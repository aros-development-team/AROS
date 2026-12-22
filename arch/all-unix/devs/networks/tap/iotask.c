/*
 * tap - TUN/TAP network driver for AROS
 * Copyright (C) 2007 Robert Norris. All rights reserved.
 * Copyright (C) 2010-2026 The AROS Development Team. All rights reserved.
 *
 * This program is free software; you can redistribute it and/or modify it
 * under the same terms as AROS itself.
 */

#include <hidd/unixio.h>

#include <proto/alib.h>             /* __sprintf() */

#include "tap.h"
#include <devices/timer.h>

#include <signal.h>

/* this fires whenever data is waiting to be read on the tap descriptor */
static void tap_receive(struct tap_base *TAPBase, struct tap_unit *unit)
{
    unsigned char *buf = unit->rxbuf, *packet;
    int nread, ioerr;
    struct ethhdr *eth;
    UWORD packet_type;		/* unsigned: ethertypes >= 0x8000 (e.g. IPv6
				 * 0x86dd) must not sign-extend, or the compare
				 * against ios2_PacketType (ULONG) never matches */
    char *dest;
    struct tap_opener *opener, *opener_next;
    struct IOSana2Req *req, *req_next;
    BOOL bcast = FALSE, mcast = FALSE;
    BOOL accepted = 0, wanted = FALSE, was_held;
    struct tap_tracker *tracker, *tracker_next;

    D(bug("[tap] [io:%d] got a packet\n", unit->num));

    /* the frame held for a read request, else the next one */
    was_held = unit->rxheld != 0;
    if (was_held)
        nread = unit->rxheld;
    else
        nread = Hidd_UnixIO_ReadFile(TAPBase->unixio, unit->fd, buf, unit->frame_max, &ioerr);
    ObtainSemaphore(&unit->lock);
    unit->rxheld = 0;
    if (nread == -1)
    {
        D(bug("[tap] [io:%d] read failed (%d)\n", unit->num, ioerr));
        ReleaseSemaphore(&unit->lock);
        return;
    }

    if (!(unit->flags & tu_ONLINE)) {
        D(bug("[tap] [io:%d] we're offline, dropping it\n", unit->num));
        ReleaseSemaphore(&unit->lock);
        return;
    }

    D(bug("[tap] [io:%d] packet dump (%d bytes):\n", unit->num, nread));
    D(tap_hexdump(buf, nread));

    eth = (struct ethhdr *) buf;
    packet_type = AROS_BE2WORD(eth->h_proto);   /* AROS_BE2WORD === ntohs */

    D(bug("[tap] [io:%d] source address: %02x:%02x:%02x:%02x:%02x:%02x\n", unit->num,
          eth->h_source[0], eth->h_source[1], eth->h_source[2],
          eth->h_source[3], eth->h_source[4], eth->h_source[5]));
    D(bug("[tap] [io:%d] dest address: %02x:%02x:%02x:%02x:%02x:%02x\n", unit->num,
          eth->h_dest[0], eth->h_dest[1], eth->h_dest[2],
          eth->h_dest[3], eth->h_dest[4], eth->h_dest[5]));
    D(bug("[tap] [io:%d] packet type: 0x%04x\n", unit->num, packet_type));

    /* broadcast packets have the top 40 bits (5 bytes) set */
    dest = eth->h_dest;
    if ((*((ULONG *) (dest)) == 0xffffffff) &&
        (*((UWORD *) (dest + 4)) == 0xffff)) {
        D(bug("[tap] [io:%d] broadcast packet\n"));
        bcast = TRUE;
    }

    /* multicasts have the top bit set */
    else if ((eth->h_dest[0] & 0x1) != 0) {
        D(bug("[tap] [io:%d] multicast packet\n"));
        mcast = TRUE;
    }

    /*
     * Deliver multicast frames to openers (they used to be dropped here).
     * The tap is a virtual wire with no hardware multicast filter, so pass
     * all multicast up and let the protocol stack's group membership decide
     * what to keep; the SANA2IOF_MCAST flag is recorded on the read request
     * below.  This is required for IPv6 Neighbour Discovery (NS/NA/RS/RA are
     * all multicast) and for IPv4 multicast / IGMP.
     */

    /* now we loop through our openers, seeing if anyone wants the packet */
    ForeachNodeSafe(&(unit->openers), opener, opener_next) {

        /* loop pending read requests */
        ForeachNodeSafe(&(opener->read_pending.mp_MsgList), req, req_next) {

            if (req->ios2_PacketType == packet_type) {
                D(bug("[tap] [io:%d] found a request that wants this packet, sending it\n", unit->num));
                wanted = TRUE;

                /* record broadcast/multicast status */
                req->ios2_Req.io_Flags &= ~(SANA2IOF_BCAST | SANA2IOF_MCAST);
                if (bcast)
                    req->ios2_Req.io_Flags |= SANA2IOF_BCAST;
                if (mcast)
                    req->ios2_Req.io_Flags |= SANA2IOF_MCAST;

                /* copy source, dest, type */
                CopyMem(eth->h_source, req->ios2_SrcAddr, ETH_ALEN);
                CopyMem(eth->h_dest, req->ios2_DstAddr, ETH_ALEN);
                req->ios2_PacketType = packet_type;

                /* if they want the raw header, then use as-is */
                if (req->ios2_Req.io_Flags & SANA2IOF_RAW) {
                    req->ios2_DataLength = nread;
                    packet = buf;
                }

                /* otherwise rip the header off */
                else {
                    req->ios2_DataLength = nread - ETH_HLEN;
                    packet = &(buf[ETH_HLEN]);
                }

                /* user filter. the packet gets blocked if
                 *  - the request is CMD_READ, and
                 *  - they provided a filter, and
                 *  - the filter returns false
                 */
                if (req->ios2_Req.io_Command == CMD_READ &&
                    opener->filter != NULL &&
                    ! CallHookPkt(opener->filter, req, packet)) {
                    D(bug("[tap] [io:%d] packet blocked by opener filter\n", unit->num));

                    continue;
                }

                /* hand it to the opener via the provided rx function */
                if (! opener->rx(req->ios2_Data, packet, req->ios2_DataLength)) {
                    D(bug("[tap] [io:%d] opener signaled error during rx copy\n", unit->num));

                    req->ios2_Req.io_Error = S2ERR_NO_RESOURCES;
                    req->ios2_WireError = S2WERR_BUFF_ERROR;
                }

                else {
                    D(bug("[tap] [io:%d] packet copied successfully\n", unit->num));
                }

                Remove((APTR) req);
                ReplyMsg((APTR) req);

                accepted = TRUE;
            }

            if (accepted)
                break;
        }

        if (accepted)
            break;
    }

    /* no request for it now (a request that took it, or whose filter
     * refused it, set wanted), but its type is read: hold it, and read
     * nothing more until a CMD_READ (tap_read() signals), for at most
     * TAP_HOLD_MS; then it is dropped, and its type forgotten until a
     * CMD_READ of it records it again */
    if (! wanted) {
        ULONG i;

        for (i = 0; i < unit->nrxtypes && unit->rxtypes[i] != packet_type; i++)
            ;
        if (i < unit->nrxtypes) {
            if (was_held && unit->rxexpired)
                unit->rxtypes[i] = unit->rxtypes[--unit->nrxtypes];
            else
                unit->rxheld = nread;
        }
        unit->rxexpired = FALSE;
        if (unit->rxheld) {
            D(bug("[tap] [io:%d] no request for the packet yet, holding it\n", unit->num));
            if (! was_held)
                unit->rxholdseq++;
            ReleaseSemaphore(&unit->lock);
            return;
        }
    }
    unit->rxexpired = FALSE;

    if (! accepted) {
        D(bug("[tap] [io:%d] no one claimed the packet, orphaning\n", unit->num));

        /* XXX handle orphans */
    }

    /* update tracked stats */
    ForeachNodeSafe(&(unit->trackers), tracker, tracker_next) {
        if (tracker->packet_type == packet_type) {
            tracker->stats.PacketsReceived ++;
            tracker->stats.BytesReceived += nread;
            if (! accepted)
                tracker->stats.PacketsDropped ++;
        }
    }

    /* update global stats too */
    unit->stats.PacketsReceived ++;
    if (! accepted)
        unit->stats.UnknownTypesReceived ++;
    ReleaseSemaphore(&unit->lock);
}

