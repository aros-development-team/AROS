/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    Desc: H4 framing and the unit task.
*/

#include <aros/debug.h>
#include <exec/exec.h>
#include <exec/errors.h>
#include <dos/dostags.h>
#include <proto/exec.h>
#include <proto/dos.h>
#include <proto/utility.h>
#include <proto/pl011bt.h>
#include <proto/bcm7271bt.h>
#include <proto/timer.h>
#include <bluetooth/hci.h>

#include <string.h>

#include "h4bthci_intern.h"

/* The protos declare these as APTR for a resource, not a library base --
 * a resource is not opened with OpenLibrary and has no library node. The unit
 * task opens one of them: pl011bt on BCM283x/2711, bcm7271bt on BCM2712. */
APTR PL011BTBase;
APTR BCM7271BTBase;

/* The two resources share calls, return codes and capability bits. */
static LONG tp_Claim(APTR owner)
{
    return PL011BTBase ? PL011BTClaim(owner) : BCM7271BTClaim(owner);
}

static void tp_Release(APTR owner)
{
    if (PL011BTBase)
        PL011BTRelease(owner);
    else
        BCM7271BTRelease(owner);
}

static LONG tp_Configure(APTR owner, ULONG baud)
{
    return PL011BTBase ?
        PL011BTConfigure(owner, baud, PL011BT_CONFIG_RTS_CTS) :
        BCM7271BTConfigure(owner, baud, BCM7271BT_CONFIG_RTS_CTS);
}

static LONG tp_SetPower(APTR owner, ULONG enabled)
{
    return PL011BTBase ? PL011BTSetPower(owner, enabled) :
                         BCM7271BTSetPower(owner, enabled);
}

static LONG tp_Write(APTR owner, const void *data, ULONG length)
{
    return PL011BTBase ? PL011BTWrite(owner, data, length) :
                         BCM7271BTWrite(owner, data, length);
}

static LONG tp_Read(APTR owner, void *data, ULONG capacity)
{
    return PL011BTBase ? PL011BTRead(owner, data, capacity) :
                         BCM7271BTRead(owner, data, capacity);
}

static LONG tp_SetRxSignal(APTR owner, struct Task *task, ULONG sigmask)
{
    return PL011BTBase ? PL011BTSetRxSignal(owner, task, sigmask) :
                         BCM7271BTSetRxSignal(owner, task, sigmask);
}

static ULONG tp_Caps(void)
{
    return PL011BTBase ? PL011BTGetCapabilities() : BCM7271BTGetCapabilities();
}

/* pl011bt API 2: RX signal, RTS/CTS cap. bcm7271bt has both from API 1. */
static BOOL tp_API2(void)
{
    return PL011BTBase ? PL011BTGetAPIVersion() >= 2 : TRUE;
}

/*
 * A UART hands over bytes; HCI is packets. Everything in this file exists to
 * bridge that, and the H4 encoding is the whole of the bridge: one type byte,
 * then a header whose length field says how much more to wait for.
 *
 * The lengths differ per type and there is no generic answer:
 *   EVENT  1 byte type,  1 byte length
 *   ACL    2 byte handle, 2 byte length (little endian on the wire)
 *   SCO    2 byte handle, 1 byte length
 * so the reassembler has to know all three to know when a packet is whole.
 */
static ULONG h4bthci_PacketLength(const UBYTE *buf, ULONG have)
{
    switch (buf[0])
    {
    case H4BTHCI_EVENT:
        if (have < 3)
            return 0;
        return 3 + buf[2];

    case H4BTHCI_ACL:
        if (have < 5)
            return 0;
        return 5 + buf[3] + (((ULONG)buf[4]) << 8);

    case H4BTHCI_SCO:
        if (have < 4)
            return 0;
        return 4 + buf[3];

    default:
        /*
         * Not a type this transport knows. Resynchronising by guessing where
         * the next packet starts would invent data; dropping the byte and
         * saying so is the only honest recovery, and a controller that does
         * this is broken in a way worth seeing in the log.
         */
        bug("[h4bthci] unknown H4 packet type 0x%02x, dropping a byte\n",
            buf[0]);
        return (ULONG)-1;
    }
}

