/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    Desc: Chelsio T3 10GbE SANA-II driver, the units: bring-up, interrupt,
          send and receive, and the task that serves deferred requests.
*/

#include <aros/debug.h>

#include <exec/types.h>
#include <exec/execbase.h>
#include <exec/lists.h>
#include <exec/memory.h>
#include <exec/errors.h>
#include <hardware/intbits.h>
#include <dos/dos.h>
#include <devices/timer.h>
#include <devices/newstyle.h>
#include <hidd/pci.h>
#include <aros/macros.h>

#include <proto/exec.h>
#include <proto/utility.h>
#include <proto/oop.h>
#include <proto/timer.h>
#include <proto/dos.h>
#include <dos/var.h>
#include <stdio.h>

#include "cxgb.h"

#undef UtilityBase
#undef OOPBase
#define OOPBase (base->cxm_OOPBase)

static const UBYTE cxgb_broadcast[ETH_ADDRESSSIZE] =
    { 0xff, 0xff, 0xff, 0xff, 0xff, 0xff };

static void CXGB_UnitTask(void);
static ULONG CXGB_ConfigMTU(ULONG port);
static void CXGB_CheckLink(struct CXGBBase *base, struct CXGBUnit *unit);
static void CXGB_SlowEvents(struct CXGBBase *base);
void cxgb_os_pci_enable(struct adapter *a);
extern struct Device *TimerBase;

/* The service task makes no DOS calls, so it can be a bare exec task */
#define CXGB_TASK_STACK 65536


/* == small helpers ====================================================== */

static BOOL cxgb_sameaddr(const UBYTE *a, const UBYTE *b)
{
    ULONG i;

    for (i = 0; i < ETH_ADDRESSSIZE; i++)
    {
        if (a[i] != b[i])
            return FALSE;
    }
    return TRUE;
}

/*
 * A 48-bit address split for range comparisons: the first four bytes as
 * one long, the last two as a word.
 */
static void cxgb_splitaddr(const UBYTE *addr, ULONG *left, UWORD *right)
{
    *left = ((ULONG)addr[0] << 24) | ((ULONG)addr[1] << 16) |
            ((ULONG)addr[2] << 8) | addr[3];
    *right = ((UWORD)addr[4] << 8) | addr[5];
}

struct TypeStats *CXGB_FindTypeStats(struct MinList *list, ULONG packet_type)
{
    struct TypeStats *stats;

    ForeachNode(list, stats)
    {
        if (stats->packet_type == packet_type)
            return stats;
    }

    return NULL;
}

void CXGB_ReportEvents(struct CXGBBase *base, struct CXGBUnit *unit,
                        ULONG events)
{
    struct IOSana2Req *request, *tail, *next;
    struct List *list;

    list = &unit->cxu_RequestPorts[EVENT_QUEUE]->mp_MsgList;

    CXGB_PORT_LOCK(base, unit->cxu_RequestPorts[EVENT_QUEUE]);
    next = (APTR)list->lh_Head;
    tail = (APTR)&list->lh_Tail;
    while (next != tail)
    {
        request = next;
        next = (APTR)request->ios2_Req.io_Message.mn_Node.ln_Succ;

        if ((request->ios2_WireError & events) != 0)
        {
            request->ios2_WireError = events;
            Remove((APTR)request);
            request->ios2_Req.io_Message.mn_Node.ln_Type = NT_FREEMSG;
            ReplyMsg((APTR)request);
        }
    }
    CXGB_PORT_UNLOCK(base, unit->cxu_RequestPorts[EVENT_QUEUE]);
}

/* == address filtering ================================================== */

static struct AddressRange *cxgb_findrange(struct CXGBUnit *unit,
    ULONG lower_left, UWORD lower_right, ULONG upper_left, UWORD upper_right)
{
    struct AddressRange *range;

    ForeachNode(&unit->cxu_MulticastRanges, range)
    {
        if (range->lower_bound_left == lower_left &&
            range->lower_bound_right == lower_right &&
            range->upper_bound_left == upper_left &&
            range->upper_bound_right == upper_right)
            return range;
    }

    return NULL;
}

BOOL CXGB_AddMulticastRange(struct CXGBBase *base, struct CXGBUnit *unit,
                             const UBYTE *lower, const UBYTE *upper)
{
    struct AddressRange *range;
    ULONG lower_left, upper_left;
    UWORD lower_right, upper_right;

    cxgb_splitaddr(lower, &lower_left, &lower_right);
    cxgb_splitaddr(upper, &upper_left, &upper_right);

    range = cxgb_findrange(unit, lower_left, lower_right,
                            upper_left, upper_right);
    if (range)
    {
        range->add_count++;
        return TRUE;
    }

    range = AllocMem(sizeof(struct AddressRange), MEMF_PUBLIC | MEMF_CLEAR);
    if (!range)
        return FALSE;

    range->add_count = 1;
    range->lower_bound_left = lower_left;
    range->lower_bound_right = lower_right;
    range->upper_bound_left = upper_left;
    range->upper_bound_right = upper_right;

    CXGB_LIST_LOCK(base, unit);
    AddTail((struct List *)&unit->cxu_MulticastRanges, (struct Node *)range);
    CXGB_LIST_UNLOCK(base, unit);
    unit->cxu_RangeCount++;

    return TRUE;
}

BOOL CXGB_RemMulticastRange(struct CXGBBase *base, struct CXGBUnit *unit,
                             const UBYTE *lower, const UBYTE *upper)
{
    struct AddressRange *range;
    ULONG lower_left, upper_left;
    UWORD lower_right, upper_right;

    cxgb_splitaddr(lower, &lower_left, &lower_right);
    cxgb_splitaddr(upper, &upper_left, &upper_right);

    range = cxgb_findrange(unit, lower_left, lower_right,
                            upper_left, upper_right);
    if (!range)
        return FALSE;

    if (--range->add_count == 0)
    {
        CXGB_LIST_LOCK(base, unit);
        Remove((struct Node *)range);
        CXGB_LIST_UNLOCK(base, unit);
        FreeMem(range, sizeof(struct AddressRange));
        unit->cxu_RangeCount--;
    }

    return TRUE;
}

/* Called with the unit's list lock held */
BOOL CXGB_AddressFilter(struct CXGBBase *base, struct CXGBUnit *unit,
                         UBYTE *address)
{
    struct AddressRange *range;
    ULONG address_left;
    UWORD address_right;

    if (unit->cxu_Flags & IFF_PROMISC)
        return TRUE;

    /* The hardware's perfect filter already threw out foreign unicast */
    if ((address[0] & 0x1) == 0)
        return TRUE;

    if (cxgb_sameaddr(address, cxgb_broadcast))
        return TRUE;

    cxgb_splitaddr(address, &address_left, &address_right);

    ForeachNode(&unit->cxu_MulticastRanges, range)
    {
        if ((address_left > range->lower_bound_left ||
             (address_left == range->lower_bound_left &&
              address_right >= range->lower_bound_right)) &&
            (address_left < range->upper_bound_left ||
             (address_left == range->upper_bound_left &&
              address_right <= range->upper_bound_right)))
            return TRUE;
    }

    unit->cxu_SpecialStats[S2SS_ETHERNET_BADMULTICAST & 0xffff]++;
    return FALSE;
}

/* == receive delivery =================================================== */

