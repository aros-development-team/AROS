#ifndef USB2OTG_INTERN_H
#define USB2OTG_INTERN_H
/*
    Copyright (C) 2013-2026, The AROS Development Team. All rights reserved.
    $Id$
*/

#include LC_LIBDEFS_FILE

#include <aros/debug.h>
#include <aros/atomic.h>
#include <aros/libcall.h>
#include <aros/asmcall.h>
#include <aros/symbolsets.h>
#include <aros/types/spinlock_s.h>

#include <exec/types.h>
#include <exec/lists.h>
#include <exec/memory.h>
#include <exec/libraries.h>
#include <exec/interrupts.h>
#include <exec/semaphores.h>
#include <exec/execbase.h>
#include <exec/devices.h>
#include <exec/io.h>
#include <exec/ports.h>
#include <exec/errors.h>
#include <exec/resident.h>
#include <exec/initializers.h>
#include <dos/dos.h>

#include <string.h>

#include <devices/timer.h>
#include <utility/utility.h>

#include <devices/usbhardware.h>
#include <devices/newstyle.h>

#include <oop/oop.h>

#include <proto/kernel.h>

extern IPTR __arm_periiobase;
#define ARM_PERIIOBASE __arm_periiobase
#include <hardware/bcm2708.h>
#include <hardware/usb2otg.h>
#include <hardware/videocore.h>

/*
    Force the USB chipset to run in Host mode
    AFAIK Poseidon doesnt support device mode? - TODO
*/
//#define OTG_FORCEHOSTMODE
//#define OTG_FORCEDEVICEMODE

#include <asm/cpu.h>

/* Reply the iorequest with success */
#define RC_OK	      0

/* Magic cookie, don't set error fields & don't reply the ioreq */
#define RC_DONTREPLY  -1

#define MAX_ROOT_PORTS	 16

#define VCMB_PROPCHAN   8
#define VCPOWER_USBHCD  3

static inline ULONG rd32le(IPTR iobase) {
    ULONG val;
    dmb();
    val = AROS_LE2LONG(*(volatile ULONG *)(iobase));
    dsb();
    return val;
}

static inline UWORD rd16le(IPTR iobase) {
    UWORD val;
    dmb();
    val = AROS_LE2WORD(*(volatile UWORD *)(iobase));
    dsb();
    return val;
}

static inline UBYTE rd8(IPTR iobase) {
    UBYTE val;
    dmb();
    val = *(volatile UBYTE *)(iobase);
    dsb();
    return val;
}

static inline void wr32le(IPTR iobase, ULONG value) {
    dsb();
    *(volatile ULONG *)(iobase) = AROS_LONG2LE(value);
    dmb();
}

static inline void wr16le(IPTR iobase, UWORD value) {
    dsb();
    *(volatile UWORD *)(iobase) = AROS_WORD2LE(value);
    dmb();
}

static inline void wr8be(IPTR iobase, UBYTE value) {
    dsb();
    *(volatile UBYTE *)(iobase) = value;
    dmb();
}

/*
 * Spin-wait for AHB master IDLE (RESET[31]). Required by DWC2 spec
 * before any soft reset or FIFO flush.
 */
static inline BOOL usb2otg_wait_ahb_idle(int timeout, const char *where)
{
    while (!(rd32le(USB2OTG_RESET) & USB2OTG_RESET_AHBIDLE) && --timeout > 0)
        asm volatile("yield\n");
    if (timeout <= 0)
    {
        bug("[USB2OTG] AHB IDLE wait timed out (%s)\n", where);
        return FALSE;
    }
    return TRUE;
}

/* Spin-wait for a self-clearing RESET bit (CORESOFT/TXFIFOFLUSH/RXFIFOFLUSH). */
static inline BOOL usb2otg_wait_reset_bit_clear(ULONG bit, int timeout,
    const char *what)
{
    while ((rd32le(USB2OTG_RESET) & bit) && --timeout > 0)
        asm volatile("yield\n");
    if (timeout <= 0)
    {
        bug("[USB2OTG] %s timed out\n", what);
        return FALSE;
    }
    return TRUE;
}

/*
 * RMW HOSTPORT with W1C status-change bits masked out, so toggling a
 * feature doesn't accidentally acknowledge port-change events.
 */
/*
 * Core-state snapshot for diffing the boot baseline against the
 * post-recovery state (transfers work after the former, die after the
 * latter — the difference must be visible somewhere below).
 */
static inline void usb2otg_dump_core_state(const char *tag)
{
    D(bug("[USB2OTG:CORE %s] GOTG=%08x GUSB=%08x GAHB=%08x GINTMSK=%08x GRST=%08x\n",
        tag,
        rd32le(USB2OTG_OTGCTRL),
        rd32le(USB2OTG_USB),
        rd32le(USB2OTG_AHB),
        rd32le(USB2OTG_INTRMASK),
        rd32le(USB2OTG_RESET));)
    D(bug("[USB2OTG:CORE %s] HCFG=%08x HFIR=%08x HPRT=%08x HFNUM=%08x HAINTMSK=%08x\n",
        tag,
        rd32le(USB2OTG_HOSTCFG),
        rd32le(USB2OTG_HOSTFRAMEINTERV),
        rd32le(USB2OTG_HOSTPORT),
        rd32le(USB2OTG_HOSTFRAMENO),
        rd32le(USB2OTG_HOSTINTRMASK));)
    D(bug("[USB2OTG:CORE %s] RXF=%08x NPTXF=%08x PTXF=%08x NPTXSTS=%08x HPTXSTS=%08x\n",
        tag,
        rd32le(USB2OTG_RCVSIZE),
        rd32le(USB2OTG_NONPERIFIFOSIZE),
        rd32le(USB2OTG_PERIFIFOSIZE),
        rd32le(USB2OTG_NONPERIFIFOSTATUS),
        rd32le(USB2OTG_HOSTFIFOSTATUS));)
    (void)tag;
}

static inline void usb2otg_hostport_rmw(ULONG set, ULONG clear)
{
    ULONG v = rd32le(USB2OTG_HOSTPORT);
    v &= ~USB2OTG_HOSTPORT_SC_BITS;
    v &= ~clear;
    v |= set;
    wr32le(USB2OTG_HOSTPORT, v);
}

/*
 * TRUE if any host channel has CHENA set. TxFIFO flush is only legal
 * with AHB idle and no active channels (DWC2 programming guide);
 * flushing with a channel enabled corrupts the core's request-queue/
 * FIFO pointers — armed channels then never execute (CHENA stuck,
 * INTR=0, TSIZE untouched) and their halt never completes.
 */
static inline BOOL usb2otg_any_channel_enabled(void)
{
    int chan;

    for (chan = 0; chan < 8; chan++)
    {
        if (rd32le(USB2OTG_CHANNEL_REG(chan, CHARBASE)) & USB2OTG_HOSTCHAR_ENABLE)
            return TRUE;
    }
    return FALSE;
}

/* Clear stale retry state in DriverPrivate slots at xfer-entry. */
static inline void usb2otg_reset_retry_state(struct IOUsbHWReq *ioreq)
{
    ioreq->iouh_DriverPrivate1 = 0;
    ioreq->iouh_DriverPrivate2 = 0;
}

struct USBNSDeviceQueryResult
{
    ULONG               DevQueryFormat;
    ULONG               SizeAvailable;
    UWORD               DeviceType;
    UWORD               DeviceSubType;
    const UWORD         *SupportedCommands;     /* 0 terminated list of cmd's   */
};

/*
 * Isochronous transfers run on a hardware channel taken from the shared
 * pool while an iso endpoint is bound to it; the schedulers skip a lent
 * channel (hu_IsoChanMask). One endpoint per channel, so a headset
 * can stream both ways.
 */
#define USB2OTG_ISO_CHANS       2
#define USB2OTG_ISO_BUFSIZE     3072    /* high-bandwidth: 3 x 1024 */
#define USB2OTG_RT_SLOTS        4       /* packets a realtime stream keeps queued */

struct USB2OTGIso
{
    struct List         is_Queue;       /* UHCMD_ISOXFER for the bound endpoint */
    struct IOUsbHWReq   *is_Req;        /* request whose packets are going out */
    struct IOUsbHWReq   *is_AbortReq;   /* is_Req, to be ended at the next halt */
    ULONG               is_Offset;      /* bytes of is_Req handed to the channel */
    ULONG               is_Pending;     /* channel intr bits seen before the halt */
    UWORD               is_Next;        /* HFNUM the next packet is due */
    UWORD               is_Len;         /* bytes of is_Req in this packet */
    UWORD               is_Size;        /* XFERSIZE armed */
    UWORD               is_PLen;        /* packet bytes: OUT to send, IN room */
    UWORD               is_POff;        /* split: packet bytes sent/received */
    UWORD               is_Chunk;       /* split: OUT bytes armed */
    UWORD               is_At;          /* split: HFNUM of the next transaction */
    UWORD               is_Frame;       /* split: frame of the packet */
    UBYTE               is_Split;
    UBYTE               is_Phase;
    UBYTE               is_HubAddr;
    UBYTE               is_HubPort;
    UBYTE               is_Fresh;       /* bound, the channel not yet cleared */
    UBYTE               is_OddFlip;     /* direct: this core's ODDFRM sense */
    /* Census, reported when the channel is handed back */
    ULONG               is_Pkts;
    ULONG               is_Lost;
    ULONG               is_DropOut;     /* split OUT start-split failed */
    ULONG               is_DropSS;      /* split IN start-split failed */
    ULONG               is_DropCS;      /* split IN complete-split failed */
    ULONG               is_DropLate;    /* split sequence ran out of its frame */
    UBYTE               is_Chan;
    UBYTE               is_Bound;
    UBYTE               is_Armed;
    UBYTE               is_Dev;
    UBYTE               is_Ep;
    UBYTE               is_Dir;
    UBYTE               is_Idle;        /* SOFs with nothing queued */
    UBYTE               is_Age;         /* SOFs the armed packet has waited */
    UBYTE               *is_Buf;        /* 64-aligned DMA bounce */
};