/* Hand a complete event to whoever is waiting, and to every listener. */
static void h4bthci_DeliverEvent(struct H4BTHCIUnit *unit,
                                   const UBYTE *packet, ULONG length)
{
    struct IOBTHCIReq *ioreq = NULL;
    struct MinNode *mn;

    ObtainSemaphore(&unit->hu_QueueLock);
    if (unit->hu_EventQueue.mlh_Head->mln_Succ)
        ioreq = (struct IOBTHCIReq *)RemHead((struct List *)&unit->hu_EventQueue);
    ReleaseSemaphore(&unit->hu_QueueLock);

    if (ioreq)
    {
        ULONG payload = length - 1;     /* without the H4 type byte */

        if (payload > ioreq->iobt_Length)
        {
            ioreq->iobt_Actual = ioreq->iobt_Length;
            ioreq->iobt_Req.io_Error = BTIOERR_OVERFLOW;
        }
        else
        {
            ioreq->iobt_Actual = payload;
            ioreq->iobt_Req.io_Error = 0;
        }
        if (ioreq->iobt_Data && ioreq->iobt_Actual)
            CopyMem((APTR)(packet + 1), ioreq->iobt_Data, ioreq->iobt_Actual);

        ReplyMsg(&ioreq->iobt_Req.io_Message);
    }

    /*
     * Listeners registered through BTCMD_ADDMSGPORT get a copy. They are not
     * consumers in the request sense -- the stack uses them to watch events it
     * did not ask for -- so a missing listener is not an error and a listener
     * that cannot be allocated for is dropped rather than blocking the wire.
     */
    ObtainSemaphore(&unit->hu_QueueLock);
    for (mn = unit->hu_Listeners.mlh_Head; mn->mln_Succ; mn = mn->mln_Succ)
    {
        struct H4BTHCIListener *listener = (struct H4BTHCIListener *)mn;
        struct BTHCIEventMsg *msg;

        msg = AllocVec(sizeof(struct BTHCIEventMsg), MEMF_PUBLIC | MEMF_CLEAR);
        if (!msg)
            continue;

        msg->bem_Msg.mn_Node.ln_Type = NT_MESSAGE;
        msg->bem_Msg.mn_Length = sizeof(struct BTHCIEventMsg);
        CopyMem((APTR)(packet + 1), &msg->bem_Event,
                (length - 1) > sizeof(struct BTHCIEvent)
                    ? sizeof(struct BTHCIEvent) : (length - 1));
        PutMsg(listener->hl_Port, &msg->bem_Msg);
    }
    ReleaseSemaphore(&unit->hu_QueueLock);
}

static void h4bthci_DeliverACL(struct H4BTHCIUnit *unit,
                                 const UBYTE *packet, ULONG length)
{
    struct IOBTHCIReq *ioreq = NULL;

    ObtainSemaphore(&unit->hu_QueueLock);
    if (unit->hu_ACLQueue.mlh_Head->mln_Succ)
        ioreq = (struct IOBTHCIReq *)RemHead((struct List *)&unit->hu_ACLQueue);
    ReleaseSemaphore(&unit->hu_QueueLock);

    if (!ioreq)
        return;         /* nothing waiting: the packet is dropped, as USB does */

    {
        ULONG payload = length - 1;

        if (payload > ioreq->iobt_Length)
        {
            ioreq->iobt_Actual = ioreq->iobt_Length;
            ioreq->iobt_Req.io_Error = BTIOERR_OVERFLOW;
        }
        else
        {
            ioreq->iobt_Actual = payload;
            ioreq->iobt_Req.io_Error = 0;
        }
        if (ioreq->iobt_Data && ioreq->iobt_Actual)
            CopyMem((APTR)(packet + 1), ioreq->iobt_Data, ioreq->iobt_Actual);
    }

    ReplyMsg(&ioreq->iobt_Req.io_Message);
}

static BOOL h4bthci_TrackSpeed(struct H4BTHCIUnit *unit,
                                 const UBYTE *ev, ULONG length);