void CXGB_CopyPacket(struct CXGBBase *base, struct CXGBUnit *unit,
                      struct IOSana2Req *request, ULONG packet_size,
                      UWORD packet_type, struct eth_frame *frame)
{
    struct Library *UtilityBase = base->cxm_UtilityBase;
    struct Opener *opener;
    UBYTE *ptr;
    BOOL filtered = FALSE;

    request->ios2_Req.io_Flags &= ~(SANA2IOF_BCAST | SANA2IOF_MCAST);
    if (cxgb_sameaddr(frame->eth_packet_dest, cxgb_broadcast))
        request->ios2_Req.io_Flags |= SANA2IOF_BCAST;
    else if ((frame->eth_packet_dest[0] & 0x1) != 0)
        request->ios2_Req.io_Flags |= SANA2IOF_MCAST;

    CopyMem(frame->eth_packet_source, request->ios2_SrcAddr, ETH_ADDRESSSIZE);
    CopyMem(frame->eth_packet_dest, request->ios2_DstAddr, ETH_ADDRESSSIZE);
    request->ios2_PacketType = packet_type;

    if ((request->ios2_Req.io_Flags & SANA2IOF_RAW) == 0)
    {
        packet_size -= ETH_HEADERSIZE;
        ptr = frame->eth_packet_data;
    }
    else
        ptr = (UBYTE *)frame;

    request->ios2_DataLength = packet_size;

    opener = request->ios2_BufferManagement;
    if (request->ios2_Req.io_Command == CMD_READ &&
        opener->filter_hook != NULL)
    {
        if (!CallHookPkt(opener->filter_hook, request, ptr))
            filtered = TRUE;
    }

    /* A rejected packet puts the request back for the next one (the
       caller took it off its queue) */
    if (filtered)
    {
        PutMsg(CXGB_QueuePort(unit, request), (struct Message *)request);
        return;
    }

    if (!opener->rx_function(request->ios2_Data, ptr, packet_size))
    {
        request->ios2_Req.io_Error = S2ERR_NO_RESOURCES;
        request->ios2_WireError = S2WERR_BUFF_ERROR;
        CXGB_ReportEvents(base, unit, S2EVENT_ERROR | S2EVENT_SOFTWARE |
                           S2EVENT_BUFF | S2EVENT_RX);
    }

    ReplyMsg((APTR)request);
}

static void CXGB_RXPacket(struct CXGBBase *base, struct CXGBUnit *unit,
                           struct eth_frame *frame, ULONG length)
{
    struct Opener *opener, *opener_tail;
    struct IOSana2Req *request, *request_tail;
    struct TypeStats *tracker;
    BOOL accepted, is_orphan = TRUE;
    UWORD packet_type;

    /* Openers, trackers and ranges change from other CPUs; all of this holds the list lock */
    CXGB_LIST_LOCK(base, unit);
    if (!CXGB_AddressFilter(base, unit, frame->eth_packet_dest))
    {
        CXGB_LIST_UNLOCK(base, unit);
        return;
    }

    /*
     * Kept unsigned: an ethertype with the high bit set would otherwise
     * sign-extend and never match an opener's ULONG packet type.
     */
    packet_type = (UWORD)AROS_BE2WORD(frame->eth_packet_type);

    unit->cxu_Stats.PacketsReceived++;

    tracker = CXGB_FindTypeStats(&unit->cxu_TypeTrackers, packet_type);
    if (tracker)
    {
        tracker->stats.PacketsReceived++;
        tracker->stats.BytesReceived += length;
    }

    opener = (APTR)unit->cxu_Openers.mlh_Head;
    opener_tail = (APTR)&unit->cxu_Openers.mlh_Tail;

    while (opener != opener_tail)
    {
        struct MsgPort *port = &opener->read_port;

        accepted = FALSE;

        /* Find the request and take it off the queue under the port's
           lock; the copy and the reply happen outside it */
        CXGB_PORT_LOCK(base, port);
        request = (APTR)port->mp_MsgList.lh_Head;
        request_tail = (APTR)&port->mp_MsgList.lh_Tail;
        while (request != request_tail)
        {
            /* An 802.3 length field matches any small-type request */
            if (request->ios2_PacketType == packet_type ||
                (request->ios2_PacketType <= ETH_MTU &&
                 packet_type <= ETH_MTU))
            {
                Remove((APTR)request);
                request->ios2_Req.io_Message.mn_Node.ln_Type = NT_FREEMSG;
                accepted = TRUE;
                break;
            }
            request = (APTR)request->ios2_Req.io_Message.mn_Node.ln_Succ;
        }
        CXGB_PORT_UNLOCK(base, port);

        if (accepted)
        {
            CXGB_CopyPacket(base, unit, request, length, packet_type, frame);
            is_orphan = FALSE;
        }

        opener = (APTR)opener->node.mln_Succ;
    }
    CXGB_LIST_UNLOCK(base, unit);

    if (is_orphan)
    {
        struct MsgPort *port = unit->cxu_RequestPorts[ADOPT_QUEUE];

        unit->cxu_Stats.UnknownTypesReceived++;

        request = CXGB_TakeHead(base, port);
        if (request)
            CXGB_CopyPacket(base, unit, request, length, packet_type, frame);
    }
}

/* == the receive ring =================================================== */

void CXGB_FlushUnit(struct CXGBBase *base, struct CXGBUnit *unit,
                     UBYTE last_queue, BYTE error)
{
    struct IOSana2Req *request;
    struct Opener *opener;
    UBYTE i;

    for (i = 0; i <= last_queue; i++)
    {
        while ((request = CXGB_TakeHead(base, unit->cxu_RequestPorts[i])) != NULL)
        {
            request->ios2_Req.io_Error = error;
            ReplyMsg((APTR)request);
        }
    }

    CXGB_LIST_LOCK(base, unit);
    ForeachNode(&unit->cxu_Openers, opener)
    {
        while ((request = CXGB_TakeHead(base, &opener->read_port)) != NULL)
        {
            request->ios2_Req.io_Error = error;
            ReplyMsg((APTR)request);
        }
    }
    CXGB_LIST_UNLOCK(base, unit);
}

/* == the rings ========================================================== */

/* == what the hardware layer calls back ================================= */

static struct CXGBUnit *cxgb_unit_of(struct adapter *adap, int port)
{
    struct CXGBBase *base = adap->os;

    return (port >= 0 && port < CXGB_MAX_UNITS) ? base->cxm_Units[port] : NULL;
}

int cxgb_os_promisc(struct port_info *port)
{
    struct CXGBUnit *unit = cxgb_unit_of(port->adapter, port->port_id);

    return unit && (unit->cxu_Flags & IFF_PROMISC);
}

/* Group addresses are all let through; CXGB_AddressFilter() sorts them */
int cxgb_os_allmulti(struct port_info *port)
{
    return 1;
}

unsigned int cxgb_os_foreach_mcaddr(struct port_info *port,
    unsigned int (*cb)(void *, struct sockaddr_dl *, unsigned int), void *arg)
{
    return 0;
}

void t3_os_set_hw_addr(adapter_t *adap, int port_idx, u8 hw_addr[])
{
    CopyMem(hw_addr, adap->port[port_idx].hw_addr, ETH_ADDRESSSIZE);
}

void t3_os_link_intr(struct port_info *pi)
{
    struct CXGBUnit *unit = cxgb_unit_of(pi->adapter, pi->port_id);

    if (unit && unit->cxu_Task)
        Signal(unit->cxu_Task, SIGBREAKF_CTRL_F);
}

void t3_os_link_changed(adapter_t *adap, int port_id, int link_status, int speed, int duplex, int fc,
                        int mac_was_reset)
{
    struct CXGBUnit *unit = cxgb_unit_of(adap, port_id);

    D(bug("[cxgb] port %d: link %s, %d Mbit\n", port_id, link_status ? "up" : "down", speed);)
    if (!unit)
        return;
    if (mac_was_reset)
    {
        struct cmac *mac = &unit->cxu_PI->mac;
        struct t3_rx_mode rm;

        t3_mac_set_mtu(mac, unit->cxu_MTU);
        t3_mac_set_address(mac, 0, unit->cxu_DevAddr);
        t3_init_rx_mode(&rm, unit->cxu_PI);
        t3_mac_set_rx_mode(mac, &rm);
    }
    if (link_status && speed > 0)
    {
        unit->cxu_SpeedMbps = speed;
        unit->cxu_Sana2Info.BPS = speed >= 4000 ? 4000000000UL : speed * 1000000UL;
    }
    if ((link_status ? TRUE : FALSE) != unit->cxu_LinkUp)
    {
        unit->cxu_LinkUp = link_status ? TRUE : FALSE;
        CXGB_ReportEvents((struct CXGBBase *)adap->os, unit, link_status ? S2EVENT_CONNECT : S2EVENT_DISCONNECT);
    }
}