struct USB2OTGRTSlot
{
    struct IOUsbHWReq       rs_Req;     /* first: the done list hands it back */
    struct IOUsbHWBufferReq rs_BufReq;
    struct USB2OTGRTIso     *rs_RT;
    UBYTE                   *rs_Buf;
    BOOL                    rs_Busy;
};

struct USB2OTGRTIso
{
    struct IOUsbHWRTIso     *rt_URTI;
    struct IOUsbHWBufferReq rt_BufReq;
    ULONG                   rt_PktSize;
    BOOL                    rt_Running;
    BOOL                    rt_Dying;   /* removed: freed once no slot is busy */
    struct USB2OTGRTSlot    rt_Slots[USB2OTG_RT_SLOTS];
};

/*
 * Bulk give-up state per endpoint: a requeued request can come back on
 * any channel, and other bulk may use its old one in between.
 */
struct USB2OTGBulkTrack
{
    struct IOUsbHWReq * bt_Req;             /* NULL = free */
    UWORD               bt_Key;             /* dev << 5 | ep << 1 | in */
    UBYTE               bt_RequeueCount;
    UBYTE               bt_NoProgressCount;
    UWORD               bt_BareChhltdTotal; /* cumulative bare-CHHLTD per request; absolute give-up cap */
    UWORD               bt_LastIntr;
    ULONG               bt_StartFrame;
    ULONG               bt_LastProgressFrame;
    ULONG               bt_LastActual;
};
#define USB2OTG_BULK_TRACKS     8

struct USB2OTGUnit
{
    struct Unit         hu_Unit;

    struct List         hu_IOPendingQueue;	/* Root Hub Pending IO Requests */

    struct List         hu_TDQueue;
    struct List         hu_PeriodicTDQueue;
    struct List         hu_CtrlXFerQueue;
    struct List         hu_IntXFerQueue;
    struct List         hu_IntXFerScheduled;
    struct List         hu_BulkXFerQueue;
    struct List         hu_FinishedXfers;
    /*
     * Single lock for all USB internal state. DWC2 IRQ is pinned to
     * CPU 0; this only provides cross-CPU exclusion for task-context
     * submission. Single lock minimizes barriers on the hot IRQ path.
     */
    spinlock_t          hu_Lock;


    struct USB2OTGChannel {
        struct IOUsbHWReq * hc_Request;
        ULONG               hc_XferSize;
        APTR                hc_OrigBuffer;  /* Non-NULL when bounce buffer is active (stores original unaligned ptr) */
        ULONG               hc_BounceLen;   /* Bytes in bounce buffer for copy-back */
        UBYTE               hc_BounceDir;   /* Direction: 0=OUT, 1=IN */
        UBYTE               hc_WatchdogCount; /* Incremented each NakTimeout period while channel active */
        UBYTE               hc_SplitCSplitPending; /* SSPLIT was issued and request must not be resubmitted yet */
        UBYTE               hc_DeferCount;     /* Consecutive watchdog defers; caps total defer time */
        UBYTE               hc_CsplitRetry;    /* CSPLIT NYET retries this interval; caps to TT result window */
        UBYTE               hc_SplitState;     /* periodic-split SM: USB2OTG_SPLIT_{IDLE,SS,CS} */
        UWORD               hc_SplitSSUframe;  /* HFNUM&0x3fff uframe the SSPLIT was issued in */
        UWORD               hc_SsArmUframe;    /* HFNUM&0x3fff at the last INT SSPLIT arm */
        struct IOUsbHWReq * hc_BulkReq;     /* Last bulk request sampled on this channel */
        ULONG               hc_StartHfnum;    /* HFNUM at last StartChannel arm; for bulk progress timing */
        UBYTE               hc_QuietIdleStreak; /* consecutive WAIT-QUIET defers with NPTX queue+FIFO fully idle (wedge signature) */
        UBYTE               hc_OddfrmFlip;    /* invert ODDFRM choice for direct periodic; toggled on deschedule (self-calibrating) */
        ULONG               hc_LastSampleHfnum; /* sample snapshot for WAIT-QUIET liveness check */
        ULONG               hc_LastSampleTsize;
        ULONG               hc_LastSampleActual;
        UWORD               hc_LastSampleIntr;
        UBYTE               hc_Type;          /* USB2OTG_HCT_*: role of hc_Request, set when it is armed */
        UBYTE               hc_Armed;         /* hc_Request is live on the bus */
        UBYTE               hc_ArmedRole;     /* USB2OTG_CHANROLE_*: role of the last arm; role
                                               * change forces an exorcise (stale periodic-split
                                               * state kills direct arms with bare CHHLTD) */
        UBYTE               hc_GiveupStreak;  /* consecutive split give-ups; reset on completion; burn at 4 */
        UBYTE               hc_GiveupDev;     /* device address at streak start */
        UBYTE               hc_GiveupCross;   /* streak spans more than one device */
        UBYTE               hc_TraceCount;    /* ctrl-split IRQ events since SetupChannel */
        UBYTE               hc_TraceAnom;     /* anomalous events logged for this submission */
    }                   hu_Channel[8];

/*
 * Per-channel DMA bounce buffers for unaligned transfers. DWC2 DMA
 * on BCM2835/2837 requires DWORD-aligned addresses. Sized to fit a
 * typical AROS 16 KB SCSI WRITE cluster (8 chans x 16 KB = 128 KB).
 */
#define DMA_BOUNCE_SIZE (16 * 1024)

//    struct IOUsbHWReq * hu_InProgressXFer[8];
//    ULONG               hu_InProgressXFerSize[8];

    struct List         hu_AbortQueue;

    APTR                hu_GlobalIRQHandle;
    struct Interrupt	hu_PendingInt;
    struct Interrupt    hu_NakTimeoutInt;
    struct timerequest  hu_NakTimeoutReq;
    struct MsgPort      hu_NakTimeoutMsgPort;

    /* SOF gate: masked while no periodic work needs it. */
    volatile UBYTE      hu_SofGated;            /* SOF masked by the gate */
    volatile UWORD      hu_SofGateWakeFrame;    /* frame the wake was aimed at */
    ULONG               hu_SofGateMasks;        /* census: gate closures */
    ULONG               hu_SofGateWakes;        /* census: wakes (timer or work) */
    /* timer.device reopens the gate; two requests so a later one can stay queued */
    struct MsgPort      hu_SofGatePort;         /* PA_SOFTINT */
    struct Interrupt    hu_SofGateInt;
    struct timerequest  hu_SofGateReq[2];
    ULONG               hu_SofGateDue[2];       /* SYSTIMER_CLO at expiry */
    UBYTE               hu_SofGateBusy;         /* bit per request: sent, not replied */
    /* Wake lateness in frames: <1, <4, <16, more. */
    ULONG               hu_SofGateLate[4];
    ULONG               hu_SofGateLateMax;
    /* Isochronous: see USB2OTG_ISO_CHANS */
    struct USB2OTGIso   hu_Iso[USB2OTG_ISO_CHANS];
    APTR                hu_IsoBufRaw;
    UBYTE               hu_IsoChanMask;         /* hardware channels lent to iso */
    struct List         hu_IsoDone;             /* finished iso requests and RT slots */
    struct SignalSemaphore hu_IsoSem;           /* RT handler commands vs. completions */
    struct Task         *hu_WorkerTask;
    struct MsgPort      *hu_WorkerPort;
    void                *hu_WorkerAffinity;     /* the worker task's, once it runs */
    ULONG               hu_WorkFlags;

    UBYTE               hu_OperatingMode;       /* HOST/DEVICE mode */
    UBYTE               hu_HubAddr;
    UBYTE               hu_HostChans;
    UBYTE               hu_DevEPs;
    UBYTE               hu_DevInEPs;

    BOOL                hu_UnitAllocated;       /* unit opened */
    BOOL                hu_HubPortChanged;      /* Root port state change */
    UBYTE               hu_PortRecoverState;    /* post-core-reset port bring-up SM (watchdog-driven) */
    UWORD               hu_PortRecoverTick;     /* ticks waited for reconnect in state 1 */
    BOOL                hu_PortForceConnChange; /* synthetic connect-change: recovery PRTRST W1Cs the HW bit */
    BOOL                hu_PortForceDisconnect; /* recovery phase 1: report port as disconnected so the
                                                 * hub class tears the stale tree down before the reconnect */
    ULONG               hu_BootGusbCfg;         /* known-good GUSBCFG captured at boot; a power-cycled
                                                 * core reads back power-on defaults, not the config */

