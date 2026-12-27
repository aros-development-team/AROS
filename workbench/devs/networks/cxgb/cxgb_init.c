/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    Desc: Chelsio T3 10GbE SANA-II driver, initialisation.
*/

#include <aros/debug.h>

#include <exec/types.h>
#include <exec/resident.h>
#include <exec/io.h>
#include <exec/errors.h>
#include <devices/timer.h>
#include <utility/tagitem.h>

#include <proto/exec.h>
#include <proto/utility.h>

#include <devices/sana2.h>

#include LC_LIBDEFS_FILE

#include "cxgb.h"

#undef UtilityBase

extern struct Device *TimerBase;

static int CXGB_Init(LIBBASETYPEPTR LIBBASE)
{
    LIBBASE->cxm_Found = FALSE;
    InitSemaphore(&LIBBASE->cxm_UnitSem);
    InitSemaphore(&LIBBASE->cxm_HWSem);
    InitSemaphore(&LIBBASE->cxm_MDIOSem);
    InitSemaphore(&LIBBASE->cxm_ElmerSem);

    LIBBASE->cxm_ExecLockBase = OpenResource("execlock.resource");
    LIBBASE->cxm_UtilityBase = TaggedOpenLibrary(TAGGEDOPEN_UTILITY);
    LIBBASE->cxm_OOPBase = OpenLibrary("oop.library", 0);
    if (!LIBBASE->cxm_UtilityBase || !LIBBASE->cxm_OOPBase)
        return FALSE;

    LIBBASE->cxm_TimerReq = AllocMem(sizeof(struct timerequest), MEMF_PUBLIC | MEMF_CLEAR);
    if (!LIBBASE->cxm_TimerReq)
        return FALSE;
    LIBBASE->cxm_TimerReq->tr_node.io_Message.mn_Length = sizeof(struct timerequest);
    if (OpenDevice((CONST_STRPTR)"timer.device", UNIT_MICROHZ, (struct IORequest *)LIBBASE->cxm_TimerReq, 0) != 0)
        return FALSE;
    LIBBASE->cxm_TimerBase = LIBBASE->cxm_TimerReq->tr_node.io_Device;
    TimerBase = LIBBASE->cxm_TimerBase;

    if (!CXGB_FindAdapter(LIBBASE))
    {
        D(bug("[cxgb] no usable adapter\n");)
        return FALSE;
    }

    LIBBASE->cxm_Found = TRUE;
    return TRUE;
}

static int CXGB_Expunge(LIBBASETYPEPTR LIBBASE)
{
    ULONG i;

    for (i = 0; i < CXGB_MAX_UNITS; i++)
    {
        if (LIBBASE->cxm_Units[i])
        {
            if (LIBBASE->cxm_Units[i]->cxu_OpenCount)
                return FALSE;
        }
    }
    /* The waits below can let another task run while the device is still
       on the list */
    LIBBASE->cxm_Expunging = TRUE;
    /* No interrupt may still find a unit when the units go */
    CXGB_AdapterStop(LIBBASE);
    for (i = 0; i < CXGB_MAX_UNITS; i++)
        CXGB_DeleteUnit(LIBBASE, LIBBASE->cxm_Units[i]);
    CXGB_AdapterDown(LIBBASE);
    CXGB_ReleaseAdapter(LIBBASE);

    if (LIBBASE->cxm_TimerBase)
    {
        CloseDevice((struct IORequest *)LIBBASE->cxm_TimerReq);
        LIBBASE->cxm_TimerBase = NULL;
    }
    if (LIBBASE->cxm_TimerReq)
    {
        FreeMem(LIBBASE->cxm_TimerReq, sizeof(struct timerequest));
        LIBBASE->cxm_TimerReq = NULL;
    }
    if (LIBBASE->cxm_OOPBase)
    {
        CloseLibrary(LIBBASE->cxm_OOPBase);
        LIBBASE->cxm_OOPBase = NULL;
    }
    if (LIBBASE->cxm_UtilityBase)
    {
        CloseLibrary(LIBBASE->cxm_UtilityBase);
        LIBBASE->cxm_UtilityBase = NULL;
    }
    return TRUE;
}