void t3_os_phymod_changed(struct adapter *adap, int port_id)
{
    D(bug("[cxgb] port %d: module type %d\n", port_id, adap->port[port_id].phy.modtype);)
}

void t3_sge_err_intr_handler(adapter_t *adap)
{
    u32 status = t3_read_reg(adap, A_SG_INT_CAUSE);

    D(bug("[cxgb] queue engine error, cause %08x\n", status);)
    t3_write_reg(adap, A_SG_INT_CAUSE, status);
}

void t3_fatal_err(adapter_t *adap)
{
    struct CXGBBase *base = adap->os;

    bug("[cxgb] fatal hardware error, adapter stopped\n");
    if (base->cxm_Up)
    {
        cxgb_sge_stop(adap);
        t3_write_reg(adap, A_XGM_TX_CTRL, 0);
        t3_write_reg(adap, A_XGM_RX_CTRL, 0);
        t3_write_reg(adap, XGM_REG(A_XGM_TX_CTRL, 1), 0);
        t3_write_reg(adap, XGM_REG(A_XGM_RX_CTRL, 1), 0);
        t3_intr_disable(adap);
    }
}

void t3_sge_prep(adapter_t *adap, struct sge_params *p)
{
    int i;

    p->max_pkt_size = CXGB_JFL_BUF_MAX - sizeof(struct cpl_rx_data);
    for (i = 0; i < SGE_QSETS; i++)
    {
        struct qset_params *q = p->qset + i;

        q->coalesce_usecs = 5;
        q->polling = 0;
        q->rspq_size = CXGB_RSPQ_SIZE;
        q->fl_size = CXGB_RING_MAX;
        q->jumbo_size = CXGB_RING_MAX;
        q->jumbo_buf_size = CXGB_JFL_BUF_MAX;
        q->txq_size[TXQ_ETH] = CXGB_RING_MAX;
        q->txq_size[TXQ_OFLD] = 16;
        q->txq_size[TXQ_CTRL] = CXGB_CTRLQ_SIZE;
        q->cong_thres = 0;
    }
}

/* Register setup of the queue engine after a chip reset, as the reference's t3_sge_init */
void t3_sge_init(adapter_t *adap, struct sge_params *p)
{
    u32 ctrl;

    ctrl = F_DROPPKT | V_PKTSHIFT(2) | F_FLMODE | F_AVOIDCQOVFL | F_CQCRDTCTRL | F_CONGMODE | F_TNLFLMODE |
           F_FATLPERREN | V_HOSTPAGESIZE(12 - 11) | F_BIGENDIANINGRESS | V_USERSPACESIZE(0) | F_ISCSICOALESCING;
    if (adap->params.rev > 0 && !(adap->flags & (USING_MSIX | USING_MSI)))
        ctrl |= F_ONEINTMULTQ | F_OPTONEINTMULTQ;
    t3_write_reg(adap, A_SG_CONTROL, ctrl);
    t3_write_reg(adap, A_SG_EGR_RCQ_DRB_THRSH, V_HIRCQDRBTHRSH(512) | V_LORCQDRBTHRSH(512));
    t3_write_reg(adap, A_SG_TIMER_TICK, core_ticks_per_usec(adap) / 10);
    t3_write_reg(adap, A_SG_CMDQ_CREDIT_TH, V_THRESHOLD(32) | V_TIMEOUT(200 * core_ticks_per_usec(adap)));
    t3_write_reg(adap, A_SG_HI_DRB_HI_THRSH, adap->params.rev < T3_REV_C ? 1000 : 500);
    t3_write_reg(adap, A_SG_HI_DRB_LO_THRSH, 256);
    t3_write_reg(adap, A_SG_LO_DRB_HI_THRSH, 1000);
    t3_write_reg(adap, A_SG_LO_DRB_LO_THRSH, 256);
    t3_write_reg(adap, A_SG_OCO_BASE, V_BASE1(0xfff));
    t3_write_reg(adap, A_SG_DRB_PRI_THRESH, 63 * 1024);
}

/* == send =============================================================== */

static AROS_INTH1(CXGB_TXIntF, struct CXGBUnit *, unit)
{
    AROS_INTFUNC_INIT

    struct CXGBBase *base = unit->cxu_Base;
    struct cxgb_qset *qs = unit->cxu_QS;
    struct MsgPort *port = unit->cxu_RequestPorts[WRITE_QUEUE];
    BOOL proceed = TRUE;

    while (proceed && !IsListEmpty(&port->mp_MsgList))
    {
        struct IOSana2Req *request;
        struct Opener *opener;
        ULONG data_size, packet_size, wire_error = 0;
        UBYTE *buffer;
        BYTE error = 0;

        if (!cxgb_sge_tx_space(qs))
        {
            proceed = FALSE;
            break;
        }

        request = CXGB_TakeHead(base, port);
        if (!request)
            break;

        buffer = cxgb_sge_tx_buffer(qs);
        data_size = packet_size = request->ios2_DataLength;
        opener = request->ios2_BufferManagement;

        if ((request->ios2_Req.io_Flags & SANA2IOF_RAW) == 0)
        {
            struct eth_frame *frame = (struct eth_frame *)buffer;

            packet_size += ETH_HEADERSIZE;
            CopyMem(request->ios2_DstAddr, frame->eth_packet_dest, ETH_ADDRESSSIZE);
            CopyMem(unit->cxu_DevAddr, frame->eth_packet_source, ETH_ADDRESSSIZE);
            frame->eth_packet_type = AROS_WORD2BE((UWORD)request->ios2_PacketType);
            if (packet_size > qs->tx_buf ||
                !opener->tx_function(frame->eth_packet_data, request->ios2_Data, data_size))
                error = S2ERR_NO_RESOURCES;
        }
        else
        {
            if (packet_size > qs->tx_buf || !opener->tx_function(buffer, request->ios2_Data, data_size))
                error = S2ERR_NO_RESOURCES;
        }

        D(
            if (error == 0 && unit->cxu_TXShown < 12)
            {
                unit->cxu_TXShown++;
                bug("[cxgb] unit %u send %u: %u bytes, type %02x%02x\n", unit->cxu_Port, unit->cxu_TXShown,
                    packet_size, buffer[12], buffer[13]);
            }
        )
        if (error == 0 && cxgb_sge_tx(qs, buffer, packet_size) != 0)
            error = S2ERR_NO_RESOURCES;

        if (error != 0)
        {
            wire_error = S2WERR_BUFF_ERROR;
            CXGB_ReportEvents(base, unit, S2EVENT_ERROR | S2EVENT_SOFTWARE | S2EVENT_BUFF | S2EVENT_TX);
        }
        else
        {
            struct TypeStats *tracker;
            UWORD packet_type = ((UWORD)buffer[12] << 8) | buffer[13];

            unit->cxu_Stats.PacketsSent++;
            CXGB_LIST_LOCK(base, unit);
            tracker = CXGB_FindTypeStats(&unit->cxu_TypeTrackers, packet_type);
            if (tracker)
            {
                tracker->stats.PacketsSent++;
                tracker->stats.BytesSent += packet_size;
            }
            CXGB_LIST_UNLOCK(base, unit);
        }

        request->ios2_Req.io_Error = error;
        request->ios2_WireError = wire_error;
        ReplyMsg((APTR)request);
    }

    if (!proceed)
        unit->cxu_TXStalls++;

    /*
     * A full queue stalls the port; returned credits reopen it. Stall
     * first, then look again, so a credit that came in between is seen
     * by one side or the other (see CXGB_TXComplete).
     */
    if (proceed)
        port->mp_Flags = PA_SOFTINT;
    else
    {
        port->mp_Flags = PA_IGNORE;
        __atomic_thread_fence(__ATOMIC_SEQ_CST);
        if (cxgb_sge_tx_space(qs))
        {
            port->mp_Flags = PA_SOFTINT;
            Cause(&unit->cxu_TXInt);
        }
    }

    return FALSE;

    AROS_INTFUNC_EXIT
}

