/*
    Copyright (C) 2025-2026, The AROS Development Team. All rights reserved

    Desc: xHCI chipset driver isochronous transfer support functions
*/

#include <proto/exec.h>
#include <proto/utility.h>
#include <proto/poseidon.h>
#include <proto/oop.h>
#include <hidd/pci.h>

#include <devices/usb_hub.h>

#include "uhwcmd.h"
#include "xhciproto.h"
#include "xhci_schedule.h"

#ifdef base
#undef base
#endif
#define base (hc->hc_Device)

#define XHCI_ISO_TBC(x)     (((ULONG)(x) & 0x3) << 7)
#define XHCI_ISO_TLBPC(x)   (((ULONG)(x) & 0xF) << 16)

#if defined(AROS_USE_LOGRES)
#ifdef LogHandle
#undef LogHandle
#endif
#ifdef LogResBase
#undef LogResBase
#endif
#define LogHandle (hc->hc_LogRHandle)
#define LogResBase (base->hd_LogResBase)
#endif

static struct PTDNode *xhciNextIsoPTD(struct RTIsoNode *rtn)
{
    if(!rtn || !rtn->rtn_PTDs || !rtn->rtn_PTDCount)
        return NULL;

    for(UWORD offset = 0; offset < rtn->rtn_PTDCount; offset++) {
        UWORD idx = (rtn->rtn_NextPTD + offset) % rtn->rtn_PTDCount;
        struct PTDNode *ptd = rtn->rtn_PTDs[idx];

        if(!ptd)
            continue;

        if(!(ptd->ptd_Flags & (PTDF_ACTIVE | PTDF_BUFFER_VALID))) {
            rtn->rtn_NextPTD = (idx + 1) % rtn->rtn_PTDCount;
            return ptd;
        }
    }

    return NULL;
}

/*
 * Return the complete payload capacity of one RTISO IN service opportunity.
 * High-speed endpoints may carry up to three transactions per microframe;
 * SuperSpeed endpoints carry their companion-descriptor service payload.
 */
static ULONG xhciRTIsoServiceLength(const struct IOUsbHWReq *ioreq)
{
    ULONG length;

    if(!ioreq)
        return 0;

    length = ioreq->iouh_MaxPktSize;
    if(!length)
        return 0;

    if(ioreq->iouh_Flags & UHFF_SUPERSPEED) {
        if(ioreq->iouh_SS_BytesPerInterval)
            return ioreq->iouh_SS_BytesPerInterval;

        length *= (ULONG)(ioreq->iouh_SS_MaxBurst + 1);
        length *= (ULONG)(ioreq->iouh_SS_Mult + 1);
    } else if(ioreq->iouh_Flags & UHFF_HIGHSPEED) {
        if((ioreq->iouh_Flags & UHFF_MULTI_3) == UHFF_MULTI_3)
            length *= 3;
        else if(ioreq->iouh_Flags & UHFF_MULTI_2)
            length *= 2;
    }

    return length;
}

static void xhciFreeIsoPTD(struct PCIController *hc, struct PTDNode *ptd)
{
    if(!ptd)
        return;

    if(ptd->ptd_BounceBuffer)
        FREEPCIMEM(hc, hc->hc_PCIDriverObject, ptd->ptd_BounceBuffer);

    if(ptd->ptd_Descriptor)
        FreeMem(ptd->ptd_Descriptor, sizeof(struct pciusbXHCITRBParams));

    FreeMem(ptd, sizeof(*ptd));
}

static void xhciDeferIsoPTD(struct PCIController *hc, struct PTDNode *ptd)
{
    struct XhciHCPrivate *xhcic = xhciGetHCPrivate(hc);

    if(!xhcic || !ptd)
        return;

    ObtainSemaphore(&xhcic->xhc_DevLock);
    ptd->ptd_NextPTD = xhcic->xhc_DeferredIsoPTDs;
    xhcic->xhc_DeferredIsoPTDs = ptd;
    ReleaseSemaphore(&xhcic->xhc_DevLock);
}

