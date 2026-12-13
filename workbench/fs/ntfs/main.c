/*
 * ntfs.handler - New Technology FileSystem handler
 *
 * Copyright (C) 2012-2025 The AROS Development Team
 *
 * This program is free software; you can redistribute it and/or modify it
 * under the same terms as AROS itself.
 *
 * $Id $
 */

#include <aros/asmcall.h>
#include <aros/macros.h>
#include <exec/types.h>
#include <exec/execbase.h>
#include <exec/memory.h>
#include <dos/dos.h>
#include <dos/dosextens.h>
#include <dos/dostags.h>
#include <dos/filehandler.h>
#include <devices/trackdisk.h>

#include <proto/exec.h>
#include <proto/dos.h>

#include <string.h>

#include "ntfs_fs.h"
#include "ntfs_protos.h"
#include "charset.h"

#include "debug.h"

struct ExecBase *SysBase;

struct DiskChangeData {
    struct Interrupt interrupt;
    struct ExecBase *sys_base;
    struct Task *task;
    ULONG signal;
};

/* Keep in step with the version and date in ntfs.conf. */
const TEXT version_string[] = "$VER: ntfs.handler 42.1 (12.12.2026)";

struct Globals *NTFSGlobals(void)
{
    return FindTask(NULL)->tc_UserData;
}

static void RunHandler(struct Globals *state, struct DosPacket *startup)
{
    ULONG packets = 1u << state->ourport->mp_SigBit;
    ULONG changed = 1u << state->diskchgsig_bit;
    ULONG notify = 1u << state->notifyport->mp_SigBit;
    ULONG timer = 1u << state->timerport->mp_SigBit;
    ULONG mask = packets | changed | notify | timer;

    state->devnode->dol_Task = state->ourport;
    startup->dp_Res1 = DOSTRUE;
    startup->dp_Res2 = 0;
    ReplyPacket(startup);
    ProcessDiskChange();

    while (!state->quit) {
        ULONG signals = Wait(mask);

        if (signals & changed)
            ProcessDiskChange();
        if (signals & packets)
            ProcessPackets();
        if (signals & notify)
            ProcessNotify();
        if (signals & timer)
            HandleTimer();
    }
}

LONG handler(struct ExecBase *sys_base)
{
    struct Process *process;
    struct DosPacket *startup;
    struct MsgPort *port;
    struct Globals *state;
    struct Message *message;
    APTR previous;
    LONG error = ERROR_NO_FREE_STORE;

    SysBase = sys_base;
    process = (struct Process *)FindTask(NULL);
    port = &process->pr_MsgPort;
    WaitPort(port);
    message = GetMsg(port);
    startup = (struct DosPacket *)message->mn_Node.ln_Name;
    state = AllocVec(sizeof(*state) + sizeof(*state->disk_change), MEMF_PUBLIC | MEMF_CLEAR);
    if (!state)
        goto reply;
    previous = process->pr_Task.tc_UserData;
    process->pr_Task.tc_UserData = state;
    state->disk_change = (struct DiskChangeData *)(state + 1);
    state->ourtask = &process->pr_Task;
    state->ourport = port;
    state->devnode = BADDR(startup->dp_Arg3);
    state->fssm = BADDR(startup->dp_Arg2);
    NEWLIST(&state->sblist);

    state->notifyport = CreateMsgPort();
    state->mempool = CreatePool(MEMF_PUBLIC, DEF_POOL_SIZE, DEF_POOL_THRESHOLD);
    state->dos_base = (struct DosLibrary *)TaggedOpenLibrary(TAGGEDOPEN_DOS);
    state->utility_base = OpenLibrary("utility.library", 37);
    if (!state->notifyport || !state->mempool || !state->dos_base || !state->utility_base)
        goto cleanup;
    error = InitTimer();
    if (error)
        goto cleanup;
    InitCharsetTables();
    error = InitDiskHandler(state->fssm);
    if (!error) {
        RunHandler(state, startup);
        startup = NULL;
        CleanupDiskHandler();
    }
    CleanupTimer();

cleanup:
    if (state->death_packet)
        ReplyPacket(state->death_packet);
    if (state->utility_base)
        CloseLibrary(state->utility_base);
    if (state->dos_base)
        CloseLibrary((struct Library *)state->dos_base);
    if (state->mempool)
        DeletePool(state->mempool);
    if (state->notifyport)
        DeleteMsgPort(state->notifyport);
    process->pr_Task.tc_UserData = previous;
    FreeVec(state);

reply:
    if (startup) {
        struct MsgPort *reply_port = startup->dp_Port;

        startup->dp_Port = port;
        startup->dp_Res1 = DOSFALSE;
        startup->dp_Res2 = error;
        PutMsg(reply_port, startup->dp_Link);
    }
    return error ? RETURN_FAIL : RETURN_OK;
}

