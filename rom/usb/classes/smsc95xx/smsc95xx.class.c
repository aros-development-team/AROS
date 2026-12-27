/*
 *----------------------------------------------------------------------------
 *                        smsc95xx class for poseidon
 *----------------------------------------------------------------------------
 * Copyright (C) 2026, The AROS Development Team.
 *
 * SMSC LAN9500/LAN9512/LAN9514 USB ethernet, the on-board ethernet of the
 * Raspberry Pi 1 B/B+, 2 B and 3 B. Task, SANA-II and binding code follow
 * lan78xx.class. Chip init, MII access and RX/TX framing are ports of
 * FreeBSD's and OpenBSD's if_smsc.c, redistributed under this licence:
 *
 * Copyright (c) 2012
 *	Ben Gray <bgray@freebsd.org>.
 * All rights reserved.
 *
 * Redistribution and use in source and binary forms, with or without
 * modification, are permitted provided that the following conditions
 * are met:
 * 1. Redistributions of source code must retain the above copyright
 *    notice, this list of conditions and the following disclaimer.
 * 2. Redistributions in binary form must reproduce the above copyright
 *    notice, this list of conditions and the following disclaimer in the
 *    documentation and/or other materials provided with the distribution.
 *
 * THIS SOFTWARE IS PROVIDED BY THE AUTHOR ``AS IS'' AND ANY EXPRESS OR
 * IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE IMPLIED WARRANTIES
 * OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE ARE DISCLAIMED.
 * IN NO EVENT SHALL THE AUTHOR BE LIABLE FOR ANY DIRECT, INDIRECT,
 * INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING, BUT
 * NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES; LOSS OF USE,
 * DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON ANY
 * THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT
 * (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE OF
 * THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.
 */

#include "debug.h"

#include "smsc95xx.class.h"

#include <proto/openfirmware.h>

static const STRPTR libname = MOD_NAME_STRING;

static const APTR DevFuncTable[] = {
    &AROS_SLIB_ENTRY(devOpen, dev, 1),
    &AROS_SLIB_ENTRY(devClose, dev, 2),
    &AROS_SLIB_ENTRY(devExpunge, dev, 3),
    &AROS_SLIB_ENTRY(devReserved, dev, 4),
    &AROS_SLIB_ENTRY(devBeginIO, dev, 5),
    &AROS_SLIB_ENTRY(devAbortIO, dev, 6),
    (APTR)-1,
};

static BOOL smsc_supported_device(IPTR vendid, IPTR prodid);
static BOOL smsc_pick_interface(struct NepClassEth *ncp);
static void smsc_signal_ready(struct NepClassEth *ncp);
static void smsc_hw_ready(struct NepClassEth *ncp);
static void smsc_seed_mac(struct NepClassEth *ncp);
static BOOL smsc_mac_valid(const UBYTE *mac);
static void smsc_store_mac(struct NepClassEth *ncp, ULONG lo, ULONG hi);
static void smsc_mac_from_dt(struct NepClassEth *ncp);
static BOOL smsc_claim_dt_mac(struct NepClassEth *ncp);
static void smsc_set_macaddr(struct NepClassEth *ncp);
static BOOL smsc_wait_reg_clear(struct NepClassEth *ncp, UWORD reg, ULONG mask);
static LONG smsc_phy_init(struct NepClassEth *ncp);
static LONG smsc_chip_init(struct NepClassEth *ncp);
static void smsc_handle_rx_buffer(struct NepClassEth *ncp, UBYTE *buf, ULONG total_len);
static void smsc_link_poll(struct NepClassEth *ncp);

static inline void *callcopy(APTR routine, APTR to, APTR from, ULONG len)
{
    void *(*call)(APTR, APTR, ULONG) = (void *(*)(APTR, APTR, ULONG))routine;
    return (*call)(to, from, len);
}

#define callfilter(hook, obj, msg) CALLHOOKPKT((hook), (obj), (msg))

#if defined(__AROSEXEC_SMP__)
APTR KernelBase;
#endif

static int libInit(LIBBASETYPEPTR nh)
{
    struct NepClassEth *ncp;

    nh->nh_UtilityBase = OpenLibrary("utility.library", 39);

#define UtilityBase nh->nh_UtilityBase

    if (!UtilityBase) {
        return (FALSE);
    }

    NewList(&nh->nh_Units);
#if defined(__AROSEXEC_SMP__)
    if (!(KernelBase = OpenResource("kernel.resource")))
        return (FALSE);
#endif

    nh->nh_DevBase = (struct NepEthDevBase *)MakeLibrary((APTR)DevFuncTable, NULL, (APTR)devInit,
                                                         sizeof(struct NepEthDevBase), NULL);
    if (!nh->nh_DevBase) {
        CloseLibrary(UtilityBase);
        return (FALSE);
    }

    ncp = &nh->nh_DummyNCP;
    ncp->ncp_ClsBase = nh;
    ncp->ncp_Interface = NULL;
    ncp->ncp_CDC = AllocVec(sizeof(struct ClsDevCfg), MEMF_PUBLIC | MEMF_CLEAR);
    if (!ncp->ncp_CDC) {
        CloseLibrary(UtilityBase);
        return (FALSE);
    }

    nh->nh_DevBase->np_ClsBase = nh;
    Forbid();
    AddDevice((struct Device *)nh->nh_DevBase);
    nh->nh_DevBase->np_Library.lib_OpenCnt++;
    Permit();

    return (TRUE);
}

static int libOpen(LIBBASETYPEPTR nh)
{
    nLoadClassConfig(nh);
    return (TRUE);
}

static int libExpunge(LIBBASETYPEPTR nh)
{
    struct NepClassEth *ncp;

    if (nh->nh_DevBase->np_Library.lib_OpenCnt != 1) {
        return (FALSE);
    }

    CloseLibrary((struct Library *)UtilityBase);

    ncp = (struct NepClassEth *)nh->nh_Units.lh_Head;
    while (ncp->ncp_Unit.unit_MsgPort.mp_Node.ln_Succ) {
        Remove((struct Node *)ncp);
        FreeVec(ncp->ncp_CDC);
        FreeVec(ncp);
        ncp = (struct NepClassEth *)nh->nh_Units.lh_Head;
    }

    nh->nh_DevBase->np_Library.lib_OpenCnt--;
    RemDevice((struct Device *)nh->nh_DevBase);
    return (TRUE);
}

ADD2INITLIB(libInit, 0)
ADD2OPENLIB(libOpen, 0)
ADD2EXPUNGELIB(libExpunge, 0)

struct NepClassEth *usbAttemptDeviceBinding(struct NepEthBase *nh, struct PsdDevice *pd)
{
    struct Library *ps;
    IPTR prodid = 0;
    IPTR vendid = 0;

    ps = OpenLibrary("poseidon.library", 4);
    if (!ps) {
        return (NULL);
    }

    psdGetAttrs(PGA_DEVICE, pd, DA_VendorID, &vendid, DA_ProductID, &prodid, TAG_END);
    CloseLibrary(ps);

    if (!smsc_supported_device(vendid, prodid)) {
        return (NULL);
    }

    return (usbForceDeviceBinding(nh, pd));
}

struct NepClassEth *usbForceDeviceBinding(struct NepEthBase *nh, struct PsdDevice *pd)
{
    struct Library *ps;
    struct NepClassEth *ncp;
    struct NepClassEth *tmpncp;
    struct ClsDevCfg *cfg;
    struct Task *tmptask;
    STRPTR devname = NULL;
    STRPTR devidstr = NULL;
    IPTR prodid = 0;
    IPTR vendid = 0;
    ULONG unitno;
    BOOL unitfound;
    UBYTE buf[64];

    ps = OpenLibrary("poseidon.library", 4);
    if (!ps) {
        return (NULL);
    }

    psdGetAttrs(PGA_DEVICE, pd, DA_ProductID, &prodid, DA_VendorID, &vendid, DA_ProductName, &devname, DA_IDString,
                &devidstr, TAG_END);

    if (!smsc_supported_device(vendid, prodid) || !devidstr) {
        CloseLibrary(ps);
        return (NULL);
    }

    Forbid();
    unitfound = FALSE;
    unitno = (ULONG)-1;
    ncp = (struct NepClassEth *)nh->nh_Units.lh_Head;
    while (ncp->ncp_Unit.unit_MsgPort.mp_Node.ln_Succ) {
        if (!strcmp((const char *)ncp->ncp_DevIDString, devidstr)) {
            unitno = ncp->ncp_UnitNo;
            unitfound = TRUE;
            break;
        }
        ncp = (struct NepClassEth *)ncp->ncp_Unit.unit_MsgPort.mp_Node.ln_Succ;
    }

    if (!unitfound) {
        ncp = AllocVec(sizeof(struct NepClassEth), MEMF_PUBLIC | MEMF_CLEAR);
        if (!ncp) {
            Permit();
            CloseLibrary(ps);
            return (NULL);
        }

        cfg = AllocVec(sizeof(struct ClsDevCfg), MEMF_PUBLIC | MEMF_CLEAR);
        if (!cfg) {
            Permit();
            FreeVec(ncp);
            CloseLibrary(ps);
            return (NULL);
        }

        ncp->ncp_CDC = cfg;
        ncp->ncp_UnitNo = (ULONG)-1;
        ncp->ncp_Unit.unit_MsgPort.mp_SigBit = (UBYTE)-1;
        NewList(&ncp->ncp_Unit.unit_MsgPort.mp_MsgList);
        NewList(&ncp->ncp_OrphanQueue);
        NewList(&ncp->ncp_WriteQueue);
        NewList(&ncp->ncp_BufManList);
        NewList(&ncp->ncp_EventList);
        NewList(&ncp->ncp_TrackList);
        NewList(&ncp->ncp_Multicasts);
        NewList((struct List *)&ncp->ncp_OpenWaiters);
#if defined(__AROSEXEC_SMP__)
        KrnSpinInit(&ncp->ncp_Lock);
#endif
        strncpy((char *)ncp->ncp_DevIDString, (const char *)devidstr, sizeof(ncp->ncp_DevIDString) - 1);
        AddTail(&nh->nh_Units, &ncp->ncp_Unit.unit_MsgPort.mp_Node);
    }