void xhciReleaseDeferredIsoPTDs(struct PCIController *hc, UBYTE slot, UBYTE epid)
{
    struct XhciHCPrivate *xhcic = xhciGetHCPrivate(hc);
    struct PTDNode **link;
    struct PTDNode *ready = NULL;

    if(!xhcic || !slot)
        return;

    ObtainSemaphore(&xhcic->xhc_DevLock);
    link = &xhcic->xhc_DeferredIsoPTDs;

    while(*link) {
        struct PTDNode *scan = *link;
        BOOL match = (scan->ptd_DeferredSlot == slot) &&
                     ((epid == 0xff) || (scan->ptd_DeferredEPID == epid));

        if(match) {
            *link = scan->ptd_NextPTD;
            scan->ptd_NextPTD = ready;
            ready = scan;
        } else {
            link = &scan->ptd_NextPTD;
        }
    }

    ReleaseSemaphore(&xhcic->xhc_DevLock);

    while(ready) {
        struct PTDNode *next = ready->ptd_NextPTD;

        xhciFreeIsoPTD(hc, ready);
        ready = next;
    }
}

static void xhciDisposeIsoPTD(struct PCIController *hc, struct PTDNode *ptd)
{
    if(!ptd)
        return;

    if(ptd->ptd_BounceBuffer && ptd->ptd_DeferredSlot) {
        xhciDeferIsoPTD(hc, ptd);
        return;
    }

    xhciFreeIsoPTD(hc, ptd);
}