/* this fires whenever we can write to the tap descriptor */
static void tap_send(struct tap_base *TAPBase, struct tap_unit *unit)
{
    struct IOSana2Req *req;
    int packet_length;
    struct tap_opener *opener;
    unsigned char *buf = unit->txbuf, *packet;
    struct ethhdr *eth;
    int ioerr, nwritten = 0;
    struct tap_tracker *tracker, *tracker_next;

    ObtainSemaphore(&unit->lock);
    if (!unit->write_queue->mp_MsgList.lh_Head->ln_Succ) {
        ReleaseSemaphore(&unit->lock);
        return;
    }

    /* grab the first pending request */
    req = (struct IOSana2Req *) unit->write_queue->mp_MsgList.lh_Head;

    eth = (struct ethhdr *) buf;

    D(bug("[tap] [io:%d] buffer has %d bytes%s\n", unit->num, req->ios2_DataLength, req->ios2_Req.io_Flags & SANA2IOF_RAW ? " (RAW is set)" : ""));

    /* build a header if they didn't send us one */
    if (! (req->ios2_Req.io_Flags & SANA2IOF_RAW)) {
        D(bug("[tap] [io:%d] adding ethernet header\n", unit->num));

        CopyMem(unit->hwaddr, eth->h_source, ETH_ALEN);
        CopyMem(req->ios2_DstAddr, eth->h_dest, ETH_ALEN);
        eth->h_proto = AROS_WORD2BE(req->ios2_PacketType);  /* AROS_WORD2BE === htons */

        packet = &(buf[ETH_HLEN]);
        packet_length = ETH_HLEN + req->ios2_DataLength;
    }

    /* otherwise just use what they give us */
    else {
        packet = buf;
        packet_length = req->ios2_DataLength;
    }

    /* reject anything larger than the configured frame - the tx buffer is only
     * frame_max bytes, so an oversized write must not be copied into it */
    if (packet_length > (int)unit->frame_max) {
        D(bug("[tap] [io:%d] frame of %d bytes exceeds MTU (max %d), rejecting\n",
              unit->num, packet_length, (int)unit->frame_max));
        req->ios2_Req.io_Error = S2ERR_MTU_EXCEEDED;
        req->ios2_WireError = S2WERR_GENERIC_ERROR;

        Remove((APTR) req);
        ReleaseSemaphore(&unit->lock);
        ReplyMsg((APTR) req);
        return;
    }

    /* user magic functions */
    opener = (struct tap_opener *) req->ios2_BufferManagement;

    /* get the opener to magick into a buffer we can use */
    if (! opener->tx(packet, req->ios2_Data, req->ios2_DataLength)) {
        D(bug("[tap] [io:%d] opener signaled error during tx copy\n", unit->num));

        req->ios2_Req.io_Error = S2ERR_NO_RESOURCES;
        req->ios2_WireError = S2WERR_BUFF_ERROR;
    }

    else {
        D(bug("[tap] [io:%d] packet dump (%d bytes):\n", unit->num, packet_length));
        D(tap_hexdump(buf, packet_length));

        D(bug("[tap] [io:%d] source address: %02x:%02x:%02x:%02x:%02x:%02x\n", unit->num,
              eth->h_source[0], eth->h_source[1], eth->h_source[2],
              eth->h_source[3], eth->h_source[4], eth->h_source[5]));
        D(bug("[tap] [io:%d] dest address: %02x:%02x:%02x:%02x:%02x:%02x\n", unit->num,
              eth->h_dest[0], eth->h_dest[1], eth->h_dest[2],
              eth->h_dest[3], eth->h_dest[4], eth->h_dest[5]));
        D(bug("[tap] [io:%d] packet type: 0x%04x\n", unit->num, AROS_BE2WORD(eth->h_proto)));

        /* got a viable buffer, send it out */
        nwritten = Hidd_UnixIO_WriteFile(TAPBase->unixio, unit->fd, buf, packet_length, &ioerr);
        if (nwritten < 0) {
            D(bug("[tap] [io:%d] write failed (%d)\n", unit->num, ioerr));
            req->ios2_Req.io_Error = S2ERR_NO_RESOURCES;
        }
        else if (nwritten < packet_length) {
            D(bug("[tap] [io:%d] short write, only %d bytes written, reporting error\n", unit->num, nwritten));
            req->ios2_Req.io_Error = S2ERR_NO_RESOURCES;
        }
        else
            D(bug("[tap] [io:%d] wrote %d bytes\n", unit->num, nwritten));
    }

    /* update stats */
    if (req->ios2_Req.io_Error == 0) {

        /* tracked */
        ForeachNodeSafe(&(unit->trackers), tracker, tracker_next) {
            if (tracker->packet_type == req->ios2_PacketType) {
                tracker->stats.PacketsSent ++;
                tracker->stats.BytesSent += nwritten;
            }
        }

        /* global */
        unit->stats.PacketsSent ++;
    }

    /* remove and reply to the request */
    Remove((APTR) req);
    ReleaseSemaphore(&unit->lock);
    ReplyMsg((APTR) req);
};