static void CXGB_TXComplete(struct CXGBUnit *unit)
{
    struct MsgPort *port = unit->cxu_RequestPorts[WRITE_QUEUE];

    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    if (port->mp_Flags == PA_IGNORE && (unit->cxu_Flags & IFF_UP) && cxgb_sge_tx_space(unit->cxu_QS))
    {
        port->mp_Flags = PA_SOFTINT;
        Cause(&unit->cxu_TXInt);
    }
}

/* == the interrupt ====================================================== */

static void CXGB_RXFrame(void *ctx, int port, const uint8_t *frame, unsigned len)
{
    struct CXGBBase *base = ctx;
    struct CXGBUnit *unit = (port >= 0 && port < CXGB_MAX_UNITS) ? base->cxm_Units[port] : NULL;

    if (unit && (unit->cxu_Flags & IFF_UP) && len >= ETH_HEADERSIZE)
        CXGB_RXPacket(base, unit, (struct eth_frame *)frame, len);
}

/* An error or link event: not from here, the slow path sleeps. Mask it and hand it to a unit task */
static void CXGB_SlowInterrupt(struct CXGBBase *base)
{
    struct adapter *adap = &base->cxm_Adapter;
    ULONG i;

    t3_write_reg(adap, A_PL_INT_ENABLE0, 0);
    (void)t3_read_reg(adap, A_PL_INT_ENABLE0);
    base->cxm_SlowPending = 1;
    for (i = 0; i < CXGB_MAX_UNITS; i++)
    {
        struct CXGBUnit *unit = base->cxm_Units[i];

        if (unit && unit->cxu_Task)
            Signal(unit->cxu_Task, SIGBREAKF_CTRL_E);
    }
}

/*
 * One interrupt for the whole adapter. The data interrupt register says
 * which response queues have work and whether there is an error or link
 * event as well.
 */
static AROS_INTH1(CXGB_IntHandlerF, struct CXGBBase *, base)
{
    AROS_INTFUNC_INIT

    struct adapter *adap = &base->cxm_Adapter;
    ULONG map, i, handled = 0;

    if (!base->cxm_Up || base->cxm_Tripped)
        return FALSE;

    if (base->cxm_MSI)
    {
        /*
         * MSI: the vector is ours alone and there is nothing to
         * acknowledge. Every queue is looked at; a wake-up that finds no
         * response is an error or link event.
         */
        map = (1UL << adap->params.nports) - 1;
    }
    else
    {
        /* Takes the interrupt request back; without it the line stays asserted */
        t3_write_reg(adap, A_PL_CLI, 0);
        map = t3_read_reg(adap, A_SG_DATA_INTR);
        if (!map)
            return FALSE;
    }

    D(
        static ULONG shown;
        if (shown < 8)
        {
            shown++;
            bug("[cxgb] interrupt %u: map %08x\n", shown, map);
        }
    )

    base->cxm_Irqs++;

    if (!base->cxm_MSI && (map & F_ERRINTR))
        CXGB_SlowInterrupt(base);

    for (i = 0; i < adap->params.nports; i++)
    {
        if ((map & (1 << i)) && (base->cxm_QSReady & (1 << i)))
        {
            struct CXGBUnit *unit;
            int n = cxgb_sge_poll(&base->cxm_QS[i], CXGB_RX_BUDGET, base->cxm_RXMap, CXGB_RXFrame, base);

            handled += n;
            if (n >= CXGB_RX_BUDGET)
                base->cxm_BudgetHits++;
            unit = base->cxm_Units[i];
            if (unit)
                CXGB_TXComplete(unit);
        }
    }

    if (base->cxm_MSI && handled == 0)
        CXGB_SlowInterrupt(base);

    /*
     * Cut-off. An interrupt this handler cannot quieten would stop the
     * whole machine without a word (the pin is shared). Only interrupts
     * that found no work count: past a rate of those the card is silenced
     * and says what it saw. Bringing the adapter up again clears it.
     */
    if (handled == 0)
    {
        struct EClockVal now;
        ULONG freq = ReadEClock(&now);
        UQUAD t = ((UQUAD)now.ev_hi << 32) | now.ev_lo;

        if (t - base->cxm_StormStart > freq)
        {
            base->cxm_StormStart = t;
            base->cxm_StormCount = 0;
        }
        if (++base->cxm_StormCount > CXGB_STORM_LIMIT)
        {
            ULONG cause0 = t3_read_reg(adap, A_PL_INT_CAUSE0), en0 = t3_read_reg(adap, A_PL_INT_ENABLE0);
            ULONG sgc = t3_read_reg(adap, A_SG_INT_CAUSE), again = t3_read_reg(adap, A_SG_DATA_INTR);

            base->cxm_Tripped = TRUE;
            t3_write_reg(adap, A_PL_INT_ENABLE0, 0);
            t3_set_reg_field(adap, A_SG_CONTROL, F_GLOBALENABLE, 0);
            cxgb_os_pci_write(adap, 4, cxgb_os_pci_read(adap, 4, 2) | 0x400, 2);
            bug("[cxgb] INTERRUPT STORM: more than %u without work in a second - card silenced. map %08x "
                "(again %08x), PL_INT_CAUSE0 %08x, PL_INT_ENABLE0 %08x, SG_INT_CAUSE %08x, responses %lu/%lu\n",
                CXGB_STORM_LIMIT, map, again, cause0, en0, sgc, base->cxm_QS[0].responses, base->cxm_QS[1].responses);
        }
    }

    return FALSE;

    AROS_INTFUNC_EXIT
}

/* == the adapter ======================================================== */

/* A control message; the queue drains through the interrupt handler */
static int CXGB_CtrlSend(struct CXGBBase *base, const void *wr, unsigned len)
{
    int tries = 1000, ret;

    while ((ret = cxgb_sge_ctrl_tx(&base->cxm_QS[0], wr, len)) == -ENOSPC && --tries)
        cxgb_os_udelay(100);
    return ret;
}

/*
 * Rev C adapters check the parity of the TP memories. Every entry of the
 * SMT, L2T and routing tables and TCB 0 is written once, so no entry is
 * read with the parity it happened to have at power-on. After FreeBSD's
 * init_tp_parity().
 */
