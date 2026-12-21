/*
    Copyright (C) 2020-2025, The AROS Development Team. All rights reserved.
*/

#include <proto/exec.h>
#include <devices/trackdisk.h>
#include <devices/newstyle.h>
#include <asm/io.h>
#include <hidd/pci.h>
#include <exec/errors.h>
#include <exec/memory.h>

#include <string.h>
#include <stddef.h>

#if defined(__AROSEXEC_SMP__)
#include <proto/kernel.h>
#endif

#include "nvme_debug.h"
#include "nvme_intern.h"
#include "nvme_hw.h"
#include "nvme_queue_io.h"

/*
    IO Queue Support Functions
*/

void nvme_complete_ioevent(struct nvme_queue *nvmeq, struct nvme_completion *cqe)
{
    D(bug ("[NVME:IOQ] %s(0x%p)\n", __func__, cqe);)
    if (nvmeq->cehandlers[AROS_LE2WORD(cqe->command_id)]) {
        struct completionevent_handler *slot = nvmeq->cehandlers[AROS_LE2WORD(cqe->command_id)];

        D(bug ("[NVME:IOQ] %s: completing queue entry #%u\n", __func__, AROS_LE2WORD(cqe->command_id));)

        struct IOExtTD *iotd = (struct IOExtTD *)slot->ceh_Msg;
        struct Task *sigtask = slot->ceh_Task;
        ULONG sigset = slot->ceh_SigSet;

        slot->ceh_Result = AROS_LE2LONG(cqe->result);
        slot->ceh_Status = (AROS_LE2WORD(cqe->status) >> 1) & ~(3 << 12); //Cache the status flag masking out the reserved bits

        /*
         * This runs from the queue's interrupt as well as from tasks that
         * poll for their completion, so it must not touch the memory
         * allocator: exec's memory lock is not interrupt safe, and on SMP
         * an interrupt that lands on a task holding it spins on that lock
         * forever. The DMA mappings and the PRP/SGL storage are therefore
         * released by the queue's task (nvme_finish_ioevent) before it
         * replies to the request.
         */
        if (slot->ceh_Status) {
            D(UBYTE sct = (slot->ceh_Status >> 7) & 0x7, sc = (slot->ceh_Status) & 0x7F;)
            iotd->iotd_Req.io_Error = IOERR_ABORTED;
            iotd->iotd_Req.io_Actual = 0;
            D(bug("[NVME:IOQ] %s: NVME IO Error %u:%u\n", __func__, sct, sc);)
        } else {
            iotd->iotd_Req.io_Error = 0;
            iotd->iotd_Req.io_Actual = iotd->iotd_Req.io_Command == CMD_UPDATE ?
                0 : iotd->iotd_Req.io_Length;
        }

        /*
         * Publish the completion last. Once ceh_Reply is set the queue's
         * task - possibly already scanning the slots on another CPU - may
         * reply to the request and recycle the slot, so neither may be
         * touched after this point.
         */
        __atomic_store_n(&slot->ceh_Reply, TRUE, __ATOMIC_RELEASE);

        D(bug ("[NVME:IOQ] %s: Signaling 0x%p (%08x)\n", __func__, sigtask, sigset);)
        Signal(sigtask, sigset);
    }
}