    ncp->ncp_ClsBase = nh;
    ncp->ncp_Device = pd;
    ncp->ncp_UnitProdID = (UWORD)prodid;
    ncp->ncp_UnitVendorID = (UWORD)vendid;

    nLoadBindingConfig(ncp);

    if (unitno == (ULONG)-1) {
        unitno = ncp->ncp_CDC->lc_DefaultUnit;
        tmpncp = (struct NepClassEth *)nh->nh_Units.lh_Head;
        while (tmpncp->ncp_Unit.unit_MsgPort.mp_Node.ln_Succ) {
            if (tmpncp->ncp_UnitNo == unitno) {
                unitno++;
                tmpncp = (struct NepClassEth *)nh->nh_Units.lh_Head;
            } else {
                tmpncp = (struct NepClassEth *)tmpncp->ncp_Unit.unit_MsgPort.mp_Node.ln_Succ;
            }
        }
    }

    ncp->ncp_UnitNo = unitno;
    Permit();

    psdSafeRawDoFmt(buf, sizeof(buf), "smsc95xx.class<%08lx>", ncp);
    ncp->ncp_HwReady = FALSE;
    ncp->ncp_LinkUp = 0; /* a rebind redoes the link-up setup */
    ncp->ncp_ReadySignal = SIGB_SINGLE;
    ncp->ncp_ReadySigTask = FindTask(NULL);
    SetSignal(0, SIGF_SINGLE);
    tmptask = psdSpawnSubTask((STRPTR)buf, nEthTask, ncp);
    if (tmptask) {
        psdBorrowLocksWait(tmptask, 1L << ncp->ncp_ReadySignal);
        if (ncp->ncp_Task) {
            ncp->ncp_ReadySigTask = NULL;
            psdAddErrorMsg(RETURN_OK, (STRPTR)libname, "Bound '%s' on %s unit %ld",
                           devname ? devname : (STRPTR) "LAN95xx", nh->nh_DevBase->np_Library.lib_Node.ln_Name,
                           ncp->ncp_UnitNo);
            CloseLibrary(ps);
            return (ncp);
        }
    }

    ncp->ncp_ReadySigTask = NULL;
    smsc_hw_ready(ncp);
    CloseLibrary(ps);
    return (NULL);
}

void usbReleaseDeviceBinding(struct NepEthBase *nh, struct NepClassEth *ncp)
{
    struct Library *ps;
    STRPTR devname = NULL;

    (void)nh;

    ps = OpenLibrary("poseidon.library", 4);
    if (!ps) {
        return;
    }

    Forbid();
    ncp->ncp_ReadySignal = SIGB_SINGLE;
    ncp->ncp_ReadySigTask = FindTask(NULL);
    if (ncp->ncp_Task) {
        Signal(ncp->ncp_Task, SIGBREAKF_CTRL_C);
    }
    Permit();

    while (ncp->ncp_Task) {
        Wait(1L << ncp->ncp_ReadySignal);
    }

    psdGetAttrs(PGA_DEVICE, ncp->ncp_Device, DA_ProductName, &devname, TAG_END);
    psdAddErrorMsg(RETURN_OK, (STRPTR)libname, "Released '%s'", devname ? devname : (STRPTR) "LAN95xx");
    CloseLibrary(ps);
}

AROS_LH3(LONG, usbGetAttrsA, AROS_LHA(ULONG, type, D0), AROS_LHA(APTR, usbstruct, A0),
         AROS_LHA(struct TagItem *, tags, A1), LIBBASETYPEPTR, nh, 5, nep)
{
    AROS_LIBFUNC_INIT

    struct TagItem *ti;
    LONG count = 0;

    switch (type) {
    case UGA_CLASS:
        if ((ti = FindTagItem(UCCA_Priority, tags))) {
            *((SIPTR *)ti->ti_Data) = 0;
            count++;
        }
        if ((ti = FindTagItem(UCCA_Description, tags))) {
            *((STRPTR *)ti->ti_Data) = "SMSC LAN95xx USB ethernet class via usbsmsc95xx.device";
            count++;
        }
        if ((ti = FindTagItem(UCCA_HasClassCfgGUI, tags))) {
            *((IPTR *)ti->ti_Data) = FALSE;
            count++;
        }
        if ((ti = FindTagItem(UCCA_HasBindingCfgGUI, tags))) {
            *((IPTR *)ti->ti_Data) = FALSE;
            count++;
        }
        if ((ti = FindTagItem(UCCA_AfterDOSRestart, tags))) {
            *((IPTR *)ti->ti_Data) = FALSE;
            count++;
        }
        if ((ti = FindTagItem(UCCA_UsingDefaultCfg, tags))) {
            *((IPTR *)ti->ti_Data) = nh->nh_DummyNCP.ncp_UsingDefaultCfg;
            count++;
        }
        break;

    case UGA_BINDING:
        if ((ti = FindTagItem(UCBA_UsingDefaultCfg, tags))) {
            *((IPTR *)ti->ti_Data) = ((struct NepClassEth *)usbstruct)->ncp_UsingDefaultCfg;
            count++;
        }
        break;
    }

    return (count);
    AROS_LIBFUNC_EXIT
}

AROS_LH3(LONG, usbSetAttrsA, AROS_LHA(ULONG, type, D0), AROS_LHA(APTR, usbstruct, A0),
         AROS_LHA(struct TagItem *, tags, A1), LIBBASETYPEPTR, nh, 6, nep)
{
    AROS_LIBFUNC_INIT(void) type;
    (void)usbstruct;
    (void)tags;
    (void)nh;
    return (0);
    AROS_LIBFUNC_EXIT
}

AROS_LH2(IPTR, usbDoMethodA, AROS_LHA(ULONG, methodid, D0), AROS_LHA(IPTR *, methoddata, A1), LIBBASETYPEPTR, nh, 7,
         nep)
{
    AROS_LIBFUNC_INIT

    struct NepClassEth *ncp;

    switch (methodid) {
    case UCM_AttemptDeviceBinding:
        return ((IPTR)usbAttemptDeviceBinding(nh, (struct PsdDevice *)methoddata[0]));

    case UCM_ForceDeviceBinding:
        return ((IPTR)usbForceDeviceBinding(nh, (struct PsdDevice *)methoddata[0]));

    case UCM_ReleaseDeviceBinding:
        usbReleaseDeviceBinding(nh, (struct NepClassEth *)methoddata[0]);
        return (TRUE);

    case UCM_ConfigChangedEvent:
        nLoadClassConfig(nh);
        Forbid();
        ncp = (struct NepClassEth *)nh->nh_Units.lh_Head;
        while (ncp->ncp_Unit.unit_MsgPort.mp_Node.ln_Succ) {
            nLoadBindingConfig(ncp);
            ncp = (struct NepClassEth *)ncp->ncp_Unit.unit_MsgPort.mp_Node.ln_Succ;
        }
        Permit();
        return (TRUE);

    case UCM_OpenCfgWindow:
    case UCM_OpenBindingCfgWindow:
        return (FALSE);
    }

    return (0);
    AROS_LIBFUNC_EXIT
}

BOOL nLoadClassConfig(struct NepEthBase *nh)
{
    struct NepClassEth *ncp = &nh->nh_DummyNCP;
    struct Library *ps;
    struct ClsDevCfg *cfg;
    struct PsdIFFContext *pic;

    if (ncp->ncp_GUITask) {
        return (FALSE);
    }

    ps = OpenLibrary("poseidon.library", 4);
    if (!ps) {
        return (FALSE);
    }

    cfg = ncp->ncp_CDC;
    cfg->lc_ChunkID = AROS_LONG2BE(MAKE_ID('S', '9', '5', 'X'));
    cfg->lc_Length = AROS_LONG2BE(sizeof(struct ClsDevCfg) - 8);
    cfg->lc_DefaultUnit = 0;
    cfg->lc_MediaType = 0;
    ncp->ncp_UsingDefaultCfg = TRUE;

    pic = psdGetClsCfg(libname);
    if (pic) {
        cfg = psdGetCfgChunk(pic, AROS_LONG2BE(ncp->ncp_CDC->lc_ChunkID));
        if (cfg) {
            CopyMem(((UBYTE *)cfg) + 8, ((UBYTE *)ncp->ncp_CDC) + 8,
                    min(AROS_BE2LONG(cfg->lc_Length), AROS_BE2LONG(ncp->ncp_CDC->lc_Length)));
            psdFreeVec(cfg);
            ncp->ncp_UsingDefaultCfg = FALSE;
        }
    }

    CloseLibrary(ps);
    return (FALSE);
}

