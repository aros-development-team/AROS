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

#include <exec/types.h>
#include <exec/execbase.h>
#include <dos/dosextens.h>
#include <dos/filehandler.h>
#include <devices/input.h>
#include <devices/inputevent.h>
#include <intuition/intuition.h>
#include <intuition/intuitionbase.h>

#include <proto/intuition.h>
#include <proto/exec.h>
#include <proto/alib.h>

#include <stdarg.h>
#include <string.h>

#include "ntfs_fs.h"
#include "support.h"

#include "debug.h"

void SendEvent(LONG event)
{
    struct IOStdReq *InputRequest;
    struct MsgPort *InputPort;
    struct InputEvent *ie;

    if ((InputPort = (struct MsgPort*)CreateMsgPort())) {

        if ((InputRequest = (struct IOStdReq*)CreateIORequest(InputPort, sizeof(struct IOStdReq)))) {

            if (!OpenDevice("input.device", 0, (struct IORequest*)InputRequest, 0)) {

                if ((ie = AllocVec(sizeof(struct InputEvent), MEMF_PUBLIC | MEMF_CLEAR))) {
                    ie->ie_Class = event;
                    InputRequest->io_Command = IND_WRITEEVENT;
                    InputRequest->io_Data = ie;
                    InputRequest->io_Length = sizeof(struct InputEvent);

                    DoIO((struct IORequest*)InputRequest);

                    FreeVec(ie);
                }
                CloseDevice((struct IORequest*)InputRequest);
            }
            DeleteIORequest((struct IORequest *)InputRequest);
        }
        DeleteMsgPort (InputPort);
    }
}

/*-------------------------------------------------------------------------*/

int ilog2(ULONG data)
{
    int bitoffset = 31;
    ULONG bitmask = 1 << bitoffset;

    do {
        if ((data & bitmask) != 0)
            return bitoffset;

        bitoffset--;
        bitmask >>= 1;
    } while (bitmask != 0);

    return 0;
}

/*-----------------------------------------------------------------------*/

void ErrorMessage(CONST_STRPTR fmt, ...)
{
    struct IntuitionBase *IntuitionBase;

    IntuitionBase = (struct IntuitionBase *)OpenLibrary("intuition.library", 36);
    if (IntuitionBase) {
        struct EasyStruct es = {
            sizeof (struct EasyStruct),
            0,
            "NTFS filesystem critical error",
            NULL,
            "Ok"
        };

        es.es_TextFormat = fmt;
        AROS_SLOWSTACKFORMAT_PRE(fmt);
        EasyRequestArgs(NULL, &es, NULL, AROS_SLOWSTACKFORMAT_ARG(fmt));
        AROS_SLOWSTACKFORMAT_POST(fmt);
        CloseLibrary((struct Library *)IntuitionBase);
    }
}

#define NTFS_DOS_EPOCH (0x02C51CD000ULL * 10000000ULL)

void NTFS2DateStamp(const void *disk_time, struct DateStamp *date)
{
    UQUAD time, ticks;

    memcpy(&time, disk_time, sizeof(time));
    time = AROS_LE2QUAD(time);
    ticks = time < NTFS_DOS_EPOCH ? 0 : (time - NTFS_DOS_EPOCH) / 200000;
    date->ds_Days = ticks / (50 * 60 * 1440);
    date->ds_Minute = (ticks / (50 * 60)) % 1440;
    date->ds_Tick = ticks % (50 * 60);
}

BOOL DateStampToNTFS(const struct DateStamp *date, UQUAD *disk_time)
{
    UQUAD ticks;

    if (date->ds_Days < 0 || date->ds_Minute < 0 || date->ds_Minute >= 1440 ||
        date->ds_Tick < 0 || date->ds_Tick >= 50 * 60)
        return FALSE;
    ticks = ((UQUAD)date->ds_Days * 1440 + date->ds_Minute) * (50 * 60) + date->ds_Tick;
    if (ticks > (0x7fffffffffffffffULL - NTFS_DOS_EPOCH) / 200000)
        return FALSE;
    *disk_time = AROS_QUAD2LE(NTFS_DOS_EPOCH + ticks * 200000);
    return TRUE;
}

APTR _AllocVecPooled(APTR mem_pool, ULONG size)
{
    APTR newvec = AllocVecPooled(mem_pool, size);
    D(bug("**** [pool:0x%p] Allocated %d bytes @ 0x%p\n", mem_pool, size, newvec));
    return newvec;
}

void _FreeVecPooled(APTR mem_pool, APTR vecaddr)
{
    D(bug("**** [pool:0x%p] Freeing 0x%p\n", mem_pool, vecaddr));
    FreeVecPooled(mem_pool, vecaddr);
}