static void IOHandler(int fd, int mode, void *data)
{
    struct tap_unit *unit = data;
    D(bug("[tap] IO interrupt received\n"));
    Signal(unit->iotask, 1 << unit->io_signal);
}


/*
 * The host's side of the tap: 1 up, 0 down, -1 if it cannot be read (no
 * sysfs: the link is not watched).
 */
static int tap_link_read(struct tap_base *TAPBase, struct tap_unit *unit)
{
    char path[64], text[32];
    int fd, n, ioerr, i;
    ULONG flags = 0;

    __sprintf(path, TAP_LINK_FLAGS, unit->name);
    fd = Hidd_UnixIO_OpenFile(TAPBase->unixio, path, O_RDONLY, 0, &ioerr);
    if (fd < 0)
        return -1;
    n = Hidd_UnixIO_ReadFile(TAPBase->unixio, fd, text, sizeof(text) - 1, &ioerr);
    Hidd_UnixIO_CloseFile(TAPBase->unixio, fd, NULL);
    if (n < 3 || text[0] != '0' || (text[1] != 'x' && text[1] != 'X'))
        return -1;
    for (i = 2; i < n; i++) {           /* "0x1003\n" */
        char c = text[i];

        if (c >= '0' && c <= '9')
            flags = (flags << 4) | (c - '0');
        else if (c >= 'a' && c <= 'f')
            flags = (flags << 4) | (c - 'a' + 10);
        else if (c >= 'A' && c <= 'F')
            flags = (flags << 4) | (c - 'A' + 10);
        else
            break;
    }
    return (flags & IFF_UP) ? 1 : 0;
}