BOOL nLoadBindingConfig(struct NepClassEth *ncp)
{
    struct NepEthBase *nh = ncp->ncp_ClsBase;
    struct Library *ps;
    struct ClsDevCfg *cfg;
    struct PsdIFFContext *pic;

    if (ncp->ncp_GUITask) {
        return (FALSE);
    }

    *ncp->ncp_CDC = *nh->nh_DummyNCP.ncp_CDC;
    ncp->ncp_UsingDefaultCfg = TRUE;

    ps = OpenLibrary("poseidon.library", 4);
    if (!ps) {
        return (FALSE);
    }

    pic = psdGetUsbDevCfg(libname, ncp->ncp_DevIDString, NULL);
    if (pic) {
        cfg = psdGetCfgChunk(pic, AROS_LONG2BE(ncp->ncp_CDC->lc_ChunkID));
        if (cfg) {
            CopyMem(((UBYTE *)cfg) + 8, ((UBYTE *)ncp->ncp_CDC) + 8,
                    min(AROS_BE2LONG(cfg->lc_Length), AROS_BE2LONG(ncp->ncp_CDC->lc_Length)));
            psdFreeVec(cfg);
            ncp->ncp_UsingDefaultCfg = FALSE;
        }
    }

    CloseLibrary(ps);
    return (FALSE);
}

LONG nOpenBindingCfgWindow(struct NepEthBase *nh, struct NepClassEth *ncp)
{
    (void)nh;
    (void)ncp;
    return (FALSE);
}

#undef ps
#define ps ncp->ncp_Base

/* Which RX slot a completed pipe belongs to, or -1. */
static int nRxSlot(struct NepClassEth *ncp, struct PsdPipe *pp)
{
    int i;

    for (i = 0; i < SMSC_RX_QUEUE; i++) {
        if (ncp->ncp_EPInPipe[i] == pp)
            return (i);
    }
    return (-1);
}

AROS_UFH0(void, nEthTask)
{
    struct NepClassEth *ncp;
    struct IOSana2Req *ioreq;
    struct PsdPipe *pp;
    struct MsgPort *timerPort = NULL;
    struct timerequest *timerReq = NULL;
    BOOL timerOpen = FALSE;
    BOOL timerPending = FALSE;
    ULONG sigmask;
    ULONG sigs;
    int rxbudget;
    BOOL drainmore = FALSE;
    BOOL idlepace = FALSE;

    AROS_USERFUNC_INIT

    ncp = nAllocEth();
    if (!ncp) {
        /* Nobody signals the opener here; say so rather than hang. */
        KPrintF("[SMSC95XX] nAllocEth failed - unit will not come up\n");
    }
    if (ncp) {
        /* Hardware init only.  Don't bring the interface online here —
         * that would arm the bulk-IN pipe immediately and NAK-storm the
         * USB bus before AROSTCP has any reason to listen.  We go online
         * when the stack issues S2_CONFIGINTERFACE or S2_ONLINE. */
        nInitHardware(ncp);
        /* Rebound while online: program the new chip's filter */
        if (ncp->ncp_StateFlags & DDF_ONLINE)
            nUpdateRXMode(ncp);
        smsc_hw_ready(ncp);
        smsc_signal_ready(ncp);

        /* Set up a 1-second tick used by the link watcher.  The timer
         * runs independently of the USB pipe traffic; its signal bit
         * is folded into sigmask below. */
        if ((timerPort = CreateMsgPort())) {
            if ((timerReq = (struct timerequest *)CreateIORequest(timerPort, sizeof(struct timerequest)))) {
                if (!OpenDevice("timer.device", UNIT_VBLANK, (struct IORequest *)timerReq, 0)) {
                    timerOpen = TRUE;
                    timerReq->tr_node.io_Command = TR_ADDREQUEST;
                    timerReq->tr_time.tv_secs = 1;
                    timerReq->tr_time.tv_micro = 0;
                    SendIO((struct IORequest *)timerReq);
                    timerPending = TRUE;
                }
            }
        }

        sigmask =
            (1L << ncp->ncp_Unit.unit_MsgPort.mp_SigBit) | (1L << ncp->ncp_TaskMsgPort->mp_SigBit) | SIGBREAKF_CTRL_C;
        if (timerOpen)
            sigmask |= (1L << timerPort->mp_SigBit);

        do {
            /* Keep every slot armed so the chip fills one while we parse another. */
            if ((ncp->ncp_StateFlags & DDF_ONLINE) && ncp->ncp_LinkUp) {
                int slot;

                for (slot = 0; slot < SMSC_RX_QUEUE; slot++) {
                    if (!ncp->ncp_ReadArmed[slot] && ncp->ncp_EPInPipe[slot]) {
                        ncp->ncp_ReadArmed[slot] = TRUE;
                        psdSendPipe(ncp->ncp_EPInPipe[slot], ncp->ncp_ReadBuffer[slot],
                                    SMSC_RX_BUFFER_SIZE);
                    }
                }
            }

            /*
             * Bound the drain: rearming inside the loop lets an idle
             * chip feed it indefinitely, starving the TX drain below.
             */
            rxbudget = 16;
            while ((pp = (struct PsdPipe *)GetMsg(ncp->ncp_TaskMsgPort))) {
                int rxslot;
                if (--rxbudget <= 0)
                    drainmore = TRUE;
                if (pp == ncp->ncp_EPOutPipe) {
                    ioreq = ncp->ncp_WritePending;
                    ncp->ncp_WritePending = NULL;
                    if (ioreq) {
                        LONG txerr = psdGetPipeError(pp);
                        if (txerr) {
                            KPRINTF(5, ("smsc95xx: TX err=%ld\n", (LONG)txerr));
                            nDoEvent(ncp, S2EVENT_ERROR | S2EVENT_TX);
                            ioreq->ios2_DataLength = 0;
                            ioreq->ios2_Req.io_Error = S2ERR_TX_FAILURE;
                            ioreq->ios2_WireError = S2WERR_GENERIC_ERROR;
                        } else {
                            struct Sana2PacketTypeStats *stats;

                            ETH_LOCK(ncp);
                            if ((stats = FindPacketTypeStats(ncp, ioreq->ios2_PacketType))) {
                                stats->PacketsSent++;
                                stats->BytesSent += (ULONG)ioreq->ios2_DataLength;
                            }
                            ETH_UNLOCK(ncp);
                            ncp->ncp_DeviceStats.PacketsSent++;
                            ioreq->ios2_Req.io_Error = 0;
                        }
                        ReplyMsg((struct Message *)ioreq);
                    }
                } else if ((rxslot = nRxSlot(ncp, pp)) >= 0) {
                    UBYTE *pktptr = ncp->ncp_ReadBuffer[rxslot];
                    LONG rxerr = psdGetPipeError(pp);
                    ULONG actual = psdGetPipeActual(pp);


                    /* Throttle the rearm to ~1kHz on empty bursts, so we
                     * do not monopolise the DWC2 scheduler. Only sustained
                     * idle may pay it - the delay blocks the whole task. */
                    if (rxerr == 0 && actual == 0) {
                        if (++ncp->ncp_RxIdleStreak > SMSC_RX_IDLE_STREAK)
                            idlepace = TRUE;
                    } else {
                        ncp->ncp_RxIdleStreak = 0;
                    }

                    /* Rearmed at the top of the loop. */
                    ncp->ncp_ReadArmed[rxslot] = FALSE;

                    if (rxerr) {
                        KPRINTF(5, ("smsc95xx: RX err=%ld actual=%lu\n", (LONG)rxerr, actual));
                        nDoEvent(ncp, S2EVENT_ERROR | S2EVENT_RX);
                        psdDelayMS(10);
                    } else if (pktptr && actual) {
                        smsc_handle_rx_buffer(ncp, pktptr, actual);
                    }
                }
                if (drainmore)
                    break;
            }

            /* Drain timer completions — each tick runs the link poll
             * and re-arms the timer for another second. */
            if (timerPending && CheckIO((struct IORequest *)timerReq)) {
                WaitIO((struct IORequest *)timerReq);
                timerPending = FALSE;

                smsc_link_poll(ncp);
                /* devOpen()/devClose() may have changed SANA2OPF_PROM */
                if ((ncp->ncp_StateFlags & DDF_ONLINE) &&
                    ncp->ncp_Promisc != ((ncp->ncp_OpenFlags & SANA2OPF_PROM) ? 1 : 0))
                    nUpdateRXMode(ncp);

                timerReq->tr_node.io_Command = TR_ADDREQUEST;
                timerReq->tr_time.tv_secs = 1;
                timerReq->tr_time.tv_micro = 0;
                SendIO((struct IORequest *)timerReq);
                timerPending = TRUE;
            }

            while ((ioreq = (struct IOSana2Req *)GetMsg(&ncp->ncp_Unit.unit_MsgPort))) {
                switch (ioreq->ios2_Req.io_Command) {
                case S2_CONFIGINTERFACE:
                    smsc_set_macaddr(ncp);
                    ETH_LOCK(ncp);
                    ncp->ncp_StateFlags |= DDF_CONFIGURED;
                    ETH_UNLOCK(ncp);
                    if (!(ncp->ncp_StateFlags & DDF_ONLINE))
                        nSetOnline(ncp);
                    ReplyMsg((struct Message *)ioreq);
                    break;

                case S2_ADDMULTICASTADDRESS:
                case S2_DELMULTICASTADDRESS:
                case S2_ADDMULTICASTADDRESSES:
                case S2_DELMULTICASTADDRESSES:
                    nUpdateRXMode(ncp);
                    ReplyMsg((struct Message *)ioreq);
                    break;

                case S2_ONLINE:
                    nSetOnline(ncp);
                    ReplyMsg((struct Message *)ioreq);
                    break;

                case S2_OFFLINE:
                    ETH_LOCK(ncp);
                    ncp->ncp_StateFlags &= ~DDF_ONLINE;
                    ncp->ncp_StateFlags |= DDF_OFFLINE;
                    ETH_UNLOCK(ncp);
                    ReplyMsg((struct Message *)ioreq);
                    break;

                default:
                    ioreq->ios2_Req.io_Error = IOERR_NOCMD;
                    ReplyMsg((struct Message *)ioreq);
                    break;
                }
            }

            ETH_LOCK(ncp);
            while (!ncp->ncp_WritePending && ncp->ncp_WriteQueue.lh_Head->ln_Succ) {
                ioreq = (struct IOSana2Req *)RemHead(&ncp->ncp_WriteQueue);
                ETH_UNLOCK(ncp);
                nWritePacket(ncp, ioreq);
                ETH_LOCK(ncp);
            }
            ETH_UNLOCK(ncp);

            /* After the TX drain: pacing must not delay an outgoing packet. */
            if (idlepace) {
                idlepace = FALSE;
                psdDelayMS(1);
            }

            /* Leftovers from a bounded drain: do not sleep on a full port. */
            if (drainmore) {
                drainmore = FALSE;
                SetSignal(1L << ncp->ncp_TaskMsgPort->mp_SigBit, 1L << ncp->ncp_TaskMsgPort->mp_SigBit);
            }

            sigs = Wait(sigmask);
        } while (!(sigs & SIGBREAKF_CTRL_C));

        Forbid();
        if ((ioreq = ncp->ncp_WritePending)) {
            psdAbortPipe(ncp->ncp_EPOutPipe);
            psdWaitPipe(ncp->ncp_EPOutPipe);
            ioreq->ios2_Req.io_Error = IOERR_ABORTED;
            ReplyMsg((struct Message *)ioreq);
            ncp->ncp_WritePending = NULL;
        }
        {
            int slot;

            for (slot = 0; slot < SMSC_RX_QUEUE; slot++) {
                if (ncp->ncp_ReadArmed[slot]) {
                    psdAbortPipe(ncp->ncp_EPInPipe[slot]);
                    psdWaitPipe(ncp->ncp_EPInPipe[slot]);
                    ncp->ncp_ReadArmed[slot] = FALSE;
                }
            }
        }
        Permit();

        if (timerPending) {
            AbortIO((struct IORequest *)timerReq);
            WaitIO((struct IORequest *)timerReq);
            timerPending = FALSE;
        }
        if (timerOpen) {
            CloseDevice((struct IORequest *)timerReq);
            timerOpen = FALSE;
        }
        if (timerReq) {
            DeleteIORequest((struct IORequest *)timerReq);
            timerReq = NULL;
        }
        if (timerPort) {
            DeleteMsgPort(timerPort);
            timerPort = NULL;
        }

        nDoEvent(ncp, S2EVENT_OFFLINE);
        nFreeEth(ncp);
    }

    AROS_USERFUNC_EXIT
}