AROS_LH1(void, CXGB_BeginIO,
    AROS_LHA(struct IOSana2Req *, req, A1),
    LIBBASETYPEPTR, LIBBASE, 5, CXGB)
{
    AROS_LIBFUNC_INIT

    struct CXGBUnit *unit = (APTR)req->ios2_Req.io_Unit;

    /* Not on a queue yet, whatever the caller left in the node */
    req->ios2_Req.io_Message.mn_Node.ln_Type = NT_FREEMSG;
    req->ios2_Req.io_Error = 0;

    if (!unit || !unit->cxu_InputPort)
    {
        req->ios2_Req.io_Error = IOERR_OPENFAIL;
        if (!(req->ios2_Req.io_Flags & IOF_QUICK))
            ReplyMsg(&req->ios2_Req.io_Message);
        return;
    }

    if (AttemptSemaphore(&unit->cxu_Lock))
        CXGB_HandleRequest(LIBBASE, req);
    else
    {
        req->ios2_Req.io_Flags &= ~IOF_QUICK;
        PutMsg(unit->cxu_InputPort, &req->ios2_Req.io_Message);
    }

    AROS_LIBFUNC_EXIT
}

AROS_LH1(LONG, CXGB_AbortIO,
    AROS_LHA(struct IOSana2Req *, req, A1),
    LIBBASETYPEPTR, LIBBASE, 6, CXGB)
{
    AROS_LIBFUNC_INIT

    /*
     * A request waits either on the unit's input port (BeginIO found the
     * unit busy) or on the queue of its command. Whoever takes it off a
     * queue changes the node type under that queue's lock, so NT_MESSAGE
     * seen under the lock means it is still linked there.
     */
    {
        struct CXGBUnit *unit = (struct CXGBUnit *)req->ios2_Req.io_Unit;
        struct MsgPort *input, *port;
        BOOL queued = FALSE;

        if (!unit || unit == (APTR)-1 || (req->ios2_Req.io_Flags & IOF_QUICK) != 0)
            return 0;

        input = unit->cxu_InputPort;
        if (input)
        {
            struct Node *node;

            CXGB_PORT_LOCK(LIBBASE, input);
            ForeachNode(&input->mp_MsgList, node)
            {
                if (node == (struct Node *)req)
                {
                    Remove(node);
                    node->ln_Type = NT_FREEMSG;
                    queued = TRUE;
                    break;
                }
            }
            CXGB_PORT_UNLOCK(LIBBASE, input);
        }

        port = CXGB_QueuePort(unit, req);
        if (!queued && port && port != input)
        {
            CXGB_PORT_LOCK(LIBBASE, port);
            if (req->ios2_Req.io_Message.mn_Node.ln_Type == NT_MESSAGE)
            {
                Remove((struct Node *)req);
                req->ios2_Req.io_Message.mn_Node.ln_Type = NT_FREEMSG;
                queued = TRUE;
            }
            CXGB_PORT_UNLOCK(LIBBASE, port);
        }

        if (queued)
        {
            req->ios2_Req.io_Error = IOERR_ABORTED;
            req->ios2_WireError = S2WERR_GENERIC_ERROR;
            ReplyMsg(&req->ios2_Req.io_Message);
        }
    }

    return 0;

    AROS_LIBFUNC_EXIT
}

static const IPTR cxgb_rx_tags[] =
{
    S2_CopyToBuff,
    S2_CopyToBuff16
};

static const IPTR cxgb_tx_tags[] =
{
    S2_CopyFromBuff,
    S2_CopyFromBuff16,
    S2_CopyFromBuff32
};

