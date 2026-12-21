/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    Desc: DesignWare MAC SANA-II driver, the unit: rings, interrupts and
          the process that serves deferred requests.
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
#include <aros/macros.h>

#include <proto/exec.h>
#include <proto/utility.h>
#include <proto/dos.h>

#include "dwmac.h"
#include "dwmac_unit_hw.h"

#undef UtilityBase

static const UBYTE dwmac_broadcast[ETH_ADDRESSSIZE] =
    { 0xff, 0xff, 0xff, 0xff, 0xff, 0xff };

static void DWMAC_TXComplete(struct DWMACUnit *unit);
static void DWMAC_UnitTask(void);

/* The service task makes no DOS calls, so it can be a bare exec task */
#define DWMAC_TASK_STACK 32768

/* == small helpers ====================================================== */

static ULONG dwmac_next_index(ULONG index, ULONG count)
{
    index++;
    return (index == count) ? 0 : index;
}

static BOOL dwmac_sameaddr(const UBYTE *a, const UBYTE *b)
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
static void dwmac_splitaddr(const UBYTE *addr, ULONG *left, UWORD *right)
{
    *left = ((ULONG)addr[0] << 24) | ((ULONG)addr[1] << 16) |
            ((ULONG)addr[2] << 8) | addr[3];
    *right = ((UWORD)addr[4] << 8) | addr[5];
}

struct TypeStats *DWMAC_FindTypeStats(struct MinList *list, ULONG packet_type)
{
    struct TypeStats *stats;

    ForeachNode(list, stats)
    {
        if (stats->packet_type == packet_type)
            return stats;
    }

    return NULL;
}

void DWMAC_ReportEvents(struct DWMACBase *base, struct DWMACUnit *unit,
                        ULONG events)
{
    struct IOSana2Req *request, *tail, *next;
    struct List *list;

    list = &unit->dwu_RequestPorts[EVENT_QUEUE]->mp_MsgList;

    DWMAC_PORT_LOCK(base, unit->dwu_RequestPorts[EVENT_QUEUE]);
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
            ReplyMsg((APTR)request);
        }
    }
    DWMAC_PORT_UNLOCK(base, unit->dwu_RequestPorts[EVENT_QUEUE]);
}

/* == address filtering ================================================== */

static struct AddressRange *dwmac_findrange(struct DWMACUnit *unit,
    ULONG lower_left, UWORD lower_right, ULONG upper_left, UWORD upper_right)
{
    struct AddressRange *range;

    ForeachNode(&unit->dwu_MulticastRanges, range)
    {
        if (range->lower_bound_left == lower_left &&
            range->lower_bound_right == lower_right &&
            range->upper_bound_left == upper_left &&
            range->upper_bound_right == upper_right)
            return range;
    }

    return NULL;
}

BOOL DWMAC_AddMulticastRange(struct DWMACBase *base, struct DWMACUnit *unit,
                             const UBYTE *lower, const UBYTE *upper)
{
    struct AddressRange *range;
    ULONG lower_left, upper_left;
    UWORD lower_right, upper_right;

    dwmac_splitaddr(lower, &lower_left, &lower_right);
    dwmac_splitaddr(upper, &upper_left, &upper_right);

    range = dwmac_findrange(unit, lower_left, lower_right,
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

    Disable();
    AddTail((struct List *)&unit->dwu_MulticastRanges, (struct Node *)range);
    Enable();
    unit->dwu_RangeCount++;

    return TRUE;
}

BOOL DWMAC_RemMulticastRange(struct DWMACBase *base, struct DWMACUnit *unit,
                             const UBYTE *lower, const UBYTE *upper)
{
    struct AddressRange *range;
    ULONG lower_left, upper_left;
    UWORD lower_right, upper_right;

    dwmac_splitaddr(lower, &lower_left, &lower_right);
    dwmac_splitaddr(upper, &upper_left, &upper_right);

    range = dwmac_findrange(unit, lower_left, lower_right,
                            upper_left, upper_right);
    if (!range)
        return FALSE;

    if (--range->add_count == 0)
    {
        Disable();
        Remove((struct Node *)range);
        Enable();
        FreeMem(range, sizeof(struct AddressRange));
        unit->dwu_RangeCount--;
    }

    return TRUE;
}

BOOL DWMAC_AddressFilter(struct DWMACBase *base, struct DWMACUnit *unit,
                         UBYTE *address)
{
    struct AddressRange *range;
    ULONG address_left;
    UWORD address_right;

    if (unit->dwu_Flags & IFF_PROMISC)
        return TRUE;

    /* The hardware's perfect filter already threw out foreign unicast */
    if ((address[0] & 0x1) == 0)
        return TRUE;

    if (dwmac_sameaddr(address, dwmac_broadcast))
        return TRUE;

    dwmac_splitaddr(address, &address_left, &address_right);

    ForeachNode(&unit->dwu_MulticastRanges, range)
    {
        if ((address_left > range->lower_bound_left ||
             (address_left == range->lower_bound_left &&
              address_right >= range->lower_bound_right)) &&
            (address_left < range->upper_bound_left ||
             (address_left == range->upper_bound_left &&
              address_right <= range->upper_bound_right)))
            return TRUE;
    }

    unit->dwu_SpecialStats[S2SS_ETHERNET_BADMULTICAST & 0xffff]++;
    return FALSE;
}

/* == receive delivery =================================================== */

void DWMAC_CopyPacket(struct DWMACBase *base, struct DWMACUnit *unit,
                      struct IOSana2Req *request, ULONG packet_size,
                      UWORD packet_type, struct eth_frame *frame)
{
    struct Library *UtilityBase = base->dwm_UtilityBase;
    struct Opener *opener;
    UBYTE *ptr;
    BOOL filtered = FALSE;

    request->ios2_Req.io_Flags &= ~(SANA2IOF_BCAST | SANA2IOF_MCAST);
    if (dwmac_sameaddr(frame->eth_packet_dest, dwmac_broadcast))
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
        PutMsg(DWMAC_QueuePort(unit, request), (struct Message *)request);
        return;
    }

    if (!opener->rx_function(request->ios2_Data, ptr, packet_size))
    {
        request->ios2_Req.io_Error = S2ERR_NO_RESOURCES;
        request->ios2_WireError = S2WERR_BUFF_ERROR;
        DWMAC_ReportEvents(base, unit, S2EVENT_ERROR | S2EVENT_SOFTWARE |
                           S2EVENT_BUFF | S2EVENT_RX);
    }

    ReplyMsg((APTR)request);
}

