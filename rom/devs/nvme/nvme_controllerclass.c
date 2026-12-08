/*
    Copyright (C) 2020-2026, The AROS Development Team. All rights reserved.
*/

#include <proto/exec.h>
/* We want all other bases obtained from our base */
#define __NOLIBBASE__
#include <proto/kernel.h>
#include <proto/utility.h>
#include <proto/alib.h>

#include <hidd/hidd.h>
#include <hidd/pci.h>
#include <hardware/pci.h>
#include <hidd/nvme.h>
#include <hidd/storage.h>

#include <oop/oop.h>
#include <utility/tagitem.h>

#include <stdio.h>
#include <string.h>

#include LC_LIBDEFS_FILE

#include "nvme_debug.h"
#include "nvme_intern.h"
#include "nvme_timer.h"
#include "nvme_hw.h"
#include "nvme_queue.h"
#include "nvme_queue_admin.h"

#ifndef PAGESHIFT
#define PAGESHIFT 12
#endif

#if defined(DEBUG) && (DEBUG > 0)
#define DIRQ(x) x
#else
#define DIRQ(x)
#endif

extern const char GM_UNIQUENAME(LibName)[];

/*
    By rights, we should disable the nvme controller completly on shutdown
    but doing so causes problems (we need to wait for the irq, which lets other things run)
    and crashes the shutdown process eventually.
*/
//#define DISABLE_CONTROLLER_ONSHUTDOWN

/*
    NVME_AdminIntCode:
        handle incomming completion event interrupts
        for the controllers Admin queue.
*/
static AROS_INTH1(NVME_AdminIntCode, struct nvme_queue *, nvmeq)
{
    AROS_INTFUNC_INIT

    device_t dev = nvmeq->dev;
    ULONG q;

    D(bug ("[NVME:Controller] %s(0x%p)\n", __func__, nvmeq);)

    int processed = nvme_process_cq(nvmeq);

    /*
     * Every queue shares the pin, and the controller holds it asserted
     * until they are all drained. A completion left behind keeps the
     * line down with no further edge to report it, so the io queues are
     * swept here too rather than waiting for an interrupt that cannot
     * arrive. Harmless when they signal by message instead - a queue
     * with nothing in it costs a read of its phase bit.
     */
    if (dev && dev->dev_Queues)
    {
        for (q = 1; q <= dev->queuecnt; q++)
        {
            if (dev->dev_Queues[q])
                processed += nvme_process_cq(dev->dev_Queues[q]);
        }
    }

    D(bug ("[NVME:Controller] %s: finished\n", __func__);)

    /* Claim the interrupt only if it was ours - the io queues share
       the line when the device signals with a pin */
    return (processed != 0);

    AROS_INTFUNC_EXIT
}

/*
 * Power is about to go, or the machine to be reset: send the normal shutdown
 * notification and wait for the controller to report it complete. Only then
 * has it finished its work and written its volatile write cache to the
 * medium. Disabling it does not ask for that, and power lost while the drive
 * is still programming its flash leaves whole pages of it unreadable. The
 * wait polls the status register - no timer, so it also works when the
 * shutdown runs in supervisor mode - and is bounded, so a controller that
 * never answers cannot hold up the rest of the shutdown.
 */
#define NVME_CC_SHN_MASK        (3 << 14)
#define NVME_CSTS_SHST_MASK     (3 << 2)
#define NVME_SHUTDOWN_POLLS     4000000

static void nvme_shutdown_notify(device_t dev)
{
    ULONG polls, csts = 0;

    dev->ctrl_config = (dev->ctrl_config & ~NVME_CC_SHN_MASK) | NVME_CC_SHN_NORMAL;
    dev->dev_nvmeregbase->cc = dev->ctrl_config;

    for (polls = 0; polls < NVME_SHUTDOWN_POLLS; polls++)
    {
        csts = dev->dev_nvmeregbase->csts;
        if (csts == (ULONG)~0 || (csts & NVME_CSTS_SHST_MASK) == NVME_CSTS_SHST_CMPLT)
            break;
    }
    if (csts == (ULONG)~0 || (csts & NVME_CSTS_SHST_MASK) != NVME_CSTS_SHST_CMPLT)
        bug("[NVME:Controller] shutdown notification not completed (csts %08x)\n", csts);
    DIRQ(bug("[NVME:Controller] shutdown notification: csts %08x after %u polls\n", csts, polls);)
}

