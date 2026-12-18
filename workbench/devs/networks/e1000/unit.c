/*
 * $Id$
 */
/*
    This program is free software; you can redistribute it and/or modify
    it under the terms of the GNU General Public License as published by
    the Free Software Foundation; either version 2 of the License, or
    (at your option) any later version.

    This program is distributed in the hope that it will be useful, but
    WITHOUT ANY WARRANTY; without even the implied warranty of
    MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the GNU
    General Public License for more details.

    You should have received a copy of the GNU General Public License
    along with this program; if not, write to the Free Software
    Foundation, Inc., 59 Temple Place - Suite 330, Boston,
    MA 02111-1307, USA.
*/

#include <exec/types.h>
#include <exec/resident.h>
#include <exec/io.h>
#include <exec/ports.h>
#include <exec/errors.h>

#include <aros/io.h>

#include <devices/sana2.h>
#include <devices/sana2specialstats.h>
#include <devices/newstyle.h>
#include <devices/timer.h>

#include <utility/utility.h>
#include <utility/tagitem.h>
#include <utility/hooks.h>

#include <proto/exec.h>
#include <proto/dos.h>
#include <proto/oop.h>
#include <proto/timer.h>
#include <proto/utility.h>

#include <stdlib.h>
#include <stdio.h>
#include <string.h>

#include "e1000_hw.h"
#include "e1000_api.h"
#include "e1000_defines.h"
#include "unit.h"
#include LC_LIBDEFS_FILE

ULONG ReadCarrier(struct e1000Unit *unit)
{
    ULONG status = E1000_READ_REG((struct e1000_hw *)unit->e1ku_Private00, E1000_STATUS);

    return (status & E1000_STATUS_LU) ? S2EVENT_CONNECT : S2EVENT_DISCONNECT;
}

/* Called with EVENT_QUEUE locked for both queued and immediate replies. */
VOID RecordEvent(struct e1000Unit *unit, struct IOSana2Req *request, ULONG events)
{
    struct Opener *opener = request->ios2_BufferManagement;

    request->ios2_WireError = events;
    if (opener && (events & (S2EVENT_CONNECT | S2EVENT_DISCONNECT)))
    {
        opener->carrier_session = unit->e1ku_carrier_session;
        opener->last_carrier = events & (S2EVENT_CONNECT | S2EVENT_DISCONNECT);
    }
}

static VOID CollectEvents(struct e1000Unit *unit, ULONG events, struct List *matched)
{
    struct MsgPort *port = unit->e1ku_request_ports[EVENT_QUEUE];
    struct IOSana2Req *request, *tail, *next_request;
    struct List *list;

    list = &port->mp_MsgList;

    /* Go through list of event listeners. Take the ones waiting for one of
     * these events off the port, and reply them once the port is unlocked */
    next_request = (APTR)list->lh_Head;
    tail = (APTR)&list->lh_Tail;
    while(next_request != tail)
    {
        request = next_request;
        next_request = (APTR)request->ios2_Req.io_Message.mn_Node.ln_Succ;

        if((request->ios2_WireError&events) != 0)
        {
            RecordEvent(unit, request, events);
            Remove((APTR)request);
            AddTail(matched, (APTR)request);
        }
    }
}

static VOID ReplyEvents(struct List *matched)
{
    struct IOSana2Req *request;

    while ((request = (APTR)RemHead(matched)) != NULL)
        ReplyMsg((APTR)request);
}

VOID ReportEvents(struct e1000Base *e1KBase, struct e1000Unit *unit, ULONG events)
{
    struct MsgPort *port = unit->e1ku_request_ports[EVENT_QUEUE];
    struct List matched;

    NEWLIST(&matched);
    e1000func_lock_port(e1KBase, port);
    CollectEvents(unit, events, &matched);
    e1000func_unlock_port(e1KBase, port);
    ReplyEvents(&matched);
}

static VOID LinkChange(struct e1000Unit *unit)
{
    struct MsgPort *port = unit->e1ku_request_ports[EVENT_QUEUE];
    struct List matched;

    NEWLIST(&matched);
    e1000func_lock_port(unit->e1ku_device, port);
    if (unit->e1ku_ifflags & IFF_UP)
    {
        ULONG carrier = ReadCarrier(unit);

        if (carrier != unit->e1ku_carrier)
        {
            unit->e1ku_carrier = carrier;
            CollectEvents(unit, carrier, &matched);
        }
    }
    e1000func_unlock_port(unit->e1ku_device, port);
    ReplyEvents(&matched);
}

struct TypeStats *FindTypeStats(struct e1000Base *e1KBase, struct e1000Unit *unit, 
                    struct MinList *list, ULONG packet_type)
{
    struct TypeStats *stats, *tail;
    BOOL found = FALSE;

    stats = (APTR)list->mlh_Head;
    tail = (APTR)&list->mlh_Tail;

    while(stats != tail && !found)
    {
        if(stats->packet_type == packet_type)
            found = TRUE;
        else
            stats = (APTR)stats->node.mln_Succ;
    }

    if(!found)
        stats = NULL;

    return stats;
}

void FlushUnit(LIBBASETYPEPTR LIBBASE, struct e1000Unit *unit, UBYTE last_queue, BYTE error)
{
    struct IORequest *request;
    UBYTE i;
    struct Opener *opener, *tail;

    D(bug("[%s]: %s()\n", unit->e1ku_name, __func__));

    /* Abort queued operations */

    for (i=0; i <= last_queue; i++)
    {
        while ((request = (APTR)GetMsg(unit->e1ku_request_ports[i])) != NULL)
        {
            request->io_Error = IOERR_ABORTED;
            ReplyMsg((struct Message *)request);
        }
    }

    opener = (APTR)unit->e1ku_Openers.mlh_Head;
    tail = (APTR)&unit->e1ku_Openers.mlh_Tail;

    /* Flush every opener's read queue */

    while(opener != tail)
    {
        while ((request = (APTR)GetMsg(&opener->read_port)) != NULL)
        {
            request->io_Error = error;
            ReplyMsg((struct Message *)request);
        }
        opener = (struct Opener *)opener->node.mln_Succ;
    }
}

/*
 * Interrupt generated by Cause() to push new packets into the NIC interface
 */