static int CXGB_InitTPParity(struct CXGBBase *base)
{
    struct adapter *adap = &base->cxm_Adapter;
    struct cxgb_qset *qs = &base->cxm_QS[0];
    unsigned long first = qs->rx_other, want = 16 + 2048 + 2048 + 1;
    int i, ret = 0, attempts = 5;

    t3_tp_set_offload_mode(adap, 1);

    for (i = 0; i < 16 && !ret; i++)
    {
        struct cpl_smt_write_req req;

        memset(&req, 0, sizeof(req));
        req.wr.wrh_hi = htonl(V_WR_OP(FW_WROPCODE_FORWARD));
        OPCODE_TID(&req) = htonl(MK_OPCODE_TID(CPL_SMT_WRITE_REQ, i));
        req.iff = i;
        ret = CXGB_CtrlSend(base, &req, sizeof(req));
    }
    for (i = 0; i < 2048 && !ret; i++)
    {
        struct cpl_l2t_write_req req;

        memset(&req, 0, sizeof(req));
        req.wr.wrh_hi = htonl(V_WR_OP(FW_WROPCODE_FORWARD));
        OPCODE_TID(&req) = htonl(MK_OPCODE_TID(CPL_L2T_WRITE_REQ, i));
        req.params = htonl(V_L2T_W_IDX(i));
        ret = CXGB_CtrlSend(base, &req, sizeof(req));
    }
    for (i = 0; i < 2048 && !ret; i++)
    {
        struct cpl_rte_write_req req;

        memset(&req, 0, sizeof(req));
        req.wr.wrh_hi = htonl(V_WR_OP(FW_WROPCODE_FORWARD));
        OPCODE_TID(&req) = htonl(MK_OPCODE_TID(CPL_RTE_WRITE_REQ, i));
        req.l2t_idx = htonl(V_L2T_W_IDX(i));
        ret = CXGB_CtrlSend(base, &req, sizeof(req));
    }
    if (!ret)
    {
        struct cpl_set_tcb_field req;

        memset(&req, 0, sizeof(req));
        req.wr.wrh_hi = htonl(V_WR_OP(FW_WROPCODE_FORWARD));
        OPCODE_TID(&req) = htonl(MK_OPCODE_TID(CPL_SET_TCB_FIELD, 0));
        req.mask = __builtin_bswap64(1);
        ret = CXGB_CtrlSend(base, &req, sizeof(req));
    }
    if (!ret)
    {
        while (qs->rx_other - first < want)
        {
            if (!--attempts)
            {
                ret = -ETIMEDOUT;
                break;
            }
            t3_os_sleep(10);
        }
    }
    D(bug("[cxgb] TP parity initialisation: %d, %lu of %lu replies\n", ret, qs->rx_other - first, want);)
    t3_tp_set_offload_mode(adap, 0);
    return ret;
}

static void CXGB_ReleaseMSI(struct CXGBBase *base)
{
    if (base->cxm_MSI)
    {
        HIDD_PCIDevice_ReleaseVectors(base->cxm_PCIDevice);
        base->cxm_MSI = FALSE;
        base->cxm_Adapter.flags &= ~USING_MSI;
    }
}

/*
 * A port's queue set, sized for the port's MTU: send buffers of one frame,
 * a list of large receive buffers only when a frame does not fit a small
 * one, and rings halved while they would take more than their share of
 * the memory the card can reach. Needs cxm_UnitSem.
 */
static BOOL CXGB_QSetUp(struct CXGBBase *base, ULONG port)
{
    struct adapter *adap = &base->cxm_Adapter;
    struct cxgb_qset_sizes sz;
    ULONG mtu, frame, per_entry, ring = CXGB_RING_MAX;
    UQUAD share = (UQUAD)AvailMem(MEMF_31BIT) / CXGB_DMA_SHARE;
    int ret;

    if (base->cxm_QSReady & (1 << port))
        return TRUE;

    mtu = CXGB_ConfigMTU(port);
    frame = mtu + ETH_HEADERSIZE;
    sz.tx_buf = (frame + 63) & ~63UL;
    sz.jfl_buf = 0;
    if (frame + 2 + sizeof(struct cpl_rx_pkt) > CXGB_FL_BUF)
        sz.jfl_buf = (frame + 2 + sizeof(struct cpl_rx_pkt) + 255) & ~255UL;
    per_entry = CXGB_FL_BUF + sz.jfl_buf + sz.tx_buf;
    while (ring > CXGB_RING_MIN && (UQUAD)ring * per_entry > share)
        ring >>= 1;
    sz.fl_size = sz.txq_size = ring;
    sz.jfl_size = sz.jfl_buf ? ring : 0;

    /* As the reference: one interrupt for all queues only on the pin of rev > 0 */
    ret = cxgb_sge_alloc_qset(adap, &base->cxm_QS[port], port, &adap->port[port],
                              (adap->params.rev > 0 && !base->cxm_MSI) ? -1 : 0, &sz);
    if (ret)
    {
        D(bug("[cxgb] queue set %u failed (%d)\n", port, ret);)
        return FALSE;
    }
    D(bug("[cxgb] queue set %u: MTU %u, rings of %u, %u KB of buffers\n", port, mtu, ring,
          (unsigned)((UQUAD)ring * per_entry >> 10));)
    base->cxm_QSMTU[port] = mtu;
    __atomic_or_fetch(&base->cxm_QSReady, 1 << port, __ATOMIC_SEQ_CST);
    return TRUE;
}

static void CXGB_QSetsDown(struct CXGBBase *base)
{
    ULONG i;

    __atomic_store_n(&base->cxm_QSReady, 0, __ATOMIC_SEQ_CST);
    for (i = 0; i < CXGB_MAX_UNITS; i++)
        cxgb_sge_free_qset(&base->cxm_QS[i]);
}

/*
 * Hardware initialisation, the first queue set (it carries the control
 * queue, whichever port is opened first), interrupt: once, when the first
 * unit is made. Needs cxm_UnitSem.
 */
static BOOL CXGB_AdapterUp(struct CXGBBase *base)
{
    struct adapter *adap = &base->cxm_Adapter;
    static uint8_t cpus[SGE_QSETS + 1];
    static uint16_t rspq_map[RSS_TABLE_SIZE];
    int i, ret;

    if (base->cxm_Up)
        return TRUE;

    base->cxm_Tripped = FALSE;
    base->cxm_StormCount = 0;

    /* One MSI vector if the system gives one; the queue engine is set up for it by t3_sge_init() */
    {
        struct TagItem want[] = {{ tHidd_PCIVector_Min, 1 }, { tHidd_PCIVector_Max, 1 }, { TAG_DONE, 0 }};
        struct TagItem got[] = {{ tHidd_PCIVector_Int, (IPTR)-1 }, { TAG_DONE, 0 }};

        base->cxm_MSI = FALSE;
        adap->flags &= ~USING_MSI;
        if (HIDD_PCIDevice_ObtainVectors(base->cxm_PCIDevice, want))
        {
            HIDD_PCIDevice_GetVectorAttribs(base->cxm_PCIDevice, 0, got);
            if (got[0].ti_Data != (IPTR)-1)
            {
                base->cxm_MSI = TRUE;
                base->cxm_MSIInt = got[0].ti_Data;
                adap->flags |= USING_MSI;
            }
            else
                HIDD_PCIDevice_ReleaseVectors(base->cxm_PCIDevice);
        }
        D(bug("[cxgb] interrupt: %s\n", base->cxm_MSI ? "MSI" : "PCI pin");)
    }

    D(bug("[cxgb] bring-up: hardware\n");)
    ret = t3_init_hw(adap, 0);
    if (ret)
    {
        D(bug("[cxgb] hardware initialisation failed (%d)\n", ret);)
        CXGB_ReleaseMSI(base);
        return FALSE;
    }
    t3_set_reg_field(adap, A_TP_PARA_REG5, 0, F_RXDDPOFFINIT);
    t3_write_reg(adap, A_ULPRX_TDDP_PSZ, V_HPZ0(0));

    if (!CXGB_QSetUp(base, 0))
    {
        CXGB_ReleaseMSI(base);
        return FALSE;
    }

    for (i = 0; i < SGE_QSETS; i++)
        cpus[i] = i;
    cpus[SGE_QSETS] = 0xff;
    for (i = 0; i < RSS_TABLE_SIZE / 2; i++)
    {
        rspq_map[i] = 0;
        rspq_map[i + RSS_TABLE_SIZE / 2] = adap->params.nports > 1 ? 1 : 0;
    }
    t3_config_rss(adap, F_RQFEEDBACKENABLE | F_TNLLKPEN | F_TNLMAPEN | F_TNLPRTEN | F_TNL2TUPEN | F_TNL4TUPEN |
                  F_OFDMAPEN | F_RRCPLMAPEN | V_RRCPLCPUSIZE(6) | F_HASHTOEPLITZ, cpus, rspq_map);

    t3_intr_clear(adap);

    /* The handler is in place before the queue engine can raise anything */
    base->cxm_IRQHandler.is_Node.ln_Type = NT_INTERRUPT;
    base->cxm_IRQHandler.is_Node.ln_Name = "cxgb.device";
    base->cxm_IRQHandler.is_Code = (VOID_FUNC)CXGB_IntHandlerF;
    base->cxm_IRQHandler.is_Data = base;
    base->cxm_Up = TRUE;
    cxgb_os_pci_enable(adap);
    D(bug("[cxgb] bring-up: queues ready, adding the interrupt handler\n");)
    if (base->cxm_MSI)
        AddIntServer(INTB_KERNEL + base->cxm_MSIInt, &base->cxm_IRQHandler);
    else if (!HIDD_PCIDevice_AddInterrupt(base->cxm_PCIDevice, &base->cxm_IRQHandler))
    {
        D(bug("[cxgb] no interrupt\n");)
        base->cxm_Up = FALSE;
        CXGB_QSetsDown(base);
        return FALSE;
    }
    base->cxm_IRQAdded = TRUE;

    D(bug("[cxgb] bring-up: starting the queue engine\n");)
    cxgb_sge_start(adap);
    D(bug("[cxgb] bring-up: enabling interrupts\n");)
    t3_intr_enable(adap);
    if (adap->params.rev >= T3_REV_C && !(adap->flags & TP_PARITY_INIT) && is_offload(adap)
        && CXGB_InitTPParity(base) == 0)
        adap->flags |= TP_PARITY_INIT;
    if (adap->flags & TP_PARITY_INIT)
    {
        t3_write_reg(adap, A_TP_INT_CAUSE, F_CMCACHEPERR | F_ARPLUTPERR);
        t3_write_reg(adap, A_TP_INT_ENABLE, 0x7fbfffff);
    }
    D(bug("[cxgb] bring-up: binding queues\n");)

    for (i = 0; i < (int)adap->params.nports; i++)
    {
        struct mngt_pktsched_wr req;

        memset(&req, 0, sizeof(req));
        req.wr.wrh_hi = htonl(V_WR_OP(FW_WROPCODE_MNGT));
        req.mngt_opcode = FW_MNGTOPCODE_PKTSCHED_SET;
        req.sched = 1;
        req.idx = i;
        req.min = -1;
        req.max = -1;
        req.binding = adap->port[i].tx_chan;
        cxgb_sge_ctrl_tx(&base->cxm_QS[0], &req, sizeof(req));
    }
    D(bug("[cxgb] adapter up, %u queue sets\n", adap->params.nports);)
    return TRUE;
}