static int CXGB_Open(LIBBASETYPEPTR LIBBASE, struct IORequest *io,
                      ULONG unitnum, ULONG flags)
{
    struct Library *UtilityBase = LIBBASE->cxm_UtilityBase;
    struct IOSana2Req *req = (struct IOSana2Req *)io;
    struct CXGBUnit *unit;
    struct Opener *opener;
    struct TagItem *tags;
    ULONG i;

    io->io_Error = IOERR_OPENFAIL;
    io->io_Unit = NULL;

    if (!LIBBASE->cxm_Found || LIBBASE->cxm_Expunging || unitnum >= CXGB_MAX_UNITS)
        return FALSE;

    if (io->io_Message.mn_Length < sizeof(struct IOSana2Req))
    {
        D(bug("[cxgb] open request is not a sana2 one\n");)
        return FALSE;
    }

    /* The hardware side comes up on first open and then stays up */
    ObtainSemaphore(&LIBBASE->cxm_UnitSem);
    if (!LIBBASE->cxm_Units[unitnum])
        CXGB_CreateUnit(LIBBASE, unitnum);
    unit = LIBBASE->cxm_Units[unitnum];
    ReleaseSemaphore(&LIBBASE->cxm_UnitSem);
    if (!unit)
        return FALSE;

    opener = AllocMem(sizeof(struct Opener), MEMF_PUBLIC | MEMF_CLEAR);
    if (!opener)
        return FALSE;

    tags = req->ios2_BufferManagement;
    for (i = 0; i < sizeof(cxgb_rx_tags) / sizeof(IPTR); i++)
        opener->rx_function =
            (APTR)GetTagData(cxgb_rx_tags[i], (IPTR)opener->rx_function,
                             tags);
    for (i = 0; i < sizeof(cxgb_tx_tags) / sizeof(IPTR); i++)
        opener->tx_function =
            (APTR)GetTagData(cxgb_tx_tags[i], (IPTR)opener->tx_function,
                             tags);
    opener->filter_hook = (APTR)GetTagData(S2_PacketFilter, 0, tags);

    if (!opener->rx_function || !opener->tx_function)
    {
        D(bug("[cxgb] opener brought no copy functions\n");)
        FreeMem(opener, sizeof(struct Opener));
        return FALSE;
    }

    NEWLIST(&opener->read_port.mp_MsgList);
    opener->read_port.mp_Flags = PA_IGNORE;
    NEWLIST(&opener->initial_stats);

    if (flags & SANA2OPF_PROM)
        unit->cxu_Flags |= IFF_PROMISC;

    req->ios2_BufferManagement = opener;
    io->io_Unit = (struct Unit *)unit;
    io->io_Error = 0;

    CXGB_LIST_LOCK(LIBBASE, unit);
    AddTail((struct List *)&unit->cxu_Openers, (struct Node *)opener);
    CXGB_LIST_UNLOCK(LIBBASE, unit);
    unit->cxu_OpenCount++;

    return TRUE;
}

static int CXGB_Close(LIBBASETYPEPTR LIBBASE, struct IORequest *io)
{
    struct IOSana2Req *req = (struct IOSana2Req *)io;
    struct CXGBUnit *unit = (APTR)io->io_Unit;
    struct Opener *opener = req->ios2_BufferManagement;
    struct IOSana2Req *pending;
    struct Node *node;

    if (unit && opener)
    {
        CXGB_LIST_LOCK(LIBBASE, unit);
        Remove((struct Node *)opener);
        CXGB_LIST_UNLOCK(LIBBASE, unit);

        while ((pending = CXGB_TakeHead(LIBBASE, &opener->read_port)) != NULL)
        {
            pending->ios2_Req.io_Error = IOERR_ABORTED;
            pending->ios2_WireError = S2WERR_GENERIC_ERROR;
            ReplyMsg(&pending->ios2_Req.io_Message);
        }

        while ((node = RemHead((struct List *)&opener->initial_stats)))
            FreeMem(node, sizeof(struct TypeStats));

        FreeMem(opener, sizeof(struct Opener));
        req->ios2_BufferManagement = NULL;
        unit->cxu_OpenCount--;
    }

    io->io_Unit = (struct Unit *)-1;
    io->io_Device = (struct Device *)-1;

    return TRUE;
}

ADD2INITLIB(CXGB_Init, 0)
ADD2EXPUNGELIB(CXGB_Expunge, 0)
ADD2OPENDEV(CXGB_Open, 0)
ADD2CLOSEDEV(CXGB_Close, 0)