struct NepClassEth *nAllocEth(void)
{
    struct Task *thistask;
    struct NepClassEth *ncp;
    LONG sigbit;

    thistask = FindTask(NULL);
    ncp = thistask->tc_UserData;

    ncp->ncp_Base = OpenLibrary("poseidon.library", 4);
    if (!ncp->ncp_Base) {
        Alert(AG_OpenLib);
        return (NULL);
    }

    if (!smsc_pick_interface(ncp)) {
        psdAddErrorMsg(RETURN_FAIL, (STRPTR)libname, "No LAN95xx bulk endpoint pair found");
        goto fail;
    }

    psdGetAttrs(PGA_ENDPOINT, ncp->ncp_EPOut, EA_MaxPktSize, &ncp->ncp_EPOutMaxPktSize, TAG_END);

    sigbit = AllocSignal(-1);
    if (sigbit < 0) {
        goto fail;
    }
    ncp->ncp_Unit.unit_MsgPort.mp_SigBit = (UBYTE)sigbit;

    ncp->ncp_Unit.unit_MsgPort.mp_SigTask = thistask;
    ncp->ncp_Unit.unit_MsgPort.mp_Node.ln_Type = NT_MSGPORT;
    ncp->ncp_Unit.unit_MsgPort.mp_Flags = PA_SIGNAL;

    {
        int slot;

        for (slot = 0; slot < SMSC_RX_QUEUE; slot++) {
            ncp->ncp_ReadBuffer[slot] = AllocVec(SMSC_RX_BUFFER_SIZE, MEMF_PUBLIC | MEMF_CLEAR);
            if (!ncp->ncp_ReadBuffer[slot]) {
                KPrintF("[SMSC95XX] alloc: RX buffer %ld failed\n", (LONG)slot);
                goto fail;
            }
        }
    }
    ncp->ncp_WriteBuffer[0] = AllocVec(SMSC_TX_BUFFER_SIZE, MEMF_PUBLIC | MEMF_CLEAR);
    ncp->ncp_WriteBuffer[1] = AllocVec(SMSC_TX_BUFFER_SIZE, MEMF_PUBLIC | MEMF_CLEAR);
    if (!ncp->ncp_WriteBuffer[0] || !ncp->ncp_WriteBuffer[1]) {
        KPrintF("[SMSC95XX] alloc: TX buffers failed\n");
        goto fail;
    }

    ncp->ncp_TaskMsgPort = CreateMsgPort();
    if (!ncp->ncp_TaskMsgPort) {
        goto fail;
    }

    ncp->ncp_EP0Pipe = psdAllocPipe(ncp->ncp_Device, ncp->ncp_TaskMsgPort, NULL);
    if (!ncp->ncp_EP0Pipe) {
        goto fail;
    }

    ncp->ncp_EPOutPipe = psdAllocPipe(ncp->ncp_Device, ncp->ncp_TaskMsgPort, ncp->ncp_EPOut);
    if (!ncp->ncp_EPOutPipe) {
        goto fail;
    }

    psdSetAttrs(PGA_PIPE, ncp->ncp_EPOutPipe, PPA_NoShortPackets, FALSE, PPA_NakTimeout, FALSE, PPA_NakTimeoutTime,
                5000, TAG_END);

    {
        int slot;

        for (slot = 0; slot < SMSC_RX_QUEUE; slot++) {
            ncp->ncp_EPInPipe[slot] = psdAllocPipe(ncp->ncp_Device, ncp->ncp_TaskMsgPort, ncp->ncp_EPIn);
            if (!ncp->ncp_EPInPipe[slot]) {
                KPrintF("[SMSC95XX] alloc: RX pipe %ld failed\n", (LONG)slot);
                goto fail;
            }
            psdSetAttrs(PGA_PIPE, ncp->ncp_EPInPipe[slot], PPA_NakTimeout, FALSE,
                        PPA_NakTimeoutTime, 5000, PPA_AllowRuntPackets, TRUE, TAG_END);
        }
    }

    ncp->ncp_Task = thistask;
    return (ncp);

fail:
    nFreeEth(ncp);
    return (NULL);
}

void nFreeEth(struct NepClassEth *ncp)
{
    struct IOSana2Req *ioreq;

    /* Under the lock: dev.c fails requests for a port without a task */
    ETH_LOCK(ncp);
    ncp->ncp_Unit.unit_MsgPort.mp_SigTask = NULL;
    ncp->ncp_Unit.unit_MsgPort.mp_Flags = PA_IGNORE;
    while ((ioreq = (struct IOSana2Req *)GetMsg(&ncp->ncp_Unit.unit_MsgPort))) {
        ioreq->ios2_Req.io_Error = IOERR_ABORTED;
        ReplyMsg((struct Message *)ioreq);
    }
    ETH_UNLOCK(ncp);
    if (ncp->ncp_Unit.unit_MsgPort.mp_SigBit != (UBYTE)-1) {
        FreeSignal((LONG)ncp->ncp_Unit.unit_MsgPort.mp_SigBit);
        ncp->ncp_Unit.unit_MsgPort.mp_SigBit = (UBYTE)-1;
    }

    {
        int slot;

        for (slot = 0; slot < SMSC_RX_QUEUE; slot++) {
            if (ncp->ncp_EPInPipe[slot]) {
                psdFreePipe(ncp->ncp_EPInPipe[slot]);
                ncp->ncp_EPInPipe[slot] = NULL;
            }
        }
    }
    if (ncp->ncp_EPOutPipe) {
        psdFreePipe(ncp->ncp_EPOutPipe);
        ncp->ncp_EPOutPipe = NULL;
    }
    if (ncp->ncp_EP0Pipe) {
        psdFreePipe(ncp->ncp_EP0Pipe);
        ncp->ncp_EP0Pipe = NULL;
    }

    if (ncp->ncp_TaskMsgPort) {
        DeleteMsgPort(ncp->ncp_TaskMsgPort);
        ncp->ncp_TaskMsgPort = NULL;
    }

    {
        int slot;

        for (slot = 0; slot < SMSC_RX_QUEUE; slot++) {
            if (ncp->ncp_ReadBuffer[slot]) {
                FreeVec(ncp->ncp_ReadBuffer[slot]);
                ncp->ncp_ReadBuffer[slot] = NULL;
            }
        }
    }
    if (ncp->ncp_WriteBuffer[0]) {
        FreeVec(ncp->ncp_WriteBuffer[0]);
        ncp->ncp_WriteBuffer[0] = NULL;
    }
    if (ncp->ncp_WriteBuffer[1]) {
        FreeVec(ncp->ncp_WriteBuffer[1]);
        ncp->ncp_WriteBuffer[1] = NULL;
    }

    if (ncp->ncp_Base) {
        CloseLibrary(ncp->ncp_Base);
        ncp->ncp_Base = NULL;
    }

    smsc_hw_ready(ncp);
    Forbid();
    ncp->ncp_Task = NULL;
    if (ncp->ncp_ReadySigTask) {
        Signal(ncp->ncp_ReadySigTask, 1L << ncp->ncp_ReadySignal);
    }
    Permit();
}