    /*
     * Driver-internal Clear_TT_Buffer request. Statically embedded (no
     * allocation in IRQ context) and single-in-flight; TermIO
     * recognises it by address and must not ReplyMsg it.
     */
    struct IOUsbHWReq   hu_TTClearReq;
    BOOL                hu_TTClearBusy;

    /*
     * Clears that arrived while one was in flight. The old
     * single-slot "dropped if one is pending" lost the keyboard's
     * clears while the slot was tied up failing against an unplugged
     * hub - the internal TT then refused those endpoints forever
     * (pipes armed, zero completions, until reboot). tc_Hub == 0
     * marks a free slot; TermIO drains the table in order.
     */
#define USB2OTG_TTCLEAR_PENDING 8
    struct {
        UBYTE           tc_Hub;
        UBYTE           tc_Port;
        UWORD           tc_wValue;
    }                   hu_TTClearPending[USB2OTG_TTCLEAR_PENDING];

    APTR                hu_USB2OTGBase;

    ULONG               hu_XferSizeWidth;
    ULONG               hu_PktSizeWidth;

    ULONG               hu_PIDBits[128];        /* PID 2-bit pairs, one ULONG per device, each ULONG contains 2-bits for every endpoint */

    /*
     * Per-(device, direction) bulk NAK rate gate ([0]=OUT, [1]=IN).
     * Stores the earliest microframe (14-bit HOSTFRAMENO) at which the
     * next bulk retry may arm; 0xFFFF = no gate. Mirrors FreeBSD
     * dwc_otg's did_nak rate-check (dwc_otg.c:1215-1250). Stops
     * NAK-storm CPU0 burn. Split per direction: an idle bulk-IN poll
     * NAKs constantly, and letting that gate the whole device throttled
     * the same device's OUT endpoint to ~1 frame per gate period
     * (lan78xx TX starvation, 100-200 Kbit/s).
     */
    UWORD               hu_NakGate[128][2];

    /*
     * Consecutive bulk bare-CHHLTD giveups (UHIOERR_TIMEOUT) per
     * device with no progress. An unplugged device answers every
     * transaction with bare CHHLTD; the class keeps retrying the CBW,
     * and each attempt would otherwise churn 250 no-progress rounds.
     * At >= 2 the giveup threshold drops to 25 (fast fail) so the bus
     * frees up for the hub's disconnect report. Reset on any transfer
     * completion for the device.
     */
    UBYTE               hu_BulkGiveupStreak[128];

    struct USB2OTGBulkTrack hu_BulkTrack[USB2OTG_BULK_TRACKS];
    UBYTE               hu_BulkTrackNext;   /* next entry to recycle when all are taken */

    /*
     * Microframes still to wait before a channel's pending CSPLIT is
     * re-armed, counted down by the SOF handler. 0 = nothing pending.
     */
    LONG                hu_DelayedChannel[8];

    /* Frame the SOF handler last acted on, for wrap detection. */
    ULONG               hu_LastSOFFrame;

    ULONG               hu_IntStatsTicks;   /* ticks until the next INT stats dump */
    ULONG               hu_LastResetTick;   /* tick of the last core-reset attempt */

    /*
     * Rate limiters for log lines that are emitted outside D(), so they
     * cannot become a serial flood on a wedged bus.
     */
    ULONG               hu_LogStallCount;
    ULONG               hu_LogGiveupCount;
    ULONG               hu_LogFlushCount;
    ULONG               hu_LogWdCount;

    /* 150 ms watchdog ticks since init; the driver's coarse clock. */
    ULONG               hu_WdTicks;

    /*
     * Observability counters. Debug builds print them; nothing acts on
     * them. Per unit rather than module-global so a second unit would
     * not silently share one set.
     */
    ULONG               hu_IntPollCount[8];     /* INT arms, per device address */
    ULONG               hu_IntCompCount[8];     /* INT completions */
    ULONG               hu_IntNakCount[8];      /* INT polls answered with NAK */
    ULONG               hu_IntChhCount[8];      /* bare-CHHLTD silent requeues */
    ULONG               hu_IntChhLastIntr[8];   /* most recent intr on that path */
    ULONG               hu_IntChhSeenIntr[8];   /* OR of every intr seen there */
    ULONG               hu_IntArmHfnum[8];      /* HFNUM at the last INT arm */
    ULONG               hu_IntArmChar[8];       /* HCCHAR as armed (ODDFRM visible) */
    ULONG               hu_IntHltHfnum[8];      /* HFNUM at the last bare-CHHLTD halt */
    /* Bulk throughput census. */
    ULONG               hu_BulkArmCount;
    ULONG               hu_BulkCompCount;
    ULONG               hu_BulkBytes;
    ULONG               hu_PendRunCount;

    ULONG               hu_CtrlArmCount;        /* control transfers armed */
    ULONG               hu_CtrlFinCount;        /* control transfers finished */

    /* IRQ-cause census. */
    ULONG               hu_IrqCount;            /* GlobalIRQHandler entries */
    ULONG               hu_IrqSofCount;         /* entries with SOF asserted */
    ULONG               hu_IrqSofOnly;          /* SOF without HOSTCHANNEL */
    ULONG               hu_IrqSofIdle;          /* SOF-only, no periodic work */
    ULONG               hu_IrqHcCount;          /* entries with HOSTCHANNEL */
    ULONG               hu_IrqPortCount;        /* entries with PORT */
    ULONG               hu_IrqStatTicks;        /* ticks until the next dump */
    ULONG               hu_IrqCountLast;        /* snapshots at the last dump */
    ULONG               hu_IrqSofIdleLast;
    ULONG               hu_IntIrqCount[8];      /* raw channel IRQs per INT device */
    UWORD               hu_IntLastIval[8];      /* iouh_Interval at the last arm */

    /* Last 8 INT promotions; dev |0x100 = watchdog. */
    ULONG               hu_PromRingF[8];
    ULONG               hu_PromRingD[8];
    ULONG               hu_PromRingDev[8];
    ULONG               hu_PromRingPos;
    ULONG               hu_PromCount[8];        /* INT promotions per device */
    UBYTE               hu_IntNakStreak[8];     /* consecutive NAKs per device */
    ULONG               hu_CtrlErrCount;        /* control transfers failed */
    ULONG               hu_CtrlNakRequeues;     /* split-NAK retry path */
    ULONG               hu_CtrlChhRequeues;     /* bare-CHHLTD retry path */
    ULONG               hu_CtrlXactRetries;     /* XactErr/DTErr/BNA retry path */
    UBYTE               hu_CtrlLastErr;         /* io_Error of the last failure */

    /* Watchdog tick a channel was quarantined at, to log the dark time. */
    ULONG               hu_QuarSetTick[8];

    /*
     * Bitmask of quarantined channels whose CHENA is stuck (halt +
     * HCLKSOFT + core reset all failed). Schedulers skip these so new
     * requests aren't armed on dead hardware. Cleared after a
     * successful wedge-recovery reset (all channel SMs reset).
     */
    UBYTE               hu_DeadChannels;

    /* Channels whose split engine cannot be revived. Never cleared. */
    UBYTE               hu_BurnedChannels;
    BOOL                hu_IntAsBulk;       /* direct INT armed as BULK (BCM2835 workaround) */
    BOOL                hu_NPTxGate;        /* drain NPTxFIFO before bulk OUT (QEMU has no FIFO) */

/*
 * DMA buffers — must be in heap memory so the 0xC0000000 VC bus
 * alias maps correctly. Kernel static arrays in 0xf8XXXXXX VA do not.
 * ULONG arrays guarantee 4-byte alignment for DMA.
 */
    ULONG               hu_StatusDmaBuf[4];
    /*
     * Per-channel bounce rows, 64-byte aligned so cache maintenance never
     * touches a line a row does not own. aligned(64) on an embedded array
     * is void in practice: AllocPooled ignores member alignment and lands
     * the unit at 32 mod 64 (seen on real Pi, IVAC tripwire), so every
     * invalidate clipped 32 bytes of neighbouring unit fields. The rows
     * therefore live in their own allocation; hu_BounceRaw keeps the
     * unaligned base for FreeMem.
     */
    APTR                hu_BounceRaw;
    UBYTE               *hu_BounceBuf[8];
};

/* PRIVATE device node */
struct USB2OTGDevice
{
    struct Library	hd_Library;	        /* standard */
    UWORD		hd_Flags;	        /* various flags */

    APTR		hd_KernelBase;		/* kernel.resource base */
    APTR                hd_UtilityBase;	        /* for tags etc */

    APTR		hd_MemPool;	        /* memory pool */

    struct USB2OTGUnit  *hd_Unit;	        /* we only currently support a single unit.. */

    struct MsgPort	*hd_MsgPort;
    struct timerequest	*hd_TimerReq;	        /* Timer I/O Requests */

};

#define FNAME_DEV(x)            USB2OTG__Dev__ ## x
#define FNAME_ROOTHUB(x)        USB2OTG__RootHub__ ## x

void                    usb2otg_clear_delayed_channel(struct USB2OTGUnit *unit,
                            int chan);
void                    usb2otg_exorcise_channel(int chan);


#define USB2OTG_WORK_PENDING    (1U << 0)
#define USB2OTG_WORK_NAKTIMEOUT (1U << 1)
#define USB2OTG_WORK_GATEARM    (1U << 2)   /* send the SOF gate's timer request */