void xhciScheduleIsoTDs(struct PCIController *hc)
{
    struct PCIUnit *unit = hc->hc_Unit;
    struct IOUsbHWReq *ioreq, *ionext;
    UWORD devadrep;

    pciusbXHCIDebug("xHCI", DEBUGFUNCCOLOR_SET "%s()" DEBUGCOLOR_RESET" \n", __func__);

    pciusbXHCIDebug("xHCI", DEBUGCOLOR_SET "Scheduling new ISO transfers ..." DEBUGCOLOR_RESET" \n");
    ForeachNodeSafe(&hc->hc_IsoXFerQueue, ioreq, ionext) {
        devadrep = xhciDevEPKey(ioreq);

        if(unit->hu_DevBusyReq[devadrep] &&
                unit->hu_DevBusyReq[devadrep]->iouh_Req.io_Command != UHCMD_ISOXFER) {
            pciusbWarn("xHCI", "DevEP %02lx in use!\n", devadrep);
            continue;
        }

        volatile struct pcisusbXHCIRing *epring = NULL;
        struct pciusbXHCIIODevPrivate *driprivate = (struct pciusbXHCIIODevPrivate *)ioreq->iouh_DriverPrivate1;
        ULONG trbflags = 0;
        WORD queued = -1;

        if(!driprivate || !driprivate->dpDevice) {
            pciusbError("xHCI",
                        DEBUGWARNCOLOR_SET "xHCI: Missing prepared ISO transfer context for Dev=%u EP=%u" DEBUGCOLOR_RESET" \n",
                        ioreq->iouh_DevAddr, ioreq->iouh_Endpoint);
            if(ioreq->iouh_DriverPrivate2)
                ((struct PTDNode *)ioreq->iouh_DriverPrivate2)->ptd_Flags &= ~(PTDF_ACTIVE | PTDF_BUFFER_VALID | PTDF_QUEUED);
#if defined(__AROSEXEC_SMP__)
            /* the request queues are shared with other tasks and the NAK timeout soft interrupt */
            xhciUnitLock(unit);
#endif
            Remove(&ioreq->iouh_Req.io_Message.mn_Node);
#if defined(__AROSEXEC_SMP__)
            xhciUnitUnlock(unit);
#endif
            ioreq->iouh_Req.io_Error = UHIOERR_HOSTERROR;
            ReplyMsg(&ioreq->iouh_Req.io_Message);
            continue;
        }

        trbflags |= TRBF_FLAG_TRTYPE_ISOCH;
        if(ioreq->iouh_Dir == UHDIR_IN)
            trbflags |= TRBF_FLAG_ISP;

        BOOL explicit_frame = FALSE;
        struct PTDNode *ptd = (struct PTDNode *)ioreq->iouh_DriverPrivate2;
        if(ptd)
            explicit_frame = (ptd->ptd_Flags & PTDF_EXPLICIT_FRAME) != 0;
        else
            explicit_frame = (ioreq->iouh_Frame != 0);

        if(!explicit_frame)
            trbflags |= TRBF_FLAG_SIA;
        trbflags |= TRBF_FLAG_FRAMEID(ioreq->iouh_Frame);

        if(!(ioreq->iouh_Flags & UHFF_SUPERSPEED) && (ioreq->iouh_Flags & UHFF_HIGHSPEED) &&
                (ioreq->iouh_Flags & UHFF_MULTI_2) && ioreq->iouh_MaxPktSize) {
            ULONG burst = ((ioreq->iouh_Flags & UHFF_MULTI_3) == UHFF_MULTI_3) ? 3 : 2;
            ULONG packets = (ioreq->iouh_Length + ioreq->iouh_MaxPktSize - 1) / ioreq->iouh_MaxPktSize;

            if(!packets)
                packets = 1;
            trbflags |= XHCI_ISO_TBC((packets + burst - 1) / burst - 1);
            trbflags |= XHCI_ISO_TLBPC((packets - 1) % burst);
        }

#if defined(__AROSEXEC_SMP__)
        xhciUnitLock(unit);
#endif
        Remove(&ioreq->iouh_Req.io_Message.mn_Node);
#if defined(__AROSEXEC_SMP__)
        xhciUnitUnlock(unit);
#endif
        if(ptd)
            ptd->ptd_Flags &= ~PTDF_QUEUED;

        BOOL txdone = FALSE;
        driprivate->dpSTRB = (UWORD)-1;
        driprivate->dpSttTRB = (UWORD)-1;

        if(xhciActivateEndpointTransfer(hc, unit, ioreq, driprivate, devadrep, &epring)) {
            queued = xhciQueuePayloadTRBs(hc, ioreq, driprivate, epring, trbflags, TRUE);

            if(queued != -1) {
#if defined(__AROSEXEC_SMP__)
                xhciUnitLock(unit);
#endif
                AddTail(&hc->hc_PeriodicTDQueue, (struct Node *) ioreq);
#if defined(__AROSEXEC_SMP__)
                xhciUnitUnlock(unit);
#endif
                if(ptd) {
                    ptd->ptd_Flags |= PTDF_ACTIVE;
                    ptd->ptd_Flags &= ~PTDF_BUFFER_VALID;
                }
                txdone = TRUE;
            }
        }

        if(!txdone) {
            driprivate->dpSTRB = (UWORD)-1;
            driprivate->dpTxSTRB = (UWORD)-1;
            driprivate->dpTxETRB = (UWORD)-1;
            driprivate->dpSttTRB = (UWORD)-1;

            xhciUnitLock(unit);
            pciusbError("xHCI", DEBUGWARNCOLOR_SET "xHCI: Failed to submit ISO transaction" DEBUGCOLOR_RESET" \n");
            if(ptd)
                ptd->ptd_Flags |= PTDF_QUEUED;  /* restore: ioreq is back on IsoXFerQueue */
            AddHead(&hc->hc_IsoXFerQueue, (struct Node *) ioreq);
            xhciUnitUnlock(unit);
        } else {
            xhciRingDoorbell(hc, driprivate->dpDevice->dc_SlotID, driprivate->dpEPID);
        }
    }
}