BOOL nInitHardware(struct NepClassEth *ncp)
{
    ULONG maclo = 0;
    ULONG machi = 0;
    UBYTE cfgmac[ETHER_ADDR_SIZE];
    BOOL configured = (ncp->ncp_StateFlags & DDF_CONFIGURED) ? TRUE : FALSE;

    if (configured)
        CopyMem(ncp->ncp_MacAddress, cfgmac, ETHER_ADDR_SIZE);

    /* A fitted EEPROM has already loaded MAC_ADDRL/H; the Pi has none. */
    if (!smsc_read_reg(ncp, SMSC_MAC_ADDRL, &maclo) && !smsc_read_reg(ncp, SMSC_MAC_ADDRH, &machi)) {
        smsc_store_mac(ncp, maclo, machi);
    }
    if (!smsc_mac_valid(ncp->ncp_ROMAddress)) {
        smsc_mac_from_dt(ncp);
    }
    smsc_seed_mac(ncp);
    /* A rebind keeps the address the stack configured */
    if (configured)
        CopyMem(cfgmac, ncp->ncp_MacAddress, ETHER_ADDR_SIZE);

    if (smsc_chip_init(ncp) != 0) {
        psdAddErrorMsg(RETURN_FAIL, (STRPTR)libname, "LAN95xx chip initialisation failed");
        return (FALSE);
    }

    KPRINTF(1, ("smsc95xx: id_rev=%08lx prod=%04lx mac=%02lx:%02lx:%02lx:%02lx:%02lx:%02lx\n", ncp->ncp_ChipID,
                (ULONG)ncp->ncp_UnitProdID, ncp->ncp_MacAddress[0], ncp->ncp_MacAddress[1], ncp->ncp_MacAddress[2],
                ncp->ncp_MacAddress[3], ncp->ncp_MacAddress[4], ncp->ncp_MacAddress[5]));

    return (TRUE);
}

void nSetOnline(struct NepClassEth *ncp)
{
    ETH_LOCK(ncp);
    ncp->ncp_StateFlags |= DDF_ONLINE;
    ncp->ncp_StateFlags &= ~DDF_OFFLINE;
    ETH_UNLOCK(ncp);

    nUpdateRXMode(ncp);

    /* RX is armed once smsc_link_poll() sees the link come up. */
    nDoEvent(ncp, S2EVENT_ONLINE);
}

/*
 * Receive filter, as in BSD smsc_iff(). dev.c's UpdateMulticastHash()
 * builds the chip's 64-bit table (top 6 bits of the BE CRC).
 */
void nUpdateRXMode(struct NepClassEth *ncp)
{
    const UBYTE *mc = ncp->ncp_MulticastArray;
    ULONG hashl;
    ULONG hashh;

    UpdateMulticastHash(ncp);

    ncp->ncp_MacCsr &= ~(SMSC_MAC_CSR_HPFILT | SMSC_MAC_CSR_MCPAS | SMSC_MAC_CSR_PRMS);
    ncp->ncp_Promisc = (ncp->ncp_OpenFlags & SANA2OPF_PROM) ? 1 : 0;
    if (ncp->ncp_Promisc) {
        ncp->ncp_MacCsr |= SMSC_MAC_CSR_MCPAS | SMSC_MAC_CSR_PRMS;
    } else {
        ncp->ncp_MacCsr |= SMSC_MAC_CSR_HPFILT;
    }

    hashl = (ULONG)mc[0] | ((ULONG)mc[1] << 8) | ((ULONG)mc[2] << 16) | ((ULONG)mc[3] << 24);
    hashh = (ULONG)mc[4] | ((ULONG)mc[5] << 8) | ((ULONG)mc[6] << 16) | ((ULONG)mc[7] << 24);

    smsc_write_reg(ncp, SMSC_HASHH, hashh);
    smsc_write_reg(ncp, SMSC_HASHL, hashl);
    smsc_write_reg(ncp, SMSC_MAC_CSR, ncp->ncp_MacCsr);

    KPRINTF(5, ("smsc95xx: MAC_CSR=%08lx hash=%08lx:%08lx\n", ncp->ncp_MacCsr, hashh, hashl));
}

void nDoEvent(struct NepClassEth *ncp, ULONG events)
{
    struct IOSana2Req *worknode;
    struct IOSana2Req *nextnode;

    ETH_LOCK(ncp);
    worknode = (struct IOSana2Req *)ncp->ncp_EventList.lh_Head;
    while ((nextnode = (struct IOSana2Req *)(((struct Node *)worknode)->ln_Succ))) {
        if (worknode->ios2_WireError & events) {
            Remove(&worknode->ios2_Req.io_Message.mn_Node);
            ReplyMsg(&worknode->ios2_Req.io_Message);
        }
        worknode = nextnode;
    }
    ETH_UNLOCK(ncp);
}

BOOL nWritePacket(struct NepClassEth *ncp, struct IOSana2Req *ioreq)
{
    struct BufMan *bufman;
    struct EtherPacketHeader *eph;
    UBYTE *buf;
    UBYTE *copydest;
    ULONG *txhdr;
    ULONG packettype;
    ULONG writelen;
    ULONG frame_len;
    ULONG total_len;
    ULONG data_end;
    BOOL israw;

    packettype = ioreq->ios2_PacketType;
    writelen = ioreq->ios2_DataLength;
    bufman = (struct BufMan *)ioreq->ios2_BufferManagement;
    israw = (ioreq->ios2_Req.io_Flags & SANA2IOF_RAW) ? TRUE : FALSE;

    if (!bufman || !bufman->bm_CopyFromBuf) {
        nDoEvent(ncp, S2EVENT_ERROR | S2EVENT_TX);
        ioreq->ios2_DataLength = 0;
        ioreq->ios2_Req.io_Error = S2ERR_BAD_ARGUMENT;
        ioreq->ios2_WireError = S2WERR_NULL_POINTER;
        ReplyMsg((struct Message *)ioreq);
        return (FALSE);
    }

    frame_len = writelen;
    if (!israw)
        frame_len += sizeof(struct EtherPacketHeader);
    if (frame_len < ETHER_MIN_LEN)
        frame_len = ETHER_MIN_LEN;

    total_len = SMSC_TX_HDR_LEN + frame_len;
    if (total_len > SMSC_TX_BUFFER_SIZE) {
        nDoEvent(ncp, S2EVENT_ERROR | S2EVENT_TX | S2EVENT_BUFF);
        ioreq->ios2_DataLength = 0;
        ioreq->ios2_Req.io_Error = S2ERR_MTU_EXCEEDED;
        ioreq->ios2_WireError = S2WERR_GENERIC_ERROR;
        ReplyMsg((struct Message *)ioreq);
        return (FALSE);
    }

    buf = ncp->ncp_WriteBuffer[ncp->ncp_WriteBufNum];

    /* Single-segment frame: TX_CTRL_0 buffer size, TX_CTRL_1 packet length. */
    txhdr = (ULONG *)buf;
    txhdr[0] = AROS_LONG2LE(SMSC_TX_CTRL_0_BUF_SIZE(frame_len) | SMSC_TX_CTRL_0_FIRST_SEG | SMSC_TX_CTRL_0_LAST_SEG);
    txhdr[1] = AROS_LONG2LE(SMSC_TX_CTRL_1_PKT_LENGTH(frame_len));

    copydest = buf + SMSC_TX_HDR_LEN;

    if (!israw) {
        UWORD cnt;
        eph = (struct EtherPacketHeader *)copydest;
        for (cnt = 0; cnt < ETHER_ADDR_SIZE; cnt++) {
            eph->eph_Dest[cnt] = ioreq->ios2_DstAddr[cnt];
            eph->eph_Src[cnt] = ncp->ncp_MacAddress[cnt];
        }
        eph->eph_Type = AROS_WORD2BE(packettype);
        copydest += sizeof(struct EtherPacketHeader);
    }

    if (callcopy(bufman->bm_CopyFromBuf, copydest, ioreq->ios2_Data, writelen) == NULL) {
        nDoEvent(ncp, S2EVENT_ERROR | S2EVENT_TX | S2EVENT_BUFF);
        ioreq->ios2_DataLength = 0;
        ioreq->ios2_Req.io_Error = S2ERR_NO_RESOURCES;
        ioreq->ios2_WireError = S2WERR_BUFF_ERROR;
        ReplyMsg((struct Message *)ioreq);
        return (FALSE);
    }

    /* Zero-pad runts to the ethernet minimum. */
    data_end = SMSC_TX_HDR_LEN + (israw ? 0 : sizeof(struct EtherPacketHeader)) + writelen;
    if (data_end < total_len) {
        memset(buf + data_end, 0, total_len - data_end);
    }

    ncp->ncp_WritePending = ioreq;
    psdSendPipe(ncp->ncp_EPOutPipe, buf, total_len);
    ncp->ncp_WriteBufNum ^= 1;

    return (TRUE);
}