#ifdef UtilityBase
#undef UtilityBase
#endif

#ifdef KernelBase
#undef KernelBase
#endif

#define	UtilityBase     USB2OTGBase->hd_UtilityBase

#define KernelBase      USB2OTGBase->hd_KernelBase

/* Channel names only set the allocators' search order. */
#define CHAN_CTRL       0
#define CHAN_BULK       1
#define CHAN_INT1       2
#define CHAN_INT2       3
#define CHAN_INT3       4
#define CHAN_INT4       5
#define CHAN_INT5       6
#define CHAN_BULK2      7

/*
 * One split transaction per TT hub at a time (usb2otg_tt_in_flight).
 * 0 lets them overlap as dwc2 does; not tested since the CSPLIT timing
 * fixes. Split iso runs on lent channels outside the rule.
 */
#define USB2OTG_TT_ONE_SPLIT    1

/*
 * Last microframe an INT SSPLIT may start in. Later ones leave too
 * little of the frame for the CSPLITs: the TT answers NYET until we
 * give up, and the report is lost. Later arms wait for the next frame.
 */
#define USB2OTG_SSPLIT_LAST_UFRAME  2

/* hc_Type values. */
#define USB2OTG_HCT_CTRL        1
#define USB2OTG_HCT_CTRL_SPLIT  2
#define USB2OTG_HCT_BULK        3
#define USB2OTG_HCT_INT         4

/* hc_ArmedRole values. */
#define USB2OTG_CHANROLE_UNUSED 0
#define USB2OTG_CHANROLE_SPLIT  1
#define USB2OTG_CHANROLE_DIRECT 2

/* Periodic-split sequencer state (hc_SplitState). */
#define USB2OTG_SPLIT_IDLE  0   /* not a split, or split sequence finished */
#define USB2OTG_SPLIT_SS    1   /* SSPLIT issued, awaiting ACK */
#define USB2OTG_SPLIT_CS    2   /* CSPLIT issued/pending, awaiting completion */

/*
 * Testing hook: force one power-cycle recovery at this watchdog tick
 * (150 ms units, 0 = disabled). Lets QEMU exercise the recovery path
 * without a hotplug-induced give-up.
 */
#define USB2OTG_DEBUG_FORCE_RECOVER_TICK 0

/*
 * Testing hook: treat every Nth completing control-split CSPLIT as if
 * the TT had NAKed it (0 = disabled). QEMU's emulated devices never
 * NAK a control transaction, so the retry path that kills a real
 * tester's low-speed keyboard is otherwise unreachable here.
 *
 * What this can prove: the retry path runs, the channel survives it,
 * and enumeration still completes. What it CANNOT prove: that the
 * real fix works - QEMU's split engine is never poisoned to begin
 * with, so a pass means "no worse", not "fixed".
 */
#define USB2OTG_DEBUG_FORCE_CTRL_NAK 0

/*
 * Monotonic experiment revision, stamped into every trace. Two builds
 * with identical debug flags were once indistinguishable after the
 * fact, which cost a hardware round trip. Bump on every behavioural
 * change handed to a tester.
 *  1: NAK exorcise + interval fix
 *  2: burn only on cross-device give-up streaks; TT-clear pending queue
 *  3: exorcise audit - 11 abandon sites + both in-place ctrl retries
 *  4: INT pool overflow (split<->direct) with exorcise on role flip
 *  5: bulk and INT channels allocated per request from one pool
 *  6: control channels allocated per request as well
 *  7: iso binds any channel from the pool
 */
#define USB2OTG_BUILD_REV 7

/*
 * Testing hook: after _AFTER split-interrupt HCINT events have passed
 * (so enumeration and class binding finish undisturbed), rewrite the
 * next _BURST of them into ChHltd+XactErr (0 = disabled). Reproduces
 * the transaction-error burst a hub hot-plug throws onto the interrupt
 * pipes of already-enumerated LS/FS devices - the storm that used to
 * burn both split-INT channels. Guarded to devices at address >= 3 so
 * the first hub's own pipes are spared.
 */
#define USB2OTG_DEBUG_FORCE_XACTERR_AFTER 300
#define USB2OTG_DEBUG_FORCE_XACTERR_BURST 0



/*
 * Core-reset/power-cycle recovery on split-ctrl give-up. DISABLED —
 * final verdict after exhaustive testing: no runtime reinit revives
 * the core. After CSftRst (or mailbox power-cycle + reinit with the
 * boot GUSBCFG snapshot, TATTDB-debounced port bring-up and two-phase
 * synthetic replug — every earlier recovery bug fixed and the whole
 * chain QEMU-verified), the register state is bit-identical to the
 * boot baseline yet the core executes ZERO real transactions, at any
 * uframe (mid-frame arms verified via post-gate armHFN). The delta vs
 * cold boot is invisible to software (suspects: firmware no-opping
 * SETPOWER OFF for the USB block since it powers the LAN chip, or
 * PHY/ULPI state outside the register file). Without recovery the bus
 * and ethernet SURVIVE a failed replug; with it everything dies —
 * so off. Known limitation: after unplugging a LS/FS device behind
 * the TT, the core's non-periodic split engine stays wedged until
 * reboot (re-enumeration of that device fails; HS devices and all
 * existing traffic are unaffected).
 */
#define USB2OTG_ENABLE_CORE_RESET_RECOVERY 0

/*
 * Hub class request Clear_TT_Buffer (USB 2.0 §11.24.2.3, Table 11-16).
 * Not in devices/usb.h. wValue = EP_Num[3:0] | DevAddr[10:4] |
 * EP_Type[12:11] | Dir[15]; wIndex = TT port.
 */
#define USR_CLEAR_TT_BUFFER   0x08
#define USB2OTG_TT_EPTYPE_CTRL 0
#define USB2OTG_TT_EPTYPE_ISO  1
#define USB2OTG_TT_EPTYPE_BULK 2
#define USB2OTG_TT_EPTYPE_INT  3

/*
 * Bulk-OUT per-packet throttle (busy-wait iterations before arming).
 * Some flash devices with tiny SRAM buffers go silent (no NYET/NAK)
 * when overrun. Value 0 disables; ~1M iterations ≈ 1 ms per packet
 * on Cortex-A7 @ 1.2 GHz.
 */
#define USB2OTG_BULK_OUT_THROTTLE_COUNT 0

/*
 * Per-transfer-type watchdog thresholds in 150 ms ticks. Channel
 * must be active this many ticks before force-fail. Inspired by
 * FreeBSD dwc_otg_timer_start().
 */
#define USB2OTG_WD_TICKS_INT_DIRECT   3   /* HS INT direct: 450 ms */
#define USB2OTG_WD_TICKS_INT_SPLIT    6   /* LS/FS INT through TT: 900 ms */
#define USB2OTG_WD_TICKS_CTRL         6   /* Control transfers: 900 ms */
#define USB2OTG_WD_TICKS_BULK_DIRECT 20   /* HS bulk direct: 3 s */
#define USB2OTG_WD_TICKS_BULK_SPLIT  10   /* LS/FS bulk through TT: 1.5 s */
#define USB2OTG_WD_TICKS_DEFAULT      3   /* anything else */

/*
 * A direct bulk IN on NAK is waiting, not wedged: the core retries the
 * token itself, so a re-latched NAK counts as liveness.
 */
#define USB2OTG_BULK_IN_NAK_LIVENESS  1

/*
 * Consecutive watchdog-wedge retries for an INT request before it is
 * failed with UHIOERR_TIMEOUT. A timed-out interrupt pipe makes the
 * class drivers (hid/hub) treat the device as unplugged, so wedged
 * INT polls are requeued instead; counter lives in iouh_DriverPrivate2
 * and resets on any liveness (completion/NAK).
 */
#define USB2OTG_INT_WEDGE_RETRY_LIMIT  3

/* Bulk NAK rate gate: 8 microframes = 1 ms at HS. */
#define USB2OTG_NAK_GATE_NONE          0xFFFFU
#define USB2OTG_BULK_NAK_GATE_UFRAMES  8

/*
 * Flash-busy defer cap (WAIT-QUIET). Each cycle is 20 ticks × 150 ms
 * = 3 s. Cap × 3 s = total tolerated NAK-storm time. The halt path
 * triggered when the cap hits can leave Pi 3B+ in an unrecoverable
 * CHENA+CHDIS state (neither NPTXFIFO flush nor HCLKSOFT clears it),
 * so set high (200 × 3 s = 10 min) to tolerate cheap-stick FTL GC
 * pauses.
 */
#define USB2OTG_FLASH_BUSY_DEFER_CAP   200

/*
 * Per-request retry budget shared across transient errors (XactErr,
 * DataTglErr, BNA — USB 2.0 §8.4.6). Counter in iouh_DriverPrivate2;
 * resets on XFERCOMPL/NAK/NYET. Matches FreeBSD dwc_otg errcnt.
 */
#define USB2OTG_TRANSIENT_RETRY_LIMIT  3

/*
 * Split-control NAK give-up budget. A CSPLIT to a dead port behind a
 * TT is NAKed by the HUB forever (the hub is alive, the device is
 * not); without a cap the retry loop runs at ~1 kHz and starves all
 * other control traffic. Counter in iouh_DriverPrivate2, reset on
 * XFERCOMPL. 64 retries x backoff ≈ 0.3 s per attempt before
 * UHIOERR_TIMEOUT, which feeds Poseidon's pd_DeadCount removal path.
 */