static void h4bthci_Reassemble(struct H4BTHCIUnit *unit)
{
    while (unit->hu_RXLen > 0)
    {
        ULONG want = h4bthci_PacketLength(unit->hu_RX, unit->hu_RXLen);

        if (want == (ULONG)-1)
        {
            memmove(unit->hu_RX, unit->hu_RX + 1, --unit->hu_RXLen);
            continue;
        }
        if (want == 0 || want > unit->hu_RXLen)
            break;                      /* incomplete: wait for more bytes */

        switch (unit->hu_RX[0])
        {
        case H4BTHCI_EVENT:
            if (!h4bthci_TrackSpeed(unit, unit->hu_RX, want))
                h4bthci_DeliverEvent(unit, unit->hu_RX, want);
            break;
        case H4BTHCI_ACL:
            h4bthci_DeliverACL(unit, unit->hu_RX, want);
            break;
        default:
            break;                      /* SCO is accepted and discarded */
        }

        unit->hu_RXLen -= want;
        if (unit->hu_RXLen)
            memmove(unit->hu_RX, unit->hu_RX + want, unit->hu_RXLen);
    }
}

/*
 * Send one packet, type byte first.
 *
 * PL011BTWrite() returns the number of bytes it accepted, not a status: a
 * successful one-byte write returns 1. This compared that against PL011BT_OK,
 * which is 0, so every successful write was read as a failure and every HCI
 * command came back as "HCI transmission failed, host error (3)" -- the
 * transport being up made that look like the radio not answering.
 *
 * It is also a non-blocking write that stops at TXFF, so a full FIFO means a
 * short write rather than an error. The caller has to push the remainder,
 * which nothing did.
 */
static LONG h4bthci_WriteAll(struct H4BTHCIUnit *unit, const UBYTE *data,
                               ULONG length)
{
    ULONG done = 0;
    ULONG spins = 0;

    while (done < length)
    {
        LONG n = tp_Write(unit, data + done, length - done);

        if (n < 0)
        {
            bug("[h4bthci] transport write failed, rc=%ld\n", (LONG)n);
            return BTIOERR_HOSTERROR;
        }
        if (n == 0)
        {
            /* FIFO full: give it room rather than spinning forever. */
            if (++spins > 100000)
            {
                bug("[h4bthci] transmit FIFO stayed full, %lu of %lu sent\n",
                    done, length);
                return BTIOERR_HOSTERROR;
            }
            continue;
        }
        spins = 0;
        done += (ULONG)n;
    }
    return 0;
}

static LONG h4bthci_Send(struct H4BTHCIUnit *unit, UBYTE type,
                           const UBYTE *data, ULONG length)
{
    UBYTE hdr = type;
    LONG err = h4bthci_WriteAll(unit, &hdr, 1);

    if (err)
        return err;
    if (length)
        return h4bthci_WriteAll(unit, data, length);

    return 0;
}

/* How long each speed step waits for its reply (ms) */
#define H4SPEED_MS          500
#define H4SPEED_POWER_MS    1000

/* Uptime in ms, wrapping: compare by difference */
static ULONG h4bthci_Now(struct H4BTHCIUnit *unit)
{
    struct Device *TimerBase = unit->hu_TimerBase;
    struct timeval tv;

    GetUpTime(&tv);
    return (ULONG)tv.tv_secs * 1000 + tv.tv_micro / 1000;
}

static void h4bthci_SpeedStep(struct H4BTHCIUnit *unit, UBYTE step,
                                ULONG baud, ULONG ms)
{
    static const UBYTE reset[3] = { 0x03, 0x0c, 0 };

    /* On failure the step still times out and moves on. */
    if (tp_Configure(unit, baud) == PL011BT_OK)
        unit->hu_Baud = baud;
    else
        bug("[h4bthci] the UART cannot run at %lu baud\n", (ULONG)baud);
    unit->hu_Speed = step;
    unit->hu_SpeedDue = h4bthci_Now(unit) + ms;
    h4bthci_Send(unit, H4BTHCI_COMMAND, reset, sizeof(reset));
}