static AROS_INTH1(e1000func_TX_Int, struct e1000Unit *,  unit)
{
    AROS_INTFUNC_INIT

    struct e1000Base *e1KBase = unit->e1ku_device;
    struct e1000_tx_ring *tx_ring = &unit->e1ku_txRing[0];
    struct e1000_tx_desc *tx_desc = NULL;
    struct e1000_buffer *buffer_info;
    struct eth_frame *frame;
    struct IOSana2Req *request;
    struct Opener *opener;
    struct MsgPort *port;
    struct TypeStats *tracker;
    int tx_flags = E1000_TX_FLAGS_IPV4;
    unsigned int i;
    ULONG txd_upper = 0, txd_lower = E1000_TXD_CMD_IFCS;
    UWORD packet_size, data_size;
    UBYTE *buffer, error;
    ULONG wire_error=0;
    BOOL proceed = FALSE;

    D(bug("[%s]: ## %s()\n", unit->e1ku_name, __func__));

    if (tx_flags & E1000_TX_FLAGS_TSO) {
            txd_lower |= E1000_TXD_CMD_DEXT | E1000_TXD_DTYP_D |
                         E1000_TXD_CMD_TSE;
            txd_upper |= E1000_TXD_POPTS_TXSM << 8;

            if (tx_flags & E1000_TX_FLAGS_IPV4)
                    txd_upper |= E1000_TXD_POPTS_IXSM << 8;
    }

    if (tx_flags & E1000_TX_FLAGS_CSUM) {
            txd_lower |= E1000_TXD_CMD_DEXT | E1000_TXD_DTYP_D;
            txd_upper |= E1000_TXD_POPTS_TXSM << 8;
    }

    if (tx_flags & E1000_TX_FLAGS_VLAN) {
            txd_lower |= E1000_TXD_CMD_VLE;
            txd_upper |= (tx_flags & E1000_TX_FLAGS_VLAN_MASK);
    }

    i = tx_ring->next_to_use;

    proceed = TRUE; /* Success by default */
    port = unit->e1ku_request_ports[WRITE_QUEUE];

    D(bug("[%s] ## %s: nxt to use = %d, write queue port @ %p\n", unit->e1ku_name, __func__, i, port));

    while(proceed && (!IsMsgPortEmpty(port)))
    {
        /* Ring-full guard: never hand the NIC a descriptor it has not given
         * back yet. Overrunning next_to_clean would reuse a buffer the NIC is
         * still DMAing from and make TDT pass TDH (the NIC then sees an empty
         * ring and stops). Leave the rest queued; e1000func_IntHandler causes
         * this soft interrupt again once e1000func_clean_tx_irq frees slots. */
        if (((tx_ring->next_to_clean > i) ? 0 : tx_ring->count) +
            tx_ring->next_to_clean - i - 1 == 0)
            break;

        /* GetMsg() takes the port lock: the request is ours from here on */
        if ((request = (APTR)GetMsg(port)) == NULL)
            break;

        error = 0;
        wire_error = 0;
        data_size = packet_size = request->ios2_DataLength;

        opener = (APTR)request->ios2_BufferManagement;

        buffer_info = &tx_ring->buffer_info[i];

        /* Preallocated at ring setup: no AllocMem() in interrupt context */
        frame = buffer_info->buffer;

        if((request->ios2_Req.io_Flags & SANA2IOF_RAW) == 0)
            packet_size += ETH_PACKET_DATA;

        if (frame == NULL)
        {
            error = S2ERR_NO_RESOURCES;
            wire_error = S2WERR_BUFF_ERROR;
        }
        else if (packet_size > tx_ring->buf_size)
        {
            error = S2ERR_MTU_EXCEEDED;
            wire_error = S2WERR_GENERIC_ERROR;
        }
        else
        {
            if((request->ios2_Req.io_Flags & SANA2IOF_RAW) == 0)
            {
                CopyMem(request->ios2_DstAddr, frame->eth_packet_dest, ETH_ADDRESSSIZE);
                CopyMem(unit->e1ku_dev_addr, frame->eth_packet_source, ETH_ADDRESSSIZE);
                frame->eth_packet_type = AROS_WORD2BE(request->ios2_PacketType);

                buffer = frame->eth_packet_data;
            }
            else
                buffer = (UBYTE *)frame;

            if (!opener->tx_function(buffer, request->ios2_Data, data_size))
            {
                error = S2ERR_NO_RESOURCES;
                wire_error = S2WERR_BUFF_ERROR;
                ReportEvents(LIBBASE, unit,
                    S2EVENT_ERROR | S2EVENT_SOFTWARE | S2EVENT_BUFF
                    | S2EVENT_TX);
            }
        }

        /* Only a fully built frame consumes a descriptor. A failed request
         * is replied with its error and leaves the slot untouched: advancing
         * past an unwritten descriptor would resubmit the previous lap's
         * stale descriptor to the NIC. */
        if (error == 0)
        {
            D(bug("[%s] ## %s: packet %d [type = %d] queued for transmission.\n", unit->e1ku_name, __func__, i, AROS_BE2WORD(frame->eth_packet_type)));

            /* Set the ring details for the packet .. */
            buffer_info->length = packet_size;

            tx_desc = E1000_TX_DESC(tx_ring, i);
            tx_desc->buffer_addr = (IPTR)buffer_info->dma;
            tx_desc->lower.data = AROS_LONG2LE(txd_lower | buffer_info->length);
            tx_desc->upper.data = AROS_LONG2LE(txd_upper);
            tx_desc->lower.data |= AROS_LONG2LE(unit->txd_cmd);

            buffer_info->next_to_watch = i;

            if (++i == tx_ring->count) i = 0;
        }

        /* Reply packet */
        request->ios2_Req.io_Error = error;
        request->ios2_WireError = wire_error;

        /* Update statistics before ReplyMsg(): the request belongs to the
         * client again once it has been replied */
        if(error == 0)
        {
            tracker = FindTypeStats(LIBBASE, unit, &unit->e1ku_type_trackers, request->ios2_PacketType);

            if(tracker != NULL)
            {
                tracker->stats.PacketsSent++;
                tracker->stats.BytesSent += packet_size;
            }
        }

        ReplyMsg((APTR)request);
    }

    if (tx_ring->next_to_use != i)
    {
        tx_ring->next_to_use = i;

        MMIO_W32((APTR)(((struct e1000_hw *)unit->e1ku_Private00)->hw_addr + tx_ring->tdt), tx_ring->next_to_use);
    }

    return 0;

    AROS_INTFUNC_EXIT
}

/*
 * Watchdog Interupt
 */
AROS_INTH1(e1000func_WatchdogHandler,struct e1000Unit *,unit)
{
    AROS_INTFUNC_INIT

    struct Device *TimerBase = unit->e1ku_TimerSlowReq->tr_node.io_Device;
    struct timeval time;

    GetSysTime(&time);
//    D(bug("[%s]: ## e1000func_WatchdogHandler()\n", unit->e1ku_name));

    /*
     * If timeout timer is expected, and time elapsed - regenerate the 
     * interrupt handler 
     */
    if (unit->e1ku_toutNEED && (CmpTime(&time, &unit->e1ku_toutPOLL ) < 0))
    {
        unit->e1ku_toutNEED = FALSE;
        //Cause(&unit->e1ku_tx_end_int);
    }

    return FALSE;

    AROS_INTFUNC_EXIT
}

/*
 * The interrupt handler - schedules code execution to proper handlers depending
 * on the message from e1000.
 * 
 * NOTE.
 * 
 * Don't be surprised - this driver used to restart itself several times, in
 * order to handle events which occur when the driver was handling previous
 * events. It reduces the latency and amount of dropped packets. Additionally, 
 * this interrupt may put itself into deep sleep (or just quit) and restarts 
 * after certain amount of time (POLL_WAIT).
 */