WORD xhciInitIsochIO(struct PCIController *hc, struct RTIsoNode *rtn)
{
    ULONG inlen = 0;

    pciusbXHCIDebug("xHCI", DEBUGFUNCCOLOR_SET "%s()" DEBUGCOLOR_RESET" \n", __func__);

    if(!rtn->rtn_PTDs || !rtn->rtn_PTDCount)
        return UHIOERR_BADPARAMS;

    if(rtn->rtn_RTIso && (rtn->rtn_IOReq.iouh_Dir == UHDIR_IN)) {
        inlen = xhciRTIsoServiceLength(&rtn->rtn_IOReq);
        if(!inlen)
            return UHIOERR_BADPARAMS;
    }

    xhciStopIsochIO(hc, rtn);

    for(UWORD idx = 0; idx < rtn->rtn_PTDCount; idx++) {
        struct PTDNode *ptd = rtn->rtn_PTDs[idx];

        if(ptd) {
            xhciDisposeIsoPTD(hc, ptd);
            rtn->rtn_PTDs[idx] = NULL;
        }

        ptd = AllocMem(sizeof(*ptd), MEMF_CLEAR);
        if(!ptd)
            goto fail;

        ptd->ptd_Descriptor = AllocMem(sizeof(struct pciusbXHCITRBParams), MEMF_CLEAR);
        if(!ptd->ptd_Descriptor) {
            FreeMem(ptd, sizeof(*ptd));
            rtn->rtn_PTDs[idx] = NULL;
            goto fail;
        }

        CopyMem(&rtn->rtn_IOReq, &ptd->ptd_IOReq, sizeof(ptd->ptd_IOReq));
        ptd->ptd_IOReq.iouh_DriverPrivate1 = NULL;
        ptd->ptd_IOReq.iouh_DriverPrivate2 = NULL;
        ptd->ptd_IOReq.iouh_Req.io_Message.mn_Node.ln_Succ = NULL;
        ptd->ptd_IOReq.iouh_Req.io_Message.mn_Node.ln_Pred = NULL;
        ptd->ptd_RTIsoNode = rtn;

        if(inlen) {
            ptd->ptd_BounceBuffer =
                ALLOCPCIMEM(hc, hc->hc_PCIDriverObject, inlen);
            if(!ptd->ptd_BounceBuffer) {
                FreeMem(ptd->ptd_Descriptor, sizeof(struct pciusbXHCITRBParams));
                FreeMem(ptd, sizeof(*ptd));
                rtn->rtn_PTDs[idx] = NULL;
                goto fail;
            }
            ptd->ptd_BounceLength = inlen;
        }

        rtn->rtn_PTDs[idx] = ptd;
    }

    rtn->rtn_NextPTD = 0;
    rtn->rtn_BounceBuffer = NULL;

    return RC_OK;

fail:
    xhciFreeIsochIO(hc, rtn);
    return UHIOERR_OUTOFMEMORY;
}