/* Copy one packet into a read that is off its queue; called unlocked. */
static UWORD nReadIOReq(struct NepClassEth *ncp, struct EtherPacketHeader *eph, UWORD datasize,
                        struct IOSana2Req *ioreq, BOOL filter)
{
    struct BufMan *bufman = (struct BufMan *)ioreq->ios2_BufferManagement;
    UBYTE *copyfrom;
    UWORD cnt;
    UWORD res = 0;

    if (ioreq->ios2_Req.io_Flags & SANA2IOF_RAW) {
        /* FCS already stripped by smsc_handle_rx_buffer() */
        copyfrom = (UBYTE *)eph;
        datasize += sizeof(struct EtherPacketHeader);
    } else {
        copyfrom = (UBYTE *)(eph + 1);
    }

    ioreq->ios2_PacketType = AROS_BE2WORD(eph->eph_Type);
    for (cnt = 0; cnt < ETHER_ADDR_SIZE; cnt++) {
        ioreq->ios2_SrcAddr[cnt] = eph->eph_Src[cnt];
        ioreq->ios2_DstAddr[cnt] = eph->eph_Dest[cnt];
    }
    ioreq->ios2_DataLength = datasize;

    if (filter && bufman && bufman->bm_PacketFilter && !callfilter(bufman->bm_PacketFilter, ioreq, copyfrom)) {
        return (RXFILTERED);
    }

    if (ioreq->ios2_DstAddr[0] & 1) {
        static const UBYTE bcast[ETHER_ADDR_SIZE] = {0xff, 0xff, 0xff, 0xff, 0xff, 0xff};
        if (memcmp(bcast, ioreq->ios2_DstAddr, ETHER_ADDR_SIZE) == 0)
            ioreq->ios2_Req.io_Flags |= SANA2IOF_BCAST;
        else
            ioreq->ios2_Req.io_Flags |= SANA2IOF_MCAST;
    }

    if (!callcopy(bufman->bm_CopyToBuf, ioreq->ios2_Data, copyfrom, ioreq->ios2_DataLength)) {
        res = RXBUFERR;
        ioreq->ios2_DataLength = 0;
        ioreq->ios2_Req.io_Error = S2ERR_NO_RESOURCES;
        ioreq->ios2_WireError = S2WERR_BUFF_ERROR;
    }

    ReplyMsg((struct Message *)ioreq);
    return (res);
}

BOOL nReadPacket(struct NepClassEth *ncp, UBYTE *pktptr, ULONG pktlen)
{
    struct EtherPacketHeader *eph;
    struct BufMan *bufman;
    struct IOSana2Req *worknode, *nextnode;
    struct Sana2PacketTypeStats *stats;
    struct List readers;
    UWORD type;
    UWORD datasize;
    UWORD res;
    BOOL bufferr = FALSE;
    BOOL delivered = FALSE;

    if (pktlen < sizeof(struct EtherPacketHeader)) {
        ncp->ncp_DeviceStats.BadData++;
        return (FALSE);
    }

    ncp->ncp_DeviceStats.PacketsReceived++;
    eph = (struct EtherPacketHeader *)pktptr;
    type = AROS_BE2WORD(eph->eph_Type);
    datasize = pktlen - sizeof(struct EtherPacketHeader);

    if (pktlen > ETHER_MAX_LEN) {
        ncp->ncp_DeviceStats.BadData++;
        return (FALSE);
    }

    /* Take the first matching read of each opener off its queue. CopyToBuf
     * may block (AROSTCP's MGET takes a semaphore), so it runs unlocked. */
    NewList(&readers);
    ETH_LOCK(ncp);
    if ((stats = FindPacketTypeStats(ncp, type))) {
        stats->PacketsReceived++;
        stats->BytesReceived += datasize;
    }
    bufman = (struct BufMan *)ncp->ncp_BufManList.lh_Head;
    while (((struct Node *)bufman)->ln_Succ) {
        worknode = (struct IOSana2Req *)bufman->bm_RXQueue.lh_Head;
        while ((nextnode = (struct IOSana2Req *)(((struct Node *)worknode)->ln_Succ))) {
            if (worknode->ios2_PacketType == type || (type < ETHERPKT_SIZE && worknode->ios2_PacketType < ETHERPKT_SIZE)) {
                Remove((struct Node *)worknode);
                AddTail(&readers, (struct Node *)worknode);
                break;
            }
            worknode = nextnode;
        }
        bufman = (struct BufMan *)(((struct Node *)bufman)->ln_Succ);
    }
    ETH_UNLOCK(ncp);

    while ((worknode = (struct IOSana2Req *)RemHead(&readers))) {
        res = nReadIOReq(ncp, eph, datasize, worknode, TRUE);
        if (res & RXFILTERED) {
            /* Not for this reader: back on its queue, unless devAbortIO() came meanwhile */
            ETH_LOCK(ncp);
            if (worknode->ios2_Req.io_Error == IOERR_ABORTED)
                ReplyMsg((struct Message *)worknode);
            else
                AddHead((struct List *)&((struct BufMan *)worknode->ios2_BufferManagement)->bm_RXQueue,
                        (struct Node *)worknode);
            ETH_UNLOCK(ncp);
        } else if (res & RXBUFERR) {
            bufferr = TRUE;
        } else {
            delivered = TRUE;
        }
    }

    if (!delivered) {
        /* Every orphan read gets a copy */
        ETH_LOCK(ncp);
        while ((worknode = (struct IOSana2Req *)RemHead(&ncp->ncp_OrphanQueue)))
            AddTail(&readers, (struct Node *)worknode);
        ncp->ncp_DeviceStats.UnknownTypesReceived++;
        ETH_UNLOCK(ncp);

        while ((worknode = (struct IOSana2Req *)RemHead(&readers))) {
            if (nReadIOReq(ncp, eph, datasize, worknode, FALSE) & RXBUFERR)
                bufferr = TRUE;
            else
                delivered = TRUE;
        }
        if (!delivered) {
            ETH_LOCK(ncp);
            if ((stats = FindPacketTypeStats(ncp, type)))
                stats->PacketsDropped++;
            ETH_UNLOCK(ncp);
        }
    }

    if (bufferr)
        nDoEvent(ncp, S2EVENT_ERROR | S2EVENT_RX | S2EVENT_BUFF);
    if (!delivered)
        nDoEvent(ncp, S2EVENT_ERROR | S2EVENT_RX);

    return (delivered);
}

/*
 * One bulk-IN transfer can carry several frames (HW_CFG.MEF). Each sits
 * on a 4-byte boundary: status word, RXDOFF pad, frame including FCS.
 * Framing as in FreeBSD smsc_bulk_read_callback().
 */
static void smsc_handle_rx_buffer(struct NepClassEth *ncp, UBYTE *buf, ULONG total_len)
{
    ULONG off = 0;

    /* The chip sends a short dummy transfer after the interface comes up. */
    if (total_len < SMSC_RX_HDR_LEN + ETHER_CRC_LEN)
        return;

    while (off + SMSC_RX_HDR_LEN <= total_len) {
        ULONG rxhdr = AROS_LE2LONG(*(ULONG *)(buf + off));
        ULONG pktlen = SMSC_RX_STAT_FRM_LENGTH(rxhdr);

        off += SMSC_RX_HDR_LEN + SMSC_RX_DATA_OFFSET;
        if (off > total_len || pktlen > total_len - off) {
            ncp->ncp_DeviceStats.BadData++;
            break;
        }

        if (rxhdr & SMSC_RX_STAT_ERROR) {
            ncp->ncp_DeviceStats.BadData++;
            nDoEvent(ncp, S2EVENT_HARDWARE | S2EVENT_RX);
        } else if (pktlen >= ETHER_HDR_LEN + ETHER_CRC_LEN) {
            nReadPacket(ncp, buf + off, pktlen - ETHER_CRC_LEN);
        } else {
            ncp->ncp_DeviceStats.BadData++;
        }

        off = (off + pktlen + 3) & ~3UL;
    }
}

void nGUITaskCleanup(struct NepClassEth *ncp) { (void)ncp; }

AROS_UFH0(void, nGUITask){AROS_USERFUNC_INIT AROS_USERFUNC_EXIT}

LONG smsc_read_reg(struct NepClassEth *ncp, UWORD reg, ULONG *val)
{
    LONG ioerr;
    ULONG data = 0;

    psdPipeSetup(ncp->ncp_EP0Pipe, URTF_IN | URTF_VENDOR | URTF_DEVICE, SMSC_UR_READ_REG, 0, (ULONG)reg);

    ioerr = psdDoPipe(ncp->ncp_EP0Pipe, &data, 4);
    if (!ioerr) {
        *val = AROS_LE2LONG(data);
    } else {
        *val = 0;
    }

    return (ioerr);
}

LONG smsc_write_reg(struct NepClassEth *ncp, UWORD reg, ULONG val)
{
    ULONG data = AROS_LONG2LE(val);

    psdPipeSetup(ncp->ncp_EP0Pipe, URTF_OUT | URTF_VENDOR | URTF_DEVICE, SMSC_UR_WRITE_REG, 0, (ULONG)reg);

    return (psdDoPipe(ncp->ncp_EP0Pipe, &data, 4));
}

static ULONG smsc_mii_addr(UWORD reg)
{
    return (((ULONG)SMSC_PHY_INTERNAL << SMSC_MII_PHY_SHIFT) | ((ULONG)reg << SMSC_MII_REG_SHIFT) | SMSC_MII_BUSY);
}