AROS_INTH1(e1000func_IntHandler,struct e1000Unit *,unit)
{
    AROS_INTFUNC_INIT

    struct Device *TimerBase = unit->e1ku_TimerSlowReq->tr_node.io_Device;
	int rx_cleaned, tx_cleaned, i, j;

    ULONG icr = E1000_READ_REG((struct e1000_hw *)unit->e1ku_Private00, E1000_ICR);

    D(bug("[%s]: %s(status %x) - ", unit->e1ku_name, __func__, icr));

    if (!icr)
    {
        D(bug("Skipping\n"));
        return FALSE;  /* Not our interrupt */
    }

    if (icr & E1000_ICR_LSC)
        LinkChange(unit);

    D(bug("Processing ..\n"));
    E1000_WRITE_REG((struct e1000_hw *)unit->e1ku_Private00, E1000_IMC, ~0);
    E1000_WRITE_FLUSH((struct e1000_hw *)unit->e1ku_Private00);

//	adapter->total_tx_bytes = 0;
//	adapter->total_rx_bytes = 0;
//	adapter->total_tx_packets = 0;
//	adapter->total_rx_packets = 0;

    for (i = 0; i < E1000_MAX_INTR; i++) {
        rx_cleaned = 0;
        for (j = 0; j < unit->e1ku_rxRing_QueueSize; j++)
            rx_cleaned |= e1000func_clean_rx_irq(unit, &unit->e1ku_rxRing[j]);

        tx_cleaned = 0;
        for (j = 0 ; j < unit->e1ku_txRing_QueueSize ; j++)
            tx_cleaned |= e1000func_clean_tx_irq(unit, &unit->e1ku_txRing[j]);

        if (!rx_cleaned && !tx_cleaned)
            break;

        /* Descriptors were given back: resume any writes the Tx soft
         * interrupt left queued because the ring was full */
        if (tx_cleaned && !IsMsgPortEmpty(unit->e1ku_request_ports[WRITE_QUEUE]))
            Cause(&unit->e1ku_tx_int);
    }

//	if (adapter->itr_setting & 3)
//		e1000_set_itr(adapter);
    
    e1000func_irq_enable(unit);

   return 0;
 
   AROS_INTFUNC_EXIT
}

/*
 * Called with the request's port locked. Returns TRUE when the request has
 * been taken off its port: the caller replies it after unlocking the port.
 */
BOOL CopyPacket(struct e1000Base *e1KBase, struct e1000Unit *unit, 
    struct IOSana2Req *request, UWORD packet_size, UWORD packet_type,
    struct eth_frame *buffer)
{
    struct Opener *opener;
    BOOL filtered = FALSE;
    UBYTE *ptr;
    const UBYTE broadcast[6] = { 0xff, 0xff, 0xff, 0xff, 0xff, 0xff };

    D(bug("[%s]: %s(packet @ %x, len = %d)\n", unit->e1ku_name, __func__, buffer, packet_size));

    /* Set multicast and broadcast flags */

    request->ios2_Req.io_Flags &= ~(SANA2IOF_BCAST | SANA2IOF_MCAST);
    if(memcmp(buffer->eth_packet_dest, broadcast, ETH_ADDRESSSIZE) == 0)
    {
       request->ios2_Req.io_Flags |= SANA2IOF_BCAST;
        D(bug("[%s] %s: BROADCAST Flag set\n", unit->e1ku_name, __func__));
    }
    else if((buffer->eth_packet_dest[0] & 0x1) != 0)
    {
       request->ios2_Req.io_Flags |= SANA2IOF_MCAST;
        D(bug("[%s] %s: MULTICAST Flag set\n", unit->e1ku_name, __func__));
    }

    /* Set source and destination addresses and packet type */
    CopyMem(buffer->eth_packet_source, request->ios2_SrcAddr, ETH_ADDRESSSIZE);
    CopyMem(buffer->eth_packet_dest, request->ios2_DstAddr, ETH_ADDRESSSIZE);
    request->ios2_PacketType = packet_type;

    /* Adjust for cooked packet request */

    if((request->ios2_Req.io_Flags & SANA2IOF_RAW) == 0)
    {
        packet_size -= ETH_PACKET_DATA;
        ptr = (UBYTE*)&buffer->eth_packet_data[0];
    }
    else
    {
        ptr = (UBYTE*)buffer;
    }

    request->ios2_DataLength = packet_size;

    D(bug("[%s] %s: packet @ 0%p (%d bytes)\n", unit->e1ku_name, __func__, ptr, packet_size));

    /* Filter packet */

    opener = request->ios2_BufferManagement;
    if((request->ios2_Req.io_Command == CMD_READ) &&
        (opener->filter_hook != NULL))
        if(!CallHookPkt(opener->filter_hook, request, ptr))
        {
            D(bug("[%s] %s: packet filtered\n", unit->e1ku_name, __func__));
            filtered = TRUE;
        }

    if(!filtered)
    {
        /* Copy packet into opener's buffer and reply packet */
        D(bug("[%s] %s: opener recieve packet .. ", unit->e1ku_name, __func__));
        if(!opener->rx_function(request->ios2_Data, ptr, packet_size))
        {
            D(bug("ERROR occured!!\n"));
            request->ios2_Req.io_Error = S2ERR_NO_RESOURCES;
            request->ios2_WireError = S2WERR_BUFF_ERROR;
            ReportEvents(LIBBASE, unit, S2EVENT_ERROR | S2EVENT_SOFTWARE | S2EVENT_BUFF | S2EVENT_RX);
        }
        else
        {
            D(bug("SUCCESS!!\n"));
        }
        Remove((APTR)request);
        return TRUE;
    }

    return FALSE;
}

/* The port a request waits on, as queued by the command handlers */
struct MsgPort *e1000func_queue_port(struct e1000Unit *unit, struct IOSana2Req *request)
{
    struct Opener *opener = request->ios2_BufferManagement;

    switch (request->ios2_Req.io_Command)
    {
    case CMD_READ:          return opener ? &opener->read_port : NULL;
    case CMD_WRITE:
    case S2_BROADCAST:
    case S2_MULTICAST:      return unit->e1ku_request_ports[WRITE_QUEUE];
    case S2_ONEVENT:        return unit->e1ku_request_ports[EVENT_QUEUE];
    case S2_READORPHAN:     return unit->e1ku_request_ports[ADOPT_QUEUE];
    default:                return unit->e1ku_input_port;
    }
}

BOOL AddressFilter(struct e1000Base *e1KBase, struct e1000Unit *unit, UBYTE *address)
{
    struct AddressRange *range, *tail;
    BOOL accept = TRUE;
    const UBYTE broadcast[6] = { 0xff, 0xff, 0xff, 0xff, 0xff, 0xff };

    /* Check whether address is unicast/broadcast or multicast */

    if((address[0] & 0x01) != 0 && memcmp(address, broadcast, ETH_ADDRESSSIZE) != 0)
    {
        /* Check if this multicast address is wanted */

        range = (APTR)unit->e1ku_multicast_ranges.mlh_Head;
        tail = (APTR)&unit->e1ku_multicast_ranges.mlh_Tail;
        accept = FALSE;

        while((range != tail) && !accept)
        {
            if ((memcmp(address, range->lower_bound, ETH_ADDRESSSIZE) >= 0) &&
                (memcmp(address, range->upper_bound, ETH_ADDRESSSIZE) <= 0))
                accept = TRUE;
            range = (APTR)range->node.mln_Succ;
        }

        if(!accept)
            unit->e1ku_special_stats[S2SS_ETHERNET_BADMULTICAST & 0xffff]++;
    }
    return accept;
}