static AROS_INTH1(NVME_ResetHandler, device_t, dev)
{
    AROS_INTFUNC_INIT

    struct completionevent_handler cehandle;
    struct nvme_command c;
    UWORD qIRQ;

    DIRQ(bug ("[NVME:Controller] %s(0x%p)\n", __func__, dev);)

    /* A registered reset callback may outlive controller cleanup. Quiesced
       controllers have no queues; quarantined controllers retain their DMA
       storage but no longer deliver completions. Neither needs another reset
       sequence, including the optional admin-command shutdown below. */
    if (dev->dev_Quiesced || dev->dev_Quarantined ||
        !dev->dev_Queues || !dev->dev_Queues[0])
        return TRUE;

    nvme_shutdown_notify(dev);

    memset(&c, 0, sizeof(c));
    memset(&cehandle, 0, sizeof(cehandle));
    nvme_dma_init(&cehandle);

    cehandle.ceh_Task = FindTask(NULL);
    cehandle.ceh_SigSet = SIGF_SINGLE;

    qIRQ = dev->dev_Queues[0]->q_irq;

    DIRQ(bug ("[NVME:Controller] %s: disabling io queue interrupts\n", __func__);)
    dev->ctrl_config &= ~(NVME_CC_IOSQES | NVME_CC_IOCQES);
    dev->dev_nvmeregbase->cc = dev->ctrl_config;
#if defined(DISABLE_CONTROLLER_ONSHUTDOWN)
    DIRQ(bug ("[NVME:Controller] %s: deleting submission queue\n", __func__);)
    c.delete_queue.op.opcode = nvme_admin_delete_sq;
    c.delete_queue.qid = AROS_WORD2LE(1);
    if (nvme_submit_admincmd(dev, &c, &cehandle) == 0) {
        Wait(cehandle.ceh_SigSet);
    } else {
        cehandle.ceh_Status = 1;
    }
    if (!cehandle.ceh_Status) {
        DIRQ(bug ("[NVME:Controller] %s: deleting completion queue\n", __func__);)
        c.delete_queue.op.opcode = nvme_admin_delete_cq;
        c.delete_queue.qid = AROS_WORD2LE(1);
        if (nvme_submit_admincmd(dev, &c, &cehandle) == 0) {
            Wait(cehandle.ceh_SigSet);
        } else {
            cehandle.ceh_Status = 1;
        }
    }
#endif
    DIRQ(bug ("[NVME:Controller] %s: disabling controller interrupts\n", __func__);)
    dev->ctrl_config &= ~(NVME_CC_ENABLE | NVME_CC_CSS_NVM);
    dev->ctrl_config &= ~(NVME_CC_ARB_RR | NVME_CC_SHN_NONE);
    dev->dev_nvmeregbase->cc = dev->ctrl_config;

#if defined(DISABLE_CONTROLLER_ONSHUTDOWN)
    if (!cehandle.ceh_Status) {
        c.features.op.opcode = nvme_admin_set_features;
        c.features.fid = AROS_LONG2LE(NVME_FEAT_NUM_QUEUES);
        c.features.dword11 = 0;
#if defined(USE_MSI)
        DIRQ(bug ("[NVME:Controller] %s: disabling nvme MSI capability, and\n", __func__);)
#endif
        DIRQ(bug ("[NVME:Controller] %s: setting queue count to 0\n", __func__);)
        if (nvme_submit_admincmd(dev, &c, &cehandle) == 0) {
            Wait(cehandle.ceh_SigSet);
        } else {
            cehandle.ceh_Status = 1;
        }
        if (!cehandle.ceh_Status) {
            DIRQ(bug ("[NVME:Controller] %s: Controller ready for shutdown\n", __func__);)
        }
    }
#endif
#if defined(USE_MSI)
    struct NVMEBase *NVMEBase = dev->dev_NVMEBase;
    IPTR PCIIntLine = 0;
    OOP_GetAttr(dev->dev_Object, aHidd_PCIDevice_INTLine, &PCIIntLine);
    if (PCIIntLine != qIRQ) {
        DIRQ(bug ("[NVME:Controller] %s: disabling MSI interrupts\n", __func__);)
        HIDD_PCIDevice_ReleaseVectors(dev->dev_Object);
    }
#endif

    DIRQ(bug ("[NVME:Controller] %s: finished (staus = %08x)\n", __func__, cehandle.ceh_Status);)

    return (cehandle.ceh_Status == 0);

    AROS_INTFUNC_EXIT
}