WORD xhciQueueIsochIO(struct PCIController *hc, struct RTIsoNode *rtn)
{
    struct IOUsbHWReq *ioreq = pciusbIsoGetIOReq(rtn);
    struct PTDNode *ptd = xhciNextIsoPTD(rtn);
    struct IOUsbHWRTIso *urti = rtn->rtn_RTIso;
    ULONG interval_uf;
    ULONG interval_frames;

    pciusbXHCIDebug("xHCI", DEBUGFUNCCOLOR_SET "%s()" DEBUGCOLOR_RESET" \n", __func__);

    if(!ptd)
        return UHIOERR_NAKTIMEOUT;

    struct IOUsbHWBufferReq *bufreq = &ptd->ptd_BufferReq;
    BOOL explicit_frame;

    *bufreq = rtn->rtn_BufferReq;

    if(urti) {
        /*
         * The frame of the previous request is not this one's: unless the
         * client schedules frames itself, its request hook sees 0 and the
         * controller places the TD (Start Isoch ASAP).
         */
        if(!(rtn->rtn_Flags & RTISO_FLAG_EXPLICIT_FRAME))
            bufreq->ubr_Frame = 0;
        if(ioreq->iouh_Dir == UHDIR_IN) {
            /*
             * RTISO IN is post-receive scatter/gather. Receive one complete
             * service payload into HCD-owned storage first; the client hooks
             * consume it after the actual byte count is known.
             */
            if(!ptd->ptd_BounceBuffer || !ptd->ptd_BounceLength)
                return UHIOERR_OUTOFMEMORY;

            bufreq->ubr_Buffer = ptd->ptd_BounceBuffer;
            bufreq->ubr_Length = ptd->ptd_BounceLength;
            bufreq->ubr_Frame = 0;
            bufreq->ubr_Flags = 0;
        } else {
            if(urti->urti_OutReqHook)
                CallHookPkt(urti->urti_OutReqHook, urti, bufreq);
        }
    } else {
        bufreq->ubr_Buffer = ioreq->iouh_Data;
        bufreq->ubr_Length = ioreq->iouh_Length;
        bufreq->ubr_Frame = ioreq->iouh_Frame;
        bufreq->ubr_Flags = 0;
    }

    if(!bufreq->ubr_Length)
        bufreq->ubr_Length = ioreq->iouh_Length;

    explicit_frame = (bufreq->ubr_Frame != 0);
    if(explicit_frame) {
        rtn->rtn_Flags |= RTISO_FLAG_EXPLICIT_FRAME;
        ptd->ptd_Flags |= PTDF_EXPLICIT_FRAME;
    } else {
        rtn->rtn_Flags &= ~RTISO_FLAG_EXPLICIT_FRAME;
        ptd->ptd_Flags &= ~PTDF_EXPLICIT_FRAME;
    }

    {
        /* poseidon passes the service interval: microframes for HS/SS, frames for FS */
        ULONG interval = ioreq->iouh_Interval ? ioreq->iouh_Interval : 1;

        interval_uf = (ioreq->iouh_Flags & (UHFF_SUPERSPEED | UHFF_HIGHSPEED)) ? interval : interval * 8;
    }

    interval_frames = (interval_uf + 7) >> 3;
    if(interval_frames < 1)
        interval_frames = 1;

    if(!bufreq->ubr_Frame) {
        /*
         * xHCI needs ISO TDs queued sufficiently ahead of the service
         * interval. A single-interval lead is often too tight on VMware.
         */
        ULONG lead_uf = interval_uf * 2;
        ULONG lead_frames = (lead_uf + 7) >> 3;
        ULONG base_frame = hc->hc_FrameCounter >> 3;
        ULONG next = rtn->rtn_NextFrame ? rtn->rtn_NextFrame : (base_frame + lead_frames);
        bufreq->ubr_Frame = next;
    }
    rtn->rtn_NextFrame = bufreq->ubr_Frame + interval_frames;

    ptd->ptd_FrameIdx = bufreq->ubr_Frame;
    ptd->ptd_Flags |= PTDF_BUFFER_VALID;
    /*
     * RTISO IN keeps rtn_BufferReq as client scatter state. The staging
     * buffer is PTD-private and must not replace that state.
     */
    if(!urti || (ioreq->iouh_Dir != UHDIR_IN)) {
        rtn->rtn_BufferReq = *bufreq;
        if(urti)
            rtn->rtn_BufferReq.ubr_Buffer += bufreq->ubr_Length;
    }

    return RC_OK;
}

/*
 * Hand the oldest request xhciQueueIsochIO() has prepared to the controller.
 * Returns FALSE if there was none, or it could not be started.
 */