#define USB2OTG_CTRL_SPLIT_NAK_LIMIT      64

/*
 * Inter-transaction pacing for split control, in microframes.
 * Arming the next split transaction immediately after the previous
 * CHHLTD event sometimes gets it descheduled with bare CHHLTD and
 * poisons the channel's split engine (the give-up storms during HID
 * binding). Empirically proven by accident: a ~9 ms serial log line
 * between every IRQ event and its re-arm made split ctrl 100%
 * reliable (and in every older trace the wedge struck exactly where
 * event logging stopped). 72 uframes reproduced that spacing
 * deliberately; bisected down to 16 (2 ms), verified clean on
 * hardware. Control is enumeration/setup traffic only, so the cost
 * is a few ms per LS control transfer.
 *
 * Applied to every split-control re-arm, not just the success path:
 * the four retry paths (CSPLIT NAK, NYET cap, transient error,
 * bare-CHHLTD retry-in-place) used to hardcode 8 uframes for no
 * stated reason.
 *
 * This is consistency, not a fix. The 8 was suspected of poisoning
 * the split engine on a tester's low-speed keyboard; forcing a NAK on
 * hardware disproved it - the storm follows a NAKed CSPLIT at 16
 * uframes exactly as it did at 8. The real cause was the missing
 * engine reset, see usb2otg_exorcise_channel().
 */
#define USB2OTG_CTRL_SPLIT_PACE_UFRAMES   16

/*
 * Microframes an interrupt split may sit in SSPLIT state with zero
 * HCINT events before the SOF handler writes it off as never-run
 * (armed with CHENA set but the core never executes it — no
 * handshake, no halt, no interrupt coming). Only the SS state is
 * rescued: a channel in CS phase is mid-transaction and gets its
 * events. 24 uframes = 3 ms >> the 1-2 frames a healthy SSPLIT
 * needs to reach the bus.
 */
#define USB2OTG_SPLIT_INT_STALL_UFRAMES   24

/*
 * Control retry backoff in frames (ms). Encoded into DriverPrivate1
 * as 0x80000000 | earliest_frame; ScheduleCtrlTDs defers the request
 * until the frame counter passes it (wall time, unlike the legacy
 * call-count delay which a Cause() storm burns through instantly).
 */
#define USB2OTG_CTRL_RETRY_BACKOFF_FRAMES 4
#define USB2OTG_CTRL_BACKOFF_FLAG         0x80000000UL

/*
 * Encode a ctrl retry backoff: flag | parked wd-tick byte [19:12] |
 * earliest frame [10:0]. The tick byte is a failsafe — if the frame
 * counter stops (port disabled after a core reset => no SOF), the
 * frame comparison alone would park the request forever; the
 * watchdog tick keeps counting regardless.
 */
static inline APTR usb2otg_ctrl_backoff(struct USB2OTGUnit *unit,
    ULONG frnm)
{
    return (APTR)(IPTR)(USB2OTG_CTRL_BACKOFF_FLAG |
        ((unit->hu_WdTicks & 0xff) << 12) |
        ((frnm + USB2OTG_CTRL_RETRY_BACKOFF_FRAMES) & 0x7ff));
}

/*
 * A pipe that NAKed the last STREAK polls is polled every BACKOFF
 * frames instead of its interval, as OpenBSD dwc2 does.
 */
#define USB2OTG_INT_NAK_BACKOFF_STREAK  4
#define USB2OTG_INT_NAK_BACKOFF_FRAMES  8

/*
 * Shorter waits are cheaper on SOFs than re-arming the wake. The wake is
 * a timer.device request: system timer channel 1 is timer.device's own.
 */
#define USB2OTG_SOF_GATE                1
#define USB2OTG_SOF_GATE_MIN_FRAMES     2

/*
 * Ask for a wake in 'frames' ms. An earlier one already pending will do;
 * a later one stays queued (an early wake is harmless). FALSE if no
 * request is free: the caller reopens. Not from the IRQ: timer.device
 * there can preempt timer.device's own handler (aarch64 Enable() in an
 * IRQ unmasks), double-counting time or spinning in AbortIO. Caller
 * holds Disable().
 */
static inline BOOL usb2otg_sof_gate_arm(struct USB2OTGUnit *unit, ULONG frames)
{
    ULONG due = rd32le(SYSTIMER_CLO) + frames * 1000;
    struct timerequest *tr;
    int i;

    for (i = 0; i < 2; i++)
    {
        if ((unit->hu_SofGateBusy & (1 << i)) &&
            (LONG)(unit->hu_SofGateDue[i] - due) <= 0)
            return TRUE;
    }
    for (i = 0; i < 2; i++)
    {
        if (unit->hu_SofGateBusy & (1 << i))
            continue;
        tr = &unit->hu_SofGateReq[i];
        tr->tr_node.io_Command = TR_ADDREQUEST;
        tr->tr_time.tv_secs = frames / 1000;
        tr->tr_time.tv_micro = (frames % 1000) * 1000;
        /* Atomic: the gate softint clears bits from any CPU */
        AROS_ATOMIC_OR(unit->hu_SofGateBusy, 1 << i);
        unit->hu_SofGateDue[i] = due;
        SendIO(&tr->tr_node);
        return TRUE;
    }
    return FALSE;
}

/* Caller runs in the IRQ or holds Disable(). */
static inline void usb2otg_sof_gate_mask(struct USB2OTGUnit *unit)
{
    wr32le(USB2OTG_INTRMASK,
        rd32le(USB2OTG_INTRMASK) & ~USB2OTG_INTRCORE_DMASTARTOFFRAME);
    unit->hu_SofGated = TRUE;
    unit->hu_SofGateMasks++;
}

static inline void usb2otg_sof_gate_wake(struct USB2OTGUnit *unit)
{
    if (!unit->hu_SofGated)
        return;
    unit->hu_SofGated = FALSE;
    unit->hu_SofGateWakes++;

    /* How late the reopen landed, in frames. */
    if (unit->hu_SofGateWakeFrame != 0xffff)
    {
        ULONG now = (rd32le(USB2OTG_HOSTFRAMENO) & 0x3fff) >> 3;
        ULONG late = (now - unit->hu_SofGateWakeFrame) & 0x7ff;

        if (late > 0x400)
            late = 0;                   /* reopened early — harmless */
        if (late > unit->hu_SofGateLateMax)
            unit->hu_SofGateLateMax = late;
        unit->hu_SofGateLate[late < 1 ? 0 : late < 4 ? 1 : late < 16 ? 2 : 3]++;
        unit->hu_SofGateWakeFrame = 0xffff;
    }
    /* Start the reopened gate on a fresh frame. */
    wr32le(USB2OTG_INTR, USB2OTG_INTRCORE_DMASTARTOFFRAME);
    wr32le(USB2OTG_INTRMASK,
        rd32le(USB2OTG_INTRMASK) | USB2OTG_INTRCORE_DMASTARTOFFRAME);
}

/*
 * Clamp an INT scheduling interval to the 11-bit frame window.
 * hub.class submits 2048, which aliases to +0 mod 2048 in the DP1
 * frame math — i.e. poll every single frame.
 */
static inline ULONG usb2otg_clamp_interval(ULONG interval)
{
    if (interval == 0)
        interval = 1;
    if (interval > 1024)
        interval = 1024;
    return interval;
}

static inline ULONG usb2otg_current_uframe(void)
{
    /* HFNUM[13:0] FRNUM: 14-bit microframe counter, wraps every 2.048 s. */
    return rd32le(USB2OTG_HOSTFRAMENO) & 0x3fff;
}

/* Gate-direction index for a request: [0]=OUT, [1]=IN. */
static inline UBYTE usb2otg_gate_dir(struct IOUsbHWReq *req)
{
    return (req->iouh_Dir == UHDIR_IN) ? 1 : 0;
}

static inline BOOL usb2otg_nak_gated(struct USB2OTGUnit *u, UBYTE dev, UBYTE dir)
{
    UWORD gate = u->hu_NakGate[dev & 0x7f][dir & 1];
    ULONG now;
    ULONG delta;

    if (gate == USB2OTG_NAK_GATE_NONE)
        return FALSE;

    now = usb2otg_current_uframe();
    /* gate in future iff delta is within half the 14-bit wrap (~1 s). */
    delta = (gate - now) & 0x3fff;
    if (delta == 0 || delta >= 0x2000)
    {
        /* Gate reached/past — clear. */
        D(
            {
                static ULONG cleared = 0;
                if (++cleared <= 3 || (cleared & 0x3f) == 0)
                    bug("[USB2OTG:GATE] cleared dev=%d dir=%d gate=%04x now=%04lx delta=%lu (#%lu)\n",
                        (int)dev, (int)dir, (unsigned)gate, (unsigned long)now,
                        (unsigned long)delta, (unsigned long)cleared);
            }
        )
        u->hu_NakGate[dev & 0x7f][dir & 1] = USB2OTG_NAK_GATE_NONE;
        return FALSE;
    }
    return TRUE;
}