/*
 * CC.EN and CSTS.RDY are the two halves of a handshake. The controller
 * acts on the enable bit once and moves RDY to match when it has
 * finished; until then it is still using the admin queue registers, so
 * they must not be written, and no command may be submitted. CAP.TO
 * gives the deadline, in 500ms units.
 */
static BOOL nvme_wait_ready(device_t dev, struct IORequest *tmr, UQUAD cap, ULONG want)
{
    ULONG slices = NVME_CAP_TIMEOUT(cap) * 5;   /* 100ms each */
    ULONG csts = 0;

    if (slices < 5)
        slices = 5;

    for (;;)
    {
        csts = dev->dev_nvmeregbase->csts;

        if (csts == (ULONG)~0)
        {
            bug("[NVME:Controller] %s: controller stopped responding\n", __func__);
            return FALSE;
        }
        if (!want && !(csts & NVME_CSTS_RDY))
            return TRUE;
        if (want && (csts & NVME_CSTS_CFS)) {
            bug("[NVME:Controller] %s: controller reports fatal status\n", __func__);
            return FALSE;
        }

        if ((csts & NVME_CSTS_RDY) == want)
            return TRUE;

        if (slices-- == 0)
            break;

        nvme_WaitTO(tmr, 0, 100000, 0);
    }

    bug("[NVME:Controller] %s: timed out waiting for CSTS.RDY = %u (csts %08x)\n",
        __func__, want, csts);

    return FALSE;
}

/*
 * INTMS and INTMC only mean anything while the controller signals with
 * its pin or with plain MSI. Once MSI-X is enabled they must be left
 * alone - the result of touching them is undefined - and it can already
 * be enabled before we have asked for any vectors: a previous owner may
 * have left it on, and a bus with no interrupt pins to offer (a device
 * behind an Intel VMD, say) turns it on to give us an interrupt at all.
 */
static BOOL nvme_msix_enabled(device_t dev)
{
    struct NVMEBase *NVMEBase = dev->dev_NVMEBase;
    IPTR capmsix = 0;

    OOP_GetAttr(dev->dev_Object, aHidd_PCIDevice_CapabilityMSIX, &capmsix);
    if (!capmsix)
        return FALSE;

    return (HIDD_PCIDevice_ReadConfigWord(dev->dev_Object,
                capmsix + PCIMSIX_FLAGS) & PCIMSIXF_ENABLE) != 0;
}

/* Failure rollback is only called before any unit is published. If the
   controller will not acknowledge disable, retain its DMA allocations. */