/* The chip raises nothing more and the handler is gone; the units and the queues are still there */
void CXGB_AdapterStop(struct CXGBBase *base)
{
    struct adapter *adap = &base->cxm_Adapter;

    ObtainSemaphore(&base->cxm_HWSem);
    if (!base->cxm_Up)
    {
        ReleaseSemaphore(&base->cxm_HWSem);
        return;
    }
    t3_intr_disable(adap);
    cxgb_sge_stop(adap);
    base->cxm_Up = FALSE;
    ReleaseSemaphore(&base->cxm_HWSem);
    if (base->cxm_IRQAdded)
    {
        if (base->cxm_MSI)
        {
            RemIntServer(INTB_KERNEL + base->cxm_MSIInt, &base->cxm_IRQHandler);
            HIDD_PCIDevice_ReleaseVectors(base->cxm_PCIDevice);
            base->cxm_MSI = FALSE;
        }
        else
            HIDD_PCIDevice_RemoveInterrupt(base->cxm_PCIDevice, &base->cxm_IRQHandler);
        base->cxm_IRQAdded = FALSE;
    }
}

/* After CXGB_AdapterStop() and when no unit is left */
void CXGB_AdapterDown(struct CXGBBase *base)
{
    struct adapter *adap = &base->cxm_Adapter;
    int i;

    CXGB_AdapterStop(base);
    base->cxm_Tripped = FALSE;
    if (!base->cxm_QSReady)
        return;
    /* The chip must forget the DMA memory before it goes back; as the reference, wait for it to answer again */
    t3_write_reg(adap, A_PL_RST, F_CRSTWRM | F_CRSTWRMMODE);
    for (i = 0; i < 10; i++)
    {
        msleep(50);
        if (cxgb_os_pci_read(adap, 0, 2) == 0x1425)
            break;
    }
    CXGB_QSetsDown(base);
}

/* == bringing a port up and down ======================================== */

void CXGB_SetMACAddress(struct CXGBUnit *unit, const UBYTE *addr)
{
    struct CXGBBase *base = unit->cxu_Base;

    ObtainSemaphore(&base->cxm_HWSem);
    CopyMem((APTR)addr, unit->cxu_PI->hw_addr, ETH_ADDRESSSIZE);
    if (unit->cxu_Flags & IFF_UP)
        t3_mac_set_address(&unit->cxu_PI->mac, 0, unit->cxu_PI->hw_addr);
    ReleaseSemaphore(&base->cxm_HWSem);
}

void CXGB_GoOnline(struct CXGBBase *base, struct CXGBUnit *unit)
{
    struct adapter *adap = &base->cxm_Adapter;
    struct port_info *pi = unit->cxu_PI;
    struct cmac *mac = &pi->mac;
    struct t3_rx_mode rm;

    unit->cxu_Stats.PacketsSent = 0;
    unit->cxu_Stats.PacketsReceived = 0;
    unit->cxu_Stats.BadData = 0;
    unit->cxu_Stats.Overruns = 0;
    unit->cxu_Stats.UnknownTypesReceived = 0;

    ObtainSemaphore(&base->cxm_HWSem);
    CopyMem(unit->cxu_DevAddr, pi->hw_addr, ETH_ADDRESSSIZE);
    t3_port_intr_enable(adap, pi->port_id);
    t3_mac_init(mac);
    t3_mac_set_mtu(mac, unit->cxu_MTU);
    t3_mac_set_address(mac, 0, pi->hw_addr);
    t3_init_rx_mode(&rm, pi);
    unit->cxu_Flags |= IFF_UP;
    t3_mac_set_rx_mode(mac, &rm);
    t3_link_start(&pi->phy, mac, &pi->link_config);
    t3_mac_enable(mac, MAC_DIRECTION_RX | MAC_DIRECTION_TX);
    ReleaseSemaphore(&base->cxm_HWSem);

    unit->cxu_RequestPorts[WRITE_QUEUE]->mp_Flags = PA_SOFTINT;
    D(bug("[cxgb] unit %u online\n", unit->cxu_Port);)
    CXGB_ReportEvents(base, unit, S2EVENT_ONLINE);
}

void CXGB_GoOffline(struct CXGBBase *base, struct CXGBUnit *unit)
{
    struct adapter *adap = &base->cxm_Adapter;
    struct port_info *pi = unit->cxu_PI;
    struct IOSana2Req *request;
    BOOL was_up;

    unit->cxu_Flags &= ~IFF_UP;
    unit->cxu_RequestPorts[WRITE_QUEUE]->mp_Flags = PA_IGNORE;

    ObtainSemaphore(&base->cxm_HWSem);
    t3_port_intr_disable(adap, pi->port_id);
    t3_mac_disable(&pi->mac, MAC_DIRECTION_RX | MAC_DIRECTION_TX);
    pi->link_config.link_ok = 0;
    pi->phy.ops->power_down(&pi->phy, 1);
    was_up = unit->cxu_LinkUp;
    unit->cxu_LinkUp = FALSE;
    ReleaseSemaphore(&base->cxm_HWSem);

    while ((request = CXGB_TakeHead(base, unit->cxu_RequestPorts[WRITE_QUEUE])) != NULL)
    {
        request->ios2_Req.io_Error = S2ERR_OUTOFSERVICE;
        request->ios2_WireError = S2WERR_UNIT_OFFLINE;
        ReplyMsg((APTR)request);
    }

    CXGB_ReportEvents(base, unit, was_up ? S2EVENT_OFFLINE | S2EVENT_DISCONNECT : S2EVENT_OFFLINE);
}