static inline void usb2otg_nak_gate_set(struct USB2OTGUnit *u, UBYTE dev,
    UBYTE dir, ULONG uframes)
{
    UWORD new_gate = (UWORD)((usb2otg_current_uframe() + uframes) & 0x3fff);
    u->hu_NakGate[dev & 0x7f][dir & 1] = new_gate;
    D(
        if (uframes >= 100)
        {
            bug("[USB2OTG:GATE] set dev=%d dir=%d gate=%04x uframes=%lu now=%04lx\n",
                (int)dev, (int)dir, (unsigned)new_gate, (unsigned long)uframes,
                (unsigned long)usb2otg_current_uframe());
        }
    )
}

static inline UBYTE usb2otg_watchdog_ticks(struct IOUsbHWReq *req)
{
    BOOL split;

    /* ISO is absent: the driver does not implement isochronous transfers. */
    if (req == NULL)
        return USB2OTG_WD_TICKS_DEFAULT;

    split = (req->iouh_Flags & UHFF_SPLITTRANS) != 0;

    switch (req->iouh_Req.io_Command)
    {
        case UHCMD_INTXFER:
            return split ? USB2OTG_WD_TICKS_INT_SPLIT
                         : USB2OTG_WD_TICKS_INT_DIRECT;
        case UHCMD_CONTROLXFER:
            return USB2OTG_WD_TICKS_CTRL;
        case UHCMD_BULKXFER:
            return split ? USB2OTG_WD_TICKS_BULK_SPLIT
                         : USB2OTG_WD_TICKS_BULK_DIRECT;
        default:
            return USB2OTG_WD_TICKS_DEFAULT;
    }
}

struct Unit             *FNAME_DEV(OpenUnit)(struct IOUsbHWReq *, LONG, struct USB2OTGDevice *);
void                    FNAME_DEV(CloseUnit)(struct IOUsbHWReq *, struct USB2OTGUnit *, struct USB2OTGDevice *);

void                    FNAME_DEV(TermIO)(struct IOUsbHWReq *, struct USB2OTGDevice *);

WORD                    FNAME_DEV(cmdNSDeviceQuery)(struct IOStdReq *, struct USB2OTGUnit *, struct USB2OTGDevice *);
WORD                    FNAME_DEV(cmdQueryDevice)(struct IOUsbHWReq *, struct USB2OTGUnit *, struct USB2OTGDevice *);

WORD                    FNAME_DEV(cmdReset)(struct IOUsbHWReq *, struct USB2OTGUnit *, struct USB2OTGDevice *);
WORD                    FNAME_DEV(cmdFlush)(struct IOUsbHWReq *, struct USB2OTGUnit *, struct USB2OTGDevice *);

WORD                    FNAME_DEV(cmdUsbReset)(struct IOUsbHWReq *, struct USB2OTGUnit *, struct USB2OTGDevice *);
WORD                    FNAME_DEV(cmdUsbResume)(struct IOUsbHWReq *, struct USB2OTGUnit *, struct USB2OTGDevice *);
WORD                    FNAME_DEV(cmdUsbSuspend)(struct IOUsbHWReq *, struct USB2OTGUnit *, struct USB2OTGDevice *);
WORD                    FNAME_DEV(cmdUsbOper)(struct IOUsbHWReq *, struct USB2OTGUnit *, struct USB2OTGDevice *);
WORD                    FNAME_DEV(cmdControlXFer)(struct IOUsbHWReq *, struct USB2OTGUnit *, struct USB2OTGDevice *);
WORD                    FNAME_DEV(cmdBulkXFer)(struct IOUsbHWReq *, struct USB2OTGUnit *, struct USB2OTGDevice *);
WORD                    FNAME_DEV(cmdIntXFer)(struct IOUsbHWReq *, struct USB2OTGUnit *, struct USB2OTGDevice *);

void                    FNAME_DEV(Cause)(struct USB2OTGDevice *, struct Interrupt *);

static inline BOOL usb2otg_track_bulk_req(struct IOUsbHWReq *req)
{
    return req != NULL &&
           req->iouh_Req.io_Command == UHCMD_BULKXFER;
}

/* Enable to trace all bulk I/O (mass storage, ethernet, etc.). */
#define USB2OTG_DEBUG_MASS_STORAGE 1

static inline BOOL usb2otg_trace_bulk(int chan, struct IOUsbHWReq *req)
{
#if USB2OTG_DEBUG_MASS_STORAGE
    return req != NULL &&
           req->iouh_Req.io_Command == UHCMD_BULKXFER;
#else
    (void)chan; (void)req;
    return FALSE;
#endif
}

static inline ULONG usb2otg_frame(void)
{
    return (rd32le(USB2OTG_HOSTFRAMENO) & 0x3fff) >> 3;
}

/* INT, or split control: both run on the periodic-split pacing paths. */
static inline BOOL usb2otg_chan_periodic(struct USB2OTGUnit *unit, int chan)
{
    UBYTE type = unit->hu_Channel[chan].hc_Type;

    return type == USB2OTG_HCT_INT || type == USB2OTG_HCT_CTRL_SPLIT;
}

static inline BOOL usb2otg_same_endpoint(struct IOUsbHWReq *a, struct IOUsbHWReq *b)
{
    return a->iouh_DevAddr == b->iouh_DevAddr &&
           a->iouh_Endpoint == b->iouh_Endpoint &&
           a->iouh_Dir == b->iouh_Dir;
}

/*
 * Put a halted request back on queue. Bulk goes ahead of later requests
 * on its endpoint, so the endpoint's stream stays in order. Split control
 * halted on a periodic path restarts from the control queue, with the
 * usual backoff; the caller exorcises its channel. hu_Lock held.
 */
static inline void usb2otg_requeue(struct USB2OTGUnit *unit, struct List *queue,
    struct IOUsbHWReq *req, BOOL head)
{
    struct IOUsbHWReq *q;

    if (queue == &unit->hu_IntXFerQueue &&
        req->iouh_Req.io_Command == UHCMD_CONTROLXFER)
    {
        req->iouh_DriverPrivate1 = usb2otg_ctrl_backoff(unit, usb2otg_frame());
        queue = &unit->hu_CtrlXFerQueue;
        head = FALSE;
    }
    if (queue == &unit->hu_BulkXFerQueue)
    {
        ForeachNode(queue, q)
        {
            if (usb2otg_same_endpoint(q, req))
            {
                Insert(queue, (struct Node *)req, q->iouh_Req.io_Message.mn_Node.ln_Pred);
                return;
            }
        }
    }
    if (head)
        ADDHEAD(queue, (struct Node *)req);
    else
        ADDTAIL(queue, (struct Node *)req);
}

/*
 * Move req from channel slot to follow-up queue under hu_Lock, with
 * a TOCTOU check vs the watchdog. Returns FALSE if the watchdog
 * already took the request (caller must not touch req).
 */
static inline BOOL usb2otg_irq_finish_or_requeue(struct USB2OTGUnit *unit,
    int chan, struct IOUsbHWReq *req, struct List *queue, BOOL head)
{
#if defined(__AROSEXEC_SMP__)
    /* KernelBase macro resolves through USB2OTGBase; needs local visibility. */
    struct USB2OTGDevice *USB2OTGBase = unit->hu_USB2OTGBase;
    KrnSpinLock(&unit->hu_Lock, NULL, SPINLOCK_MODE_WRITE);
    if (unit->hu_Channel[chan].hc_Request != req)
    {
        KrnSpinUnLock(&unit->hu_Lock);
        return FALSE;
    }
#else
    /* The TOCTOU guard matters on UP too: the watchdog softint runs with
     * IRQs enabled, so the IRQ handler can take the same channel slot
     * between the softint's check and its requeue (and vice versa). A
     * double requeue links the node into two lists — the SOF promotion
     * walk then chases a cycle forever (observed as a total machine hang,
     * FIQ sampler pc in GlobalIRQHandler's promotion loop). */
    if (unit->hu_Channel[chan].hc_Request != req)
        return FALSE;
#endif
    usb2otg_requeue(unit, queue, req, head);
    unit->hu_Channel[chan].hc_Request = NULL;
#if defined(__AROSEXEC_SMP__)
    KrnSpinUnLock(&unit->hu_Lock);
#endif
    return TRUE;
}

/*
 * Queue a Clear_TT_Buffer to req's parent hub (USB 2.0 §11.17.5): a
 * split transaction that is abandoned mid-flight — which is exactly
 * what happens when a LS/FS device is unplugged and we force-halt its
 * SSPLIT — leaves the TT buffer holding the orphaned transaction.
 * Until it is cleared, further splits through that TT are refused
 * (bare CHHLTD, no bus activity) while direct HS traffic to the hub
 * keeps working. Nothing else in the stack issues this request: the
 * hub class has no TT handling at all.
 *
 * Best effort: single request in flight, dropped if one is pending.
 * Safe from IRQ context (queue + Cause, like the other requeue paths).
 * Caller must hold hu_Lock.
 */
static inline void usb2otg_queue_clear_tt_buffer(struct USB2OTGUnit *unit,
    struct IOUsbHWReq *req)
{
    struct IOUsbHWReq *tt = &unit->hu_TTClearReq;
    UWORD eptype;
    UWORD wValue;