/*
 * Unit process
 */
AROS_UFH3(void, e1000func_Schedular,
    AROS_UFHA(STRPTR,              argPtr, A0),
    AROS_UFHA(ULONG,               argSize, D0),
    AROS_UFHA(struct ExecBase *,   SysBase, A6))
{
    AROS_USERFUNC_INIT

    struct e1000Startup *sm_UD = FindTask(NULL)->tc_UserData;
    struct e1000Unit *unit = sm_UD->e1ksm_Unit;

    LIBBASETYPEPTR LIBBASE = unit->e1ku_device;
    struct MsgPort *reply_port, *input;

    D(
        bug("[%s] %s()\n", unit->e1ku_name, __func__);
        bug("[%s] %s: Setting device up\n", unit->e1ku_name, __func__);
     )

    reply_port = CreateMsgPort();
    input = CreateMsgPort();

    unit->e1ku_input_port = input; 

    unit->e1ku_TimerSlowPort = CreateMsgPort();

    if (unit->e1ku_TimerSlowPort)
    {
        unit->e1ku_TimerSlowReq = (struct timerequest *)
            CreateIORequest((struct MsgPort *)unit->e1ku_TimerSlowPort, sizeof(struct timerequest));

        if (unit->e1ku_TimerSlowReq)
        {
            if (!OpenDevice("timer.device", UNIT_VBLANK,
                (struct IORequest *)unit->e1ku_TimerSlowReq, 0))
            {
                struct Message *msg = AllocVec(sizeof(struct Message), MEMF_PUBLIC|MEMF_CLEAR);
                ULONG sigset;

                D(bug("[%s] %s: Got VBLANK unit of timer.device\n", unit->e1ku_name, __func__));

                e1000func_reset(unit);

                msg->mn_ReplyPort = reply_port;
                msg->mn_Length = sizeof(struct Message);

                D(bug("[%s] %s: Setup complete. Sending handshake\n", unit->e1ku_name, __func__));
                PutMsg(sm_UD->e1ksm_SyncPort, msg);
                WaitPort(reply_port);
                GetMsg(reply_port);

                FreeVec(msg);

                D(bug("[%s] %s: entering forever loop ... \n", unit->e1ku_name, __func__));

                unit->e1ku_signal_0 = AllocSignal(-1);
                unit->e1ku_signal_1 = AllocSignal(-1);
                unit->e1ku_signal_2 = AllocSignal(-1);
                unit->e1ku_signal_3 = AllocSignal(-1);

                sigset = 1 << input->mp_SigBit  |
                         1 << unit->e1ku_signal_0  |
                         1 << unit->e1ku_signal_1  |
                         1 << unit->e1ku_signal_2  |
                         1 << unit->e1ku_signal_3;
                for(;;)
                {	
                    ULONG recvd = Wait(sigset);
                    if (recvd & unit->e1ku_signal_0)
                    {
                        /*
                         * Shutdown process. Driver should close everything 
                         * already and waits for our process to complete. Free
                         * memory allocared here and kindly return.
                         */
//                        unit->deinitialize(unit);
                        CloseDevice((struct IORequest *)unit->e1ku_TimerSlowReq);
                        DeleteIORequest((struct IORequest *)unit->e1ku_TimerSlowReq);
                        DeleteMsgPort(unit->e1ku_TimerSlowPort);
                        DeleteMsgPort(input);
                        DeleteMsgPort(reply_port);

                        D(bug("[%s] %s: Process shutdown.\n", unit->e1ku_name, __func__));
                        return;
                    }
                    else if (recvd & (1 << input->mp_SigBit))
                    {
                        struct IOSana2Req *io;

                        /* Handle incoming transactions */
                        while ((io = (struct IOSana2Req *)GetMsg(input))!= NULL)
                        {
                            D(bug("[%s] %s: Handle incomming transaction.\n", unit->e1ku_name, __func__));
                            ObtainSemaphore(&unit->e1ku_unit_lock);
                            handle_request(LIBBASE, io);
                        }
                    }
                    else
                    {
                        D(bug("[%s] %s: Handle incomming signal.\n", unit->e1ku_name, __func__));
                        /* Handle incoming signals */
                    }
                }
            }
        }
    }

    AROS_USERFUNC_EXIT
}

/*
 * Jumbo-frame support.
 *
 * The MTU is read once, at unit creation, from ENV:SYS/Net/e1000/unit<N>/MTU
 * (the existing environment-variable mechanism - no new device API), defaults
 * to standard Ethernet, and is clamped to what the MAC can actually carry.
 * The advertised S2_DEVICEQUERY MTU, the frame limits and the RX buffer class
 * are all derived from it; a 1500-byte MTU reproduces the previous behaviour.
 */
static ULONG e1000_unit_max_mtu(struct e1000_hw *hw)
{
    ULONG frame_max;

    switch (hw->mac.type)
    {
    /* The 8254x family, except the original 82542 */
    case e1000_82543:
    case e1000_82544:
    case e1000_82540:
    case e1000_82545:
    case e1000_82545_rev_3:
    case e1000_82546:
    case e1000_82546_rev_3:
    case e1000_82541:
    case e1000_82541_rev_2:
    case e1000_82547:
    case e1000_82547_rev_2:
        frame_max = MAX_JUMBO_FRAME_SIZE;
        break;

    case e1000_82571:
    case e1000_82572:
    case e1000_82574:
    case e1000_80003es2lan:
    case e1000_ich9lan:
    case e1000_ich10lan:
        frame_max = 9234;
        break;

    case e1000_pchlan:
        frame_max = 4096;
        break;

    /* No jumbo frames: 82542, 82573, 82583, ICH8. PCH2 and later could take
     * 9234 bytes, but only with e1000_lv_jumbo_workaround_ich8lan() and
     * RCTL.SECRC, which this driver does not use yet. */
    default:
        return ETH_MTU;
    }

    return frame_max - ETH_HEADERSIZE - ETH_CRCSIZE;
}

static ULONG e1000_unit_rx_bufsize(ULONG frame_max)
{
    /* Map the maximum frame onto a hardware RX buffer-size class (RCTL.SZ /
     * BSEX, see e1000func_setup_rctl()).  A standard frame keeps the historical
     * VLAN-sized buffer so 1500-MTU RX allocation is unchanged. */
    if (frame_max <= MAXIMUM_ETHERNET_VLAN_SIZE)
        return MAXIMUM_ETHERNET_VLAN_SIZE;
    if (frame_max <= E1000_RXBUFFER_2048)
        return E1000_RXBUFFER_2048;
    if (frame_max <= E1000_RXBUFFER_4096)
        return E1000_RXBUFFER_4096;
    if (frame_max <= E1000_RXBUFFER_8192)
        return E1000_RXBUFFER_8192;
    return E1000_RXBUFFER_16384;
}