/* The speed change is over: the stack gets its HCI_Reset reply. */
static void h4bthci_SpeedDone(struct H4BTHCIUnit *unit)
{
    unit->hu_Speed = H4SPEED_IDLE;
    bug("[h4bthci] line at %lu baud\n", (ULONG)unit->hu_Baud);
    h4bthci_DeliverEvent(unit, unit->hu_Held, unit->hu_HeldLen);
}

/*
 * Move controller and UART to the fast rate. Started from the reader on the
 * stack's HCI_Reset reply, which is held back until the change is over, so
 * the stack sends nothing meanwhile. The replies come through the
 * reassembler (h4bthci_TrackSpeed()), and the reader times the steps out
 * (h4bthci_SpeedTick()).
 */
static void h4bthci_SpeedUp(struct H4BTHCIUnit *unit, const UBYTE *ev,
                              ULONG length)
{
    ULONG fast = (tp_Caps() & PL011BT_CAP_RTS_CTS) ?
                 H4BTHCI_BAUD_FAST : H4BTHCI_BAUD_NOFLOW;
    UBYTE cmd[9] = { 0x18, 0xfc, 6, 0, 0, fast & 0xff, (fast >> 8) & 0xff,
                     (fast >> 16) & 0xff, fast >> 24 };

    CopyMem((APTR)ev, unit->hu_Held, length);
    unit->hu_HeldLen = length;
    unit->hu_SpeedFast = fast;
    unit->hu_Speed = H4SPEED_CHANGE;
    unit->hu_SpeedDue = h4bthci_Now(unit) + H4SPEED_MS;
    if (h4bthci_Send(unit, H4BTHCI_COMMAND, cmd, sizeof(cmd)) != 0)
    {
        unit->hu_NoFast = TRUE;
        h4bthci_SpeedDone(unit);
    }
}

/* Move on when a speed step had no reply in time. */
static void h4bthci_SpeedTick(struct H4BTHCIUnit *unit)
{
    if ((LONG)(h4bthci_Now(unit) - unit->hu_SpeedDue) < 0)
        return;

    switch (unit->hu_Speed)
    {
    case H4SPEED_CHANGE:
        /* the controller may have moved without saying so */
        bug("[h4bthci] no reply to the speed change, trying %lu baud\n",
            (ULONG)unit->hu_SpeedFast);
        h4bthci_SpeedStep(unit, H4SPEED_PROBE_FAST, unit->hu_SpeedFast,
                          H4SPEED_MS);
        break;
    case H4SPEED_PROBE_FAST:
        bug("[h4bthci] no reply at %lu baud, back to %lu\n",
            (ULONG)unit->hu_SpeedFast, (ULONG)H4BTHCI_BAUD);
        h4bthci_SpeedStep(unit, H4SPEED_PROBE_SLOW, H4BTHCI_BAUD,
                          H4SPEED_MS);
        break;
    case H4SPEED_PROBE_SLOW:
        if (unit->hu_Patched)
        {
            /* a power cycle would drop the patchram unseen: fail the
               stack's HCI_Reset instead */
            bug("[h4bthci] no reply at either rate after the patchram, giving up\n");
            unit->hu_NoFast = TRUE;
            unit->hu_Held[6] = 0x1f;    /* unspecified error */
            h4bthci_SpeedDone(unit);
            break;
        }
        bug("[h4bthci] no reply at either rate, power cycling the controller\n");
        tp_SetPower(unit, 0);
        Delay(5);
        tp_SetPower(unit, 1);
        Delay(25);
        h4bthci_SpeedStep(unit, H4SPEED_POWER, H4BTHCI_BAUD,
                          H4SPEED_POWER_MS);
        break;
    default:
        bug("[h4bthci] the controller does not answer\n");
        unit->hu_NoFast = TRUE;
        h4bthci_SpeedDone(unit);
        break;
    }
}

/*
 * Follow the controller's line rate across HCI_Reset and Launch_RAM, and
 * take the replies of a speed change. TRUE when the event is consumed here.
 */