LONG smsc_phy_read(struct NepClassEth *ncp, UWORD reg, UWORD *val)
{
    ULONG data = 0;

    *val = 0;
    if (!smsc_wait_reg_clear(ncp, SMSC_MII_ADDR, SMSC_MII_BUSY))
        return (-1);
    if (smsc_write_reg(ncp, SMSC_MII_ADDR, smsc_mii_addr(reg)))
        return (-1);
    if (!smsc_wait_reg_clear(ncp, SMSC_MII_ADDR, SMSC_MII_BUSY))
        return (-1);
    if (smsc_read_reg(ncp, SMSC_MII_DATA, &data))
        return (-1);

    *val = (UWORD)data;
    return (0);
}

LONG smsc_phy_write(struct NepClassEth *ncp, UWORD reg, UWORD val)
{
    if (!smsc_wait_reg_clear(ncp, SMSC_MII_ADDR, SMSC_MII_BUSY))
        return (-1);
    if (smsc_write_reg(ncp, SMSC_MII_DATA, (ULONG)val))
        return (-1);
    if (smsc_write_reg(ncp, SMSC_MII_ADDR, smsc_mii_addr(reg) | SMSC_MII_WRITE))
        return (-1);

    return (smsc_wait_reg_clear(ncp, SMSC_MII_ADDR, SMSC_MII_BUSY) ? 0 : -1);
}

static BOOL smsc_supported_device(IPTR vendid, IPTR prodid)
{
    if (vendid != SMSC_USB_VENDOR_ID) {
        return (FALSE);
    }

    switch (prodid) {
    case 0x9500: /* LAN9500 */
    case 0x9505: /* LAN9505 */
    case 0x9530: /* LAN9530 */
    case 0x9730: /* LAN9730 */
    case 0x9900: /* LAN9500 SAL10 */
    case 0x9901: /* LAN9505 SAL10 */
    case 0x9902: /* LAN9500A SAL10 */
    case 0x9903: /* LAN9505A SAL10 */
    case 0x9904: /* LAN9512/14 SAL10 */
    case 0x9905: /* LAN9500A HAL */
    case 0x9906: /* LAN9505A HAL */
    case 0x9907: /* LAN9500 ALT */
    case 0x9908: /* LAN9500A ALT */
    case 0x9909: /* LAN9512 ALT */
    case 0x9e00: /* LAN9500A */
    case 0x9e01: /* LAN9505A */
    case 0x9e08: /* LAN89530 */
    case SMSC_PRODUCT_ID_9512_14:
        return (TRUE);
    }

    return (FALSE);
}

static BOOL smsc_pick_interface(struct NepClassEth *ncp)
{
    struct List *cfgs = NULL;
    struct PsdConfig *cfg;
    struct PsdConfig *cur_cfg = NULL;

    psdGetAttrs(PGA_DEVICE, ncp->ncp_Device, DA_ConfigList, &cfgs, DA_Config, &cur_cfg, TAG_END);

    for (cfg = (struct PsdConfig *)(cfgs ? cfgs->lh_Head : NULL); cfg && cfg->pc_Node.ln_Succ;
         cfg = (struct PsdConfig *)cfg->pc_Node.ln_Succ) {
        struct List *ifs = NULL;
        struct PsdInterface *pif;

        psdGetAttrs(PGA_CONFIG, cfg, CA_InterfaceList, &ifs, TAG_END);

        for (pif = ifs ? (struct PsdInterface *)ifs->lh_Head : NULL; pif && pif->pif_Node.ln_Succ;
             pif = (struct PsdInterface *)pif->pif_Node.ln_Succ) {
            struct PsdEndpoint *in;
            struct PsdEndpoint *out;

            in = psdFindEndpoint(pif, NULL, EA_IsIn, TRUE, EA_TransferType, USEAF_BULK, TAG_END);
            out = psdFindEndpoint(pif, NULL, EA_IsIn, FALSE, EA_TransferType, USEAF_BULK, TAG_END);
            if (in && out) {
                if (cur_cfg != cfg) {
                    psdSetAttrs(PGA_DEVICE, ncp->ncp_Device, DA_Config, cfg, TAG_END);
                }
                ncp->ncp_Config = cfg;
                ncp->ncp_Interface = pif;
                ncp->ncp_EPIn = in;
                ncp->ncp_EPOut = out;
                return (TRUE);
            }
        }
    }

    return (FALSE);
}

/* Release a devOpen() that waits for the station address. */
static void smsc_hw_ready(struct NepClassEth *ncp)
{
    struct OpenWaiter *ow;

    ETH_LOCK(ncp);
    ncp->ncp_HwReady = TRUE;
    for (ow = (struct OpenWaiter *)ncp->ncp_OpenWaiters.mlh_Head; ow->ow_Node.mln_Succ;
         ow = (struct OpenWaiter *)ow->ow_Node.mln_Succ)
        Signal(ow->ow_Task, SIGF_SINGLE);
    ETH_UNLOCK(ncp);
}

static void smsc_signal_ready(struct NepClassEth *ncp)
{
    Forbid();
    if (ncp->ncp_ReadySigTask) {
        Signal(ncp->ncp_ReadySigTask, 1L << ncp->ncp_ReadySignal);
    }
    Permit();
}

static void smsc_seed_mac(struct NepClassEth *ncp)
{
    UBYTE fallback[ETHER_ADDR_SIZE] = {0x02, 0x42, 0x95, 0x00, 0x00, 0x00};

    fallback[3] = (UBYTE)(ncp->ncp_UnitVendorID & 0xff);
    fallback[4] = (UBYTE)(ncp->ncp_UnitProdID & 0xff);
    fallback[5] = (UBYTE)(ncp->ncp_UnitNo & 0xff);

    if (smsc_mac_valid(ncp->ncp_ROMAddress)) {
        if (!smsc_mac_valid(ncp->ncp_MacAddress)) {
            CopyMem(ncp->ncp_ROMAddress, ncp->ncp_MacAddress, ETHER_ADDR_SIZE);
        }
        return;
    }

    CopyMem(fallback, ncp->ncp_ROMAddress, ETHER_ADDR_SIZE);
    CopyMem(fallback, ncp->ncp_MacAddress, ETHER_ADDR_SIZE);
}

static BOOL smsc_mac_valid(const UBYTE *mac)
{
    int idx;

    if (mac[0] & 0x01) {
        return (FALSE);
    }
    for (idx = 0; idx < ETHER_ADDR_SIZE; idx++) {
        if (mac[idx] != 0) {
            return (TRUE);
        }
    }

    return (FALSE);
}

static void smsc_store_mac(struct NepClassEth *ncp, ULONG lo, ULONG hi)
{
    ncp->ncp_ROMAddress[0] = (UBYTE)(lo & 0xff);
    ncp->ncp_ROMAddress[1] = (UBYTE)((lo >> 8) & 0xff);
    ncp->ncp_ROMAddress[2] = (UBYTE)((lo >> 16) & 0xff);
    ncp->ncp_ROMAddress[3] = (UBYTE)((lo >> 24) & 0xff);
    ncp->ncp_ROMAddress[4] = (UBYTE)(hi & 0xff);
    ncp->ncp_ROMAddress[5] = (UBYTE)((hi >> 8) & 0xff);
    CopyMem(ncp->ncp_ROMAddress, ncp->ncp_MacAddress, ETHER_ADDR_SIZE);
}

/*
 * The Pi firmware puts the board MAC into the device tree node behind
 * the ethernet0 alias. Only the on-board LAN951x may take it.
 */
static void smsc_mac_from_dt(struct NepClassEth *ncp)
{
    APTR OpenFirmwareBase = OpenResource("openfirmware.resource");
    void *key;
    void *prop;

    if (!OpenFirmwareBase || ncp->ncp_UnitProdID != SMSC_PRODUCT_ID_9512_14)
        return;
    if (!(key = OF_OpenKey("/aliases")) || !(prop = OF_FindProperty(key, "ethernet0")))
        return;
    if (!(key = OF_OpenKey(OF_GetPropValue(prop))))
        return;
    /* On a Pi 4/5 ethernet0 is the SoC MAC; only take it for the on-board chip */
    prop = OF_FindProperty(key, "compatible");
    if (!prop || strcmp(OF_GetPropValue(prop), "usb424,ec00"))
        return;

    prop = OF_FindProperty(key, "local-mac-address");
    if (!prop || OF_GetPropLen(prop) != ETHER_ADDR_SIZE)
        prop = OF_FindProperty(key, "mac-address");
    if (prop && OF_GetPropLen(prop) == ETHER_ADDR_SIZE && smsc_mac_valid(OF_GetPropValue(prop)) &&
        smsc_claim_dt_mac(ncp)) {
        CopyMem(OF_GetPropValue(prop), ncp->ncp_ROMAddress, ETHER_ADDR_SIZE);
        CopyMem(ncp->ncp_ROMAddress, ncp->ncp_MacAddress, ETHER_ADDR_SIZE);
    }
}

/* Only one unit gets the board MAC; a rebind of that unit keeps it. */
static BOOL smsc_claim_dt_mac(struct NepClassEth *ncp)
{
#if defined(__AROSEXEC_SMP__)
    struct NepClassEth *owner = NULL;

    return (__atomic_compare_exchange_n(&ncp->ncp_ClsBase->nh_DTMacUnit, &owner, ncp, FALSE, __ATOMIC_ACQ_REL,
                                        __ATOMIC_ACQUIRE) ||
            owner == ncp);
#else
    /* No compare-and-swap on the 68000 */
    BOOL mine;

    Forbid();
    if (!ncp->ncp_ClsBase->nh_DTMacUnit)
        ncp->ncp_ClsBase->nh_DTMacUnit = ncp;
    mine = (ncp->ncp_ClsBase->nh_DTMacUnit == ncp);
    Permit();
    return (mine);
#endif
}