BOOL nvme_quiesce(device_t dev, struct IORequest *tmr)
{
    struct NVMEBase *NVMEBase = dev->dev_NVMEBase;
    ULONG q;
    BOOL stopped;

    if (dev->dev_Quiesced || dev->dev_Quarantined)
        return dev->dev_Quiesced;
    if (!tmr || !dev->dev_nvmeregbase)
        return FALSE;
    if (!nvme_msix_enabled(dev))
        dev->dev_nvmeregbase->intms = ~0;
    dev->dev_nvmeregbase->cc &= ~NVME_CC_ENABLE;
    stopped = nvme_wait_ready(dev, tmr, dev->dev_nvmeregbase->cap, 0);
    if (!stopped) {
        struct TagItem disableMaster[] = {
            {aHidd_PCIDevice_isMaster, FALSE}, {TAG_DONE, 0}
        };
        OOP_SetAttrs(dev->dev_Object, disableMaster);
        /* Also suppress a stuck shared INTx line at the PCI function. */
        HIDD_PCIDevice_WriteConfigWord(dev->dev_Object, PCICS_COMMAND,
            HIDD_PCIDevice_ReadConfigWord(dev->dev_Object, PCICS_COMMAND) | (1U << 10));
    }
    if (dev->dev_Queues) {
        for (q = 0; q <= KrnGetCPUCount(); q++) {
            struct nvme_queue *queue = dev->dev_Queues[q];
            if (!queue)
                continue;
            nvme_stop_completions(queue, tmr);
            if (stopped && queue->q_irq_registered == 1)
                HIDD_PCIDriver_RemoveInterrupt(dev->dev_PCIDriverObject,
                    dev->dev_Object, &queue->q_IntHandler);
            else if (stopped && queue->q_irq_registered == 2)
                RemIntServer(INTB_KERNEL + queue->q_irq, &queue->q_IntHandler);
            if (stopped)
                queue->q_irq_registered = 0;
            nvme_stop_iotask(queue);
            /* No callback can now touch a caller's stack, even if DMA
               memory must remain quarantined after a failed disable. */
            memset(queue->cehandlers, 0, queue->q_depth * sizeof(*queue->cehandlers));
            memset(queue->cehooks, 0, queue->q_depth * sizeof(*queue->cehooks));
        }
    }
    if (stopped && dev->dev_VectorsOwned) {
        HIDD_PCIDevice_ReleaseVectors(dev->dev_Object);
        dev->dev_VectorsOwned = FALSE;
    }
    dev->dev_Quiesced = stopped;
    dev->dev_Quarantined = !stopped;
    if (!stopped)
        bug("[NVME] controller did not stop; retaining DMA allocations\n");
    return stopped;
}

void nvme_release_queues(device_t dev)
{
    struct NVMEBase *NVMEBase = dev->dev_NVMEBase;
    ULONG q;
    if (!dev->dev_Quiesced || !dev->dev_Queues)
        return;
    for (q = 0; q <= KrnGetCPUCount(); q++) {
        nvme_free_queue(dev->dev_Queues[q]);
        dev->dev_Queues[q] = NULL;
    }
    FreeMem(dev->dev_Queues, sizeof(APTR) * (KrnGetCPUCount() + 1));
    dev->dev_Queues = NULL;
    dev->queuecnt = 0;
}