static BOOL h4bthci_TrackSpeed(struct H4BTHCIUnit *unit,
                                 const UBYTE *ev, ULONG length)
{
    UWORD op;

    if (length < 7 || ev[1] != 0x0e)
        return FALSE;
    op = ev[4] | (ev[5] << 8);

    if (unit->hu_Speed == H4SPEED_CHANGE && op == 0xfc18)
    {
        if (ev[6] != 0)
        {
            bug("[h4bthci] the controller refused %lu baud (status 0x%02lx)\n",
                (ULONG)unit->hu_SpeedFast, (ULONG)ev[6]);
            unit->hu_NoFast = TRUE;
        }
        else if (tp_Configure(unit, unit->hu_SpeedFast) == PL011BT_OK)
            unit->hu_Baud = unit->hu_SpeedFast;
        else
        {
            /* the controller has moved and the UART cannot follow */
            bug("[h4bthci] the UART cannot run at %lu baud\n",
                (ULONG)unit->hu_SpeedFast);
            unit->hu_SpeedDue = h4bthci_Now(unit);
            unit->hu_Speed = H4SPEED_PROBE_SLOW;
            h4bthci_SpeedTick(unit);
            return TRUE;
        }
        h4bthci_SpeedDone(unit);
        return TRUE;
    }
    if (unit->hu_Speed != H4SPEED_IDLE && op == 0x0c03)
    {
        /* a probe was answered at the rate it was sent at */
        if (unit->hu_Baud != unit->hu_SpeedFast)
            unit->hu_NoFast = TRUE;
        h4bthci_SpeedDone(unit);
        return TRUE;
    }
    if (unit->hu_Speed != H4SPEED_IDLE)
        return FALSE;

    if (op == 0xfc4e)
    {
        unit->hu_Patched = TRUE;
        /* patchram launched: the controller restarts at 115200 */
        if (unit->hu_Baud != H4BTHCI_BAUD &&
            tp_Configure(unit, H4BTHCI_BAUD) == PL011BT_OK)
            unit->hu_Baud = H4BTHCI_BAUD;
    }
    else if (op == 0x0c03 && ev[6] == 0 && unit->hu_Baud == H4BTHCI_BAUD &&
             !unit->hu_NoFast && unit->hu_TimerBase && tp_API2() &&
             length <= sizeof(unit->hu_Held))
    {
        h4bthci_SpeedUp(unit, ev, length);
        return TRUE;
    }
    return FALSE;
}