/* Must run after mac.type has been resolved (e1000_setup_init_funcs). */
static void e1000_unit_config_mtu(struct e1000Unit *unit)
{
    struct e1000_hw *hw = (struct e1000_hw *)unit->e1ku_Private00;
    ULONG hw_max = e1000_unit_max_mtu(hw);
    ULONG mtu = ETH_MTU;
    struct Library *DOSBase;

    if ((DOSBase = OpenLibrary("dos.library", 36)) != NULL)
    {
        char varname[64], value[16];

        sprintf(varname, "SYS/Net/e1000/unit%u/MTU", (unsigned)unit->e1ku_UnitNum);
        if (GetVar(varname, value, sizeof(value), LV_VAR) > 0)
        {
            LONG v = 0;
            if (StrToLong(value, &v) > 0 && v >= 576)
                mtu = (ULONG)v;
            else
            {
                D(bug("[%s] %s: ignoring out-of-range %s='%s'\n",
                      unit->e1ku_name, __func__, varname, value);)
            }
        }
        CloseLibrary(DOSBase);
    }

    if (mtu > hw_max)
    {
        D(bug("[%s] %s: MTU %u exceeds hardware maximum %u - clamping\n",
              unit->e1ku_name, __func__, (unsigned)mtu, (unsigned)hw_max);)
        mtu = hw_max;
    }

    unit->e1ku_mtu           = mtu;
    unit->e1ku_Sana2Info.MTU = mtu;
    unit->e1ku_frame_max     = mtu + ETH_HEADERSIZE + ETH_CRCSIZE;
    unit->e1ku_frame_min     = 60 + ETH_CRCSIZE;
    unit->rx_buffer_len      = e1000_unit_rx_bufsize(unit->e1ku_frame_max);

    D(bug("[%s] %s: MTU %u, frame_max %u, rx_buffer_len %u\n",
          unit->e1ku_name, __func__, (unsigned)unit->e1ku_mtu,
          (unsigned)unit->e1ku_frame_max, (unsigned)unit->rx_buffer_len);)
}

/*
 * Create new e1000 ethernet device unit
 */
/* TODO: Handle cleanup on failure in CreateUnit more elegantly */
struct e1000Unit *CreateUnit(struct e1000Base *e1KBase, OOP_Object *pciDevice)
{
    struct e1000Unit *unit;
//	UWORD eeprom_data = 0;
//	UWORD eeprom_apme_mask = E1000_EEPROM_APME;
    BOOL success = TRUE;
    int i;

    D(bug("[e1000] %s()\n", __func__));

