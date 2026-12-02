/*
 * Copyright (C) 2026, The AROS Development Team. All rights reserved.
 * Author: Michele Dipace (@kaffeine1)
 */

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

typedef void VOID;
typedef void *APTR;
typedef uintptr_t IPTR;
typedef uint32_t ULONG;
typedef uint16_t UWORD;
typedef uint8_t UBYTE;
typedef int8_t BYTE;
typedef bool BOOL;

#define TRUE true
#define FALSE false
#define STOLEN_SIG 0x1000
#define IOF_QUICK 1
#define NT_MESSAGE 5
#define NT_REPLYMSG 7
#define NT_FREEMSG 6
#define UNIT_STOP 1
#define IOERR_ABORTED -2
#define ADIOERR_NOALLOCATION -10
#define IONOERROR 0
#define D(log)

enum {
    CMD_WRITE = 3, CMD_READ, CMD_UPDATE, CMD_CLEAR, CMD_STOP, CMD_START,
    CMD_FLUSH, CMD_RESET, CMD_CLOSE, CMD_ABORTIO, ADCMD_ALLOCATE, ADCMD_FREE,
    ADCMD_PERVOL, ADCMD_SETPREC, ADCMD_FINISH, ADCMD_WAITCYCLE, ADCMD_LOCK
};

struct Task { ULONG signals; };
struct List;
struct Node
{
    struct Node *ln_Succ, *ln_Pred;
    struct List *list;
    UBYTE ln_Type;
};
struct List
{
    struct Node *lh_Head, *last;
    struct Node tail;
};
struct MsgPort
{
    struct List messages;
    struct Task *mp_SigTask;
    UBYTE mp_SigBit;
};
struct Message { struct Node mn_Node; struct MsgPort *mn_ReplyPort; };
struct Unit;
struct IORequest
{
    struct Message io_Message;
    struct Unit *io_Unit;
    UWORD io_Command;
    UBYTE io_Flags;
    BYTE io_Error;
};
struct IOAudio
{
    struct IORequest ioa_Request;
    UBYTE *ioa_Data;
    UWORD ioa_AllocKey;
};

typedef struct
{
    struct IOAudio *eu_usingme, *eu_audioio;
    struct IORequest eu_ahireq;
    struct MsgPort *eu_port;
    struct List eu_waitcyclelist, eu_writewaitlist;
    UBYTE eu_id, eu_status;
    UWORD eu_allockey;
} EUNIT;
typedef struct
{
    EUNIT *et_units[4];
    struct List et_allocatelist;
    struct MsgPort *et_portunits;
    ULONG et_allocated;
} ETASK;

static ETASK *global_eta;
static struct Task caller, recipient;
static UBYTE writechn[] = { 0, 0, 1, 0, 2, 0, 1, 0, 3, 0, 1, 0, 2, 0, 1, 0 };
static unsigned invalid_links, ahi_aborts, ahi_waits, worker_rewrites;
static unsigned checks, failures;
static BOOL spurious_ack;