    if (!(req->iouh_Flags & UHFF_SPLITTRANS) || req->iouh_SplitHubAddr == 0)
        return;
    /* Our emulated root hub has no TT — it would only STALL. */
    if (req->iouh_SplitHubAddr == unit->hu_HubAddr)
        return;
    switch (req->iouh_Req.io_Command)
    {
        case UHCMD_CONTROLXFER: eptype = USB2OTG_TT_EPTYPE_CTRL; break;
        case UHCMD_ISOXFER:     eptype = USB2OTG_TT_EPTYPE_ISO;  break;
        case UHCMD_BULKXFER:    eptype = USB2OTG_TT_EPTYPE_BULK; break;
        case UHCMD_INTXFER:     eptype = USB2OTG_TT_EPTYPE_INT;  break;
        default:                return;
    }

    wValue = (UWORD)((req->iouh_Endpoint & 0x0f)
                     | ((req->iouh_DevAddr & 0x7f) << 4)
                     | ((eptype & 3) << 11));
    /* Control endpoints are bidirectional — spec uses the IN bit only
     * for the direction the buffer was holding; OUT (0) for SETUP. */
    if (req->iouh_Req.io_Command != UHCMD_CONTROLXFER &&
        req->iouh_Dir == UHDIR_IN)
        wValue |= (1 << 15);

    if (unit->hu_TTClearBusy)
    {
        /*
         * Slot busy - park the clear instead of dropping it. A clear
         * aimed at an unplugged hub takes hundreds of retries to fail,
         * and every clear dropped while it did meant an endpoint the
         * TT refused until reboot.
         */
        int i, free_slot = -1;

        /* Already in flight for this exact target? */
        if (unit->hu_TTClearReq.iouh_DevAddr == req->iouh_SplitHubAddr &&
            AROS_LE2WORD(unit->hu_TTClearReq.iouh_SetupData.wValue) == wValue &&
            AROS_LE2WORD(unit->hu_TTClearReq.iouh_SetupData.wIndex) ==
                req->iouh_SplitHubPort)
            return;

        for (i = USB2OTG_TTCLEAR_PENDING - 1; i >= 0; i--)
        {
            if (unit->hu_TTClearPending[i].tc_Hub == 0)
                free_slot = i;
            else if (unit->hu_TTClearPending[i].tc_Hub == req->iouh_SplitHubAddr &&
                     unit->hu_TTClearPending[i].tc_Port == req->iouh_SplitHubPort &&
                     unit->hu_TTClearPending[i].tc_wValue == wValue)
                return;         /* already pending */
        }

        if (free_slot < 0)
        {
            return;
        }

        unit->hu_TTClearPending[free_slot].tc_Hub = (UBYTE)req->iouh_SplitHubAddr;
        unit->hu_TTClearPending[free_slot].tc_Port = (UBYTE)req->iouh_SplitHubPort;
        unit->hu_TTClearPending[free_slot].tc_wValue = wValue;
        return;
    }

    memset(tt, 0, sizeof(*tt));
    tt->iouh_Req.io_Message.mn_Node.ln_Type = NT_MESSAGE;
    tt->iouh_Req.io_Message.mn_Length = sizeof(*tt);
    tt->iouh_Req.io_Command = UHCMD_CONTROLXFER;
    /* IOF_QUICK so TermIO does not ReplyMsg a request nobody sent. */
    tt->iouh_Req.io_Flags = IOF_QUICK;
    tt->iouh_Req.io_Unit = (struct Unit *)unit;
    tt->iouh_DevAddr = req->iouh_SplitHubAddr;   /* the hub, always HS */
    tt->iouh_Endpoint = 0;
    tt->iouh_MaxPktSize = 64;
    tt->iouh_Dir = UHDIR_OUT;
    tt->iouh_Length = 0;
    tt->iouh_Data = NULL;
    tt->iouh_SetupData.bmRequestType = URTF_OUT | URTF_CLASS | URTF_OTHER;
    tt->iouh_SetupData.bRequest = USR_CLEAR_TT_BUFFER;
    tt->iouh_SetupData.wValue = AROS_WORD2LE(wValue);
    tt->iouh_SetupData.wIndex = AROS_WORD2LE(req->iouh_SplitHubPort);
    tt->iouh_SetupData.wLength = 0;

    unit->hu_TTClearBusy = TRUE;
    D(bug("[USB2OTG:TTCLEAR] queueing hub=%d port=%d for dev=%d ep=%d type=%d (wValue=%04x)\n",
        (int)req->iouh_SplitHubAddr, (int)req->iouh_SplitHubPort,
        (int)req->iouh_DevAddr, (int)req->iouh_Endpoint,
        (int)eptype, (unsigned)wValue);)
    ADDHEAD(&unit->hu_CtrlXFerQueue, (struct Node *)tt);
}

/*
 * Issue a Clear_TT_Buffer from stored parameters (the pending-table
 * drain; the parameters were computed by usb2otg_queue_clear_tt_buffer
 * when the slot was busy). Caller must hold hu_Lock.
 */
static inline void usb2otg_tt_clear_issue(struct USB2OTGUnit *unit,
    UBYTE hub, UBYTE port, UWORD wValue)
{
    struct IOUsbHWReq *tt = &unit->hu_TTClearReq;

    memset(tt, 0, sizeof(*tt));
    tt->iouh_Req.io_Message.mn_Node.ln_Type = NT_MESSAGE;
    tt->iouh_Req.io_Message.mn_Length = sizeof(*tt);
    tt->iouh_Req.io_Command = UHCMD_CONTROLXFER;
    tt->iouh_Req.io_Flags = IOF_QUICK;
    tt->iouh_Req.io_Unit = (struct Unit *)unit;
    tt->iouh_DevAddr = hub;
    tt->iouh_Endpoint = 0;
    tt->iouh_MaxPktSize = 64;
    tt->iouh_Dir = UHDIR_OUT;
    tt->iouh_Length = 0;
    tt->iouh_Data = NULL;
    tt->iouh_SetupData.bmRequestType = URTF_OUT | URTF_CLASS | URTF_OTHER;
    tt->iouh_SetupData.bRequest = USR_CLEAR_TT_BUFFER;
    tt->iouh_SetupData.wValue = AROS_WORD2LE(wValue);
    tt->iouh_SetupData.wIndex = AROS_WORD2LE(port);
    tt->iouh_SetupData.wLength = 0;

    unit->hu_TTClearBusy = TRUE;
    ADDHEAD(&unit->hu_CtrlXFerQueue, (struct Node *)tt);
}

/*
 * Drain one pending Clear_TT_Buffer, if any. Called by TermIO right
 * after the in-flight one released the slot. Caller must hold hu_Lock
 * (TermIO takes it for this).
 */
static inline void usb2otg_tt_clear_drain(struct USB2OTGUnit *unit)
{
    int i;

    if (unit->hu_TTClearBusy)
        return;

    for (i = 0; i < USB2OTG_TTCLEAR_PENDING; i++)
    {
        if (unit->hu_TTClearPending[i].tc_Hub != 0)
        {
            UBYTE hub = unit->hu_TTClearPending[i].tc_Hub;
            UBYTE port = unit->hu_TTClearPending[i].tc_Port;
            UWORD wValue = unit->hu_TTClearPending[i].tc_wValue;

            unit->hu_TTClearPending[i].tc_Hub = 0;
            usb2otg_tt_clear_issue(unit, hub, port, wValue);
            return;
        }
    }
}

/* Standard log cadence: first 5 events, then every 64th. */
static inline BOOL usb2otg_log_rate(ULONG count)
{
    return count <= 5 || (count & 0x3f) == 0;
}

/* Give-up state for req's endpoint; a new or recycled entry comes back zeroed and free. hu_Lock held. */
static inline struct USB2OTGBulkTrack *usb2otg_bulk_track(struct USB2OTGUnit *otg_Unit,
    struct IOUsbHWReq *req)
{
    UWORD key = (req->iouh_DevAddr << 5) | (req->iouh_Endpoint << 1) |
                (req->iouh_Dir == UHDIR_IN);
    struct USB2OTGBulkTrack *bt, *free_bt = NULL;
    int i;

    for (i = 0; i < USB2OTG_BULK_TRACKS; i++)
    {
        bt = &otg_Unit->hu_BulkTrack[i];
        if (bt->bt_Req != NULL && bt->bt_Key == key)
            return bt;
        if (bt->bt_Req == NULL && free_bt == NULL)
            free_bt = bt;
    }
    if (free_bt == NULL)
    {
        free_bt = &otg_Unit->hu_BulkTrack[otg_Unit->hu_BulkTrackNext];
        otg_Unit->hu_BulkTrackNext = (otg_Unit->hu_BulkTrackNext + 1) % USB2OTG_BULK_TRACKS;
    }
    memset(free_bt, 0, sizeof(*free_bt));
    free_bt->bt_Key = key;
    return free_bt;
}

/* A new submission starts with fresh counters, even in a reused IOReq. hu_Lock held. */
static inline void usb2otg_bulk_forget(struct USB2OTGUnit *otg_Unit,
    struct IOUsbHWReq *req)
{
    int i;

    for (i = 0; i < USB2OTG_BULK_TRACKS; i++)
        if (otg_Unit->hu_BulkTrack[i].bt_Req == req)
            otg_Unit->hu_BulkTrack[i].bt_Req = NULL;
}