/*
    Release what a completed IO command used for its transfer. Called by the
    queue's task, never from the interrupt.
*/
void nvme_finish_ioevent(struct completionevent_handler *slot)
{
    /* A command the controller refused is reported with its status code: the
       request only carries IOERR_ABORTED, which says nothing about the cause.
       The offset comes from the command's first block: io_Actual, which
       carried the upper half of a 64-bit offset, has been cleared by now. */
    if (slot->ceh_Status && slot->ceh_Msg) {
        struct IOExtTD *iotd = (struct IOExtTD *)slot->ceh_Msg;
        struct nvme_Unit *unit = (struct nvme_Unit *)iotd->iotd_Req.io_Unit;
        UQUAD off = unit ? slot->ceh_LBA << unit->au_SecShift : 0;

        bug("[NVME%02ld] command %u failed, status type %u code %u (%s): %u bytes at offset %08x%08x, %u DMA segments\n",
            unit ? unit->au_UnitNum : -1L, iotd->iotd_Req.io_Command,
            (slot->ceh_Status >> 8) & 0x7, slot->ceh_Status & 0xFF,
            (slot->ceh_Status & 0x4000) ? "final" : "retry possible",
            iotd->iotd_Req.io_Length, (ULONG)(off >> 32), (ULONG)off,
            slot->ceh_DMAMapCount);
    }
    nvme_dma_release(slot, TRUE);

#if defined(NVME_DUMP_READS)
    {
        struct IOExtTD *iotd = (struct IOExtTD *)slot->ceh_Msg;

        if (iotd && !((iotd->iotd_Req.io_Command == CMD_WRITE) ||
                (iotd->iotd_Req.io_Command == TD_WRITE64) ||
                (iotd->iotd_Req.io_Command == NSCMD_TD_WRITE64) ||
                (iotd->iotd_Req.io_Command == TD_FORMAT) ||
                (iotd->iotd_Req.io_Command == TD_FORMAT64))) {
            UBYTE *tmpdata = iotd->iotd_Req.io_Data;
            ULONG x;

            bug("[NVME:IOQ] %s: Read Data-:", __func__);
            for (x = 0; x < iotd->iotd_Req.io_Length; x++) {
                if ((x % 10) == 0) {
                    bug("\n                    ");
                }
                bug("%02x ", (UBYTE)tmpdata[x]);
            }
            if ((x % 10) != 0)
                bug("\n");
        }
    }
#endif

    /* Free up allocations used for the transfer */
    if (slot->ceh_IOMem.me_Un.meu_Addr) {
        D(bug ("[NVME:IOQ] %s: Releasing IO Allocation @ %p (%ubytes)\n", __func__, slot->ceh_IOMem.me_Un.meu_Addr, slot->ceh_IOMem.me_Length);)
        FreeMem(slot->ceh_IOMem.me_Un.meu_Addr, slot->ceh_IOMem.me_Length);

        slot->ceh_IOMem.me_Un.meu_Addr = NULL;
    }
}

int nvme_submit_iocmd(struct nvme_queue *nvmeq,
                      struct nvme_command *cmd,
                      struct completionevent_handler *handler)
{
    int retval;
    int cmdid;
    struct completionevent_handler *slot;

    D(bug ("[NVME:IOQ] %s(0x%p, 0x%p)\n", __func__, nvmeq, cmd);)

    cmdid = nvme_alloc_cmdid(nvmeq);
    if (cmdid < 0) {
        return -1;
    }

    slot = &nvmeq->ce_entries[cmdid];
    /* ceh_Reply is observed atomically by the worker and polling submitter,
       including while this slot is being reused. Do not overwrite it via CopyMem. */
    CopyMem(handler, slot, offsetof(struct completionevent_handler, ceh_Reply));
    CopyMem(handler->ceh_DMAInline, slot->ceh_DMAInline,
        sizeof(*slot) - offsetof(struct completionevent_handler, ceh_DMAInline));
    __atomic_store_n(&slot->ceh_Reply, FALSE, __ATOMIC_RELAXED);

    if (handler->ceh_DMAMapCount > NVME_INLINE_DMA_SEGMENTS) {
        slot->ceh_DMAMap = AllocMem(handler->ceh_DMAMapCount * sizeof(struct nvme_dma_segment), MEMF_ANY | MEMF_CLEAR);
        if (!slot->ceh_DMAMap) {
            nvme_release_cmdid(nvmeq, cmdid);
            nvme_dma_release(handler, TRUE);
            return -1;
        }
        CopyMem(handler->ceh_DMAMap, slot->ceh_DMAMap,
                handler->ceh_DMAMapCount * sizeof(struct nvme_dma_segment));
        slot->ceh_DMAMapCapacity = handler->ceh_DMAMapCount;
    } else {
        if (handler->ceh_DMAMapCount) {
            CopyMem(handler->ceh_DMAMap, slot->ceh_DMAInline,
                    handler->ceh_DMAMapCount * sizeof(struct nvme_dma_segment));
        }
        slot->ceh_DMAMap = slot->ceh_DMAInline;
        slot->ceh_DMAMapCapacity = NVME_INLINE_DMA_SEGMENTS;
    }
    slot->ceh_DMAMapCount = handler->ceh_DMAMapCount;

    nvme_dma_reset(handler);

    cmd->common.op.command_id = cmdid;
    nvmeq->cehooks[cmdid] = nvme_complete_ioevent;
    __atomic_store_n(&nvmeq->cehandlers[cmdid], slot, __ATOMIC_RELEASE);

    retval = nvme_submit_cmd(nvmeq, cmd);
    if (retval != 0) {
        nvmeq->cehooks[cmdid] = NULL;
        nvmeq->cehandlers[cmdid] = NULL;
        nvme_dma_release(slot, TRUE);
        nvme_release_cmdid(nvmeq, cmdid);
    }

    return retval;
}