void DWMAC_RXPacket(struct DWMACBase *base, struct DWMACUnit *unit,
                    struct eth_frame *frame, ULONG length)
{
    struct Opener *opener, *opener_tail;
    struct IOSana2Req *request, *request_tail;
    struct TypeStats *tracker;
    BOOL accepted, is_orphan = TRUE;
    UWORD packet_type;

    if (!DWMAC_AddressFilter(base, unit, frame->eth_packet_dest))
        return;

    /*
     * Kept unsigned: an ethertype with the high bit set would otherwise
     * sign-extend and never match an opener's ULONG packet type.
     */
    packet_type = (UWORD)AROS_BE2WORD(frame->eth_packet_type);

    unit->dwu_Stats.PacketsReceived++;

    tracker = DWMAC_FindTypeStats(&unit->dwu_TypeTrackers, packet_type);
    if (tracker)
    {
        tracker->stats.PacketsReceived++;
        tracker->stats.BytesReceived += length;
    }

    /* Openers come and go from other CPUs; the walk holds the list lock */
    DWMAC_LIST_LOCK(base, unit);
    opener = (APTR)unit->dwu_Openers.mlh_Head;
    opener_tail = (APTR)&unit->dwu_Openers.mlh_Tail;

    while (opener != opener_tail)
    {
        struct MsgPort *port = &opener->read_port;

        accepted = FALSE;

        /* Find the request and take it off the queue under the port's
           lock; the copy and the reply happen outside it */
        DWMAC_PORT_LOCK(base, port);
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
                accepted = TRUE;
                break;
            }
            request = (APTR)request->ios2_Req.io_Message.mn_Node.ln_Succ;
        }
        DWMAC_PORT_UNLOCK(base, port);

        if (accepted)
        {
            DWMAC_CopyPacket(base, unit, request, length, packet_type, frame);
            is_orphan = FALSE;
        }

        opener = (APTR)opener->node.mln_Succ;
    }
    DWMAC_LIST_UNLOCK(base, unit);

    if (is_orphan)
    {
        struct MsgPort *port = unit->dwu_RequestPorts[ADOPT_QUEUE];

        unit->dwu_Stats.UnknownTypesReceived++;

        DWMAC_PORT_LOCK(base, port);
        request = (APTR)RemHead(&port->mp_MsgList);
        DWMAC_PORT_UNLOCK(base, port);
        if (request)
            DWMAC_CopyPacket(base, unit, request, length, packet_type, frame);
    }
}

/* == the transmit ring ================================================== */