/* Controller class methods */
OOP_Object *NVME__Root__New(OOP_Class *cl, OOP_Object *o, struct pRoot_New *msg)
{
    struct NVMEBase *NVMEBase = (struct NVMEBase *)cl->UserData;
    device_t dev = (device_t)GetTagData(aHidd_DriverData, 0, msg->attrList);
    struct IORequest *nvmeTimer = nvme_OpenTimer(NVMEBase);
    OOP_Object *nvmeController;

    if (!nvmeTimer) {
        D(bug ("[NVME:Controller] %s: Failed to open time device\n", __func__);)
        return NULL;
    }

    nvmeController = (OOP_Object *)OOP_DoSuperMethod(cl, o, (OOP_Msg)msg);
    if (nvmeController) {
        struct TagItem pciActivateBusmaster[] = {
            { aHidd_PCIDevice_isMaster, TRUE },
            { TAG_DONE, 0UL },
        };
        struct nvme_Controller *data = OOP_INST_DATA(cl, nvmeController);
        struct nvme_queue *nvmeq;

        D(bug ("[NVME:Controller] %s: New Controller Obj @ %p\n", __func__, nvmeController);)

        /*register the controller in nvme.device */
        D(
            bug ("[NVME:Controller] %s:     Controller Entry @ 0x%p\n", __func__, data);
            bug ("[NVME:Controller] %s:     Controller Data @ 0x%p\n", __func__, dev);
        )

        data->ac_Class = cl;
        data->ac_Object = nvmeController;
        if ((data->ac_dev = dev) != NULL) {
            IPTR barsize = 0;

            dev->dev_Controller = nvmeController;
            OOP_GetAttr(dev->dev_Object, aHidd_PCIDevice_Base0, (IPTR *)&dev->dev_nvmeregbase);
            OOP_GetAttr(dev->dev_Object, aHidd_PCIDevice_Size0, &barsize);

            D(bug ("[NVME:Controller] %s:     NVME RegBase @ 0x%p\n", __func__, dev->dev_nvmeregbase);)
            if (!dev->dev_nvmeregbase) {
                /* BAR0 unassigned (no firmware PCI resource allocation) */
                bug("[NVME:Controller] %s: BAR0 not mapped, ignoring controller\n", __func__);
                nvme_CloseTimer(nvmeTimer);
                return NULL;
            }

            /* The BAR holds a bus address, and one outside the identity
               mapped window has no CPU mapping - let the driver do both. */
            dev->dev_nvmeregbase = (volatile struct nvme_registers *)
                HIDD_PCIDriver_MapPCI(dev->dev_PCIDriverObject,
                                      (APTR)dev->dev_nvmeregbase, (ULONG)barsize);
            if (!dev->dev_nvmeregbase) {
                bug("[NVME:Controller] %s: failed to map BAR0, ignoring controller\n", __func__);
                nvme_CloseTimer(nvmeTimer);
                return NULL;
            }
            D(bug ("[NVME:Controller] %s:     mapped @ 0x%p (%u bytes)\n", __func__, dev->dev_nvmeregbase, barsize);)

            dev->dbs = ((void volatile *)dev->dev_nvmeregbase) + 4096;

            dev->dev_Queues = AllocMem(sizeof(APTR) * (KrnGetCPUCount() + 1), MEMF_CLEAR);
            if (!dev->dev_Queues) {
                // TODO: dispose the controller object
                nvme_CloseTimer(nvmeTimer);
                return NULL;
            }

            D(bug ("[NVME:Controller] %s:     dbs @ 0x%p\n", __func__, dev->dbs);)
            dev->dev_Queues[0] = nvme_alloc_queue(dev, 0, 64, 0);
            D(bug ("[NVME:Controller] %s:     admin queue @ 0x%p\n", __func__, dev->dev_Queues[0]);)
            if (dev->dev_Queues[0]) {
                unsigned long timeout, cmdno;
                APTR buffer;
                UQUAD cap;
                ULONG sigs, aqa;

                aqa = dev->dev_Queues[0]->q_depth - 1;
                aqa |= aqa << 16;

                /* parse capabilities ... */
                cap = dev->dev_nvmeregbase->cap;

                dev->db_stride = NVME_CAP_STRIDE(cap);
                D(bug ("[NVME:Controller] %s:     doorbell stride = %u\n", __func__, dev->db_stride);)

                dev->pageshift = MIN(MAX(((cap >> 48) & 0xf) + 12, PAGESHIFT),
                                     ((cap >> 52) & 0xf) + 12);
                dev->pagesize = 1UL << (dev->pageshift);
                D(bug ("[NVME:Controller] %s: using pagesize %u (%u shift)\n", __func__, dev->pagesize, dev->pageshift);)

                dev->ctrl_config = NVME_CC_ENABLE | NVME_CC_CSS_NVM;
                dev->ctrl_config |= NVME_CC_ARB_RR | NVME_CC_SHN_NONE;
                dev->ctrl_config |= NVME_CC_IOSQES | NVME_CC_IOCQES;
                dev->ctrl_config |= (dev->pageshift - 12) << NVME_CC_MPS_SHIFT;

                /*
                 * Take the controller down before touching the admin queue
                 * registers. Whoever ran it before us may well have left it
                 * enabled, and its queue base can only be moved while it is
                 * idle. Disabling also discards any completion the previous
                 * owner never collected - one of those left behind keeps the
                 * interrupt asserted, with nothing we can do to answer it.
                 *
                 * Mask at the controller as well, so the line stays quiet
                 * until there is a handler able to service it.
                 */
                if (!nvme_msix_enabled(dev))
                    dev->dev_nvmeregbase->intms = ~0;
                dev->dev_nvmeregbase->cc = 0;
                if (!nvme_wait_ready(dev, nvmeTimer, cap, 0))
                    goto resetfailed;

                dev->dev_nvmeregbase->aqa = aqa;
                dev->dev_nvmeregbase->asq = dev->dev_Queues[0]->sq_dma;
                dev->dev_nvmeregbase->acq = dev->dev_Queues[0]->cq_dma;

                dev->dev_nvmeregbase->cc = dev->ctrl_config;
                if (!nvme_wait_ready(dev, nvmeTimer, cap, NVME_CSTS_RDY))
                {
resetfailed:
                    nvme_quiesce(dev, nvmeTimer);
                    nvme_release_queues(dev);
                    // TODO: dispose the controller object
                    nvme_CloseTimer(nvmeTimer);
                    return NULL;
                }

                OOP_SetAttrs(dev->dev_Object, (struct TagItem *) pciActivateBusmaster);
                /*
                 * Add the initial admin queue interrupt.
                 * Use the devices IRQ.
                 */
                dev->dev_Queues[0]->q_IntHandler.is_Node.ln_Name = "NVME Controller Interrupt";
                dev->dev_Queues[0]->q_IntHandler.is_Node.ln_Pri = 5;
                dev->dev_Queues[0]->q_IntHandler.is_Code = (VOID_FUNC) NVME_AdminIntCode;
                dev->dev_Queues[0]->q_IntHandler.is_Data = dev->dev_Queues[0];
                if (!HIDD_PCIDriver_AddInterrupt(dev->dev_PCIDriverObject, dev->dev_Object, &dev->dev_Queues[0]->q_IntHandler)) {
                    bug("[NVME:Controller] %s: ERROR - failed to add PCI interrupt handler!\n", __func__);
                    nvme_quiesce(dev, nvmeTimer);
                    nvme_release_queues(dev);
                    // TODO: dispose the controller object
                    nvme_CloseTimer(nvmeTimer);
                    return NULL;
                }

                dev->dev_Queues[0]->q_irq_registered = 1;

                /*
                 * There is someone to answer the line now - let it speak.
                 * Adding the handler may itself have switched the device
                 * to MSI-X, in which case there is no mask to lift.
                 */
                if (!nvme_msix_enabled(dev))
                    dev->dev_nvmeregbase->intmc = ~0;

                /*
                 * Nothing to retire here: the controller was taken down
                 * and brought back up above, which drops any assertion a
                 * previous owner left behind.
                 *
                 * Do not ring the head doorbell "just in case" either. It
                 * is not the no-op it looks like: a controller that counts
                 * outstanding completions treats a head write that equals
                 * the tail as one completion acknowledged, so an unmatched
                 * one drives that count below zero and it then never
                 * deasserts its (level) INTx again. The result is an
                 * interrupt storm that starves the machine from the first
                 * admin command onwards.
                 */

                buffer = HIDD_PCIDriver_AllocPCIMem(dev->dev_PCIDriverObject, 8192);
                if (buffer) {
                    struct nvme_id_ctrl *ctrl = (struct nvme_id_ctrl *)buffer;
                    struct completionevent_handler cehandle;
                    struct nvme_command c;
                    ULONG sglcap;

                    memset(&cehandle, 0, sizeof(cehandle));
                    nvme_dma_init(&cehandle);
                    cehandle.ceh_Task = FindTask(NULL);
                    cehandle.ceh_SigSet = SIGF_SINGLE;

                    memset(&c, 0, sizeof(c));
                    c.identify.op.opcode = nvme_admin_identify;
                    c.identify.nsid = 0;
                    c.identify.prp1 = AROS_QUAD2LE((UQUAD)(IPTR)HIDD_PCIDriver_CPUtoPCI(dev->dev_PCIDriverObject, buffer));
                    c.identify.cns = 1;

                    D(bug ("[NVME:Controller] %s: sending nvme_admin_identify\n", __func__);)
                    sigs = nvme_exec_admincmd(dev, nvmeTimer, &c, &cehandle) ? cehandle.ceh_SigSet : 0;
                    if ((sigs & cehandle.ceh_SigSet) && (!cehandle.ceh_Status)) {
                        D(bug ("[NVME:Controller] %s:     Model '%s'\n", __func__, ctrl->mn);)
                        D(bug ("[NVME:Controller] %s:     Serial '%s'\n", __func__, ctrl->sn);)
                        D(bug ("[NVME:Controller] %s:     F/W '%s'\n", __func__, ctrl->fr);)
                        D(bug ("[NVME:Controller] %s:        %u namespace(s)\n", __func__, ctrl->nn);)

                        D(bug ("[NVME:Controller] %s: mdts = %u\n", __func__, ctrl->mdts);)
                        dev->dev_mdts = ctrl->mdts;
                        /*
                         * MDTS is a power of two in units of the minimum memory
                         * page size (CAP.MPSMIN). A value of 0 means the controller
                         * places no limit on the transfer size.
                         */
                        if ((ctrl->mdts == 0) || ((ctrl->mdts + dev->pageshift) >= 32))
                            dev->dev_MaxXfer = 0;
                        else
                            dev->dev_MaxXfer = 1UL << (ctrl->mdts + dev->pageshift);

                        CopyMem(((UBYTE *)ctrl) + NVME_ID_CTRL_SGLS_OFFSET, &sglcap, sizeof(sglcap));
                        sglcap = AROS_LE2LONG(sglcap);

                        if (sglcap & NVME_ID_CTRL_SGLS_IO_COMMANDS) {
                            dev->dev_Features |= NVME_DEVF_SGL_SUPPORTED;
                            D(bug ("[NVME:Controller] %s: SGL support advertised  (0x%08lx)\n", __func__, sglcap);)
                        } else
                            dev->dev_Features &= ~NVME_DEVF_SGL_SUPPORTED;

                        struct TagItem attrs[] = {
                            {aHidd_Name,                (IPTR)GM_UNIQUENAME(LibName)                    },
                            {aHidd_HardwareName,        0                                               },
#define BUS_TAG_HARDWARENAME 1
                            {aHidd_Producer,            GetTagData(aHidd_Producer, 0, msg->attrList)    },
                            {aHidd_Product,             GetTagData(aHidd_Product, 0, msg->attrList)     },
                            {aHidd_DriverData,          (IPTR)dev                                       },
                            {aHidd_Bus_MaxUnits,        AROS_LE2LONG(ctrl->nn)                                        },
                            {aHidd_StorageUnit_Model,   (IPTR)ctrl->mn                                  },
                            {aHidd_StorageUnit_Serial,  (IPTR)ctrl->sn                                  },
                            {aHidd_StorageUnit_Revision,(IPTR)ctrl->fr                                  },
                            {TAG_DONE,                  0                                               }
                        };
                        attrs[BUS_TAG_HARDWARENAME].ti_Data = (IPTR)dev->dev_BusName;
                        sprintf((char *)attrs[BUS_TAG_HARDWARENAME].ti_Data, "NVME %u.%u Device Bus", (dev->dev_nvmeregbase->vs >> 16) & 0xFFFF, dev->dev_nvmeregbase->vs & 0xFFFF);

                        if (HW_AddDriver(dev->dev_Controller, NVMEBase->busClass, attrs)) {
                        /* Install reset callback */
                        data->ac_ResetHandler.is_Node.ln_Pri = SD_PRI_DOS - 1;
                        data->ac_ResetHandler.is_Node.ln_Name = ((struct Node *)dev->dev_Controller)->ln_Name;
                        data->ac_ResetHandler.is_Code         = (VOID_FUNC)NVME_ResetHandler;
                        data->ac_ResetHandler.is_Data         = dev;
                        AddResetCallback(&data->ac_ResetHandler);


                        } else {
                            nvme_quiesce(dev, nvmeTimer);
                            nvme_release_queues(dev);
                            data = NULL;
                        }
                    } else {
                        bug("[NVME:Controller] %s: ERROR - failed to query controller identity!\n", __func__);
                        {
                            /*
                             * Separate "the controller never ran the
                             * command" from "it did, and we missed the
                             * interrupt": a completion the device wrote
                             * is visible here whether or not anything
                             * told us about it. Also report the command
                             * register, since a device that was never
                             * allowed to master the bus cannot have
                             * fetched the command at all.
                             */
                            volatile struct nvme_completion *cqe =
                                &dev->dev_Queues[0]->cqba[0];
                            IPTR cmdreg = 0, ismaster = 0;

                            OOP_GetAttr(dev->dev_Object,
                                        aHidd_PCIDevice_isMaster, &ismaster);
                            cmdreg = HIDD_PCIDevice_ReadConfigWord(
                                        dev->dev_Object, PCICS_COMMAND);

                            bug("[NVME:Controller] %s:   cq[0] status %04x"
                                " cid %u sqhd %u result %08x\n", __func__,
                                AROS_LE2WORD(cqe->status),
                                AROS_LE2WORD(cqe->command_id),
                                AROS_LE2WORD(cqe->sq_head),
                                AROS_LE2LONG(cqe->result));
                            bug("[NVME:Controller] %s:   PCI command %04x,"
                                " bus master %s\n", __func__,
                                (UWORD)cmdreg, ismaster ? "on" : "OFF");
                        }
                        nvme_quiesce(dev, nvmeTimer);
                        data = NULL;
                    }
                    if (data || dev->dev_Quiesced)
                        HIDD_PCIDriver_FreePCIMem(dev->dev_PCIDriverObject, buffer);
                    if (!data)
                        nvme_release_queues(dev);
                } else {
                    D(bug ("[NVME:Controller] %s: ERROR - failed to create DMA buffer!\n", __func__);)
                    nvme_quiesce(dev, nvmeTimer);
                    nvme_release_queues(dev);
                    // TODO: dispose the controller object
                    data = NULL;
                }
            } else {
                bug("[NVME:Controller] %s: ERROR - failed to create Admin Queue!\n", __func__);
                if (dev->dev_Queues && dev->dev_Queues[0]) {
                    nvme_free_queue(dev->dev_Queues[0]);
                    dev->dev_Queues[0] = NULL;
                }
                if (dev->dev_Queues) {
                    FreeMem(dev->dev_Queues, sizeof(APTR) * (KrnGetCPUCount() + 1));
                    dev->dev_Queues = NULL;
                }
                data = NULL;
            }
        } else {
            bug("[NVME:Controller] %s: ERROR - device data missing!\n", __func__);
            data = NULL;
        }
        if (data)
            AddTail(&NVMEBase->nvme_Controllers, &data->ac_Node);
        else
            nvmeController = NULL;
    }

    D(bug ("[NVME:Controller] %s: returning 0x%p\n", __func__, nvmeController);)

    if (nvmeTimer)
        nvme_CloseTimer(nvmeTimer);

    return nvmeController;
}