BOOL xhciStartIsochIO(struct PCIController *hc, struct RTIsoNode *rtn)
{
    pciusbXHCIDebug("xHCI", DEBUGFUNCCOLOR_SET "%s()" DEBUGCOLOR_RESET" \n", __func__);

    if(!rtn->rtn_PTDs || !rtn->rtn_PTDCount)
        return FALSE;

    /*
     * PTDs are handed out in rotation, so the prepared ones lie behind the
     * slot the next request will take, the oldest first. Starting them in
     * array order instead would put two requests on the ring the wrong way
     * round whenever the rotation has just wrapped.
     */
    struct PTDNode *ptd = NULL;
    for(UWORD offset = 0; offset < rtn->rtn_PTDCount; offset++) {
        UWORD idx = (rtn->rtn_NextPTD + offset) % rtn->rtn_PTDCount;
        struct PTDNode *candidate = rtn->rtn_PTDs[idx];
        if(candidate && (candidate->ptd_Flags & PTDF_BUFFER_VALID) &&
                !(candidate->ptd_Flags & PTDF_QUEUED) &&
                !(candidate->ptd_Flags & PTDF_ACTIVE)) {
            ptd = candidate;
            break;
        }
    }

    if(!ptd)
        return FALSE;

    /* Use the IOReq stored per PTD for the actual transfer. */
    struct IOUsbHWReq *ioreq = &ptd->ptd_IOReq;

    /*
     * A request hook that asks for nothing still asked: nothing is to be
     * transferred in this service interval (denebusb sends the empty packet
     * too). It goes to the controller as a zero-length TD, so the stream
     * keeps its timing and the done hook is called for it. A prepared PTD
     * that is never started would stay in front of every later request.
     */
    if(!ptd->ptd_BufferReq.ubr_Buffer)
        ptd->ptd_BufferReq.ubr_Length = 0;

    /* no data is read through the pointer of an empty TD: any address will do */
    ioreq->iouh_Data = ptd->ptd_BufferReq.ubr_Buffer ? (APTR)ptd->ptd_BufferReq.ubr_Buffer : (APTR)ptd;
    ioreq->iouh_Length = ptd->ptd_BufferReq.ubr_Length;
    ioreq->iouh_Frame = ptd->ptd_BufferReq.ubr_Frame;
    ioreq->iouh_Req.io_Command = UHCMD_ISOXFER;
    ioreq->iouh_Req.io_Error = 0;
    ioreq->iouh_Actual = 0;
    ioreq->iouh_DriverPrivate2 = ptd;

    if(!ioreq->iouh_DriverPrivate1) {
        struct pciusbXHCIIODevPrivate *driprivate = NULL;
        if(!xhciInitIOTRBTransfer(hc, ioreq, &hc->hc_IsoXFerQueue, UHCMD_ISOXFER, FALSE,
                                  hc->hc_Unit->hu_TimerReq, &driprivate))
            return FALSE;
    }

    if(ptd->ptd_BounceBuffer && ioreq->iouh_DriverPrivate1) {
        struct pciusbXHCIIODevPrivate *dp =
            (struct pciusbXHCIIODevPrivate *)ioreq->iouh_DriverPrivate1;

        if(dp->dpDevice && dp->dpDevice->dc_SlotID &&
                (dp->dpEPID < MAX_DEVENDPOINTS)) {
            ptd->ptd_DeferredSlot = dp->dpDevice->dc_SlotID;
            ptd->ptd_DeferredEPID = (UBYTE)dp->dpEPID;
        }
    }

    /* Queue it on the ISO path. */
    ptd->ptd_Flags |= PTDF_QUEUED;
#if defined(__AROSEXEC_SMP__)
    xhciUnitLock(hc->hc_Unit);
#endif
    AddTail(&hc->hc_IsoXFerQueue, (struct Node *)&ioreq->iouh_Req.io_Message.mn_Node);
#if defined(__AROSEXEC_SMP__)
    xhciUnitUnlock(hc->hc_Unit);
#endif
    xhciScheduleIsoTDs(hc);

    return TRUE;
}

/*
 * The number of requests an RT stream keeps prepared or with the controller.
 */
static UWORD xhciIsoQueueDepth(struct RTIsoNode *rtn)
{
    const struct IOUsbHWReq *ioreq = &rtn->rtn_IOReq;
    ULONG depth = 2;

    if(rtn->rtn_PTDCount < 2)
        return 1;

    /*
     * Input keeps the two it always had. A client may give every request
     * the same buffer and empty it in its done hook (usbaudio does), and
     * more transfers in flight would only be more of them landing in it.
     */
    if(ioreq->iouh_Dir == UHDIR_OUT) {
        /* poseidon passes the service interval: microframes for HS/SS, frames for FS */
        ULONG interval = ioreq->iouh_Interval ? ioreq->iouh_Interval : 1;
        ULONG service_us = (ioreq->iouh_Flags & (UHFF_HIGHSPEED | UHFF_SUPERSPEED))
                           ? interval * 125 : interval * 1000;

        depth = (XHCI_RTISO_OUT_QUEUE_USEC + service_us - 1) / service_us;
        if(depth < 2)
            depth = 2;
    }

    if(depth > rtn->rtn_PTDCount)
        depth = rtn->rtn_PTDCount;

    return (UWORD)depth;
}

/*
 * Bring an RT stream up to its queue depth: when it is started, and each
 * time one of its transfers has completed. Every request goes to the
 * controller as soon as its hook has been called, so the ring holds them in
 * the order the client was asked for them.
 * Returns the number of requests the stream then has prepared or in flight.
 */