static void dwmac_transmit(struct DWMACUnit *unit)
{
    struct DWMACBase *base = unit->dwu_Base;
    struct MsgPort *port = unit->dwu_RequestPorts[WRITE_QUEUE];
    const struct DWMACUnitOps *ops = unit->dwu_Ops;
    ULONG tx_count = ops->tx_count;
    BOOL guarded = unit->dwu_HW->gmac3;
    BOOL proceed = TRUE, reschedule = FALSE;

    while (proceed && !IsListEmpty(&port->mp_MsgList))
    {
        ULONG slot, next, generation = 0;
        UBYTE *buffer;
        struct IOSana2Req *request;
        struct Opener *opener;
        ULONG data_size, packet_size, wire_error = 0;
        BYTE error = 0;

        if (guarded)
        {
            DWMAC_SpinLock(base, &unit->dwu_DMAGate);
            if (!unit->dwu_DMARunning)
            {
                DWMAC_SpinUnlock(base, &unit->dwu_DMAGate);
                return;
            }
            generation = unit->dwu_DMAGeneration;
        }
        slot = unit->dwu_TXHead;
        next = dwmac_next_index(slot, tx_count);
        if (next == unit->dwu_TXTail)
        {
            if (guarded)
                DWMAC_SpinUnlock(base, &unit->dwu_DMAGate);
            proceed = FALSE;
            break;
        }

        /* Off the queue first, under the port's lock: PutMsg() from
           another CPU appends to this list meanwhile */
        DWMAC_PORT_LOCK(base, port);
        request = (APTR)RemHead(&port->mp_MsgList);
        DWMAC_PORT_UNLOCK(base, port);
        if (guarded)
            DWMAC_SpinUnlock(base, &unit->dwu_DMAGate);
        if (!request)
            break;

        /* Exec serializes this soft interrupt. An unpublished TX buffer
           stays CPU-owned across a ring reset. Expunge waits for the
           soft interrupt to finish before freeing it. */
        buffer = unit->dwu_TXBuf + slot * unit->dwu_BufSize;
        data_size = packet_size = request->ios2_DataLength;
        opener = request->ios2_BufferManagement;

        if ((request->ios2_Req.io_Flags & SANA2IOF_RAW) == 0)
        {
            struct eth_frame *frame = (struct eth_frame *)buffer;

            packet_size += ETH_HEADERSIZE;
            CopyMem(request->ios2_DstAddr, frame->eth_packet_dest,
                    ETH_ADDRESSSIZE);
            CopyMem(unit->dwu_DevAddr, frame->eth_packet_source,
                    ETH_ADDRESSSIZE);
            frame->eth_packet_type =
                AROS_WORD2BE((UWORD)request->ios2_PacketType);

            if (!opener->tx_function(frame->eth_packet_data,
                                     request->ios2_Data, data_size))
                error = S2ERR_NO_RESOURCES;
        }
        else
        {
            if (!opener->tx_function(buffer, request->ios2_Data, data_size))
                error = S2ERR_NO_RESOURCES;
        }

        if (error != 0)
        {
            wire_error = S2WERR_BUFF_ERROR;
            DWMAC_ReportEvents(base, unit, S2EVENT_ERROR | S2EVENT_SOFTWARE |
                               S2EVENT_BUFF | S2EVENT_TX);
        }
        else
        {
            struct TypeStats *tracker;
            UWORD packet_type;

            while (packet_size < ETH_ZLEN)
                buffer[packet_size++] = 0;

            packet_type = ((UWORD)buffer[12] << 8) | buffer[13];

            if (guarded)
                DWMAC_SpinLock(base, &unit->dwu_DMAGate);

            /* Offline, a fatal error, or a restart can occur during the
               copy. Never submit that request to a different DMA run. */
            if (guarded && (!unit->dwu_DMARunning ||
                            generation != unit->dwu_DMAGeneration))
            {
                error = S2ERR_OUTOFSERVICE;
                wire_error = S2WERR_UNIT_OFFLINE;
            }
            else
            {
                ops->tx_submit(unit, slot, buffer, packet_size);
                unit->dwu_TXHead = next;
                /* Publish the head before a completion can interrupt. */
                ops->tx_kick(unit, next);
                unit->dwu_Stats.PacketsSent++;
            }

            if (guarded)
                DWMAC_SpinUnlock(base, &unit->dwu_DMAGate);

            if (!error)
            {
                DWMAC_LIST_LOCK(base, unit);
                tracker = DWMAC_FindTypeStats(&unit->dwu_TypeTrackers,
                                              packet_type);
                if (tracker)
                {
                    tracker->stats.PacketsSent++;
                    tracker->stats.BytesSent += packet_size;
                }
                DWMAC_LIST_UNLOCK(base, unit);
            }
        }

        request->ios2_Req.io_Error = error;
        request->ios2_WireError = wire_error;
        ReplyMsg((APTR)request);
    }

    /*
     * A full ring stalls the queue; the completion interrupt reopens it.
     * That interrupt can run between the full check above and this point
     * (on another CPU, or interrupting this soft interrupt): it then sees
     * PA_SOFTINT, frees the ring and reopens nothing, and with the ring
     * empty no further completion comes - the queue would stay stalled
     * for good. So stall first, then look at the ring again; the fences
     * pair with DWMAC_TXComplete(), which frees slots before it looks at
     * the port, so one side always sees the other.
     */
    if (guarded)
    {
        DWMAC_SpinLock(base, &unit->dwu_DMAGate);
        if (!unit->dwu_DMARunning)
        {
            DWMAC_SpinUnlock(base, &unit->dwu_DMAGate);
            return;
        }
    }

    if (proceed)
        port->mp_Flags = PA_SOFTINT;
    else
    {
        port->mp_Flags = PA_IGNORE;
        __atomic_thread_fence(__ATOMIC_SEQ_CST);
        if (dwmac_next_index(unit->dwu_TXHead, tx_count) != unit->dwu_TXTail)
        {
            port->mp_Flags = PA_SOFTINT;
            reschedule = TRUE;
        }
    }
    if (guarded)
        DWMAC_SpinUnlock(base, &unit->dwu_DMAGate);
    if (reschedule)
        Cause(&unit->dwu_TXInt);
}

static AROS_INTH1(DWMAC_TXIntF, struct DWMACUnit *, unit)
{
    AROS_INTFUNC_INIT

    dwmac_transmit(unit);

    return FALSE;

    AROS_INTFUNC_EXIT
}