    if ((unit = AllocMem(sizeof(struct e1000Unit), MEMF_PUBLIC | MEMF_CLEAR)) != NULL)
    {
        IPTR                    DeviceID,
                                RevisionID,
                                BaseAddr,
                                BaseType,
                                BaseLen,
                                IOBase = (IPTR)NULL,
                                Flash_Base = (IPTR)NULL,
                                MMIO_Base = (IPTR)NULL,
                                Flash_Size = 0,
                                MMIO_Size = 0,
                                PCIe_Cap = 0;
        OOP_Object              *driver;

        unit->e1ku_UnitNum = e1KBase->e1kb_UnitCount++;

        unit->e1ku_Sana2Info.HardwareType = S2WireType_Ethernet;
        unit->e1ku_Sana2Info.MTU = ETH_MTU;
        unit->e1ku_Sana2Info.AddrFieldSize = 8 * ETH_ADDRESSSIZE;

        if ((unit->e1ku_Private00 = (IPTR)AllocMem(sizeof(struct e1000_hw), MEMF_PUBLIC | MEMF_CLEAR)) == (IPTR)NULL)
        {
            FreeMem(unit, sizeof(struct e1000Unit));
            return NULL;
        }

        if ((unit->e1ku_hw_stats = (struct e1000_hw_stats *)AllocMem(sizeof(struct e1000_hw_stats), MEMF_PUBLIC | MEMF_CLEAR)) == NULL)
        {
            FreeMem((APTR)unit->e1ku_Private00, sizeof(struct e1000_hw));
            FreeMem(unit, sizeof(struct e1000Unit));
            return NULL;
        }

        ((struct e1000_hw *)unit->e1ku_Private00)->back = unit;
        
        if ((unit->e1ku_name = AllocVec(6 + (unit->e1ku_UnitNum/10) + 2, MEMF_PUBLIC | MEMF_CLEAR)) == NULL)
        {
            FreeMem(unit->e1ku_hw_stats, sizeof(struct e1000_hw_stats));
            FreeMem((APTR)unit->e1ku_Private00, sizeof(struct e1000_hw));
            FreeMem(unit, sizeof(struct e1000Unit));
            return NULL;
        }

        sprintf((char *)unit->e1ku_name, "e1000.%d", unit->e1ku_UnitNum);

        OOP_GetAttr(pciDevice, aHidd_PCIDevice_ProductID, &DeviceID);
        OOP_GetAttr(pciDevice, aHidd_PCIDevice_RevisionID, &RevisionID);
        OOP_GetAttr(pciDevice, aHidd_PCIDevice_Driver, (APTR)&driver);

        OOP_GetAttr(pciDevice, aHidd_PCIDevice_CapabilityPCIE, (APTR)&PCIe_Cap);
	
        unit->e1ku_device     = e1KBase;
        ((struct e1000_hw *)unit->e1ku_Private00)->device_id         = DeviceID;
        ((struct e1000_hw *)unit->e1ku_Private00)->revision_id       = RevisionID;

        unit->e1ku_PCIeCap = (UWORD)PCIe_Cap;

        unit->e1ku_mtu        = unit->e1ku_Sana2Info.MTU;
        unit->rx_buffer_len   = MAXIMUM_ETHERNET_VLAN_SIZE;
        unit->e1ku_frame_max  = unit->e1ku_mtu + ETH_HEADERSIZE + ETH_CRCSIZE;
        unit->e1ku_frame_min  = 60 + ETH_CRCSIZE;

        unit->e1ku_PCIDevice  = pciDevice;
        unit->e1ku_PCIDriver  = driver;

        InitSemaphore(&unit->e1ku_unit_lock);
        NEWLIST(&unit->e1ku_Openers);
        NEWLIST(&unit->e1ku_multicast_ranges);
        NEWLIST(&unit->e1ku_type_trackers);

        OOP_GetAttr(pciDevice, aHidd_PCIDevice_INTLine, &unit->e1ku_IRQ);
        D(bug("[%s] %s: Device IRQ  #%u\n", unit->e1ku_name, __func__, (UBYTE)unit->e1ku_IRQ));

        for (i = 1; i <= 5; i++)
        {
            OOP_GetAttr(pciDevice, aHidd_PCIDevice_Base0 + (i * 3), &BaseAddr);
            OOP_GetAttr(pciDevice, aHidd_PCIDevice_Type0 + (i * 3), &BaseType);
            OOP_GetAttr(pciDevice, aHidd_PCIDevice_Size0 + (i * 3), &BaseLen);
            if ((BaseAddr != (IPTR)NULL) && (BaseLen > 0))
            {
                if (BaseType & ADDRF_IO)
                {
                    IOBase = BaseAddr;
                    D(bug("[%s] %s: Device IO @ %p [%d bytes]\n", unit->e1ku_name, __func__, (APTR)IOBase, (int)BaseLen));
                }
                else
                {
                    Flash_Base = BaseAddr;
                    Flash_Size = BaseLen;
                    D(bug("[%s] %s: Device Flash @ %p [%d bytes]\n", unit->e1ku_name, __func__, (APTR)Flash_Base, (int)Flash_Size));
                }
            }
        }

        OOP_GetAttr(pciDevice, aHidd_PCIDevice_Base0, &MMIO_Base);
        OOP_GetAttr(pciDevice, aHidd_PCIDevice_Size0, &MMIO_Size);
        D(bug("[%s] %s: Device MMIO @ %p\n", unit->e1ku_name, __func__, (APTR)MMIO_Base));

        ((struct e1000_hw *)unit->e1ku_Private00)->io_base = (unsigned long)IOBase;
        ((struct e1000_hw *)unit->e1ku_Private00)->hw_addr = (UBYTE *)HIDD_PCIDriver_MapPCI(driver, (APTR)MMIO_Base, MMIO_Size);
        unit->e1ku_MMIOSize = MMIO_Size;

        D(bug("[%s] %s: Mapped MMIO @ %p [%d bytes]\n", unit->e1ku_name, __func__, ((struct e1000_hw *)unit->e1ku_Private00)->hw_addr, unit->e1ku_MMIOSize));

        ((struct e1000_hw *)unit->e1ku_Private00)->flash_address = (UBYTE *)HIDD_PCIDriver_MapPCI(driver, (APTR)Flash_Base, Flash_Size);
        unit->e1ku_FlashSize = Flash_Size;

        D(bug("[%s] %s: Mapped Flash Memory @ %p [%d bytes]\n", unit->e1ku_name, __func__, ((struct e1000_hw *)unit->e1ku_Private00)->flash_address, unit->e1ku_FlashSize));

#if defined(USE_FAST_PCICFG)
        unit->e1ku_ReadConfigWord = OOP_GetMethod(unit->e1ku_PCIDevice, HiddPCIDeviceBase + moHidd_PCIDevice_ReadConfigWord, &unit->e1ku_ReadConfigWord_Class);
        unit->e1ku_WriteConfigWord = OOP_GetMethod(unit->e1ku_PCIDevice, HiddPCIDeviceBase + moHidd_PCIDevice_WriteConfigWord, &unit->e1ku_WriteConfigWord_Class);
#endif

        if ((((struct e1000_hw *)unit->e1ku_Private00)->io_base) && (((struct e1000_hw *)unit->e1ku_Private00)->hw_addr))
        {
            struct TagItem attrs[] = {
                { aHidd_PCIDevice_isIO,     TRUE },
                { aHidd_PCIDevice_isMEM,    TRUE },
                { aHidd_PCIDevice_isMaster, TRUE },
                { TAG_DONE,                 0    },
            };
            OOP_SetAttrs(pciDevice, (struct TagItem *)&attrs);

            unit->e1ku_DelayPort.mp_SigBit = SIGB_SINGLE;
            unit->e1ku_DelayPort.mp_Flags = PA_SIGNAL;
            unit->e1ku_DelayPort.mp_SigTask = FindTask(NULL);
            unit->e1ku_DelayPort.mp_Node.ln_Type = NT_MSGPORT;
            NEWLIST(&unit->e1ku_DelayPort.mp_MsgList);

            unit->e1ku_DelayReq.tr_node.io_Message.mn_ReplyPort = &unit->e1ku_DelayPort;
            unit->e1ku_DelayReq.tr_node.io_Message.mn_Length = sizeof(struct timerequest);

            OpenDevice((STRPTR)"timer.device", UNIT_MICROHZ, (struct IORequest *)&unit->e1ku_DelayReq, 0);

            /* Call e1000_api.c->e1000_setup_init_funcs */
            if (e1000_setup_init_funcs((struct e1000_hw *)unit->e1ku_Private00, FALSE) != E1000_SUCCESS)
            {
                /* Should never have loaded on this device */
                D(bug("[%s] %s: Called on unsupported NIC type!!\n", unit->e1ku_name, __func__));
                e1KBase->e1kb_UnitCount = unit->e1ku_UnitNum;
                FreeVec(unit->e1ku_name);
                FreeMem((APTR)unit->e1ku_Private00, sizeof(struct e1000_hw));
                FreeMem(unit, sizeof(struct e1000Unit));
                return NULL;
            }

            D(bug("[%s] %s: Initialised Intel NIC functions..\n", unit->e1ku_name, __func__));

            /* mac.type is now known - apply the configured (jumbo) MTU and
             * size the frame/buffer parameters accordingly */
            e1000_unit_config_mtu(unit);

            unit->e1ku_txRing_QueueSize = 1;
            if ((unit->e1ku_txRing = AllocMem(sizeof(struct e1000_tx_ring) * unit->e1ku_txRing_QueueSize, MEMF_PUBLIC|MEMF_CLEAR)) == NULL)
            {
                /* TODO: Handle Tx Queue allocation failure more elegantly! */
                D(bug("[%s] %s: Failed to Allocate Tx Ring Queue!!!\n", unit->e1ku_name, __func__));
                return NULL;
            }
            D(bug("[%s] %s: Queue 0 TxRing @ %p\n", unit->e1ku_name, __func__, unit->e1ku_txRing));

            unit->e1ku_rxRing_QueueSize = 1;
            if ((unit->e1ku_rxRing = AllocMem(sizeof(struct e1000_rx_ring) * unit->e1ku_rxRing_QueueSize, MEMF_PUBLIC|MEMF_CLEAR)) == NULL)
            {
                /* TODO: Handle Rx Queue allocation failure more elegantly! */
                D(bug("[%s] %s: Failed to Allocate Rx Ring Queue!!!\n", unit->e1ku_name, __func__));
                return NULL;
            }
            D(bug("[%s] %s: Queue 0 RxRing @ %p\n", unit->e1ku_name, __func__, unit->e1ku_rxRing));

            e1000func_irq_disable(unit);
            D(bug("[%s] %s: e1000 IRQ disabled\n", unit->e1ku_name, __func__));

            if (e1000_init_mac_params((struct e1000_hw *)unit->e1ku_Private00) != E1000_SUCCESS)
            {
                D(bug("[%s] %s: Failed to init mac params\n", unit->e1ku_name, __func__));
            }
            D(bug("[%s] %s: MAC Params Initialised\n", unit->e1ku_name, __func__));

            if (e1000_init_nvm_params((struct e1000_hw *)unit->e1ku_Private00) != E1000_SUCCESS)
            {
                D(bug("[%s] %s: Failed to init nvm params\n", unit->e1ku_name, __func__));
            }
            D(bug("[%s] %s: NVM Params Initialised\n", unit->e1ku_name, __func__));

            if (e1000_init_phy_params((struct e1000_hw *)unit->e1ku_Private00) != E1000_SUCCESS)
            {
                D(bug("[%s] %s: Failed to init phy params\n", unit->e1ku_name, __func__));
            }
            D(bug("[%s] %s: PHY Params Initialised\n", unit->e1ku_name, __func__));

            e1000_get_bus_info((struct e1000_hw *)unit->e1ku_Private00);

            D(bug("[%s] %s: Retrieved Bus information..\n", unit->e1ku_name, __func__));

            e1000_init_script_state_82541((struct e1000_hw *)unit->e1ku_Private00, TRUE);
            e1000_set_tbi_compatibility_82543((struct e1000_hw *)unit->e1ku_Private00, TRUE);

            D(bug("[%s] %s: 82541/82543 Setup complete\n", unit->e1ku_name, __func__));

            ((struct e1000_hw *)unit->e1ku_Private00)->phy.autoneg_wait_to_complete = FALSE;
            ((struct e1000_hw *)unit->e1ku_Private00)->mac.adaptive_ifs = TRUE;

            /* Copper options */

            if (((struct e1000_hw *)unit->e1ku_Private00)->phy.media_type == e1000_media_type_copper)
            {
                ((struct e1000_hw *)unit->e1ku_Private00)->phy.mdix = AUTO_ALL_MODES;
                ((struct e1000_hw *)unit->e1ku_Private00)->phy.disable_polarity_correction = FALSE;
                ((struct e1000_hw *)unit->e1ku_Private00)->phy.ms_type = E1000_MASTER_SLAVE;
            }

            if (e1000_check_reset_block((struct e1000_hw *)unit->e1ku_Private00))
            {
                D(bug("[%s] %s: PHY reset is blocked due to SOL/IDER session.\n", unit->e1ku_name, __func__));
            }

            /* Hardware features, flags and workarounds */
            if (((struct e1000_hw *)unit->e1ku_Private00)->mac.type >= e1000_82540) {
                unit->e1ku_hwflags |= E1000_FLAG_HAS_SMBUS;
                unit->e1ku_hwflags |= E1000_FLAG_HAS_INTR_MODERATION;
            }

            if (((struct e1000_hw *)unit->e1ku_Private00)->mac.type == e1000_82543)
                unit->e1ku_hwflags |= E1000_FLAG_BAD_TX_CARRIER_STATS_FD;

            e1000_reset_hw((struct e1000_hw *)unit->e1ku_Private00);
            D(bug("[%s] %s: e1000 hardware reset\n", unit->e1ku_name, __func__));

            if (e1000_validate_nvm_checksum((struct e1000_hw *)unit->e1ku_Private00) < 0) {
                D(bug("[%s] %s: Warning: The NVM Checksum Is Not Valid!\n", unit->e1ku_name, __func__));
                return NULL;
            }
            else
            {
                D(bug("[%s] %s: NVM Checksum validated successfully\n", unit->e1ku_name, __func__));
            }
    
            /* copy the MAC address out of the NVM */

            if (e1000_read_mac_addr((struct e1000_hw *)unit->e1ku_Private00))
            {
                D(bug("[%s] %s: NVM Read Error\n", unit->e1ku_name, __func__));
            }
            else
            {
                D(bug("[%s] %s: MAC Address Read\n", unit->e1ku_name, __func__));
            }
            memcpy(unit->e1ku_org_addr, ((struct e1000_hw *)unit->e1ku_Private00)->mac.addr, ETH_ADDRESSSIZE);
            memcpy(unit->e1ku_dev_addr, unit->e1ku_org_addr, ETH_ADDRESSSIZE);

            D(bug("[%s] %s: MAC Address %02x:%02x:%02x:%02x:%02x:%02x\n", unit->e1ku_name, __func__,
                unit->e1ku_dev_addr[0], unit->e1ku_dev_addr[1], unit->e1ku_dev_addr[2],
                unit->e1ku_dev_addr[3], unit->e1ku_dev_addr[4], unit->e1ku_dev_addr[5]));

            {
                D(bug("[%s] %s: (PCI%s:%s:%s)\n", unit->e1ku_name, __func__,
                    ((((struct e1000_hw *)unit->e1ku_Private00)->bus.type == e1000_bus_type_pcix) ? "-X" :
                     (((struct e1000_hw *)unit->e1ku_Private00)->bus.type == e1000_bus_type_pci_express ? " Express":"")),
                    ((((struct e1000_hw *)unit->e1ku_Private00)->bus.speed == e1000_bus_speed_2500) ? "2.5Gb/s" :
                     (((struct e1000_hw *)unit->e1ku_Private00)->bus.speed == e1000_bus_speed_133) ? "133MHz" :
                     (((struct e1000_hw *)unit->e1ku_Private00)->bus.speed == e1000_bus_speed_120) ? "120MHz" :
                     (((struct e1000_hw *)unit->e1ku_Private00)->bus.speed == e1000_bus_speed_100) ? "100MHz" :
                     (((struct e1000_hw *)unit->e1ku_Private00)->bus.speed == e1000_bus_speed_66) ? "66MHz" : "33MHz"),
                    ((((struct e1000_hw *)unit->e1ku_Private00)->bus.width == e1000_bus_width_64) ? "64-bit" :
                     (((struct e1000_hw *)unit->e1ku_Private00)->bus.width == e1000_bus_width_pcie_x4) ? "Width x4" :
                     (((struct e1000_hw *)unit->e1ku_Private00)->bus.width == e1000_bus_width_pcie_x1) ? "Width x1" :
                     "32-bit")));
            }

            {
                struct Message *msg;

                unit->e1ku_irqhandler.is_Node.ln_Type = NT_INTERRUPT;
                unit->e1ku_irqhandler.is_Node.ln_Pri = 100;
                unit->e1ku_irqhandler.is_Node.ln_Name = LIBBASE->e1kb_Device.dd_Library.lib_Node.ln_Name;
                unit->e1ku_irqhandler.is_Code = (VOID_FUNC)e1000func_IntHandler;
                unit->e1ku_irqhandler.is_Data = unit;

                unit->e1ku_touthandler.is_Node.ln_Type = NT_INTERRUPT;
                unit->e1ku_touthandler.is_Node.ln_Pri = 100;
                unit->e1ku_touthandler.is_Node.ln_Name = LIBBASE->e1kb_Device.dd_Library.lib_Node.ln_Name;
                unit->e1ku_touthandler.is_Code = (VOID_FUNC)e1000func_WatchdogHandler;
                unit->e1ku_touthandler.is_Data = unit;

                unit->e1ku_tx_int.is_Node.ln_Type = NT_INTERRUPT;
                unit->e1ku_tx_int.is_Node.ln_Name = unit->e1ku_name;
                unit->e1ku_tx_int.is_Code = (VOID_FUNC)e1000func_TX_Int;
                unit->e1ku_tx_int.is_Data = unit;

                for (i = 0; i < REQUEST_QUEUE_COUNT; i++)
                {
                    struct MsgPort *port;

                    if ((port = AllocMem(sizeof(struct MsgPort), MEMF_PUBLIC | MEMF_CLEAR)) == NULL) success = FALSE;

                    if (success)
                    {
                        unit->e1ku_request_ports[i] = port;
                        NEWLIST(&port->mp_MsgList);
                        port->mp_Flags = PA_IGNORE;
                        port->mp_SigTask = &unit->e1ku_tx_int;
                    }
                }

                unit->e1ku_request_ports[WRITE_QUEUE]->mp_Flags = PA_SOFTINT;

                if (success)
                {
                    struct e1000Startup *sm_UD;
                    UBYTE tmpbuff[100];

                    if ((sm_UD = AllocMem(sizeof(struct e1000Startup), MEMF_PUBLIC | MEMF_CLEAR)) != NULL)
                    {
                        sprintf((char *)tmpbuff, e1000_TASK_NAME, unit->e1ku_name);

                        sm_UD->e1ksm_SyncPort = CreateMsgPort();
                        sm_UD->e1ksm_Unit = unit;

                        unit->e1ku_Process = CreateNewProcTags(
                                                NP_Entry, (IPTR)e1000func_Schedular,
                                                NP_Name, tmpbuff,
                                                NP_Synchronous , FALSE,
                                                NP_Priority, 0,
                                                NP_UserData, (IPTR)sm_UD,
                                                NP_StackSize, 140960,
                                                TAG_DONE);

                        WaitPort(sm_UD->e1ksm_SyncPort);
                        msg = GetMsg(sm_UD->e1ksm_SyncPort);
                        ReplyMsg(msg);
                        DeleteMsgPort(sm_UD->e1ksm_SyncPort);
                        FreeMem(sm_UD, sizeof(struct e1000Startup));

                        D(bug("[%s]  %s: Device Initialised. Unit %d @ %p\n", unit->e1ku_name, __func__, unit->e1ku_UnitNum, unit));
                        return unit;
                    }
                }
            }
        }
        else
        {
            if ((((struct e1000_hw *)unit->e1ku_Private00)->io_base) == 0)
            {
                D(bug("[%s]  %s: PANIC! Couldn't find IO area. Aborting\n", unit->e1ku_name, __func__));
            }

            if ((((struct e1000_hw *)unit->e1ku_Private00)->hw_addr) == NULL)
            {
                D(bug("[%s]  %s: PANIC! Couldn't get MMIO area. Aborting\n", unit->e1ku_name, __func__));
            }
        }
    }
    DeleteUnit(e1KBase, unit);	
    return NULL;
}