/* What the interrupt left for a task: error and link events of the whole adapter */
static void CXGB_SlowEvents(struct CXGBBase *base)
{
    struct adapter *adap = &base->cxm_Adapter;

    ObtainSemaphore(&base->cxm_HWSem);
    if (base->cxm_Up && __atomic_exchange_n(&base->cxm_SlowPending, 0, __ATOMIC_SEQ_CST))
    {
        t3_slow_intr_handler(adap);
        t3_write_reg(adap, A_PL_INT_ENABLE0, adap->slow_intr_mask);
        (void)t3_read_reg(adap, A_PL_INT_ENABLE0);
    }
    ReleaseSemaphore(&base->cxm_HWSem);
}

/*
 * On the timer. The link is looked at after a link event, and otherwise
 * only while it is down, in doubt, or the PHY cannot report changes.
 */
static void CXGB_CheckLink(struct CXGBBase *base, struct CXGBUnit *unit)
{
    struct adapter *adap = &base->cxm_Adapter;
    struct port_info *pi = unit->cxu_PI;
    BOOL event = unit->cxu_LinkEvent;

    unit->cxu_LinkEvent = FALSE;
    CXGB_SlowEvents(base);

    D(
        if (!event)
        {
            struct cxgb_qset *qs = unit->cxu_QS;
            ULONG irqs = base->cxm_Irqs, hits = base->cxm_BudgetHits;
            ULONG rx = qs->rx_frames, tx = qs->eth.sent, rsp = qs->responses, st = unit->cxu_TXStalls;

            if (rx - unit->cxu_LastRX + tx - unit->cxu_LastTX > 2000)
                bug("[cxgb] unit %u last second: %u interrupts, %u responses, %u frames in, %u frames out, "
                    "%u receive-limit hits, %u send stalls, send queue %u/%u\n", unit->cxu_Port,
                    irqs - unit->cxu_LastIrqs, rsp - unit->cxu_LastRsp, rx - unit->cxu_LastRX, tx - unit->cxu_LastTX,
                    hits - unit->cxu_LastHits, st - unit->cxu_LastStalls, qs->eth.in_use, qs->eth.size);
            unit->cxu_LastIrqs = irqs; unit->cxu_LastHits = hits; unit->cxu_LastRX = rx; unit->cxu_LastTX = tx;
            unit->cxu_LastRsp = rsp; unit->cxu_LastStalls = st;
        }
    )

    ObtainSemaphore(&base->cxm_HWSem);
    if (base->cxm_Up && (unit->cxu_Flags & IFF_UP) &&
        (event || pi->link_fault || !(pi->phy.caps & SUPPORTED_LINK_IRQ) || !pi->link_config.link_ok))
    {
        D(
            if (unit->cxu_LinkChecks < 40)
            {
                unit->cxu_LinkChecks++;
                bug("[cxgb] unit %u link check %u: event %d, fault %d, ok %d, faults so far %u\n", unit->cxu_Port,
                    unit->cxu_LinkChecks, event, pi->link_fault, pi->link_config.link_ok,
                    (unsigned)pi->mac.stats.link_faults);
            }
        )
        t3_link_changed(adap, unit->cxu_Port);
    }
    ReleaseSemaphore(&base->cxm_HWSem);
}

static void CXGB_UnitTask(void)
{
    struct CXGBUnit *unit =
        (struct CXGBUnit *)FindTask(NULL)->tc_UserData;
    struct CXGBBase *base = unit->cxu_Base;
    struct MsgPort *input, *timerport = NULL;
    struct timerequest *timerreq = NULL;
    struct IOSana2Req *request;
    BOOL timeropen = FALSE, timerpending = FALSE, running = FALSE;
    ULONG inputsig = 0, timersig = 0, sigs;

    input = CreateMsgPort();
    timerport = CreateMsgPort();
    if (timerport)
        timerreq = (struct timerequest *)
            CreateIORequest(timerport, sizeof(struct timerequest));
    if (timerreq &&
        OpenDevice((CONST_STRPTR)"timer.device", UNIT_VBLANK,
                   (struct IORequest *)timerreq, 0) == 0)
        timeropen = TRUE;

    if (input && timeropen)
    {
        unit->cxu_InputPort = input;
        inputsig = 1UL << input->mp_SigBit;
        timersig = 1UL << timerport->mp_SigBit;
        running = TRUE;

        timerreq->tr_node.io_Command = TR_ADDREQUEST;
        timerreq->tr_time.tv_secs = 1;
        timerreq->tr_time.tv_micro = 0;
        SendIO((struct IORequest *)timerreq);
        timerpending = TRUE;

        Signal(unit->cxu_DeathWatch, SIGF_SINGLE);
    }

    while (running)
    {
        sigs = Wait(inputsig | timersig | SIGBREAKF_CTRL_C | SIGBREAKF_CTRL_E | SIGBREAKF_CTRL_F);

        if (sigs & SIGBREAKF_CTRL_C)
            running = FALSE;

        if (sigs & inputsig)
        {
            while ((request = CXGB_TakeHead(base, input)) != NULL)
            {
                ObtainSemaphore(&unit->cxu_Lock);
                CXGB_HandleRequest(base, request);
            }
        }

        /* The interrupt saw an error or link event: serve it now */
        if (sigs & SIGBREAKF_CTRL_E)
            CXGB_SlowEvents(base);

        /*
         * A link event on this port. The check waits a quarter of a
         * second, as the reference does: looked at any sooner, a link
         * that is still settling reads as a fault.
         */
        if ((sigs & SIGBREAKF_CTRL_F) && running && timerpending)
        {
            AbortIO((struct IORequest *)timerreq);
            WaitIO((struct IORequest *)timerreq);
            SetSignal(0, timersig);
            timerreq->tr_node.io_Command = TR_ADDREQUEST;
            timerreq->tr_time.tv_secs = 0;
            timerreq->tr_time.tv_micro = 250000;
            SendIO((struct IORequest *)timerreq);
            unit->cxu_LinkEvent = TRUE;
            sigs &= ~timersig;
        }

        if (sigs & timersig)
        {
            if (GetMsg(timerport))
            {
                timerpending = FALSE;

                ObtainSemaphore(&unit->cxu_Lock);
                CXGB_CheckLink(base, unit);
                ReleaseSemaphore(&unit->cxu_Lock);

                if (running)
                {
                    timerreq->tr_node.io_Command = TR_ADDREQUEST;
                    timerreq->tr_time.tv_secs = 1;
                    timerreq->tr_time.tv_micro = 0;
                    SendIO((struct IORequest *)timerreq);
                    timerpending = TRUE;
                }
            }
        }
    }

    unit->cxu_InputPort = NULL;

    if (timeropen)
    {
        if (timerpending)
        {
            AbortIO((struct IORequest *)timerreq);
            WaitIO((struct IORequest *)timerreq);
        }
        CloseDevice((struct IORequest *)timerreq);
    }
    if (timerreq)
        DeleteIORequest((struct IORequest *)timerreq);
    if (timerport)
        DeleteMsgPort(timerport);
    if (input)
    {
        while ((request = CXGB_TakeHead(base, input)) != NULL)
        {
            request->ios2_Req.io_Error = IOERR_ABORTED;
            ReplyMsg((APTR)request);
        }
        DeleteMsgPort(input);
    }

    /*
     * The stack and task structure are on tc_MemEntry, so returning -
     * which removes the task - also frees them. Nothing of the unit may
     * be touched after the signal.
     */
    Forbid();
    unit->cxu_Task = NULL;
    Signal(unit->cxu_DeathWatch, SIGF_SINGLE);
}

/* == unit lifetime ====================================================== */

/*
 * The MTU comes from ENV:SYS/Net/cxgb/unit<N>/MTU, read once when the
 * unit is made, as the other AROS drivers with jumbo frames do it; the
 * stack takes it from the device query. Absent or out of range: 1500.
 */