static void DWMAC_TXComplete(struct DWMACUnit *unit)
{
    struct MsgPort *port = unit->dwu_RequestPorts[WRITE_QUEUE];
    const struct DWMACUnitOps *ops = unit->dwu_Ops;

    while (unit->dwu_TXTail != unit->dwu_TXHead)
    {
        ULONG slot = unit->dwu_TXTail;
        BOOL error;

        /* The backend invalidates and checks the generation-specific status. */
        if (!ops->tx_complete(unit, slot, &error))
            break;
        if (error)
            unit->dwu_SpecialStats[S2SS_ETHERNET_RETRIES & 0xffff]++;

        unit->dwu_TXTail = dwmac_next_index(slot, ops->tx_count);
    }

    /* Publish the freed slots before looking at the port (see DWMAC_TXIntF) */
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    if (port->mp_Flags == PA_IGNORE &&
        dwmac_next_index(unit->dwu_TXHead, ops->tx_count) != unit->dwu_TXTail)
    {
        port->mp_Flags = PA_SOFTINT;
        Cause(&unit->dwu_TXInt);
    }
}

/* == the interrupt ====================================================== */

static AROS_INTH1(DWMAC_IntHandlerF, struct DWMACUnit *, unit)
{
    AROS_INTFUNC_INIT

    struct DWMACBase *base = unit->dwu_Base;
    ULONG events;

    if (unit->dwu_HW->gmac3)
    {
        DWMAC_SpinLock(base, &unit->dwu_DMAGate);
        if (!unit->dwu_DMARunning)
            goto done;
    }
    events = unit->dwu_Ops->interrupt(unit);
    if ((events & DWMAC_IRQ_FATAL) && unit->dwu_HW->gmac3)
    {
        /* Do not touch descriptors from the failed engine. The unit task
         * drains requests and stops DMA under the normal request semaphore. */
        DWMAC_GMAC3MaskInterrupts(unit);
        unit->dwu_DMARunning = FALSE;
        __atomic_store_n(&unit->dwu_DMAFault, TRUE, __ATOMIC_RELEASE);
        Signal(unit->dwu_Task, SIGBREAKF_CTRL_E);
        goto done;
    }

    if (events & DWMAC_IRQ_RX_OVERRUN)
        unit->dwu_Stats.Overruns++;
    if (events & DWMAC_IRQ_RX)
        unit->dwu_Ops->rx_process(unit);
    if (events & DWMAC_IRQ_TX)
        DWMAC_TXComplete(unit);
    if (events & DWMAC_IRQ_FATAL)
        DWMAC_ReportEvents(base, unit, S2EVENT_ERROR | S2EVENT_HARDWARE);

done:
    if (unit->dwu_HW->gmac3)
        DWMAC_SpinUnlock(base, &unit->dwu_DMAGate);
    return FALSE;

    AROS_INTFUNC_EXIT
}

/* == bringing the interface up and down ================================= */

BOOL DWMAC_GoOnline(struct DWMACBase *base, struct DWMACUnit *unit)
{
    struct dwmac_hw *hw = unit->dwu_HW;

    if (hw->gmac3)
    {
        /* A fresh reset also resets the internal descriptor cursors and
         * discards any pre-offline FIFO contents. Nothing can use the rings
         * until start below publishes them to the new DMA run. */
        if (!DWMAC_HWInit(hw))
        {
            unit->dwu_DMAStopFailed = TRUE;
            return FALSE;
        }
        unit->dwu_DMAStopFailed = FALSE;
        unit->dwu_Ops->init_rings(unit);
    }

    unit->dwu_Stats.PacketsSent = 0;
    unit->dwu_Stats.PacketsReceived = 0;
    unit->dwu_Stats.BadData = 0;
    unit->dwu_Stats.Overruns = 0;
    unit->dwu_Stats.UnknownTypesReceived = 0;

    DWMAC_SetMACAddress(hw, unit->dwu_DevAddr);

    unit->dwu_Ops->set_filter(unit, (unit->dwu_Flags & IFF_PROMISC) != 0);
    unit->dwu_Ops->set_speed(unit, unit->dwu_SpeedMbps,
                             unit->dwu_FullDuplex);
    if (hw->gmac3)
    {
        DWMAC_SpinLock(base, &unit->dwu_DMAGate);
        unit->dwu_RequestPorts[WRITE_QUEUE]->mp_Flags = PA_SOFTINT;
        unit->dwu_DMAGeneration++;
        unit->dwu_DMARunning = TRUE;
    }
    unit->dwu_Ops->start(unit);
    unit->dwu_Flags |= IFF_UP;
    if (hw->gmac3)
        DWMAC_SpinUnlock(base, &unit->dwu_DMAGate);

    D(bug("[dwmac] online, %u Mbit %s duplex%s\n", unit->dwu_SpeedMbps,
          unit->dwu_FullDuplex ? "full" : "half",
          unit->dwu_LinkUp ? "" : " (link still negotiating)");)

    DWMAC_ReportEvents(base, unit, S2EVENT_ONLINE);
    return TRUE;
}