VOID NVME__Root__Dispose(OOP_Class *cl, OOP_Object *o, OOP_Msg msg)
{
    struct NVMEBase *NVMEBase = cl->UserData;
    struct nvme_Controller *nvmeNode, *tmpNode;

    D(bug ("[NVME:Controller] %s(0x%p)\n", __func__, o);)

    ForeachNodeSafe (&NVMEBase->nvme_Controllers, nvmeNode, tmpNode) {
        if (nvmeNode->ac_Object == o) {
            D(bug ("[NVME:Controller] %s: Destroying Controller Entry @ %p\n", __func__, nvmeNode);)
            struct IORequest *tmr = nvme_OpenTimer(NVMEBase);
            if (!tmr)
                return;
            RemResetCallback(&nvmeNode->ac_ResetHandler);
            if (nvmeNode->ac_dev) {
                if (!nvme_quiesce(nvmeNode->ac_dev, tmr)) {
                    nvme_CloseTimer(tmr);
                    return;
                }
                nvme_release_queues(nvmeNode->ac_dev);
            }
            Remove(&nvmeNode->ac_Node);
            nvme_CloseTimer(tmr);
        }
    }
}

BOOL NVME__Hidd_StorageController__RemoveBus(OOP_Class *cl, OOP_Object *o, struct pHidd_StorageController_RemoveBus *Msg)
{
    D(bug ("[NVME:Controller] %s(0x%p)\n", __func__, o);)
    /*
      * Currently we don't support unloading NVME bus drivers.
      * This is a very-very big TODO.
      */
    return FALSE;
}

BOOL NVME__Hidd_StorageController__SetUpBus(OOP_Class *cl, OOP_Object *o, struct pHidd_StorageController_SetUpBus *Msg)
{
    struct NVMEBase *NVMEBase = cl->UserData;

    D(bug ("[NVME:Controller] %s(0x%p)\n", __func__, Msg->busObject);)

    /* Add the bus to the device and start service */
    return Hidd_NVMEBus_Start(Msg->busObject, NVMEBase);
}

void NVME__Hidd_StorageController__CleanUpBus(OOP_Class *cl, OOP_Object *o, struct pHidd_StorageController_CleanUpBus *msg)
{
    D(bug ("[NVME:Controller] %s(0x%p)\n", __func__, o);)
    /* By default we have nothing to do here */
}