UWORD xhciRefillIsochIO(struct PCIController *hc, struct RTIsoNode *rtn, BOOL starting)
{
    UWORD pending = 0;
    UWORD target;

    if(!rtn->rtn_PTDs || !rtn->rtn_PTDCount)
        return 0;

    /* requests that could not be started the last time come first */
    while(xhciStartIsochIO(hc, rtn))
        ;

    for(UWORD idx = 0; idx < rtn->rtn_PTDCount; idx++) {
        struct PTDNode *scan = rtn->rtn_PTDs[idx];
        if(scan && (scan->ptd_Flags & (PTDF_ACTIVE | PTDF_BUFFER_VALID)))
            pending++;
    }

    target = xhciIsoQueueDepth(rtn);

    /*
     * A stream is started with interrupts disabled, and a request hook may
     * rely on a soft interrupt it Causes: usbaudio's mixes the block its
     * next requests are served from. That cannot run before Enable(), so
     * what is prepared here is filled from whatever the client's buffer held
     * before. Start with the two requests there always were; the first
     * completion fills the queue, from the event ring task.
     */
    if(starting && (target > 2))
        target = 2;

    while(pending < target) {
        if(xhciQueueIsochIO(hc, rtn) != RC_OK)
            break;
        pending++;
        if(!xhciStartIsochIO(hc, rtn))
            break;
    }

    return pending;
}

void xhciStopIsochIO(struct PCIController *hc, struct RTIsoNode *rtn)
{
    pciusbXHCIDebug("xHCI", DEBUGFUNCCOLOR_SET "%s()" DEBUGCOLOR_RESET" \n", __func__);

    if(!rtn->rtn_PTDs || !rtn->rtn_PTDCount)
        return;

    xhciUnitLock(hc->hc_Unit);
    for(UWORD idx = 0; idx < rtn->rtn_PTDCount; idx++) {
        struct PTDNode *ptd = rtn->rtn_PTDs[idx];

        if(ptd && ptd->ptd_IOReq.iouh_DriverPrivate1) {
            struct pciusbXHCIIODevPrivate *dp =
                (struct pciusbXHCIIODevPrivate *)ptd->ptd_IOReq.iouh_DriverPrivate1;

            if(ptd->ptd_BounceBuffer && dp->dpDevice &&
                    dp->dpDevice->dc_SlotID && (dp->dpEPID < MAX_DEVENDPOINTS)) {
                ptd->ptd_DeferredSlot = dp->dpDevice->dc_SlotID;
                ptd->ptd_DeferredEPID = (UBYTE)dp->dpEPID;
            }

            xhciFreePeriodicContext(hc, hc->hc_Unit, &ptd->ptd_IOReq);
        }
    }
    for(UWORD idx = 0; idx < rtn->rtn_PTDCount; idx++) {
        struct PTDNode *ptd = rtn->rtn_PTDs[idx];
        if(ptd)
            ptd->ptd_Flags &= ~(PTDF_ACTIVE | PTDF_BUFFER_VALID);
    }
    xhciUnitUnlock(hc->hc_Unit);

    if(rtn->rtn_BounceBuffer && rtn->rtn_BounceBuffer != rtn->rtn_BufferReq.ubr_Buffer) {
        usbReleaseBuffer(rtn->rtn_BounceBuffer, rtn->rtn_BufferReq.ubr_Buffer,
                         rtn->rtn_BufferReq.ubr_Length, rtn->rtn_IOReq.iouh_Dir);
        rtn->rtn_BounceBuffer = NULL;
    }
}

void xhciFreeIsochIO(struct PCIController *hc, struct RTIsoNode *rtn)
{
    pciusbXHCIDebug("xHCI", DEBUGFUNCCOLOR_SET "%s()" DEBUGCOLOR_RESET" \n", __func__);

    xhciStopIsochIO(hc, rtn);

    if(!rtn->rtn_PTDs || !rtn->rtn_PTDCount)
        return;

    for(UWORD idx = 0; idx < rtn->rtn_PTDCount; idx++) {
        struct PTDNode *ptd = rtn->rtn_PTDs[idx];
        if(ptd) {
            xhciDisposeIsoPTD(hc, ptd);
            rtn->rtn_PTDs[idx] = NULL;
        }
    }
}