BOOL DWMAC_GoOffline(struct DWMACBase *base, struct DWMACUnit *unit)
{
    struct IOSana2Req *request;

    ULONG events = S2EVENT_OFFLINE;

    unit->dwu_Flags &= ~IFF_UP;
    if (unit->dwu_HW->gmac3)
    {
        DWMAC_SpinLock(base, &unit->dwu_DMAGate);
        unit->dwu_DMARunning = FALSE;
        unit->dwu_RequestPorts[WRITE_QUEUE]->mp_Flags = PA_IGNORE;
        DWMAC_GMAC3MaskInterrupts(unit);
        if (__atomic_exchange_n(&unit->dwu_DMAFault, FALSE, __ATOMIC_ACQ_REL))
            events |= S2EVENT_ERROR | S2EVENT_HARDWARE;
        DWMAC_SpinUnlock(base, &unit->dwu_DMAGate);
    }

    /* After an incomplete reset the status register alone cannot prove idle. */
    if (unit->dwu_DMAStopFailed)
        unit->dwu_DMAStopFailed = !DWMAC_HWInit(unit->dwu_HW);
    else
        unit->dwu_DMAStopFailed = !unit->dwu_Ops->stop(unit);

    while ((request = (struct IOSana2Req *)
                GetMsg(unit->dwu_RequestPorts[WRITE_QUEUE])) != NULL)
    {
        request->ios2_Req.io_Error = S2ERR_OUTOFSERVICE;
        request->ios2_WireError = S2WERR_UNIT_OFFLINE;
        ReplyMsg((APTR)request);
    }

    if (unit->dwu_DMAStopFailed)
        events |= S2EVENT_ERROR | S2EVENT_HARDWARE;
    DWMAC_ReportEvents(base, unit, events);
    return !unit->dwu_DMAStopFailed;
}

void DWMAC_FlushUnit(struct DWMACBase *base, struct DWMACUnit *unit,
                     UBYTE last_queue, BYTE error)
{
    struct IOSana2Req *request;
    struct Opener *opener;
    UBYTE i;

    for (i = 0; i <= last_queue; i++)
    {
        if (!unit->dwu_RequestPorts[i])
            continue;
        while ((request = (struct IOSana2Req *)
                    GetMsg(unit->dwu_RequestPorts[i])) != NULL)
        {
            request->ios2_Req.io_Error = error;
            ReplyMsg((APTR)request);
        }
    }

    ForeachNode(&unit->dwu_Openers, opener)
    {
        while ((request = (struct IOSana2Req *)
                    GetMsg(&opener->read_port)) != NULL)
        {
            request->ios2_Req.io_Error = error;
            ReplyMsg((APTR)request);
        }
    }
}

/* == the unit process =================================================== */

static void DWMAC_CheckLink(struct DWMACUnit *unit)
{
    ULONG mbps = unit->dwu_SpeedMbps;
    BOOL fullduplex = unit->dwu_FullDuplex;
    BOOL up = DWMAC_PHYGetLink(unit->dwu_HW, &mbps, &fullduplex);

    if (up == unit->dwu_LinkUp &&
        (!up || (mbps == unit->dwu_SpeedMbps &&
                 fullduplex == unit->dwu_FullDuplex)))
        return;

    unit->dwu_LinkUp = up;

    if (up)
    {
        unit->dwu_SpeedMbps = mbps;
        unit->dwu_FullDuplex = fullduplex;
        unit->dwu_Sana2Info.BPS = mbps * 1000000UL;
        unit->dwu_Ops->set_speed(unit, mbps, fullduplex);
    }

    D(bug("[dwmac] link %s, %u Mbit %s duplex\n", up ? "up" : "down",
          mbps, fullduplex ? "full" : "half");)
}