static void smsc_set_macaddr(struct NepClassEth *ncp)
{
    const UBYTE *mac = ncp->ncp_MacAddress;

    smsc_write_reg(ncp, SMSC_MAC_ADDRL,
                   ((ULONG)mac[3] << 24) | ((ULONG)mac[2] << 16) | ((ULONG)mac[1] << 8) | (ULONG)mac[0]);
    smsc_write_reg(ncp, SMSC_MAC_ADDRH, ((ULONG)mac[5] << 8) | (ULONG)mac[4]);
}

static BOOL smsc_wait_reg_clear(struct NepClassEth *ncp, UWORD reg, ULONG mask)
{
    ULONG val = 0;
    int timeout = 100;

    while (timeout-- > 0) {
        if (smsc_read_reg(ncp, reg, &val)) {
            return (FALSE);
        }
        if (!(val & mask)) {
            return (TRUE);
        }
        psdDelayMS(1);
    }

    return (FALSE);
}

/* Internal PHY: reset, advertise 10/100 + pause, autonegotiate. From FreeBSD. */
static LONG smsc_phy_init(struct NepClassEth *ncp)
{
    UWORD bmcr = BMCR_RESET;
    int ntries;

    if (smsc_phy_write(ncp, MII_BMCR, BMCR_RESET))
        return (-1);
    for (ntries = 0; ntries < 100 && (bmcr & BMCR_RESET); ntries++) {
        psdDelayMS(10);
        if (smsc_phy_read(ncp, MII_BMCR, &bmcr))
            return (-1);
    }
    if (bmcr & BMCR_RESET) {
        KPRINTF(20, ("smsc95xx: PHY reset timed out\n"));
        return (-1);
    }

    smsc_phy_write(ncp, MII_ANAR,
                   ANAR_10 | ANAR_10_FD | ANAR_TX | ANAR_TX_FD | ANAR_CSMA | ANAR_FC | ANAR_PAUSE_ASYM);

    if (smsc_phy_read(ncp, MII_BMCR, &bmcr))
        return (-1);
    return (smsc_phy_write(ncp, MII_BMCR, bmcr | BMCR_AUTOEN | BMCR_STARTNEG));
}

/* Reset and configure the chip. Sequence from BSD smsc_chip_init(). */
static LONG smsc_chip_init(struct NepClassEth *ncp)
{
    IPTR highspeed = FALSE;
    ULONG val;

    psdGetAttrs(PGA_DEVICE, ncp->ncp_Device, DA_IsHighspeed, &highspeed, TAG_END);

    smsc_write_reg(ncp, SMSC_HW_CFG, SMSC_HW_CFG_LRST);
    if (!smsc_wait_reg_clear(ncp, SMSC_HW_CFG, SMSC_HW_CFG_LRST)) {
        KPRINTF(20, ("smsc95xx: LRST never cleared\n"));
        return (-1);
    }

    smsc_write_reg(ncp, SMSC_PM_CTRL, SMSC_PM_CTRL_PHY_RST);
    if (!smsc_wait_reg_clear(ncp, SMSC_PM_CTRL, SMSC_PM_CTRL_PHY_RST)) {
        KPRINTF(20, ("smsc95xx: PHY_RST never cleared\n"));
        return (-1);
    }
    psdDelayMS(40);

    smsc_set_macaddr(ncp);

    /* BIR: NAK an empty bulk IN instead of answering with a ZLP. */
    if (smsc_read_reg(ncp, SMSC_HW_CFG, &val))
        return (-1);
    smsc_write_reg(ncp, SMSC_HW_CFG, val | SMSC_HW_CFG_BIR);

    /* Several frames per bulk-IN transfer ("turbo mode"), FreeBSD's default. */
    smsc_write_reg(ncp, SMSC_BURST_CAP, highspeed ? SMSC_BURST_CAP_HS : SMSC_BURST_CAP_FS);
    smsc_write_reg(ncp, SMSC_BULK_IN_DLY, SMSC_BULK_IN_DLY_DEFAULT);

    if (smsc_read_reg(ncp, SMSC_HW_CFG, &val))
        return (-1);
    val &= ~SMSC_HW_CFG_RXDOFF;
    val |= (SMSC_RX_DATA_OFFSET << SMSC_HW_CFG_RXDOFF_SHIFT) | SMSC_HW_CFG_MEF | SMSC_HW_CFG_BCE;
    smsc_write_reg(ncp, SMSC_HW_CFG, val);

    smsc_write_reg(ncp, SMSC_INTR_STATUS, 0xFFFFFFFFUL);

    if (smsc_read_reg(ncp, SMSC_ID_REV, &ncp->ncp_ChipID))
        return (-1);

    if (smsc_read_reg(ncp, SMSC_LED_GPIO_CFG, &val))
        val = 0;
    smsc_write_reg(ncp, SMSC_LED_GPIO_CFG,
                   val | SMSC_LED_GPIO_CFG_SPD_LED | SMSC_LED_GPIO_CFG_LNK_LED | SMSC_LED_GPIO_CFG_FDX_LED);

    smsc_write_reg(ncp, SMSC_FLOW, 0);
    smsc_write_reg(ncp, SMSC_AFC_CFG, SMSC_AFC_CFG_DEFAULT);

    if (smsc_read_reg(ncp, SMSC_MAC_CSR, &ncp->ncp_MacCsr))
        return (-1);

    smsc_write_reg(ncp, SMSC_VLAN1, ETHERTYPE_VLAN);

    /* No checksum offload: with RX COE every frame grows a 2-byte trailer. */
    if (smsc_read_reg(ncp, SMSC_COE_CTRL, &val))
        return (-1);
    smsc_write_reg(ncp, SMSC_COE_CTRL, val & ~(SMSC_COE_CTRL_TX_EN | SMSC_COE_CTRL_RX_EN));

    if (smsc_phy_init(ncp) != 0)
        return (-1);

    ncp->ncp_MacCsr |= SMSC_MAC_CSR_TXEN;
    smsc_write_reg(ncp, SMSC_MAC_CSR, ncp->ncp_MacCsr);
    smsc_write_reg(ncp, SMSC_TX_CFG, SMSC_TX_CFG_ON);

    ncp->ncp_MacCsr |= SMSC_MAC_CSR_RXEN;
    smsc_write_reg(ncp, SMSC_MAC_CSR, ncp->ncp_MacCsr);

    return (0);
}

/*
 * 1 s PHY poll. On link up, program duplex and pause into the MAC as
 * BSD smsc_miibus_statchg() does (symmetric pause only).
 */
static void smsc_link_poll(struct NepClassEth *ncp)
{
    UWORD bmsr = 0;
    BOOL up;

    /* BMSR link status latches low; the second read is current. */
    if (smsc_phy_read(ncp, MII_BMSR, &bmsr) || smsc_phy_read(ncp, MII_BMSR, &bmsr))
        return;

    up = (bmsr & BMSR_LINK) ? TRUE : FALSE;

    if (up && !ncp->ncp_LinkUp) {
        UWORD anar = 0, anlpar = 0, common;
        ULONG afc = 0, flow = 0;
        BOOL fdx;

        if (smsc_phy_read(ncp, MII_ANAR, &anar) || smsc_phy_read(ncp, MII_ANLPAR, &anlpar) ||
            smsc_read_reg(ncp, SMSC_AFC_CFG, &afc))
            return;

        common = anar & anlpar;
        fdx = (common & ANAR_TX_FD) || (!(common & ANAR_TX) && (common & ANAR_10_FD));

        if (fdx) {
            ncp->ncp_MacCsr &= ~SMSC_MAC_CSR_RCVOWN;
            ncp->ncp_MacCsr |= SMSC_MAC_CSR_FDPX;
            if (common & ANAR_FC) {
                flow = 0xFFFF0002UL;
                afc |= 0xF;
            } else {
                afc &= ~0xFUL;
            }
        } else {
            ncp->ncp_MacCsr &= ~SMSC_MAC_CSR_FDPX;
            ncp->ncp_MacCsr |= SMSC_MAC_CSR_RCVOWN;
            afc |= 0xF;
        }

        smsc_write_reg(ncp, SMSC_MAC_CSR, ncp->ncp_MacCsr);
        smsc_write_reg(ncp, SMSC_FLOW, flow);
        smsc_write_reg(ncp, SMSC_AFC_CFG, afc);

        ncp->ncp_LinkUp = 1;
        psdAddErrorMsg(RETURN_OK, (STRPTR)libname, "Link up, %ld Mbit/s %s duplex",
                       (common & (ANAR_TX | ANAR_TX_FD)) ? 100L : 10L, fdx ? "full" : "half");
        nDoEvent(ncp, S2EVENT_CONNECT);
    } else if (!up && ncp->ncp_LinkUp) {
        int slot;

        ncp->ncp_LinkUp = 0;
        KPRINTF(1, ("smsc95xx: link DOWN (BMSR=%04lx)\n", (ULONG)bmsr));

        /* Cancel in-flight RX; the task loop stops rearming while LinkUp is 0. */
        for (slot = 0; slot < SMSC_RX_QUEUE; slot++) {
            if (ncp->ncp_ReadArmed[slot]) {
                psdAbortPipe(ncp->ncp_EPInPipe[slot]);
                psdWaitPipe(ncp->ncp_EPInPipe[slot]);
                ncp->ncp_ReadArmed[slot] = FALSE;
            }
        }

        nDoEvent(ncp, S2EVENT_DISCONNECT);
    }
}