LONG h4bthci_QueueRequest(struct H4BTHCIUnit *unit, struct IOBTHCIReq *ioreq)
{
    switch (ioreq->iobt_Req.io_Command)
    {
    case BTCMD_QUERYDEVICE:
    {
        struct TagItem *tags = (struct TagItem *)ioreq->iobt_Data;
        struct TagItem *tag;

        while (tags && (tag = NextTagItem(&tags)))
        {
            switch (tag->ti_Tag)
            {
            case BTA_Author:
                *((STRPTR *)tag->ti_Data) = "The AROS Development Team";
                break;
            case BTA_ProductName:
                *((STRPTR *)tag->ti_Data) = "Raspberry Pi onboard Bluetooth";
                break;
            case BTA_Description:
                *((STRPTR *)tag->ti_Data) = PL011BTBase ?
                    "H4 HCI transport over the BCM283x PL011" :
                    "H4 HCI transport over the BCM2712 UARTA";
                break;
            case BTA_Copyright:
                *((STRPTR *)tag->ti_Data) = "(C) 2026 The AROS Development Team";
                break;
            case BTA_Version:
                *((ULONG *)tag->ti_Data) = 45;
                break;
            case BTA_Revision:
                *((ULONG *)tag->ti_Data) = 1;
                break;
            case BTA_DriverVersion:
                *((ULONG *)tag->ti_Data) = 1;
                break;
            }
        }
        ioreq->iobt_Req.io_Error = 0;
        return 0;
    }

    case BTCMD_WRITEHCI:
        ioreq->iobt_Req.io_Error =
            h4bthci_Send(unit, H4BTHCI_COMMAND,
                           ioreq->iobt_Data, ioreq->iobt_Length);
        ioreq->iobt_Actual = ioreq->iobt_Req.io_Error ? 0 : ioreq->iobt_Length;
        return 0;

    case BTCMD_WRITEACL:
        ioreq->iobt_Req.io_Error =
            h4bthci_Send(unit, H4BTHCI_ACL,
                           ioreq->iobt_Data, ioreq->iobt_Length);
        ioreq->iobt_Actual = ioreq->iobt_Req.io_Error ? 0 : ioreq->iobt_Length;
        return 0;

    case BTCMD_READEVENT:
        ObtainSemaphore(&unit->hu_QueueLock);
        AddTail((struct List *)&unit->hu_EventQueue,
                (struct Node *)&ioreq->iobt_Req.io_Message.mn_Node);
        ReleaseSemaphore(&unit->hu_QueueLock);
        return -1;                      /* queued; the unit task replies */

    case BTCMD_READACL:
        ObtainSemaphore(&unit->hu_QueueLock);
        AddTail((struct List *)&unit->hu_ACLQueue,
                (struct Node *)&ioreq->iobt_Req.io_Message.mn_Node);
        ReleaseSemaphore(&unit->hu_QueueLock);
        return -1;

    case BTCMD_ADDMSGPORT:
    {
        struct H4BTHCIListener *listener =
            AllocVec(sizeof(struct H4BTHCIListener), MEMF_PUBLIC | MEMF_CLEAR);

        if (!listener)
        {
            ioreq->iobt_Req.io_Error = BTIOERR_OUTOFMEMORY;
            return 0;
        }
        listener->hl_Port = (struct MsgPort *)ioreq->iobt_Data;
        ObtainSemaphore(&unit->hu_QueueLock);
        AddTail((struct List *)&unit->hu_Listeners, (struct Node *)listener);
        ReleaseSemaphore(&unit->hu_QueueLock);
        ioreq->iobt_Req.io_Error = 0;
        return 0;
    }

    case BTCMD_REMMSGPORT:
    {
        struct MinNode *mn;

        ObtainSemaphore(&unit->hu_QueueLock);
        for (mn = unit->hu_Listeners.mlh_Head; mn->mln_Succ; mn = mn->mln_Succ)
        {
            struct H4BTHCIListener *listener = (struct H4BTHCIListener *)mn;

            if (listener->hl_Port == (struct MsgPort *)ioreq->iobt_Data)
            {
                Remove((struct Node *)mn);
                FreeVec(listener);
                break;
            }
        }
        ReleaseSemaphore(&unit->hu_QueueLock);
        ioreq->iobt_Req.io_Error = 0;
        return 0;
    }

    /*
     * SCO is not wired. The onboard controller supports it, but routing audio
     * needs a PCM path this port does not have, and answering the request as
     * though it worked would be worse than refusing it.
     */
    case BTCMD_SETUPSCO:
    case BTCMD_READSCO:
    case BTCMD_WRITESCO:
        ioreq->iobt_Req.io_Error = IOERR_NOCMD;
        return 0;

    default:
        ioreq->iobt_Req.io_Error = IOERR_NOCMD;
        return 0;
    }
}