#define CHECK(test) do { \
    checks++; \
    if (!(test)) { fprintf(stderr, "%u: %s\n", __LINE__, #test); failures++; } \
} while (0)

static void init_list(struct List *list)
{
    list->lh_Head = &list->tail;
}

static void AddTail(struct List *list, struct Node *node)
{
    if (node->list)
    {
        invalid_links++;
        return;
    }
    node->list = list;
    node->ln_Pred = list->last;
    node->ln_Succ = &list->tail;
    if (list->last)
        list->last->ln_Succ = node;
    else
        list->lh_Head = node;
    list->last = node;
}

static void Remove(struct Node *node)
{
    struct List *list = node->list;
    if (!list)
    {
        invalid_links++;
        return;
    }
    if (node->ln_Pred)
        node->ln_Pred->ln_Succ = node->ln_Succ;
    else
        list->lh_Head = node->ln_Succ;
    if (node->ln_Succ != &list->tail)
        node->ln_Succ->ln_Pred = node->ln_Pred;
    else
        list->last = node->ln_Pred;
    node->list = NULL;
}

static struct Node *RemHead(struct List *list)
{
    struct Node *node = list->lh_Head;
    if (node == &list->tail)
        return NULL;
    Remove(node);
    return node;
}

static struct Message *GetMsg(struct MsgPort *port)
{
    return (struct Message *)RemHead(&port->messages);
}

static void Signal(struct Task *task, ULONG mask) { task->signals |= mask; }
static struct Task *FindTask(const char *name) { return &caller; }

static void PutMsg(struct MsgPort *port, struct Message *msg)
{
    msg->mn_Node.ln_Type = NT_MESSAGE;
    AddTail(&port->messages, &msg->mn_Node);
}

static void ReplyMsg(struct Message *msg)
{
    msg->mn_Node.ln_Type = NT_REPLYMSG;
    AddTail(&msg->mn_ReplyPort->messages, &msg->mn_Node);
    Signal(msg->mn_ReplyPort->mp_SigTask, 1UL << msg->mn_ReplyPort->mp_SigBit);
}

static struct IORequest *CheckIO(struct IORequest *io)
{
    return (io->io_Flags & IOF_QUICK) || io->io_Message.mn_Node.ln_Type != NT_MESSAGE ? io : NULL;
}

static void AbortIO(struct IORequest *ahi)
{
    ahi_aborts++;
    ahi->io_Message.mn_Node.ln_Type = NT_REPLYMSG;
}

static void WaitIO(struct IORequest *ahi)
{
    ahi_waits++;
    if (ahi->io_Message.mn_Node.list)
        Remove(&ahi->io_Message.mn_Node);
}

static ULONG SetSignal(ULONG signals, ULONG mask)
{
    ULONG former = caller.signals;
    caller.signals = (former & ~mask) | (signals & mask);
    return former;
}

static VOID UnitReWrite(EUNIT *unit) { worker_rewrites++; }

/* The other worker commands are outside these exchanges. */
#define _ADCMD_ALLOCATE(io, eta) ((void)0)
#define _ADCMD_FREE(io, eta) ((void)0)
#define _ADCMD_PERVOL(io, eta) ((void)0)
#define _ADCMD_SETPREC(io, eta) ((void)0)
#define _ADCMD_FINISH(io, eta) ((void)0)
#define _ADCMD_LOCK(io, eta) ((void)0)
#define _CMD_FLUSH(io, eta) ((void)0)
#define _CMD_RESET(io, eta) ((void)0)
#define _CMD_STOP(io, eta) ((void)0)
#define _CMD_START(io, eta) ((void)0)
#define _CMD_UPDATE(io, eta) ((void)0)
#define _CMD_CLEAR(io, eta) ((void)0)
#define _CMD_READ(io, eta) ((void)0)
#define _CMD_CLOSE(io, eta) ((void)0)

static void process_UnitsCmd(struct IOAudio *command, ETASK *eta);

/* Pump the real worker dispatch once during the simulated blocking call. */
static ULONG Wait(ULONG mask)
{
    struct Message *msg;

    if (mask == STOLEN_SIG && spurious_ack)
    {
        spurious_ack = FALSE;
        return mask;
    }
    msg = GetMsg(global_eta->et_portunits);
    if (msg)
        process_UnitsCmd((struct IOAudio *)msg, global_eta);
    return SetSignal(0, mask) & mask;
}

#include "audio_worker.inc"

static struct IOAudio request(struct MsgPort *reply, UWORD command, UBYTE flags)
{
    struct IOAudio audio = { 0 };
    audio.ioa_Request.io_Message.mn_Node.ln_Type = NT_MESSAGE;
    audio.ioa_Request.io_Message.mn_ReplyPort = reply;
    audio.ioa_Request.io_Command = command;
    audio.ioa_Request.io_Flags = flags;
    audio.ioa_Request.io_Unit = (struct Unit *)(IPTR)1;
    audio.ioa_AllocKey = 9;
    return audio;
}

static void check_reply(struct MsgPort *port, struct IOAudio *audio, BYTE error)
{
    CHECK(GetMsg(port) == &audio->ioa_Request.io_Message);
    CHECK(audio->ioa_Request.io_Error == error);
}

int main(void)
{
    ETASK eta = { 0 };
    EUNIT units[4] = { 0 }, *unit = &units[0];
    struct MsgPort control = { 0 }, incoming = { 0 };
    struct MsgPort reply = { .mp_SigTask = &caller, .mp_SigBit = 3 };
    struct IOAudio active = request(&reply, CMD_WRITE, 0);
    struct IOAudio cycle = request(&reply, ADCMD_WAITCYCLE, IOF_QUICK);
    struct IOAudio cached = request(&reply, CMD_WRITE, 0);
    struct IOAudio queued = request(&reply, CMD_WRITE, 0);
    struct IOAudio unacknowledged = request(&reply, CMD_WRITE, IOF_QUICK);
    struct IOAudio idle = request(&reply, ADCMD_WAITCYCLE, IOF_QUICK);

    global_eta = &eta;
    eta.et_portunits = &control;
    init_list(&control.messages);
    init_list(&incoming.messages);
    init_list(&reply.messages);
    init_list(&eta.et_allocatelist);
    for (unsigned ch = 0; ch < 4; ch++)
    {
        eta.et_units[ch] = &units[ch];
        init_list(&units[ch].eu_waitcyclelist);
        init_list(&units[ch].eu_writewaitlist);
    }
    unit->eu_port = &incoming;
    unit->eu_allockey = 9;
    unit->eu_usingme = &active;
    /* The reply port can belong to a task other than the command caller. */
    reply.mp_SigTask = &recipient;
    spurious_ack = TRUE;
    audio_WAITCYCLE(&cycle);
    CHECK(!spurious_ack);
    spurious_ack = FALSE;
    CHECK(cycle.ioa_Request.io_Message.mn_Node.list == &unit->eu_waitcyclelist);
    CHECK(!(cycle.ioa_Request.io_Flags & IOF_QUICK));
    CHECK(GetMsg(&reply) == NULL);
    CHECK(reply.mp_SigTask == &recipient);
    ReplyWaitCycles(unit, &eta);
    check_reply(&reply, &cycle, 0);
    CHECK(GetMsg(&reply) == NULL);
    reply.mp_SigTask = &caller;

    unit->eu_ahireq.io_Message.mn_Node.ln_Type = NT_MESSAGE;
    audio_ABORTIO(&active, &eta);
    check_reply(&reply, &active, IOERR_ABORTED);
    CHECK(active.ioa_Request.io_Command == CMD_WRITE);
    CHECK(unit->eu_usingme == NULL && ahi_aborts == 1 && ahi_waits == 1);
    CHECK(worker_rewrites == 1);

    AddTail(&unit->eu_writewaitlist, &queued.ioa_Request.io_Message.mn_Node);
    audio_ABORTIO(&queued, &eta);
    check_reply(&reply, &queued, IOERR_ABORTED);
    if (queued.ioa_Request.io_Message.mn_Node.list)
        Remove(&queued.ioa_Request.io_Message.mn_Node);
    queued = request(&reply, CMD_WRITE, 0);

    unit->eu_usingme = &active;
    active = request(&reply, CMD_WRITE, 0);
    cycle = request(&reply, ADCMD_WAITCYCLE, 0);
    AddTail(&unit->eu_waitcyclelist, &cycle.ioa_Request.io_Message.mn_Node);
    unit->eu_audioio = &cached;
    AddTail(&unit->eu_writewaitlist, &queued.ioa_Request.io_Message.mn_Node);
    PutMsg(&incoming, &unacknowledged.ioa_Request.io_Message);
    SetSignal(0, STOLEN_SIG);
    ResetUnit(unit);
    check_reply(&reply, &active, IOERR_ABORTED);
    check_reply(&reply, &cached, IOERR_ABORTED);
    check_reply(&reply, &unacknowledged, IOERR_ABORTED);
    check_reply(&reply, &queued, IOERR_ABORTED);
    check_reply(&reply, &cycle, IOERR_ABORTED);
    CHECK(caller.signals & STOLEN_SIG);
    CHECK(!(unacknowledged.ioa_Request.io_Flags & IOF_QUICK));
    CHECK(unit->eu_usingme == NULL && unit->eu_audioio == NULL);
    CHECK(GetMsg(&reply) == NULL);

    audio_WAITCYCLE(&idle);
    CHECK(CheckIO(&idle.ioa_Request) != NULL && idle.ioa_Request.io_Error == 0);
    CHECK(GetMsg(&reply) == NULL);
    idle = request(&reply, ADCMD_WAITCYCLE, 0);
    idle.ioa_Request.io_Unit = NULL;
    audio_WAITCYCLE(&idle);
    check_reply(&reply, &idle, ADIOERR_NOALLOCATION);
    CHECK(GetMsg(&reply) == NULL && invalid_links == 0);

    printf("%u checks, %u failures\n", checks, failures);
    return failures ? EXIT_FAILURE : EXIT_SUCCESS;
}