/*
 * DeleteUnit - removes selected unit. Frees all resources and structures.
 * 
 * The caller should be sure, that given unit is really ready to be freed.
 */

void DeleteUnit(struct e1000Base *e1KBase, struct e1000Unit *unit)
{
    int i;
    if (unit)
    {
        if (unit->e1ku_Process)
        {
            Signal(&unit->e1ku_Process->pr_Task, unit->e1ku_signal_0);
        }

        for (i=0; i < REQUEST_QUEUE_COUNT; i++)
        {
            if (unit->e1ku_request_ports[i] != NULL) 
                FreeMem(unit->e1ku_request_ports[i], sizeof(struct MsgPort));

            unit->e1ku_request_ports[i] = NULL;
        }

        if ((struct e1000_hw *)unit->e1ku_Private00)
        {
            if (((struct e1000_hw *)unit->e1ku_Private00)->hw_addr)
            {
                HIDD_PCIDriver_UnmapPCI(unit->e1ku_PCIDriver, 
                                        (APTR)((struct e1000_hw *)unit->e1ku_Private00)->hw_addr,
                                        unit->e1ku_MMIOSize);
            }
            FreeMem((APTR)unit->e1ku_Private00, sizeof(struct e1000_hw));
        }

        if (unit->e1ku_name)
            FreeVec(unit->e1ku_name);

        if (unit->e1ku_rx_scratch)
            FreeMem(unit->e1ku_rx_scratch, unit->rx_buffer_len);

        if (unit->e1ku_Owned)
        {
            HIDD_PCIDevice_Release(unit->e1ku_PCIDevice);
            unit->e1ku_Owned = FALSE;
        }

        FreeMem(unit, sizeof(struct e1000Unit));
    }
}