static inline struct USB2OTGBulkTrack *usb2otg_bulk_assign(struct USB2OTGUnit *otg_Unit,
    int chan, struct IOUsbHWReq *req)
{
    struct USB2OTGChannel *hc = &otg_Unit->hu_Channel[chan];
    struct USB2OTGBulkTrack *bt;

    if (!usb2otg_track_bulk_req(req))
        return NULL;

    bt = usb2otg_bulk_track(otg_Unit, req);
    if (bt->bt_Req != req)
    {
        ULONG frame = usb2otg_frame();

        bt->bt_Req = req;
        bt->bt_StartFrame = frame;
        bt->bt_LastProgressFrame = frame;
        bt->bt_LastActual = req->iouh_Actual;
        bt->bt_LastIntr = 0;
        bt->bt_RequeueCount = 0;
        bt->bt_NoProgressCount = 0;
        bt->bt_BareChhltdTotal = 0;
    }
    if (hc->hc_BulkReq != req)
    {
        hc->hc_BulkReq = req;
        hc->hc_LastSampleHfnum = 0;
        hc->hc_LastSampleTsize = 0;
        hc->hc_LastSampleActual = 0;
        hc->hc_LastSampleIntr = 0;
    }
    return bt;
}

static inline void usb2otg_bulk_progress(struct USB2OTGUnit *otg_Unit, int chan,
    struct IOUsbHWReq *req, ULONG intr)
{
    struct USB2OTGBulkTrack *bt;

    if (!usb2otg_track_bulk_req(req))
        return;

    bt = usb2otg_bulk_assign(otg_Unit, chan, req);
    bt->bt_LastIntr = (UWORD)intr;

    if (req->iouh_Actual != bt->bt_LastActual)
    {
        D(ULONG prev = bt->bt_LastActual;)

        bt->bt_LastActual = req->iouh_Actual;
        bt->bt_LastProgressFrame = usb2otg_frame();

        D(
            if (bt->bt_RequeueCount >= 4 || bt->bt_NoProgressCount >= 4)
            {
                bug("[USB2OTG:BULK] bulk-progress chan=%d dev=%d ep=%d dir=%s %lu->%lu/%lu intr=%04x rq=%u np=%u split=%u\n",
                    chan,
                    (int)req->iouh_DevAddr,
                    (int)req->iouh_Endpoint,
                    req->iouh_Dir == UHDIR_IN ? "IN" : "OUT",
                    (unsigned long)prev,
                    (unsigned long)req->iouh_Actual,
                    (unsigned long)req->iouh_Length,
                    (unsigned int)intr,
                    (unsigned int)bt->bt_RequeueCount,
                    (unsigned int)bt->bt_NoProgressCount,
                    (unsigned int)otg_Unit->hu_Channel[chan].hc_SplitCSplitPending);
            }
        )

        bt->bt_RequeueCount = 0;
        bt->bt_NoProgressCount = 0;
        bt->bt_BareChhltdTotal = 0;
    }
}

static inline void usb2otg_bulk_requeue(struct USB2OTGUnit *otg_Unit, int chan,
    struct IOUsbHWReq *req, ULONG intr, const char *why)
{
    struct USB2OTGBulkTrack *bt;

    if (!usb2otg_track_bulk_req(req))
        return;

    bt = usb2otg_bulk_assign(otg_Unit, chan, req);
    bt->bt_LastIntr = (UWORD)intr;
    bt->bt_RequeueCount++;

    if (req->iouh_Actual == bt->bt_LastActual)
        bt->bt_NoProgressCount++;
    else
    {
        bt->bt_LastActual = req->iouh_Actual;
        bt->bt_LastProgressFrame = usb2otg_frame();
        bt->bt_NoProgressCount = 0;
    }

    D(
        if (bt->bt_RequeueCount == 4 ||
            bt->bt_RequeueCount == 8 ||
            bt->bt_RequeueCount == 16)
        {
            ULONG frame = usb2otg_frame();
            int int_busy = 0;
            int scan;

            for (scan = 0; scan < 8; scan++)
            {
                if (otg_Unit->hu_Channel[scan].hc_Request != NULL &&
                    otg_Unit->hu_Channel[scan].hc_Type == USB2OTG_HCT_INT)
                    int_busy++;
            }

            bug("[USB2OTG:BULK] bulk-requeue chan=%d dev=%d ep=%d dir=%s act=%lu/%lu intr=%04x why=%s rq=%u np=%u age=%lu bulkq=%d intbusy=%d split=%08x char=%08x tsize=%08x\n",
                chan,
                (int)req->iouh_DevAddr,
                (int)req->iouh_Endpoint,
                req->iouh_Dir == UHDIR_IN ? "IN" : "OUT",
                (unsigned long)req->iouh_Actual,
                (unsigned long)req->iouh_Length,
                (unsigned int)intr,
                why,
                (unsigned int)bt->bt_RequeueCount,
                (unsigned int)bt->bt_NoProgressCount,
                (unsigned long)((frame - bt->bt_StartFrame) & 0x7ff),
                (int)IsListEmpty(&otg_Unit->hu_BulkXFerQueue) ? 0 : 1,
                int_busy,
                rd32le(USB2OTG_CHANNEL_REG(chan, SPLITCTRL)),
                rd32le(USB2OTG_CHANNEL_REG(chan, CHARBASE)),
                rd32le(USB2OTG_CHANNEL_REG(chan, TRANSSIZE)));
        }
    )
}

static inline void usb2otg_bulk_finish(struct USB2OTGUnit *otg_Unit, int chan,
    struct IOUsbHWReq *req)
{
    struct USB2OTGChannel *hc = &otg_Unit->hu_Channel[chan];
    struct USB2OTGBulkTrack *bt;

    if (!usb2otg_track_bulk_req(req))
        return;

    bt = usb2otg_bulk_assign(otg_Unit, chan, req);

    D(
        if (req->iouh_Req.io_Error != 0 ||
            bt->bt_RequeueCount >= 4 ||
            bt->bt_NoProgressCount >= 4)
        {
            ULONG frame = usb2otg_frame();

            bug("[USB2OTG:BULK] bulk-finish chan=%d dev=%d ep=%d dir=%s act=%lu/%lu err=%d rq=%u np=%u age=%lu last_intr=%04x split=%u\n",
                chan,
                (int)req->iouh_DevAddr,
                (int)req->iouh_Endpoint,
                req->iouh_Dir == UHDIR_IN ? "IN" : "OUT",
                (unsigned long)req->iouh_Actual,
                (unsigned long)req->iouh_Length,
                (int)req->iouh_Req.io_Error,
                (unsigned int)bt->bt_RequeueCount,
                (unsigned int)bt->bt_NoProgressCount,
                (unsigned long)((frame - bt->bt_StartFrame) & 0x7ff),
                (unsigned int)bt->bt_LastIntr,
                (unsigned int)otg_Unit->hu_Channel[chan].hc_SplitCSplitPending);
        }
    )

    bt->bt_Req = NULL;
    hc->hc_BulkReq = NULL;
    hc->hc_LastSampleHfnum = 0;
    hc->hc_LastSampleTsize = 0;
    hc->hc_LastSampleActual = 0;
    hc->hc_LastSampleIntr = 0;
}
void                    FNAME_DEV(WorkerTask)(struct USB2OTGUnit *);

WORD                    FNAME_ROOTHUB(cmdControlXFer)(struct IOUsbHWReq *, struct USB2OTGUnit *, struct USB2OTGDevice *);
WORD                    FNAME_ROOTHUB(cmdIntXFer)(struct IOUsbHWReq *, struct USB2OTGUnit *, struct USB2OTGDevice *);
void                    FNAME_ROOTHUB(PendingIO)(struct USB2OTGUnit *);

void                    FNAME_DEV(GlobalIRQHandler)(struct USB2OTGUnit *USBUnit, struct ExecBase *SysBase);
void                    FNAME_DEV(ScheduleCtrlTDs)(struct USB2OTGUnit *);
void                    FNAME_DEV(ScheduleBulkTDs)(struct USB2OTGUnit *);
void                    FNAME_DEV(ScheduleIntTDs)(struct USB2OTGUnit *);
BOOL                    usb2otg_iso_init(struct USB2OTGUnit *);
WORD                    FNAME_DEV(cmdIsoXFer)(struct IOUsbHWReq *, struct USB2OTGUnit *, struct USB2OTGDevice *);
WORD                    FNAME_DEV(cmdRTIso)(struct IOUsbHWReq *, struct USB2OTGUnit *, struct USB2OTGDevice *);
BOOL                    usb2otg_iso_abort(struct USB2OTGUnit *, struct IOUsbHWReq *);
void                    usb2otg_iso_sof(struct USB2OTGUnit *, ULONG hfnum);
void                    usb2otg_iso_chan_irq(struct USB2OTGUnit *, int chan, ULONG intr);
void                    usb2otg_iso_pending(struct USB2OTGUnit *);
void                    usb2otg_iso_reset(struct USB2OTGUnit *);
BOOL                    FNAME_DEV(SetupChannel)(struct USB2OTGUnit *, int chan);
void                    FNAME_DEV(StartChannel)(struct USB2OTGUnit *, int chan, int quick);
int                     FNAME_DEV(AdvanceChannel)(struct USB2OTGUnit *, int chan);
void                    FNAME_DEV(FinalizeChannel)(struct USB2OTGUnit *, int chan);

#endif /* USB2OTG_INTERN_H */