static AROS_INTH1(DiskChangeIntHandler, struct DiskChangeData *, change)
{
    AROS_INTFUNC_INIT

    struct ExecBase *SysBase = change->sys_base;

    D(bug("[NTFS]: %s()\n", __func__));

    Signal(change->task, change->signal);
    return 0;

    AROS_INTFUNC_EXIT
}

LONG InitDiskHandler (struct FileSysStartupMsg *fssm)
{
    LONG err;
    BYTE diskchgintbit;
    ULONG flags;
    IPTR unit;
    UBYTE *device;

    unit = fssm->fssm_Unit;
    flags = fssm->fssm_Flags;

    D(bug("[NTFS]: %s()\n", __func__));

    device = AROS_BSTR_ADDR(fssm->fssm_Device);

    if ((diskchgintbit = AllocSignal(-1)) >= 0) {
        glob->diskchgsig_bit = diskchgintbit;

        if ((glob->diskport = CreateMsgPort())) {

            if ((glob->diskioreq = CreateIORequest(glob->diskport, sizeof(struct IOExtTD)))) {

                if (OpenDevice(device, unit, (struct IORequest *)glob->diskioreq, flags) == 0) {
                    D(bug("[NTFS] %s: %s:%d successfully opened\n", __func__, device, unit));
                    Probe_64bit_support();

                    if ((glob->diskchgreq = AllocVec(sizeof(struct IOExtTD), MEMF_PUBLIC))) {
                        CopyMem(glob->diskioreq, glob->diskchgreq, sizeof(struct IOExtTD));

                        /* fill interrupt data */
                        struct DiskChangeData *change = glob->disk_change;

                        change->sys_base = SysBase;
                        change->task = glob->ourtask;
                        change->signal = 1u << diskchgintbit;
                        change->interrupt.is_Node.ln_Type = NT_INTERRUPT;
                        change->interrupt.is_Node.ln_Name = "NTFS";
                        change->interrupt.is_Data = change;
                        change->interrupt.is_Code = (void (*)(void))AROS_ASMSYMNAME(DiskChangeIntHandler);

                        /* fill io request data */
                        glob->diskchgreq->iotd_Req.io_Command = TD_ADDCHANGEINT;
                        glob->diskchgreq->iotd_Req.io_Data = &glob->disk_change->interrupt;
                        glob->diskchgreq->iotd_Req.io_Length = sizeof(struct Interrupt);
                        glob->diskchgreq->iotd_Req.io_Flags = 0;

                        SendIO((struct IORequest*)glob->diskchgreq);

                        D(bug("[NTFS] %s: Disk change interrupt handler installed\n", __func__));

                        return 0;
                    } else
                        err = ERROR_NO_FREE_STORE;

                    CloseDevice((struct IORequest *)glob->diskioreq);
                } else
                    err = ERROR_DEVICE_NOT_MOUNTED;

                DeleteIORequest(glob->diskioreq);
                glob->diskioreq = NULL;
            } else
                err = ERROR_NO_FREE_STORE;

            DeleteMsgPort(glob->diskport);
            glob->diskport = NULL;
        } else
            err = ERROR_NO_FREE_STORE;

        FreeSignal(diskchgintbit);

        glob->diskchgsig_bit = 0;
    } else
        err = ERROR_NO_FREE_STORE;

    return err;
}

void CleanupDiskHandler(void)
{
    D(bug("[NTFS]: %s()\n", __func__));

    D(bug("[NTFS] %s: Freeing handler resources:\n", __func__));

    /* remove disk change interrupt */
    glob->diskchgreq->iotd_Req.io_Command = TD_REMCHANGEINT;
    glob->diskchgreq->iotd_Req.io_Data = &glob->disk_change->interrupt;
    glob->diskchgreq->iotd_Req.io_Length = sizeof(struct Interrupt);
    glob->diskchgreq->iotd_Req.io_Flags = 0;

    DoIO((struct IORequest*)glob->diskchgreq);
    D(bug("[NTFS] %s: Disk change interrupt handler removed\n", __func__));

    CloseDevice((struct IORequest *)glob->diskioreq);
    DeleteIORequest(glob->diskioreq);
    FreeVec(glob->diskchgreq);
    DeleteMsgPort(glob->diskport);
    D(bug("[NTFS] %s: Device closed\n", __func__));

    glob->diskioreq = NULL;
    glob->diskchgreq = NULL;
    glob->diskport = NULL;

    FreeSignal(glob->diskchgsig_bit);

    D(bug("[NTFS] %s: Done.\n", __func__));
}