/* A change of the host's side is the unit's link going or coming. */
static void tap_link_check(struct tap_base *TAPBase, struct tap_unit *unit)
{
    int up = tap_link_read(TAPBase, unit);

    if (up < 0)
        return;
    ObtainSemaphore(&unit->lock);
    if (!(unit->flags & tu_LINKWATCH)) {
        ReleaseSemaphore(&unit->lock);
        return;
    }
    if (up && !(unit->flags & tu_LINKUP)) {
        unit->flags |= tu_LINKUP;
        D(bug("[tap] [io:%d] link up\n", unit->num));
        tap_event(unit, S2EVENT_CONNECT);
    } else if (!up && (unit->flags & tu_LINKUP)) {
        unit->flags &= ~tu_LINKUP;
        D(bug("[tap] [io:%d] link down\n", unit->num));
        tap_event(unit, S2EVENT_DISCONNECT);
    }
    ReleaseSemaphore(&unit->lock);
}

void tap_iotask(struct tap_base *TAPBase, struct tap_unit *unit)
{
    struct MsgPort *reply_port, *timer_port, *link_port = NULL;
    struct timerequest *timer, *link_timer = NULL;
    struct Message *msg;
    ULONG write_signal_mask, abort_signal_mask, io_signal_mask, timer_signal_mask, signal_mask;
    ULONG link_signal_mask = 0;
    ULONG signaled = 0, timer_seq = 0;
    short write_flag = 0;
    BOOL timer_armed = FALSE;
    int link;

    D(bug("[tap] [io:%d] iotask starting up\n", unit->num));

    /* Prepare write queue */
    unit->write_queue = CreateMsgPort();
    D(bug("[tap] Write port %p\n", unit->write_queue));

    /* make some signals, one of them to shut us down, and one for I/O */
    unit->abort_signal = AllocSignal(-1);
    unit->io_signal    = AllocSignal(-1);
    write_signal_mask = 1 << unit->write_queue->mp_SigBit;
    abort_signal_mask = 1 << unit->abort_signal;
    io_signal_mask    = 1 << unit->io_signal;

    /* a timer for the frame held for a read request (TAP_HOLD_MS) */
    timer_port = CreateMsgPort();
    timer = (struct timerequest *) CreateIORequest(timer_port, sizeof(struct timerequest));
    if (timer != NULL && OpenDevice("timer.device", UNIT_MICROHZ, (struct IORequest *) timer, 0) != 0) {
        DeleteIORequest((struct IORequest *) timer);
        timer = NULL;
    }
    timer_signal_mask = timer != NULL ? 1 << timer_port->mp_SigBit : 0;

    /* the host's side of the tap, watched if it can be read */
    link = tap_link_read(TAPBase, unit);
    if (link >= 0) {
        link_port = CreateMsgPort();
        link_timer = link_port != NULL ? (struct timerequest *)
            CreateIORequest(link_port, sizeof(struct timerequest)) : NULL;
        if (link_timer != NULL &&
            OpenDevice("timer.device", UNIT_MICROHZ, (struct IORequest *) link_timer, 0) == 0) {
            unit->flags |= tu_LINKWATCH | (link ? tu_LINKUP : 0);
            link_signal_mask = 1 << link_port->mp_SigBit;
            link_timer->tr_node.io_Command = TR_ADDREQUEST;
            link_timer->tr_time.tv_secs = 0;
            link_timer->tr_time.tv_micro = TAP_LINK_POLL_MS * 1000;
            SendIO((struct IORequest *) link_timer);
        } else if (link_timer != NULL) {
            DeleteIORequest((struct IORequest *) link_timer);
            link_timer = NULL;
        }
    }

    /* bundle all the signals together */
    signal_mask = write_signal_mask | abort_signal_mask | io_signal_mask | timer_signal_mask |
                  link_signal_mask;
    D(bug("[tap] signal mask 0x%08X\n", signal_mask));

    /* start waiting for read events */
    unit->irq.fd          = unit->fd;
    unit->irq.mode        = vHidd_UnixIO_RW;
    unit->irq.handler     = IOHandler;
    unit->irq.handlerData = unit;
    Hidd_UnixIO_AddInterrupt(TAPBase->unixio, &unit->irq);

    reply_port = CreateMsgPort();
    msg = (struct Message *) AllocVec(sizeof(struct Message), MEMF_PUBLIC | MEMF_CLEAR);
    msg->mn_ReplyPort = reply_port;
    msg->mn_Length = sizeof(struct Message);
    PutMsg(unit->iosyncport, msg);
    WaitPort(reply_port);
    GetMsg(reply_port);
    FreeVec(msg);
    DeleteMsgPort(reply_port);

    D(bug("[tap] [io:%d] iotask entering loop\n", unit->num));

    while (1)
    {
        int events;

        do
        {
            ULONG mode;

            ObtainSemaphore(&unit->lock);
            if (unit->rxreset) {
                unit->rxreset = FALSE;
                unit->rxheld = 0;
                unit->nrxtypes = 0;
            }

            /* a held frame first: a read request may have come for it;
             * while it stays held, the descriptor is not read */
            if (unit->rxheld) {
                ReleaseSemaphore(&unit->lock);
                tap_receive(TAPBase, unit);
                ObtainSemaphore(&unit->lock);
            }
            mode = (unit->rxheld ? 0 : vHidd_UnixIO_Read) | write_flag;
            ReleaseSemaphore(&unit->lock);
            if (mode == 0)
                break;

            events = Hidd_UnixIO_Poll(TAPBase->unixio, unit->fd, mode, NULL);

            if (events == -1)
                continue;

            if (events & vHidd_UnixIO_Read)
            {
                D(bug("[tap] [io:%d] ready for read\n", unit->num));
                tap_receive(TAPBase, unit);
            }

            if (events & vHidd_UnixIO_Write)
            {
                D(bug("[tap] [io:%d] ready for write\n", unit->num));
                tap_send(TAPBase, unit);

                if (IsMsgPortEmpty(unit->write_queue)) {
                    D(bug("[tap] [io:%d] all packets sent, will ignore future write events\n", unit->num));
                    write_flag = 0;
                }
            }
        } while (events);

        /* one timer per hold: a frame held since timer_seq's hold is
         * dropped when it fires; without a timer, a frame is not held */
        ObtainSemaphore(&unit->lock);
        if (timer_armed && (! unit->rxheld || timer_seq != unit->rxholdseq)) {
            AbortIO((struct IORequest *) timer);
            WaitIO((struct IORequest *) timer);
            timer_armed = FALSE;
        }
        if (unit->rxheld && ! timer_armed) {
            if (timer != NULL) {
                timer->tr_node.io_Command = TR_ADDREQUEST;
                timer->tr_time.tv_secs = 0;
                timer->tr_time.tv_micro = TAP_HOLD_MS * 1000;
                SendIO((struct IORequest *) timer);
                timer_seq = unit->rxholdseq;
                timer_armed = TRUE;
            } else {
                unit->rxexpired = TRUE;
                ReleaseSemaphore(&unit->lock);
                continue;
            }
        }
        ReleaseSemaphore(&unit->lock);

        D(bug("[tap] [io:%d] waiting for an event\n", unit->num));

        signaled = Wait(signal_mask);

        if (timer_armed && (signaled & timer_signal_mask) && CheckIO((struct IORequest *) timer)) {
            WaitIO((struct IORequest *) timer);
            timer_armed = FALSE;
            ObtainSemaphore(&unit->lock);
            if (unit->rxheld && timer_seq == unit->rxholdseq) {
                D(bug("[tap] [io:%d] no read request in %d ms, dropping the held frame\n",
                      unit->num, TAP_HOLD_MS));
                unit->rxexpired = TRUE;
            }
            ReleaseSemaphore(&unit->lock);
        }

        if (link_timer != NULL && (signaled & link_signal_mask) &&
            CheckIO((struct IORequest *) link_timer)) {
            WaitIO((struct IORequest *) link_timer);
            tap_link_check(TAPBase, unit);
            link_timer->tr_node.io_Command = TR_ADDREQUEST;
            link_timer->tr_time.tv_secs = 0;
            link_timer->tr_time.tv_micro = TAP_LINK_POLL_MS * 1000;
            SendIO((struct IORequest *) link_timer);
        }

        D(bug("[tap] [io:%d] iotask signaled\n", unit->num));
        if (signaled & write_signal_mask)
        {
            D(bug("[tap] [io:%d] write requested, enabling\n", unit->num));
            write_flag = vHidd_UnixIO_Write;
        }

        if (signaled & abort_signal_mask) {
            D(bug("[tap] [io:%d] iotask received abort signal\n", unit->num));
            break;
        }

        D(bug("[tap] [io:%d] event processed, replying and looping\n", unit->num));
    }

    D(bug("[tap] [io:%d] iotask exiting\n", unit->num));

    if (timer != NULL) {
        if (timer_armed) {
            AbortIO((struct IORequest *) timer);
            WaitIO((struct IORequest *) timer);
        }
        CloseDevice((struct IORequest *) timer);
        DeleteIORequest((struct IORequest *) timer);
    }
    DeleteMsgPort(timer_port);

    if (link_timer != NULL) {
        AbortIO((struct IORequest *) link_timer);
        WaitIO((struct IORequest *) link_timer);
        CloseDevice((struct IORequest *) link_timer);
        DeleteIORequest((struct IORequest *) link_timer);
    }
    if (link_port != NULL)
        DeleteMsgPort(link_port);
    /* what still waits for an event will have none from this unit */
    {
        struct IOSana2Req *req;

        ObtainSemaphore(&unit->lock);
        unit->flags &= ~(tu_LINKWATCH | tu_LINKUP);
        while ((req = (struct IOSana2Req *) RemHead((struct List *) &unit->events)) != NULL) {
            req->ios2_Req.io_Error = IOERR_ABORTED;
            req->ios2_WireError = S2WERR_GENERIC_ERROR;
            ReplyMsg((struct Message *) req);
        }
        ReleaseSemaphore(&unit->lock);
    }

    Hidd_UnixIO_RemInterrupt(TAPBase->unixio, &unit->irq);

    FreeSignal(unit->abort_signal);
    FreeSignal(unit->io_signal);

    DeleteMsgPort(unit->write_queue);

    /*
     * Hand the closer a sync message and wait for it to reply before freeing
     * it, exactly as the startup handshake above does.  Freeing the message
     * immediately after PutMsg() (the old code) raced close()'s GetMsg(): once
     * a second unit's iotask was churning memory the freed message's list links
     * were reused before close() dequeued it, so GetMsg() returned NULL and the
     * closer faulted in ReplyMsg(NULL).
     */
    reply_port = CreateMsgPort();
    msg = (struct Message *) AllocVec(sizeof(struct Message), MEMF_PUBLIC | MEMF_CLEAR);
    msg->mn_ReplyPort = reply_port;
    msg->mn_Length = sizeof(struct Message);
    PutMsg(unit->iosyncport, msg);
    WaitPort(reply_port);
    GetMsg(reply_port);
    FreeVec(msg);
    DeleteMsgPort(reply_port);
}