static struct AddressRange *FindMulticastRange(LIBBASETYPEPTR LIBBASE, struct e1000Unit *unit, const UBYTE *lower_bound, const UBYTE *upper_bound)
{
    struct AddressRange *range, *tail;
    BOOL found = FALSE;

    range = (APTR)unit->e1ku_multicast_ranges.mlh_Head;
    tail = (APTR)&unit->e1ku_multicast_ranges.mlh_Tail;

    while((range != tail) && !found)
    {
        if (memcmp(lower_bound, range->lower_bound, ETH_ADDRESSSIZE) == 0 &&
            memcmp(upper_bound, range->upper_bound, ETH_ADDRESSSIZE) == 0)
            found = TRUE;
        else
            range = (APTR)range->node.mln_Succ;
    }

    if(!found)
        range = NULL;

    return range;
}

BOOL AddMulticastRange(LIBBASETYPEPTR LIBBASE, struct e1000Unit *unit, const UBYTE *lower_bound,
   const UBYTE *upper_bound)
{
    struct AddressRange *range;

    range = FindMulticastRange(LIBBASE, unit, lower_bound, upper_bound);

    if(range != NULL)
        range->add_count++;
    else
    {
        range = AllocMem(sizeof(struct AddressRange), MEMF_PUBLIC);
        if(range != NULL)
        {
            memcpy(range->lower_bound, lower_bound, ETH_ADDRESSSIZE);
            memcpy(range->upper_bound, upper_bound, ETH_ADDRESSSIZE);
            range->add_count = 1;

            Disable();
            AddTail((APTR)&unit->e1ku_multicast_ranges, (APTR)range);
            Enable();

            if (unit->e1ku_range_count++ == 0)
            {
                unit->e1ku_ifflags |= IFF_ALLMULTI;
                e1000func_set_multi(unit);
            }
        }
    }

    return range != NULL;
}

BOOL RemMulticastRange(LIBBASETYPEPTR LIBBASE, struct e1000Unit *unit, const UBYTE *lower_bound, const UBYTE *upper_bound)
{
    struct AddressRange *range;

    range = FindMulticastRange(LIBBASE, unit, lower_bound, upper_bound);

    if(range != NULL)
    {
        if(--range->add_count == 0)
        {
            Disable();
            Remove((APTR)range);
            Enable();
            FreeMem(range, sizeof(struct AddressRange));

            if (--unit->e1ku_range_count == 0)
            {
                unit->e1ku_ifflags &= ~IFF_ALLMULTI;
                e1000func_set_multi(unit);
            }
        }
    }
    return range != NULL;
}