static ULONG CXGB_ConfigMTU(ULONG port)
{
    ULONG mtu = ETH_MTU;
    struct Library *DOSBase;

    if ((DOSBase = OpenLibrary((CONST_STRPTR)"dos.library", 36)) != NULL)
    {
        char name[48], value[16];
        LONG v = 0;

        snprintf(name, sizeof(name), CXGB_ENV_MTU, (unsigned long)port);
        if (GetVar((CONST_STRPTR)name, value, sizeof(value), LV_VAR) > 0)
        {
            if (StrToLong(value, &v) > 0 && v >= 576 && v <= CXGB_MAX_MTU)
                mtu = (ULONG)v;
            else
            {
                D(bug("[cxgb] ignoring out-of-range %s='%s'\n", name, value);)
            }
        }
        CloseLibrary(DOSBase);
    }
    D(bug("[cxgb] unit %u MTU %u\n", port, mtu);)
    return mtu;
}

struct CXGBUnit *CXGB_CreateUnit(struct CXGBBase *base, ULONG port)
{
    struct adapter *adap = &base->cxm_Adapter;
    struct CXGBUnit *unit;
    struct Task *task;
    struct MemList *ml;
    UBYTE *stack;
    ULONG i;

    if (port >= adap->params.nports)
        return NULL;
    if (!CXGB_AdapterUp(base) || !CXGB_QSetUp(base, port))
        return NULL;

    unit = AllocMem(sizeof(struct CXGBUnit), MEMF_PUBLIC | MEMF_CLEAR);
    if (!unit)
        return NULL;

    unit->cxu_Base = base;
    unit->cxu_Port = port;
    unit->cxu_PI = &adap->port[port];
    unit->cxu_QS = &base->cxm_QS[port];
    unit->cxu_MTU = base->cxm_QSMTU[port];
    unit->cxu_SpeedMbps = 10000;
    InitSemaphore(&unit->cxu_Lock);
    NEWLIST(&unit->cxu_Openers);
    NEWLIST(&unit->cxu_MulticastRanges);
    NEWLIST(&unit->cxu_TypeTrackers);

    unit->cxu_TXInt.is_Node.ln_Type = NT_INTERRUPT;
    unit->cxu_TXInt.is_Node.ln_Name = "cxgb tx";
    unit->cxu_TXInt.is_Code = (VOID_FUNC)CXGB_TXIntF;
    unit->cxu_TXInt.is_Data = unit;

    for (i = 0; i < REQUEST_QUEUE_COUNT; i++)
    {
        struct MsgPort *mp = AllocMem(sizeof(struct MsgPort), MEMF_PUBLIC | MEMF_CLEAR);

        unit->cxu_RequestPorts[i] = mp;
        if (!mp)
        {
            CXGB_DeleteUnit(base, unit);
            return NULL;
        }
        NEWLIST(&mp->mp_MsgList);
        mp->mp_Flags = PA_IGNORE;
        mp->mp_SigTask = &unit->cxu_TXInt;
    }

    CopyMem(unit->cxu_PI->hw_addr, unit->cxu_OrgAddr, ETH_ADDRESSSIZE);
    CopyMem(unit->cxu_OrgAddr, unit->cxu_DevAddr, ETH_ADDRESSSIZE);
    D(bug("[cxgb] unit %u: station address %02x:%02x:%02x:%02x:%02x:%02x\n", port,
          unit->cxu_OrgAddr[0], unit->cxu_OrgAddr[1], unit->cxu_OrgAddr[2],
          unit->cxu_OrgAddr[3], unit->cxu_OrgAddr[4], unit->cxu_OrgAddr[5]);)

    unit->cxu_Sana2Info.SizeAvailable = sizeof(struct Sana2DeviceQuery);
    unit->cxu_Sana2Info.SizeSupplied = sizeof(struct Sana2DeviceQuery);
    unit->cxu_Sana2Info.DevQueryFormat = 0;
    unit->cxu_Sana2Info.DeviceLevel = 0;
    unit->cxu_Sana2Info.AddrFieldSize = 8 * ETH_ADDRESSSIZE;
    unit->cxu_Sana2Info.MTU = unit->cxu_MTU;
    unit->cxu_Sana2Info.BPS = 4000000000UL;     /* the field is 32 bits wide */
    unit->cxu_Sana2Info.HardwareType = S2WireType_Ethernet;

    task = AllocMem(sizeof(struct Task), MEMF_PUBLIC | MEMF_CLEAR);
    stack = AllocMem(CXGB_TASK_STACK, MEMF_PUBLIC);
    ml = AllocMem(sizeof(struct MemList) + sizeof(struct MemEntry), MEMF_PUBLIC | MEMF_CLEAR);
    if (!task || !stack || !ml)
    {
        if (task)
            FreeMem(task, sizeof(struct Task));
        if (stack)
            FreeMem(stack, CXGB_TASK_STACK);
        if (ml)
            FreeMem(ml, sizeof(struct MemList) + sizeof(struct MemEntry));
        CXGB_DeleteUnit(base, unit);
        return NULL;
    }

    ml->ml_NumEntries = 2;
    ml->ml_ME[0].me_Addr = task;
    ml->ml_ME[0].me_Length = sizeof(struct Task);
    ml->ml_ME[1].me_Addr = stack;
    ml->ml_ME[1].me_Length = CXGB_TASK_STACK;

    task->tc_Node.ln_Type = NT_TASK;
    task->tc_Node.ln_Pri = 0;
    task->tc_Node.ln_Name = "cxgb.device";
    task->tc_SPLower = stack;
    task->tc_SPUpper = stack + CXGB_TASK_STACK;
    task->tc_SPReg = stack + CXGB_TASK_STACK;
    NEWLIST(&task->tc_MemEntry);
    AddTail(&task->tc_MemEntry, (struct Node *)ml);
    task->tc_UserData = unit;

    unit->cxu_Task = task;
    unit->cxu_DeathWatch = FindTask(NULL);
    SetSignal(0, SIGF_SINGLE);

    if (AddTask(task, CXGB_UnitTask, NULL) == NULL)
    {
        unit->cxu_Task = NULL;
        FreeMem(ml, sizeof(struct MemList) + sizeof(struct MemEntry));
        FreeMem(stack, CXGB_TASK_STACK);
        FreeMem(task, sizeof(struct Task));
        CXGB_DeleteUnit(base, unit);
        return NULL;
    }

    Wait(SIGF_SINGLE);
    if (!unit->cxu_InputPort)
    {
        CXGB_DeleteUnit(base, unit);
        return NULL;
    }

    base->cxm_Units[port] = unit;
    D(bug("[cxgb] unit %u ready\n", port);)
    return unit;
}

void CXGB_DeleteUnit(struct CXGBBase *base, struct CXGBUnit *unit)
{
    BOOL alive;
    ULONG i;

    if (!unit)
        return;

    if (unit->cxu_Flags & IFF_UP)
        CXGB_GoOffline(base, unit);

    /* The interrupt must stop seeing the unit before it goes */
    Disable();
    if (base->cxm_Units[unit->cxu_Port] == unit)
        base->cxm_Units[unit->cxu_Port] = NULL;
    Enable();

    unit->cxu_DeathWatch = FindTask(NULL);
    Forbid();
    alive = (unit->cxu_Task != NULL);
    if (alive)
        Signal(unit->cxu_Task, SIGBREAKF_CTRL_C);
    Permit();
    if (alive)
        Wait(SIGF_SINGLE);

    for (i = 0; i < REQUEST_QUEUE_COUNT; i++)
    {
        if (!unit->cxu_RequestPorts[i])
            break;
    }
    if (i == REQUEST_QUEUE_COUNT)
        CXGB_FlushUnit(base, unit, GENERAL_QUEUE, IOERR_ABORTED);

    for (i = 0; i < REQUEST_QUEUE_COUNT; i++)
    {
        if (unit->cxu_RequestPorts[i])
            FreeMem(unit->cxu_RequestPorts[i], sizeof(struct MsgPort));
    }

    FreeMem(unit, sizeof(struct CXGBUnit));
}