void h4bthci_UnitTask(void)
{
    struct Task *self = FindTask(NULL);
    struct H4BTHCIUnit *unit = (struct H4BTHCIUnit *)
        ((struct Process *)self)->pr_Task.tc_UserData;
    struct Task *waiter;
    struct timerequest tr;
    BOOL started;
    BYTE rxsig;

    /*
     * Say which step failed.
     *
     * There are four of them and none of them said anything, so a failure
     * arrived at AddBTHardware as the single word "failed" -- with the
     * resource itself reporting "[PL011BT] ready" a moment earlier, which
     * makes the two impossible to tell apart from a log. Each step now names
     * itself and its return code.
     */
    PL011BTBase = OpenResource("pl011bt.resource");
    if (!PL011BTBase)
        BCM7271BTBase = OpenResource("bcm7271bt.resource");
    if (!PL011BTBase && !BCM7271BTBase)
        bug("[h4bthci] no pl011bt or bcm7271bt resource\n");
    else
    {
        LONG rc = tp_Claim(unit);

        if (rc != PL011BT_OK)
            bug("[h4bthci] claim failed, rc=%ld\n", (LONG)rc);
        else
        {
            rc = tp_SetPower(unit, 1);
            if (rc != PL011BT_OK)
                bug("[h4bthci] power on failed, rc=%ld\n", (LONG)rc);
            else
            {
                /* BT_ON may have been low: give the radio time to boot. */
                Delay(5);
                rc = tp_Configure(unit, H4BTHCI_BAUD);
                if (rc != PL011BT_OK)
                    bug("[h4bthci] configure (%lu baud) failed,"
                        " rc=%ld\n", (ULONG)H4BTHCI_BAUD, (LONG)rc);
                else
                {
                    bug("[h4bthci] transport up at %lu baud\n",
                        (ULONG)H4BTHCI_BAUD);
                    unit->hu_Baud = H4BTHCI_BAUD;
                    unit->hu_Task = self;
                }
            }
            if (!unit->hu_Task)
                tp_Release(unit);
        }
    }

    /* Tell the opener either way. A failed unit may be freed after
     * Permit(), so decide first. */
    Forbid();
    unit->hu_Ready = TRUE;
    started = (unit->hu_Task != NULL);
    waiter = unit->hu_ReadySigTask;
    if (waiter)
        Signal(waiter, 1L << unit->hu_ReadySignal);
    Permit();

    if (!started)
        return;

    /* %lu, not %u: kprintf fetches a %u as a 16-bit UWORD, and 115200
     * does not fit in one -- it would report 49664 baud. */
    bug("[h4bthci] claimed the %s at %lu baud\n",
        PL011BTBase ? "PL011" : "UARTA", (ULONG)H4BTHCI_BAUD);

    /*
     * Woken by the receive interrupt when the resource can do that (API 2);
     * an older one is polled, which costs a tick on every HCI round trip.
     */
    /* the speed change is timed by uptime; without it, no speed change */
    memset(&tr, 0, sizeof(tr));
    unit->hu_Patched = FALSE;
    unit->hu_TimerBase = NULL;
    if (OpenDevice(TIMERNAME, UNIT_MICROHZ, (struct IORequest *)&tr, 0) == 0)
        unit->hu_TimerBase = tr.tr_node.io_Device;

    rxsig = -1;
    if (tp_API2() &&
        (tp_Caps() & PL011BT_CAP_RX_INTERRUPT) &&
        (rxsig = AllocSignal(-1)) != -1 &&
        tp_SetRxSignal(unit, self, 1UL << rxsig) != PL011BT_OK)
    {
        FreeSignal(rxsig);
        rxsig = -1;
    }

    for (;;)
    {
        LONG got;

        if (SetSignal(0, 0) & SIGBREAKF_CTRL_C)
            break;

        got = tp_Read(unit, unit->hu_RX + unit->hu_RXLen,
                         H4BTHCI_RXBUF - unit->hu_RXLen);
        if (got > 0)
        {
            unit->hu_RXLen += got;
            h4bthci_Reassemble(unit);
        }
        else if (unit->hu_Speed != H4SPEED_IDLE)
            Delay(1);                   /* a speed step is polled */
        else if (rxsig != -1)
        {
            /* Wait() clears what it returns, so the top check misses it */
            if (Wait((1UL << rxsig) | SIGBREAKF_CTRL_C) & SIGBREAKF_CTRL_C)
                break;
        }
        else
            Delay(1);

        /* timed by the clock, as bytes may keep coming at the wrong rate */
        if (unit->hu_Speed != H4SPEED_IDLE)
        {
            UBYTE step = unit->hu_Speed;

            h4bthci_SpeedTick(unit);
            if (unit->hu_Speed != step)
                unit->hu_RXLen = 0;     /* bytes seen at the wrong rate */
        }
    }

    tp_SetPower(unit, 0);
    tp_Release(unit);
    if (rxsig != -1)
        FreeSignal(rxsig);
    if (unit->hu_TimerBase)
    {
        unit->hu_TimerBase = NULL;
        CloseDevice((struct IORequest *)&tr);
    }

    Forbid();
    unit->hu_Task = NULL;
    waiter = unit->hu_ReadySigTask;
    if (waiter)
        Signal(waiter, 1L << unit->hu_ReadySignal);
    Permit();
}