static void DWMAC_UnitTask(void)
{
    struct DWMACUnit *unit =
        (struct DWMACUnit *)FindTask(NULL)->tc_UserData;
    struct DWMACBase *base = unit->dwu_Base;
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
        unit->dwu_InputPort = input;
        inputsig = 1UL << input->mp_SigBit;
        timersig = 1UL << timerport->mp_SigBit;
        running = TRUE;

        timerreq->tr_node.io_Command = TR_ADDREQUEST;
        timerreq->tr_time.tv_secs = 1;
        timerreq->tr_time.tv_micro = 0;
        SendIO((struct IORequest *)timerreq);
        timerpending = TRUE;

        Signal(unit->dwu_DeathWatch, SIGF_SINGLE);
    }

    while (running)
    {
        sigs = Wait(inputsig | timersig | SIGBREAKF_CTRL_C | SIGBREAKF_CTRL_E);

        if (sigs & SIGBREAKF_CTRL_C)
            running = FALSE;

        if (sigs & SIGBREAKF_CTRL_E)
        {
            ObtainSemaphore(&unit->dwu_Lock);
            if (__atomic_load_n(&unit->dwu_DMAFault, __ATOMIC_ACQUIRE))
                DWMAC_GoOffline(base, unit);
            ReleaseSemaphore(&unit->dwu_Lock);
        }

        if (sigs & inputsig)
        {
            while ((request = (struct IOSana2Req *)GetMsg(input)) != NULL)
            {
                ObtainSemaphore(&unit->dwu_Lock);
                DWMAC_HandleRequest(base, request);
            }
        }

        if (sigs & timersig)
        {
            if (GetMsg(timerport))
            {
                timerpending = FALSE;

                ObtainSemaphore(&unit->dwu_Lock);
                if (!unit->dwu_DMAStopFailed)
                    DWMAC_CheckLink(unit);
                ReleaseSemaphore(&unit->dwu_Lock);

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

    unit->dwu_InputPort = NULL;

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
        while ((request = (struct IOSana2Req *)GetMsg(input)) != NULL)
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
    unit->dwu_Task = NULL;
    Signal(unit->dwu_DeathWatch, SIGF_SINGLE);
}

/* == unit lifetime ====================================================== */

/* A station address must have bits and must not be a group address */
static BOOL dwmac_validmac(const UBYTE *addr)
{
    ULONG i, bits = 0;

    for (i = 0; i < ETH_ADDRESSSIZE; i++)
        bits |= addr[i];

    return (bits != 0) && ((addr[0] & 0x1) == 0);
}

/*
 * Read the interface MTU once, at unit creation, from
 * ENV:SYS/Net/dwmac/unit0/MTU (there is only ever unit 0 per controller).
 * Absent or out-of-range values leave the standard 1500-byte MTU in place.
 * The value drives the advertised MTU, the transmit size limit, and the
 * ring buffer size, so it must be settled before the buffers are allocated.
 */
static void DWMAC_ConfigMTU(struct DWMACUnit *unit)
{
    ULONG mtu = ETH_MTU;
    ULONG max_mtu = unit->dwu_Ops->max_mtu;
    struct Library *DOSBase;

    if ((DOSBase = OpenLibrary((CONST_STRPTR)"dos.library", 36)) != NULL)
    {
        char value[16];

        if (GetVar((CONST_STRPTR)DWMAC_ENV_MTU_PATH, value, sizeof(value),
                   LV_VAR) > 0)
        {
            LONG v = 0;
            if (StrToLong(value, &v) > 0 && v >= 576)
                mtu = (ULONG)v;
            else
            {
                D(bug("[dwmac] ignoring out-of-range %s='%s'\n",
                      DWMAC_ENV_MTU_PATH, value);)
            }
        }
        CloseLibrary(DOSBase);
    }

    if (mtu > max_mtu)
    {
        D(bug("[dwmac] MTU %lu exceeds maximum %lu - clamping\n",
              (unsigned long)mtu, (unsigned long)max_mtu);)
        mtu = max_mtu;
    }

    if (unit->dwu_Ops->limit_mtu)
    {
        mtu = unit->dwu_Ops->limit_mtu(unit, mtu);
    }

    unit->dwu_MTU      = mtu;
    unit->dwu_FrameMax = mtu + ETH_HEADERSIZE + ETH_CRCSIZE;
    /* One whole frame per buffer, rounded up to a 64-byte cache line (also
     * satisfies the RX DMA buffer-size alignment). */
    unit->dwu_BufSize  = (unit->dwu_FrameMax + 63) & ~63UL;

    D(bug("[dwmac] MTU %lu, frame_max %lu, buffer %lu\n",
          (unsigned long)unit->dwu_MTU, (unsigned long)unit->dwu_FrameMax,
          (unsigned long)unit->dwu_BufSize);)
}

/* P4 uses identity-mapped, 32-bit bus addresses. Check the last byte
 * without overflowing even if the CPU address is wider than the bus. */
static BOOL gmac3_dma_range_fits(IPTR address, ULONG bytes)
{
    return (UQUAD)address <= (1ULL << 32) - bytes;
}

struct DWMACUnit *DWMAC_CreateUnit(struct DWMACBase *base)
{
    struct DWMACUnit *unit;
    struct dwmac_hw *hw = &base->dwm_HW;
    struct Task *task;
    struct MemList *ml;
    UBYTE *stack;
    const struct DWMACUnitOps *ops;
    ULONG i, tx_count, rx_count, stride;

#if defined(__AROSEXEC_SMP__)
    if (hw->gmac3 && !base->dwm_ExecLockBase)
        return NULL;
#endif

    unit = AllocMem(sizeof(struct DWMACUnit), MEMF_PUBLIC | MEMF_CLEAR);
    if (!unit)
        return NULL;

    unit->dwu_Base = base;
    unit->dwu_HW = hw;
    unit->dwu_Ops = hw->gmac3 ? &DWMAC_GMAC3_Ops : &DWMAC_GMAC45_Ops;
    ops = unit->dwu_Ops;
    tx_count = ops->tx_count;
    rx_count = ops->rx_count;
    stride = ops->desc_stride;

    InitSemaphore(&unit->dwu_Lock);
    NEWLIST(&unit->dwu_Openers);
    NEWLIST(&unit->dwu_MulticastRanges);
    NEWLIST(&unit->dwu_TypeTrackers);

    /* Until the PHY reports in, assume the fastest the part can do */
    unit->dwu_SpeedMbps = hw->maxSpeed;
    unit->dwu_FullDuplex = TRUE;

    unit->dwu_TXInt.is_Node.ln_Type = NT_INTERRUPT;
    unit->dwu_TXInt.is_Node.ln_Name = "dwmac tx";
    unit->dwu_TXInt.is_Code = (VOID_FUNC)DWMAC_TXIntF;
    unit->dwu_TXInt.is_Data = unit;

    for (i = 0; i < REQUEST_QUEUE_COUNT; i++)
    {
        struct MsgPort *port =
            AllocMem(sizeof(struct MsgPort), MEMF_PUBLIC | MEMF_CLEAR);

        unit->dwu_RequestPorts[i] = port;
        if (!port)
        {
            DWMAC_DeleteUnit(base, unit);
            return NULL;
        }
        NEWLIST(&port->mp_MsgList);
        port->mp_Flags = PA_IGNORE;
        port->mp_SigTask = &unit->dwu_TXInt;
    }

    DWMAC_ConfigMTU(unit);

    unit->dwu_DescMemSize =
        (tx_count + rx_count) * stride + 63;
    unit->dwu_DescMem = AllocMem(unit->dwu_DescMemSize,
                                 ops->dma_memf);
    unit->dwu_BufMemSize =
        (tx_count + rx_count) * unit->dwu_BufSize + 63;
    unit->dwu_BufMem = AllocMem(unit->dwu_BufMemSize,
                                ops->dma_memf);
    if (!unit->dwu_DescMem || !unit->dwu_BufMem)
    {
        DWMAC_DeleteUnit(base, unit);
        return NULL;
    }

    if (hw->gmac3 &&
        (!gmac3_dma_range_fits((IPTR)unit->dwu_DescMem, unit->dwu_DescMemSize) ||
         !gmac3_dma_range_fits((IPTR)unit->dwu_BufMem, unit->dwu_BufMemSize)))
    {
        DWMAC_DeleteUnit(base, unit);
        return NULL;
    }

    unit->dwu_TXDesc = (UBYTE *)
        (((IPTR)unit->dwu_DescMem + 63) & ~63);
    unit->dwu_RXDesc = unit->dwu_TXDesc + tx_count * stride;
    unit->dwu_TXBuf = (UBYTE *)(((IPTR)unit->dwu_BufMem + 63) & ~63);
    unit->dwu_RXBuf = unit->dwu_TXBuf + tx_count * unit->dwu_BufSize;

    /*
     * The tree's word beats the filter registers, which beat nothing -
     * but firmware leaves placeholders (all ones, all zeroes) in both,
     * so each source has to earn its keep.
     */
    if (hw->haveMacAddr && dwmac_validmac(hw->macAddr))
        CopyMem(hw->macAddr, unit->dwu_OrgAddr, ETH_ADDRESSSIZE);
    else if (!(DWMAC_GetMACAddress(hw, unit->dwu_OrgAddr) &&
               dwmac_validmac(unit->dwu_OrgAddr)))
    {
        static const UBYTE fallback[ETH_ADDRESSSIZE] =
            { 0x02, 'A', 'R', 'O', 'S', 0x00 };

        D(bug("[dwmac] no usable MAC address anywhere, making one up\n");)
        CopyMem((APTR)fallback, unit->dwu_OrgAddr, ETH_ADDRESSSIZE);
    }
    CopyMem(unit->dwu_OrgAddr, unit->dwu_DevAddr, ETH_ADDRESSSIZE);

    D(bug("[dwmac] station address %02x:%02x:%02x:%02x:%02x:%02x\n",
          unit->dwu_OrgAddr[0], unit->dwu_OrgAddr[1], unit->dwu_OrgAddr[2],
          unit->dwu_OrgAddr[3], unit->dwu_OrgAddr[4], unit->dwu_OrgAddr[5]);)

    if (!DWMAC_HWInit(hw) ||
        (hw->gmac3 && !DWMAC_PHYInit(hw)))
    {
        DWMAC_DeleteUnit(base, unit);
        return NULL;
    }

    DWMAC_SetMACAddress(hw, unit->dwu_DevAddr);
    if (ops->probe)
        ops->probe(unit);
    if (!hw->gmac3)
    {
        ops->init_rings(unit);
        DWMAC_PHYInit(hw);
    }

    unit->dwu_Sana2Info.SizeAvailable = sizeof(struct Sana2DeviceQuery);
    unit->dwu_Sana2Info.SizeSupplied = sizeof(struct Sana2DeviceQuery);
    unit->dwu_Sana2Info.DevQueryFormat = 0;
    unit->dwu_Sana2Info.DeviceLevel = 0;
    unit->dwu_Sana2Info.AddrFieldSize = 8 * ETH_ADDRESSSIZE;
    unit->dwu_Sana2Info.MTU = unit->dwu_MTU;
    unit->dwu_Sana2Info.BPS = unit->dwu_SpeedMbps * 1000000UL;
    unit->dwu_Sana2Info.HardwareType = S2WireType_Ethernet;

    if (!hw->irq)
    {
        D(bug("[dwmac] the tree names no interrupt source\n");)
        DWMAC_DeleteUnit(base, unit);
        return NULL;
    }

    unit->dwu_IRQHandler.is_Node.ln_Type = NT_INTERRUPT;
    unit->dwu_IRQHandler.is_Node.ln_Name = "dwmac";
    unit->dwu_IRQHandler.is_Code = (VOID_FUNC)DWMAC_IntHandlerF;
    unit->dwu_IRQHandler.is_Data = unit;
    AddIntServer(INTB_KERNEL + hw->irq, &unit->dwu_IRQHandler);
    unit->dwu_IRQAdded = TRUE;
    D(bug("[dwmac] interrupt server on source %u\n", hw->irq);)

    if (!hw->gmac3)
        unit->dwu_RequestPorts[WRITE_QUEUE]->mp_Flags = PA_SOFTINT;

    /*
     * The service task. Its stack and control block ride on
     * tc_MemEntry, so task exit frees them without help.
     */
    task = AllocMem(sizeof(struct Task), MEMF_PUBLIC | MEMF_CLEAR);
    stack = AllocMem(DWMAC_TASK_STACK, MEMF_PUBLIC);
    ml = AllocMem(sizeof(struct MemList) + sizeof(struct MemEntry),
                  MEMF_PUBLIC | MEMF_CLEAR);
    if (!task || !stack || !ml)
    {
        if (task)
            FreeMem(task, sizeof(struct Task));
        if (stack)
            FreeMem(stack, DWMAC_TASK_STACK);
        if (ml)
            FreeMem(ml, sizeof(struct MemList) + sizeof(struct MemEntry));
        DWMAC_DeleteUnit(base, unit);
        return NULL;
    }

    ml->ml_NumEntries = 2;
    ml->ml_ME[0].me_Addr = task;
    ml->ml_ME[0].me_Length = sizeof(struct Task);
    ml->ml_ME[1].me_Addr = stack;
    ml->ml_ME[1].me_Length = DWMAC_TASK_STACK;

    task->tc_Node.ln_Type = NT_TASK;
    task->tc_Node.ln_Pri = 0;
    task->tc_Node.ln_Name = "dwmac.device";
    task->tc_SPLower = stack;
    task->tc_SPUpper = stack + DWMAC_TASK_STACK;
    task->tc_SPReg = stack + DWMAC_TASK_STACK;
    NEWLIST(&task->tc_MemEntry);
    AddTail(&task->tc_MemEntry, (struct Node *)ml);
    task->tc_UserData = unit;

    unit->dwu_Task = task;
    unit->dwu_DeathWatch = FindTask(NULL);
    SetSignal(0, SIGF_SINGLE);

    if (AddTask(task, DWMAC_UnitTask, NULL) == NULL)
    {
        unit->dwu_Task = NULL;
        FreeMem(ml, sizeof(struct MemList) + sizeof(struct MemEntry));
        FreeMem(stack, DWMAC_TASK_STACK);
        FreeMem(task, sizeof(struct Task));
        DWMAC_DeleteUnit(base, unit);
        return NULL;
    }

    Wait(SIGF_SINGLE);
    if (!unit->dwu_InputPort)
    {
        DWMAC_DeleteUnit(base, unit);
        return NULL;
    }

    D(bug("[dwmac] unit ready\n");)

    return unit;
}

BOOL DWMAC_DeleteUnit(struct DWMACBase *base, struct DWMACUnit *unit)
{
    BOOL alive;
    ULONG i;

    if (!unit)
        return TRUE;

    ObtainSemaphore(&unit->dwu_Lock);
    if (((unit->dwu_Flags & IFF_UP) || unit->dwu_DMAStopFailed) &&
        !DWMAC_GoOffline(base, unit))
    {
        /* Expunge may retry. The bus master still has these addresses. */
        ReleaseSemaphore(&unit->dwu_Lock);
        return FALSE;
    }
    ReleaseSemaphore(&unit->dwu_Lock);
    if (unit->dwu_HW->gmac3 &&
        unit->dwu_TXInt.is_Node.ln_Type != NT_INTERRUPT)
        return FALSE; /* Exec still owns the queued or running soft interrupt. */

    unit->dwu_DeathWatch = FindTask(NULL);
    Forbid();
    alive = (unit->dwu_Task != NULL);
    if (alive)
        Signal(unit->dwu_Task, SIGBREAKF_CTRL_C);
    Permit();
    if (alive)
        Wait(SIGF_SINGLE);

    if (unit->dwu_IRQAdded)
        RemIntServer(INTB_KERNEL + unit->dwu_HW->irq, &unit->dwu_IRQHandler);

    DWMAC_FlushUnit(base, unit, GENERAL_QUEUE, IOERR_ABORTED);

    for (i = 0; i < REQUEST_QUEUE_COUNT; i++)
    {
        if (unit->dwu_RequestPorts[i])
            FreeMem(unit->dwu_RequestPorts[i], sizeof(struct MsgPort));
    }

    if (unit->dwu_DescMem)
        FreeMem(unit->dwu_DescMem, unit->dwu_DescMemSize);
    if (unit->dwu_BufMem)
        FreeMem(unit->dwu_BufMem, unit->dwu_BufMemSize);

    FreeMem(unit, sizeof(struct DWMACUnit));
    return TRUE;
}
