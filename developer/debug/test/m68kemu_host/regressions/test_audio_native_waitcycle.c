/*
 * Copyright (C) 2026, The AROS Development Team. All rights reserved.
 */

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

typedef void VOID;
typedef void *APTR;
typedef uintptr_t IPTR;
typedef int32_t LONG;
typedef uint32_t ULONG;
typedef uint16_t UWORD;
typedef uint8_t UBYTE;
typedef int8_t BYTE;
typedef int16_t WORD;
typedef bool BOOL;

#define TRUE true
#define FALSE false
#define IOF_QUICK 1
#define ADIOF_PERVOL 16
#define ADIOF_SYNCCYCLE 32
#define ADIOF_NOWAIT 64
#define ADIOF_WRITEMESSAGE 128
#define ADALLOC_MINPREC (-128)
#define NT_MESSAGE 5
#define NT_REPLYMSG 7
#define NT_FREEMSG 6
#define IOERR_OPENFAIL -1
#define IOERR_ABORTED -2
#define IOERR_BADADDRESS -5
#define ADIOERR_NOALLOCATION -10
#define ADIOERR_ALLOCFAILED -11
#define ADIOERR_CHANNELSTOLEN -12
#define D(log)

enum {
    CMD_WRITE = 3, CMD_READ, CMD_UPDATE, CMD_CLEAR, CMD_STOP, CMD_START,
    CMD_FLUSH, CMD_RESET, ADCMD_ALLOCATE, ADCMD_FREE,
    ADCMD_PERVOL, ADCMD_SETPREC, ADCMD_FINISH, ADCMD_WAITCYCLE, ADCMD_LOCK
};

struct Task { ULONG signals, allocated; };
struct SignalSemaphore { struct Task *owner; unsigned depth; };
typedef struct elist ELIST;
struct List;
struct Node
{
    struct Node *ln_Succ, *ln_Pred;
    struct List *list;
    UBYTE ln_Type;
    BYTE ln_Pri;
};
struct List
{
    struct Node *lh_Head, *last;
    struct Node tail;
};
struct MsgPort
{
    struct List messages;
    void *mp_SigTask;
    UBYTE mp_SigBit, mp_Flags;
    unsigned softints, callbacks;
    void (*callback)(struct MsgPort *);
};
struct Message { struct Node mn_Node; struct MsgPort *mn_ReplyPort; };
struct Unit;
struct Device
{
    struct { unsigned lib_Version, lib_OpenCnt, lib_Flags; } dd_Library;
};

#include "audio_worker_config.inc"
struct IORequest
{
    struct Message io_Message;
    struct Unit *io_Unit;
    struct Device *io_Device;
    UWORD io_Command;
    UBYTE io_Flags;
    BYTE io_Error;
};
struct IOStdReq
{
    struct Message io_Message;
    struct Unit *io_Unit;
    struct Device *io_Device;
    UWORD io_Command;
    UBYTE io_Flags;
    BYTE io_Error;
    UBYTE *io_Data;
    ULONG io_Length, io_Actual, io_Offset;
};
struct AHIRequest
{
    struct IOStdReq ahir_Std;
    ULONG ahir_Frequency, ahir_Volume;
    struct AHIRequest *ahir_Link;
};
struct IOAudio
{
    struct IORequest ioa_Request;
    UBYTE *ioa_Data;
    WORD ioa_AllocKey;
    ULONG ioa_Length;
    UWORD ioa_Period, ioa_Volume, ioa_Cycles;
    struct Message ioa_WriteMsg;
};

typedef struct
{
    struct IOAudio *eu_usingme, *eu_audioio;
    struct AHIRequest eu_ahireq;
    struct MsgPort *eu_port;
    struct List eu_waitcyclelist, eu_writewaitlist;
    UBYTE eu_id, eu_status;
    WORD eu_allockey;
    BYTE eu_pri;
    ULONG eu_clock, eu_freq, eu_volume, eu_len, eu_repfreq, eu_repvolume;
    ULONG eu_replen, eu_offset;
    UBYTE *eu_data, *eu_repdata;
    UWORD eu_cycles, eu_savecycles, eu_actcycles, eu_nextperiod, eu_nextvolume;
    UBYTE eu_cycleflags;
    struct AHIRequest eu_ahilink;
    ULONG eu_segstart[2], eu_segend[2];
    UBYTE eu_seghead, eu_segments;
} EUNIT;
typedef struct
{
    EUNIT *et_units[4];
    struct List et_allocatelist, et_locklist;
    UBYTE et_unitmask, et_heldlocks;
    WORD et_key;
    struct MsgPort *et_portunits, *et_ports[4];
    struct IOAudio *et_heldcmd;
    ULONG et_allocated;
    struct Task *et_slavetask;
} ETASK;

static ETASK *global_eta;
static struct Task caller, recipient, worker;
static struct Task *current = &caller;
static struct EmaSys emasys0;
static unsigned invalid_links, ahi_aborts, ahi_waits;
static struct IORequest *ahi_aborted[8];
static unsigned ahi_starts;
struct WriteLog
{
    struct AHIRequest *req, *link;
    UBYTE *data;
    ULONG length, frequency, volume;
};
static struct WriteLog ahi_log[64];
#ifdef FIXTURE_TEST_CONTROLS
static struct Device backend = { .dd_Library.lib_Version = 6 };
#endif
static unsigned checks, failures;
static BOOL interrupt_wait;
static EUNIT *flush_incoming;
static BOOL worker_leaving;
#ifdef FIXTURE_TEST_OPEN_NOWAIT
struct Hook;
typedef IPTR (*HOOKFUNC)(struct Hook *, struct Task *, struct TaskNotifyMsg *);
struct Hook { HOOKFUNC h_Entry; };
static struct Hook *task_hook;
static struct TaskSys ematsys0;
static ETASK *next_start;
static BOOL worker_live, start_pending, break_on_close;
static unsigned worker_starts, worker_shutdowns, free_commands;
static void (*after_dev_unlock)(void);
static void (*before_dispatch)(void);
static void (*before_exit)(void);
#endif

#define CHECK(test) do { \
    checks++; \
    if (!(test)) { fprintf(stderr, "%d: %s\n", __LINE__, #test); failures++; } \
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

static void AddHead(struct List *list, struct Node *node)
{
    if (node->list)
    {
        invalid_links++;
        return;
    }
    node->list = list;
    node->ln_Pred = NULL;
    node->ln_Succ = list->lh_Head;
    if (list->last)
        list->lh_Head->ln_Pred = node;
    else
        list->last = node;
    list->lh_Head = node;
}

static void BeginIO(struct IORequest *io)
{
    struct AHIRequest *ahi = (struct AHIRequest *)io;

    if (ahi_starts < 64)
        ahi_log[ahi_starts] = (struct WriteLog){ ahi, ahi->ahir_Link, ahi->ahir_Std.io_Data,
            ahi->ahir_Std.io_Length, ahi->ahir_Frequency, ahi->ahir_Volume };
    ahi_starts++;
    ahi->ahir_Std.io_Message.mn_Node.ln_Type = NT_MESSAGE;
    ahi->ahir_Std.io_Error = 0;
    ahi->ahir_Std.io_Actual = 0;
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
static struct Task *FindTask(const char *name)
{
    (void)name;
    return current;
}

static void ObtainSemaphore(struct SignalSemaphore *sem)
{
    CHECK(sem->owner == NULL || sem->owner == current);
    sem->owner = current;
    sem->depth++;
}

static void ReleaseSemaphore(struct SignalSemaphore *sem)
{
    CHECK(sem->owner == current && sem->depth != 0);
    if (--sem->depth == 0)
        sem->owner = NULL;
#ifdef FIXTURE_TEST_OPEN_NOWAIT
    if (sem == &emasys0.es_devsem && !sem->depth && after_dev_unlock)
    {
        void (*resume)(void) = after_dev_unlock;

        after_dev_unlock = NULL;
        resume();
    }
#endif
}

static BYTE AllocSignal(LONG requested)
{
    (void)requested;
    for (BYTE bit = 16; bit < 32; bit++)
    {
        ULONG mask = 1UL << bit;

        if (!(current->allocated & mask))
        {
            current->allocated |= mask;
            current->signals &= ~mask;
            return bit;
        }
    }
    return -1;
}

static void FreeSignal(LONG signal)
{
    if (signal >= 0)
        current->allocated &= ~(1UL << signal);
}

static void PutMsg(struct MsgPort *port, struct Message *msg)
{
    msg->mn_Node.ln_Type = NT_MESSAGE;
    AddTail(&port->messages, &msg->mn_Node);
#ifdef FIXTURE_TEST_OPEN_NOWAIT
    if (global_eta && port == global_eta->et_portunits)
    {
        UWORD command = ((struct IOAudio *)msg)->ioa_Request.io_Command;

        if (command == ADCMD_FREE)
            free_commands++;
        if (command == CMD_CLOSE && break_on_close)
        {
            break_on_close = FALSE;
            interrupt_wait = TRUE;
        }
    }
#endif
}

static void ReplyMsg(struct Message *msg)
{
    struct MsgPort *port = msg->mn_ReplyPort;

    if (!port)
    {
        msg->mn_Node.ln_Type = NT_FREEMSG;
        return;
    }
    msg->mn_Node.ln_Type = NT_REPLYMSG;
    AddTail(&port->messages, &msg->mn_Node);
    if (!port->mp_SigTask)
        return;
    if ((port->mp_Flags & PF_ACTION) == PA_SIGNAL)
        Signal(port->mp_SigTask, 1UL << port->mp_SigBit);
    if ((port->mp_Flags & PF_ACTION) == PA_SOFTINT)
        port->softints++;
    if ((port->mp_Flags & PF_ACTION) == PA_CALL)
        port->callback(port);
}

static struct IORequest *CheckIO(struct IORequest *io)
{
    return (io->io_Flags & IOF_QUICK) || io->io_Message.mn_Node.ln_Type != NT_MESSAGE ? io : NULL;
}

static void AbortIO(struct IORequest *ahi)
{
    if (ahi_aborts < 8)
        ahi_aborted[ahi_aborts] = ahi;
    ahi_aborts++;
    ahi->io_Error = IOERR_ABORTED;
    ahi->io_Message.mn_Node.ln_Type = NT_REPLYMSG;
    /* ahi.device also ends the write that waits linked behind this one. */
    for (unsigned ch = 0; global_eta && ch < 4; ch++)
    {
        EUNIT *unit = global_eta->et_units[ch];
        struct AHIRequest *linked[2] = { unit ? &unit->eu_ahireq : NULL,
                                         unit ? &unit->eu_ahilink : NULL };

        for (unsigned n = 0; n < 2; n++)
            if (linked[n] && linked[n]->ahir_Link == (struct AHIRequest *)ahi &&
                linked[n]->ahir_Std.io_Message.mn_Node.ln_Type == NT_MESSAGE)
            {
                linked[n]->ahir_Std.io_Error = IOERR_ABORTED;
                linked[n]->ahir_Std.io_Message.mn_Node.ln_Type = NT_REPLYMSG;
            }
    }
}

static BYTE WaitIO(struct IORequest *ahi)
{
    ahi_waits++;
    if (ahi->io_Message.mn_Node.list)
        Remove(&ahi->io_Message.mn_Node);
    return ahi->io_Error;
}

static ULONG SetSignal(ULONG signals, ULONG mask)
{
    ULONG former = current->signals;
    current->signals = (former & ~mask) | (signals & mask);
    return former;
}

static void Forbid(void) { CHECK(current == &worker); }
static void Delay(ULONG ticks);
static ULONG Wait(ULONG mask);
static void pump_worker(void);
static VOID free_ETask(const ETASK *eta)
{
    CHECK(!eta->et_heldcmd && !eta->et_portunits->messages.last);
    worker_leaving = TRUE;
#ifdef FIXTURE_TEST_OPEN_NOWAIT
    worker_shutdowns++;
#endif
}

#ifdef FIXTURE_TEST_OPEN_NOWAIT
static ULONG GetETaskID(const struct Task *task) { return (task == &worker) ? 1 : 0; }

static void notify_removal(struct Task *task)
{
    struct TaskNotifyMsg msg = { .tnm_Action = TNA_REMOVED, .tnm_Task = task };
    struct Task *previous = current;

    current = task;
    task_hook->h_Entry(task_hook, task, &msg);
    current = previous;
}
#endif

VOID ResetUnit(EUNIT *unit);
VOID ReplyWaitCycles(EUNIT *unit, ETASK *eta);
VOID _CMD_CLEAR(struct IOAudio *audioio, ETASK *eta);
VOID _CMD_UPDATE(struct IOAudio *audioio, ETASK *eta);
VOID _CMD_CLOSE(ETASK *eta);

#include "audio_worker.inc"

static void dispatch_worker(ETASK *eta)
{
    struct IOAudio *request;

    if (flush_incoming)
    {
        FlushUnit(flush_incoming);
        flush_incoming = NULL;
    }
    for (unsigned ch = 0; ch < 4; ch++)
        if (eta->et_ports[ch])
            process_audio_writes(eta, ch);
    while (!worker_leaving && (request = next_units_command(eta)))
        process_UnitsCmd(request, eta);
}

/* A wait consumes only matching signals. Run the worker if the caller blocks. */
static ULONG Wait(ULONG mask)
{
    if (!(current->signals & mask))
        pump_worker();
    if (!(current->signals & mask))
    {
        CHECK(current->signals & mask);
        exit(EXIT_FAILURE);
    }
    return SetSignal(0, mask) & mask;
}

static void Delay(ULONG ticks)
{
    (void)ticks;
    pump_worker();
}

static void pump_worker(void)
{
    struct Task *previous = current;

    if (interrupt_wait)
    {
        interrupt_wait = FALSE;
        Signal(current, SIGBREAKF_CTRL_C);
    }
    if (worker_leaving)
    {
#ifdef FIXTURE_TEST_OPEN_NOWAIT
        if (before_exit)
            before_exit();
        /* Only this second turn returns through DOS to Exec's finaliser. */
        if (task_hook)
            notify_removal(&worker);
        worker_live = FALSE;
#endif
        worker_leaving = FALSE;
        return;
    }

#ifdef FIXTURE_TEST_OPEN_NOWAIT
    if (before_dispatch)
        before_dispatch();
#endif
    current = &worker;
#ifdef FIXTURE_TEST_OPEN_NOWAIT
    if (start_pending)
    {
        start_pending = FALSE;
        ETASK *eta = next_start;

#include "audio_startup.inc"
        if (!eta)
            worker_leaving = TRUE;
    }
    else
#endif
        dispatch_worker(global_eta);
    current = previous;
#ifdef FIXTURE_TEST_OPEN_NOWAIT
    /* A different task can exit after the acknowledgement, before our worker. */
    if (worker_leaving && task_hook)
    {
        struct Task other = { 0 };

        notify_removal(&other);
    }
#endif
}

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

static void test_waitcycle(void)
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
    struct AudioControl pending_write = { .target = &unacknowledged };

    global_eta = &eta;
    emasys0.es_accepting = TRUE;
    eta.et_portunits = &control;
    init_list(&control.messages);
    init_list(&incoming.messages);
    init_list(&reply.messages);
    init_list(&eta.et_allocatelist);
    init_list(&eta.et_locklist);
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
    interrupt_wait = TRUE;
    audio_WAITCYCLE(&cycle);
    CHECK(!interrupt_wait && (caller.signals & SIGBREAKF_CTRL_C));
    CHECK(cycle.ioa_Request.io_Message.mn_Node.list == &unit->eu_waitcyclelist);
    CHECK(!(cycle.ioa_Request.io_Flags & IOF_QUICK));
    CHECK(GetMsg(&reply) == NULL);
    CHECK(reply.mp_SigTask == &recipient);
    ReplyWaitCycles(unit, &eta);
    check_reply(&reply, &cycle, 0);
    CHECK(GetMsg(&reply) == NULL);
    reply.mp_SigTask = &caller;

    unit->eu_ahireq.ahir_Std.io_Message.mn_Node.ln_Type = NT_MESSAGE;
    audio_ABORTIO(&active);
    check_reply(&reply, &active, IOERR_ABORTED);
    CHECK(active.ioa_Request.io_Command == CMD_WRITE);
    CHECK(unit->eu_usingme == NULL && ahi_aborts == 1 && ahi_waits == 1);

    AddTail(&unit->eu_writewaitlist, &queued.ioa_Request.io_Message.mn_Node);
    audio_ABORTIO(&queued);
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
    InitAudioAck(&pending_write.ack);
    PutMsg(&incoming, &pending_write.command.ioa_Request.io_Message);
    ResetUnit(unit);
    check_reply(&reply, &active, IOERR_ABORTED);
    check_reply(&reply, &cached, IOERR_ABORTED);
    check_reply(&reply, &unacknowledged, IOERR_ABORTED);
    check_reply(&reply, &queued, IOERR_ABORTED);
    check_reply(&reply, &cycle, IOERR_ABORTED);
    CHECK(pending_write.ack.done && (caller.signals & (1UL << pending_write.ack.signal)));
    WaitAudioAck(&pending_write.ack);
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

}

#ifdef FIXTURE_TEST_CONTROLS
struct AudioFixture
{
    ETASK eta;
    EUNIT units[4];
    struct MsgPort control, incoming[4], reply, starts;
    UBYTE sample[16];
};

static void init_fixture(struct AudioFixture *fixture)
{
    ETASK *eta = &fixture->eta;

    global_eta = eta;
    emasys0.es_accepting = TRUE;
    caller.signals = 0;
    eta->et_portunits = &fixture->control;
    eta->et_unitmask = 3;
    eta->et_key = 10;
    fixture->reply.mp_SigTask = &caller;
    fixture->reply.mp_SigBit = 3;
    fixture->starts.mp_SigTask = &caller;
    fixture->starts.mp_SigBit = 4;
    init_list(&fixture->reply.messages);
    init_list(&fixture->starts.messages);
    init_list(&fixture->control.messages);
    init_list(&eta->et_allocatelist);
    init_list(&eta->et_locklist);
    for (unsigned ch = 0; ch < 4; ch++)
    {
        EUNIT *unit = &fixture->units[ch];

        eta->et_units[ch] = unit;
        unit->eu_id = ch;
        unit->eu_port = eta->et_ports[ch] = &fixture->incoming[ch];
        unit->eu_clock = 3546895;
        unit->eu_allockey = ch < 2 ? 9 : 0;
        unit->eu_ahireq.ahir_Std.io_Device = &backend;
        init_list(&unit->eu_port->messages);
        init_list(&unit->eu_writewaitlist);
        init_list(&unit->eu_waitcyclelist);
    }
}

static struct IOAudio fixture_request(struct AudioFixture *fixture, UWORD cmd,
                                      UBYTE mask, UBYTE flags)
{
    struct IOAudio audio = request(&fixture->reply, cmd, flags);

    audio.ioa_Request.io_Unit = (struct Unit *)(IPTR)mask;
    audio.ioa_Data = fixture->sample;
    audio.ioa_Length = sizeof(fixture->sample);
    audio.ioa_Period = 200;
    audio.ioa_Volume = 20;
    audio.ioa_Cycles = 3;
    audio.ioa_WriteMsg.mn_ReplyPort = &fixture->starts;
    return audio;
}

static struct AHIRequest *playing_request(EUNIT *unit)
{
    return unit->eu_seghead ? &unit->eu_ahilink : &unit->eu_ahireq;
}

/* The AHI write playing on the channel completes. */
static void complete_cycle(struct AudioFixture *fixture, unsigned channel)
{
    EUNIT *unit = &fixture->units[channel];

    playing_request(unit)->ahir_Std.io_Message.mn_Node.ln_Type = NT_FREEMSG;
    fixture_cycle_done(unit, &fixture->eta);
}

static void read_from_callback(struct MsgPort *port)
{
    struct IOAudio read = request(NULL, CMD_READ, IOF_QUICK);

    CHECK(port->messages.last && current == &caller);
    port->callbacks++;
    if (current == &caller)
    {
        audio_READ(&read);
        CHECK(read.ioa_Request.io_Error == 0);
    }
}

static void test_command_acknowledgements(void)
{
    struct AudioFixture fixture = { 0 };
    struct IOAudio write = fixture_request(&fixture, CMD_WRITE, 1, 0);
    struct IOAudio incoming = fixture_request(&fixture, CMD_WRITE, 1, IOF_QUICK);
    struct IOAudio clear = fixture_request(&fixture, CMD_CLEAR, 1, 0);
    struct IOAudio update = fixture_request(&fixture, CMD_UPDATE, 1, 0);

    init_fixture(&fixture);
    fixture.reply.mp_Flags = PA_CALL;
    fixture.reply.callback = read_from_callback;
    write.ioa_AllocKey = 0;
    interrupt_wait = TRUE;
    audio_WRITE(&write);
    CHECK(!interrupt_wait && (caller.signals & SIGBREAKF_CTRL_C));
    check_reply(&fixture.reply, &write, ADIOERR_NOALLOCATION);

    /* The worker can flush the new WRITE while handling an earlier control. */
    flush_incoming = &fixture.units[0];
    audio_WRITE(&incoming);
    check_reply(&fixture.reply, &incoming, IOERR_ABORTED);

    ULONG reply_signal = 1UL << fixture.reply.mp_SigBit;

    Signal(&caller, reply_signal);
    audio_CLEAR(&clear);
    check_reply(&fixture.reply, &clear, 0);
    audio_UPDATE(&update);
    check_reply(&fixture.reply, &update, 0);
    CHECK((caller.signals & reply_signal) && fixture.reply.callbacks == 4);
    CHECK(GetMsg(&fixture.reply) == NULL);
}

static void test_finish(void)
{
    struct AudioFixture fixture = { 0 };
    EUNIT *unit = &fixture.units[0];
    struct IOAudio first = fixture_request(&fixture, CMD_WRITE, 1, ADIOF_PERVOL);
    struct IOAudio next = fixture_request(&fixture, CMD_WRITE, 1, ADIOF_PERVOL);
    struct IOAudio finish = fixture_request(&fixture, ADCMD_FINISH, 1, IOF_QUICK);

    init_fixture(&fixture);
    _CMD_WRITE(&first, &fixture.eta, unit);
    _CMD_WRITE(&next, &fixture.eta, unit);
    audio_FINISH(&finish);
    CHECK(CheckIO(&finish.ioa_Request) && finish.ioa_Request.io_Error == 0);
    check_reply(&fixture.reply, &first, IOERR_ABORTED);
    CHECK(unit->eu_usingme == &next);
    CHECK(GetMsg(&fixture.reply) == NULL);

    finish = fixture_request(&fixture, ADCMD_FINISH, 1, IOF_QUICK | ADIOF_SYNCCYCLE);
    audio_FINISH(&finish);
    CHECK(CheckIO(&finish.ioa_Request) && finish.ioa_Request.io_Error == 0);
    CHECK(unit->eu_usingme == &next && GetMsg(&fixture.reply) == NULL);
    CHECK(!CheckIO(&next.ioa_Request));
    complete_cycle(&fixture, 0);
    check_reply(&fixture.reply, &next, IOERR_ABORTED);
    CHECK(unit->eu_usingme == NULL && GetMsg(&fixture.reply) == NULL);
}

static void test_synccycle(void)
{
    struct AudioFixture fixture = { 0 };
    struct IOAudio first = fixture_request(&fixture, CMD_WRITE, 1, ADIOF_PERVOL);
    struct IOAudio second = fixture_request(&fixture, CMD_WRITE, 2, ADIOF_PERVOL);
    struct IOAudio pervol = fixture_request(&fixture, ADCMD_PERVOL, 3,
                                            IOF_QUICK | ADIOF_SYNCCYCLE);
    struct IOAudio flush = fixture_request(&fixture, CMD_FLUSH, 3, 0);
    ULONG frequency;

    init_fixture(&fixture);
    _CMD_WRITE(&first, &fixture.eta, &fixture.units[0]);
    _CMD_WRITE(&second, &fixture.eta, &fixture.units[1]);
    frequency = fixture.units[0].eu_clock / first.ioa_Period;
    pervol.ioa_Period = 100;
    pervol.ioa_Volume = 40;
    audio_PERVOL(&pervol);
    CHECK(CheckIO(&pervol.ioa_Request) && pervol.ioa_Request.io_Error == 0);
    CHECK((IPTR)pervol.ioa_Request.io_Unit == 3);
    CHECK(fixture.units[0].eu_freq == frequency && fixture.units[1].eu_freq == frequency);
    /* The caller can reuse the command after the synchronous acknowledgement. */
    pervol.ioa_Volume = 57;
    complete_cycle(&fixture, 0);
    CHECK(fixture.units[0].eu_ahireq.ahir_Frequency == fixture.units[0].eu_clock / 124);
    CHECK(fixture.units[0].eu_ahireq.ahir_Volume == 40 * 1024);
    CHECK(fixture.units[1].eu_ahireq.ahir_Frequency == frequency);
    CHECK(GetMsg(&fixture.reply) == NULL);
    complete_cycle(&fixture, 1);
    CHECK(fixture.units[1].eu_ahireq.ahir_Volume == 40 * 1024);
    CHECK(GetMsg(&fixture.reply) == NULL);

    pervol = fixture_request(&fixture, ADCMD_PERVOL, 3, ADIOF_SYNCCYCLE);
    audio_PERVOL(&pervol);
    check_reply(&fixture.reply, &pervol, 0);
    audio_FLUSH(&flush);
    check_reply(&fixture.reply, &first, IOERR_ABORTED);
    check_reply(&fixture.reply, &second, IOERR_ABORTED);
    check_reply(&fixture.reply, &flush, 0);
    CHECK(GetMsg(&fixture.reply) == NULL);
    first = fixture_request(&fixture, CMD_WRITE, 1, 0);
    _CMD_WRITE(&first, &fixture.eta, &fixture.units[0]);
    complete_cycle(&fixture, 0);
    CHECK(fixture.units[0].eu_ahireq.ahir_Volume == 40 * 1024);
}

static void test_lock(void)
{
    struct AudioFixture fixture = { 0 };
    struct IOAudio lock = fixture_request(&fixture, ADCMD_LOCK, 3, IOF_QUICK);
    struct IOAudio steal = fixture_request(&fixture, ADCMD_ALLOCATE, 0, 0);
    struct IOAudio nowait = fixture_request(&fixture, ADCMD_ALLOCATE, 0,
                                            IOF_QUICK | ADIOF_NOWAIT);
    struct IOAudio release = fixture_request(&fixture, ADCMD_FREE, 1, IOF_QUICK);
    UBYTE combination = 1;

    init_fixture(&fixture);
    steal.ioa_AllocKey = nowait.ioa_AllocKey = 0;
    steal.ioa_Data = nowait.ioa_Data = &combination;
    steal.ioa_Length = nowait.ioa_Length = 1;
    steal.ioa_Request.io_Message.mn_Node.ln_Pri = 10;
    nowait.ioa_Request.io_Message.mn_Node.ln_Pri = 10;

    audio_LOCK(&lock);
    CHECK(!CheckIO(&lock.ioa_Request));
    CHECK(GetMsg(&fixture.reply) == NULL);
    audio_ALLOCATE(&steal);
    check_reply(&fixture.reply, &lock, ADIOERR_CHANNELSTOLEN);
    CHECK((IPTR)lock.ioa_Request.io_Unit == 3);
    CHECK(!CheckIO(&steal.ioa_Request) && fixture.units[0].eu_allockey == 9);
    audio_ALLOCATE(&nowait);
    CHECK(CheckIO(&nowait.ioa_Request) && nowait.ioa_Request.io_Error == ADIOERR_ALLOCFAILED);
    CHECK(fixture.eta.et_allocated == 1);
    CHECK(fixture.units[0].eu_allockey == 9 && GetMsg(&fixture.reply) == NULL);
    audio_FREE(&release);
    check_reply(&fixture.reply, &steal, 0);
    CHECK(GetMsg(&fixture.reply) == NULL);
    CHECK(fixture.eta.et_unitmask == 3 && fixture.units[0].eu_allockey != 9);

    lock = fixture_request(&fixture, ADCMD_LOCK, 2, IOF_QUICK);
    audio_LOCK(&lock);
    audio_ABORTIO(&lock);
    check_reply(&fixture.reply, &lock, IOERR_ABORTED);
    lock = fixture_request(&fixture, ADCMD_LOCK, 2, IOF_QUICK);
    audio_LOCK(&lock);
    release = fixture_request(&fixture, ADCMD_FREE, 2, IOF_QUICK);
    audio_FREE(&release);
    check_reply(&fixture.reply, &lock, 0);
    CHECK((IPTR)lock.ioa_Request.io_Unit == 0);
    lock = fixture_request(&fixture, ADCMD_LOCK, 3, 0);
    audio_LOCK(&lock);
    check_reply(&fixture.reply, &lock, ADIOERR_NOALLOCATION);
    CHECK(GetMsg(&fixture.reply) == NULL);
}

#ifdef FIXTURE_TEST_OPEN_NOWAIT
static void test_locked_nowait(void)
{
    struct AudioFixture fixture = { 0 };
    struct MsgPort lock_reply = { .mp_SigTask = &recipient, .mp_SigBit = 5 };
    struct IOAudio lock = fixture_request(&fixture, ADCMD_LOCK, 1, IOF_QUICK);
    struct IOAudio allocate = fixture_request(&fixture, ADCMD_ALLOCATE, 0,
                                              IOF_QUICK | ADIOF_NOWAIT);
    struct IORequest *io = &allocate.ioa_Request;
    UBYTE combination = 1;

    init_fixture(&fixture);
    init_list(&lock_reply.messages);
    recipient.signals = 0;
    lock.ioa_Request.io_Message.mn_ReplyPort = &lock_reply;
    allocate.ioa_AllocKey = 0;
    allocate.ioa_Data = &combination;
    allocate.ioa_Length = 1;
    io->io_Message.mn_Node.ln_Pri = fixture.units[0].eu_pri + 1;

    /* With no lock, this priority would let the request steal channel 0. */
    audio_LOCK(&lock);
    CHECK(!CheckIO(&lock.ioa_Request) && GetMsg(&lock_reply) == NULL);
    audio_ALLOCATE(&allocate);

    CHECK(CheckIO(io) == io && (io->io_Flags & IOF_QUICK));
    CHECK(io->io_Error == ADIOERR_ALLOCFAILED && io->io_Unit == NULL);
    CHECK(io->io_Message.mn_Node.list == NULL && fixture.eta.et_allocated == 0);
    CHECK(fixture.units[0].eu_allockey == 9 && fixture.eta.et_heldlocks == 1);
    CHECK(GetMsg(&fixture.reply) == NULL);
    check_reply(&lock_reply, &lock, ADIOERR_CHANNELSTOLEN);
    CHECK(recipient.signals & (1UL << lock_reply.mp_SigBit));
    CHECK(GetMsg(&lock_reply) == NULL);
}

#define GM_UNIQUENAME(name) fixture_##name
typedef struct audiobase *LIBBASETYPEPTR;
typedef char *STRPTR;
struct TagItem { ULONG ti_Tag; IPTR ti_Data; };
struct Process { struct Task pr_Task; };
static unsigned blocked_open_waits;

static LONG TaskBody(void) { return 0; }

static struct Process *CreateNewProc(const struct TagItem *tags)
{
    static struct Process process;

    CHECK(tags[0].ti_Tag == NP_Entry && tags[0].ti_Data == (IPTR)&TaskBody);
    CHECK(!start_pending && !worker_live);
    worker_starts++;
    start_pending = TRUE;
    worker_live = TRUE;
    return &process;
}

static struct Task *FindTaskByPID(ULONG id)
{
    /* Dispatched between the Running and Ready scans, still in TaskBody. */
    if (worker_leaving && before_exit)
        return NULL;
    return (id == GetETaskID(&worker) && worker_live) ? &worker : NULL;
}

#define AROS_UFH3(result, name, a, b, c) result name(a, b, c)
#define AROS_UFHA(type, name, reg) type name
#define AROS_USERFUNC_INIT
#define AROS_USERFUNC_EXIT

static APTR OpenResource(const char *name)
{
    (void)name;
    return &task_hook;
}

static BOOL AddTaskNotifyHook(struct Hook *hook)
{
    if (task_hook)
        return FALSE;
    task_hook = hook;
    return TRUE;
}

static void RemTaskNotifyHook(struct Hook *hook)
{
    if (task_hook == hook)
        task_hook = NULL;
}

static BOOL AttemptSemaphore(struct SignalSemaphore *sem)
{
    if (sem->owner && sem->owner != current)
        return FALSE;
    ObtainSemaphore(sem);
    return TRUE;
}

static BOOL InitESYS(void) { return OKEY; }
static void FreeESYS(void) {}

#include "audio_lifecycle.inc"

static void device_begin_io(struct IORequest *io)
{
    CHECK(emasys0.es_devsem.depth != 0);
    io->io_Error = 0;
    io->io_Message.mn_Node.ln_Type = NT_MESSAGE;
    if (io->io_Command == ADCMD_ALLOCATE)
        audio_ALLOCATE((struct IOAudio *)io);
    else if (io->io_Command == ADCMD_FREE)
    {
        audio_FREE((struct IOAudio *)io);
    }
}

static BYTE device_wait_io(struct IORequest *io)
{
    if (!CheckIO(io))
    {
        CHECK(io->io_Command == ADCMD_ALLOCATE && emasys0.es_devsem.depth != 0);
        blocked_open_waits++;
        /* Cancel the blocked request so the baseline test completes. */
        audio_ABORTIO((struct IOAudio *)io);
    }
    if (io->io_Message.mn_Node.ln_Type == NT_REPLYMSG)
        Remove(&io->io_Message.mn_Node);
    return io->io_Error;
}

#define BeginIO device_begin_io
#define WaitIO device_wait_io
#include "audio_open_vectors.inc"
#undef WaitIO
#undef BeginIO

/* Model the single-base generated vectors and their symbol-set helpers. */
static BOOL open_device(struct audiobase *base, struct IORequest *io)
{
    if (!fixture_Open(base, io, 0, 0))
    {
        if (io->io_Error >= 0)
            io->io_Error = IOERR_OPENFAIL;
        return FALSE;
    }
    base->Dev.dd_Library.lib_OpenCnt++;
    base->Dev.dd_Library.lib_Flags &= ~LIBF_DELEXP;
    io->io_Message.mn_Node.ln_Type = NT_REPLYMSG;
    return TRUE;
}

static BOOL expunge_device(struct audiobase *base)
{
    if (base->Dev.dd_Library.lib_OpenCnt == 0 && fixture_Expunge(base))
    {
        CHECK(!worker_live && !task_hook);
        return TRUE;
    }
    base->Dev.dd_Library.lib_Flags |= LIBF_DELEXP;
    return FALSE;
}

static BOOL close_device(struct audiobase *base, struct IORequest *io)
{
    if (!fixture_Close(base, io))
        return FALSE;
    if (!base->OpenCount)
        CHECK(!worker_live && !task_hook);
    base->Dev.dd_Library.lib_OpenCnt--;
    return base->Dev.dd_Library.lib_OpenCnt == 0 &&
           (base->Dev.dd_Library.lib_Flags & LIBF_DELEXP) && expunge_device(base);
}

static void init_lifetime_fixture(struct AudioFixture *fixture)
{
    init_fixture(fixture);
    global_eta = NULL;
    emasys0.es_accepting = FALSE;
    next_start = &fixture->eta;
}


static void test_open_nowait(void)
{
    struct AudioFixture fixture = { 0 };
    struct audiobase base = { 0 };
    struct IOAudio owner = fixture_request(&fixture, CMD_READ, 3, 0);
    struct IOAudio lock = fixture_request(&fixture, ADCMD_LOCK, 1, IOF_QUICK);
    struct IOAudio opening = fixture_request(&fixture, CMD_READ, 0, ADIOF_PERVOL);
    struct IOAudio poll = fixture_request(&fixture, ADCMD_ALLOCATE, 0, ADIOF_NOWAIT);
    UBYTE combination = 1;

    init_lifetime_fixture(&fixture);
    owner.ioa_Length = 0;
    CHECK(open_device(&base, (struct IORequest *)&owner));
    owner.ioa_Request.io_Device = (struct Device *)&base;
    opening.ioa_Data = poll.ioa_Data = &combination;
    opening.ioa_Length = poll.ioa_Length = 1;
    opening.ioa_Request.io_Message.mn_Node.ln_Pri = 10;
    poll.ioa_Request.io_Message.mn_Node.ln_Pri = 10;
    poll.ioa_AllocKey = 0;

    /* A failed open can carry the existing allocation's key. */
    audio_LOCK(&lock);
    CHECK(!open_device(&base, (struct IORequest *)&opening));
    CHECK(blocked_open_waits == 0 && emasys0.es_devsem.depth == 0);
    CHECK(opening.ioa_Request.io_Error == ADIOERR_ALLOCFAILED);
    CHECK(opening.ioa_Request.io_Command == CMD_READ);
    CHECK(opening.ioa_Request.io_Flags == ADIOF_PERVOL);
    CHECK(opening.ioa_Request.io_Unit == NULL && opening.ioa_AllocKey == 9);
    CHECK(free_commands == 0 && fixture.units[0].eu_allockey == 9);
    CHECK(worker_shutdowns == 0);
    CHECK(fixture.eta.et_heldlocks == 1 && fixture.eta.et_allocated == 0);
    check_reply(&fixture.reply, &lock, ADIOERR_CHANNELSTOLEN);
    CHECK(GetMsg(&fixture.reply) == NULL);

    audio_ALLOCATE(&poll);
    CHECK(fixture.eta.et_allocated == 0);
    if (CheckIO(&poll.ioa_Request))
        check_reply(&fixture.reply, &poll, ADIOERR_ALLOCFAILED);
    else
    {
        CHECK(FALSE);
        audio_ABORTIO(&poll);
        GetMsg(&fixture.reply);
    }
    CHECK(GetMsg(&fixture.reply) == NULL);

    close_device(&base, &owner.ioa_Request);
    CHECK(emasys0.es_devsem.depth == 0 && free_commands == 1);
    CHECK(fixture.eta.et_heldlocks == 0 && fixture.units[0].eu_allockey == 0);
    CHECK(worker_shutdowns == 1);

    opening.ioa_Data = NULL;
    CHECK(!open_device(&base, (struct IORequest *)&opening));
    CHECK(opening.ioa_Request.io_Error == IOERR_BADADDRESS);
    CHECK(worker_shutdowns == 2 && free_commands == 1);

    opening.ioa_Data = &combination;
    opening.ioa_AllocKey = 0;
    CHECK(open_device(&base, (struct IORequest *)&opening));
    CHECK(opening.ioa_Request.io_Error == 0 && opening.ioa_AllocKey != 0);
    CHECK((IPTR)opening.ioa_Request.io_Unit == 1);
    CHECK(emasys0.es_devsem.depth == 0 && GetMsg(&fixture.reply) == NULL);
    close_device(&base, &opening.ioa_Request);
}

static struct audiobase *overlap_base;
static struct IOAudio *overlap_request;
static unsigned overlap_public_count;

static void open_from_peer(void)
{
    struct Task *previous = current;

    current = &recipient;
    CHECK(overlap_base->Dev.dd_Library.lib_OpenCnt == overlap_public_count);
    CHECK(open_device(overlap_base, &overlap_request->ioa_Request));
    current = previous;
}

static void test_overlapping_opens(void)
{
    struct AudioFixture fixture = { 0 };
    struct audiobase base = { 0 };
    struct IOAudio first = request(NULL, CMD_READ, 0);
    struct IOAudio peer = request(NULL, CMD_READ, 0);
    struct IOAudio reopened = request(NULL, CMD_READ, 0);
    unsigned starts = worker_starts;

    init_lifetime_fixture(&fixture);
    overlap_base = &base;
    overlap_request = &peer;
    overlap_public_count = 0;
    after_dev_unlock = open_from_peer;
    CHECK(open_device(&base, &first.ioa_Request));
    CHECK(worker_starts == starts + 1 && base.Dev.dd_Library.lib_OpenCnt == 2);
    close_device(&base, &first.ioa_Request);
    CHECK(worker_live && base.Dev.dd_Library.lib_OpenCnt == 1);

    overlap_request = &reopened;
    overlap_public_count = 1;
    after_dev_unlock = open_from_peer;
    close_device(&base, &peer.ioa_Request);
    CHECK(worker_starts == starts + 2 && worker_live && global_eta == &fixture.eta);
    close_device(&base, &reopened.ioa_Request);
}

static struct audiobase *expunge_base;

static void expunge_at_zero_count(void)
{
    struct Task *previous = current;

    before_dispatch = NULL;
    current = &recipient;
    CHECK(expunge_base->Dev.dd_Library.lib_OpenCnt == 0 && !expunge_device(expunge_base));
    current = previous;
}

static void expunge_during_exit(void)
{
    struct Task *previous = current;

    /* The lifecycle semaphore also permits recursive acquisition by its owner. */
    BOOL missed = worker_live && worker_leaving && !FindTaskByPID(GetETaskID(&worker));
    BOOL deferred = !fixture_Expunge(expunge_base);

    current = (previous == &caller) ? &recipient : &caller;
    if (missed && deferred && !fixture_Expunge(expunge_base))
        before_exit = NULL;
    current = previous;
}

static void test_worker_expunge(void)
{
    struct AudioFixture fixture = { 0 };
    struct audiobase base = { 0 };
    struct IOAudio opening = request(NULL, CMD_READ, 0);

    init_lifetime_fixture(&fixture);
    expunge_base = &base;
    before_dispatch = expunge_at_zero_count;
    after_dev_unlock = expunge_at_zero_count;
    CHECK(open_device(&base, &opening.ioa_Request) && !before_dispatch);
    base.Dev.dd_Library.lib_Flags |= LIBF_DELEXP;
    before_exit = expunge_during_exit;
    current = &recipient;
    CHECK(close_device(&base, &opening.ioa_Request) && !before_exit && !task_hook);
    current = &caller;
    CHECK(!worker_live && !global_eta && base.Expunging);
    CHECK(!open_device(&base, &opening.ioa_Request) &&
          opening.ioa_Request.io_Error == IOERR_OPENFAIL && !worker_live);
}

static void reject_during_stop(void)
{
    struct MsgPort *port = global_eta->et_portunits;
    struct IOAudio *head = (struct IOAudio *)port->messages.lh_Head;
    struct IOAudio completed = request(NULL, CMD_READ, IOF_QUICK);
    struct IOAudio late = request(NULL, CMD_READ, IOF_QUICK);
    struct Task *previous = current;

    if (!port->messages.last || head->ioa_Request.io_Command != CMD_CLOSE)
        return;

    before_dispatch = NULL;
    completed.ioa_Request.io_Message.mn_Node.ln_Type = NT_REPLYMSG;
    current = &recipient;
    CHECK(audio_ABORTIO(&completed) == IOERR_ABORTED);
    audio_READ(&late);
    CHECK(late.ioa_Request.io_Error == IOERR_ABORTED && late.ioa_Data == NULL &&
          port->messages.last == &head->ioa_Request.io_Message.mn_Node);
    current = previous;
}

static void test_lifecycle_acknowledgements(BOOL exhaust_signals)
{
    struct AudioFixture fixture = { 0 };
    struct audiobase base = { 0 };
    struct MsgPort port = { .mp_Flags = (exhaust_signals) ? PA_IGNORE : PA_SOFTINT };
    struct IOAudio opening = request(&port, CMD_READ, 0);
    unsigned shutdowns = worker_shutdowns;

    init_lifetime_fixture(&fixture);
    init_list(&port.messages);
    port.mp_SigTask = &port;
    if (exhaust_signals)
        caller.allocated = UINT32_MAX;
    Signal(&caller, SIGBREAKF_CTRL_C);
    interrupt_wait = TRUE;
    CHECK(open_device(&base, &opening.ioa_Request) && !start_pending);
    CHECK(global_eta == &fixture.eta && (caller.signals & SIGBREAKF_CTRL_C));

    caller.signals = 0;
    break_on_close = TRUE;
    before_dispatch = reject_during_stop;
    close_device(&base, &opening.ioa_Request);
    CHECK(!before_dispatch);
    caller.allocated = 0;
    CHECK((caller.signals & SIGBREAKF_CTRL_C) && worker_shutdowns == shutdowns + 1 &&
          !fixture.control.messages.last && opening.ioa_Request.io_Command == CMD_READ);
    CHECK(opening.ioa_Request.io_Message.mn_Node.ln_Type == NT_MESSAGE &&
          opening.ioa_Request.io_Message.mn_ReplyPort == &port && GetMsg(&port) == NULL &&
          port.softints == 0);

    next_start = NULL;
    interrupt_wait = TRUE;
    expunge_base = &base;
    before_exit = expunge_during_exit;
    CHECK(!open_device(&base, &opening.ioa_Request));
    CHECK(opening.ioa_Request.io_Error == IOERR_OPENFAIL && !worker_live &&
          !start_pending && (caller.signals & SIGBREAKF_CTRL_C));
    CHECK(expunge_device(&base) && !before_exit && !task_hook);
    if (worker_leaving)
        pump_worker(); /* Finish a premature return before the next case. */
}

#endif

#ifdef FIXTURE_TEST_STOP_START
static void test_stop_start(void)
{
    struct AudioFixture fixture = { 0 };
    EUNIT *unit = &fixture.units[0];
    struct IOAudio first = fixture_request(&fixture, CMD_WRITE, 1,
                                            ADIOF_PERVOL | ADIOF_WRITEMESSAGE);
    struct IOAudio next = fixture_request(&fixture, CMD_WRITE, 1, ADIOF_PERVOL);
    struct IOAudio last = fixture_request(&fixture, CMD_WRITE, 1, ADIOF_PERVOL);
    struct IOAudio stop = fixture_request(&fixture, CMD_STOP, 1, IOF_QUICK);
    struct IOAudio start = fixture_request(&fixture, CMD_START, 1, 0);
    struct IOAudio wait = fixture_request(&fixture, ADCMD_WAITCYCLE, 1, IOF_QUICK);
    struct IOAudio read = fixture_request(&fixture, CMD_READ, 1, IOF_QUICK);
    unsigned submissions;

    init_fixture(&fixture);
    first.ioa_Cycles = 2;
    next.ioa_Cycles = 1;
    last.ioa_Cycles = 1;
    _CMD_WRITE(&first, &fixture.eta, unit);
    _CMD_WRITE(&next, &fixture.eta, unit);
    CHECK(GetMsg(&fixture.starts) == &first.ioa_WriteMsg);
    complete_cycle(&fixture, 0);
    CHECK(unit->eu_actcycles == 1);
    audio_WAITCYCLE(&wait);
    playing_request(unit)->ahir_Std.io_Actual = 5;
    audio_STOP(&stop);
    CHECK(unit->eu_usingme == &first && unit->eu_status & UNIT_STOP);
    CHECK(!CheckIO(&first.ioa_Request) && unit->eu_actcycles == 1);
    CHECK(!CheckIO(&wait.ioa_Request));
    CHECK(GetMsg(&fixture.reply) == NULL);
    audio_READ(&read);
    CHECK(read.ioa_Data == NULL);
    submissions = ahi_starts;
    audio_STOP(&stop);
    _CMD_WRITE(&last, &fixture.eta, unit);
    CHECK(ahi_starts == submissions);
    audio_START(&start);
    check_reply(&fixture.reply, &start, 0);
    CHECK(unit->eu_usingme == &first && ahi_starts == submissions + 1);
    audio_READ(&read);
    CHECK(read.ioa_Data == (UBYTE *)&first);
    CHECK(unit->eu_ahireq.ahir_Std.io_Data == fixture.sample + 5);
    CHECK(unit->eu_ahireq.ahir_Std.io_Length == sizeof(fixture.sample) - 5);
    CHECK(GetMsg(&fixture.starts) == NULL);
    start = fixture_request(&fixture, CMD_START, 1, IOF_QUICK);
    audio_START(&start);
    CHECK(ahi_starts == submissions + 1 && unit->eu_audioio == &next);
    complete_cycle(&fixture, 0);
    check_reply(&fixture.reply, &first, 0);
    check_reply(&fixture.reply, &wait, 0);
    CHECK(unit->eu_usingme == &next);
    complete_cycle(&fixture, 0);
    check_reply(&fixture.reply, &next, 0);
    CHECK(unit->eu_usingme == &last);
    complete_cycle(&fixture, 0);
    check_reply(&fixture.reply, &last, 0);
    CHECK(!unit->eu_usingme && GetMsg(&fixture.reply) == NULL);
}

static void test_stop_edge_cases(void)
{
    struct AudioFixture fixture = { 0 };
    EUNIT *unit = &fixture.units[0];
    struct IOAudio first = fixture_request(&fixture, CMD_WRITE, 1, ADIOF_PERVOL);
    struct IOAudio second = fixture_request(&fixture, CMD_WRITE, 1, ADIOF_PERVOL);
    struct IOAudio stop = fixture_request(&fixture, CMD_STOP, 1, IOF_QUICK);
    struct IOAudio start = fixture_request(&fixture, CMD_START, 1, IOF_QUICK);
    unsigned submissions;

    init_fixture(&fixture);
    first.ioa_Cycles = second.ioa_Cycles = 1;
    submissions = ahi_starts;
    audio_STOP(&stop);
    _CMD_WRITE(&first, &fixture.eta, unit);
    _CMD_WRITE(&second, &fixture.eta, unit);
    CHECK(ahi_starts == submissions && unit->eu_usingme == NULL);
    audio_START(&start);
    CHECK(ahi_starts == submissions + 1 && unit->eu_usingme == &first);
    audio_STOP(&stop);
    submissions = ahi_starts;
    audio_ABORTIO(&first);
    check_reply(&fixture.reply, &first, IOERR_ABORTED);
    CHECK(ahi_starts == submissions && unit->eu_usingme == NULL);
    audio_START(&start);
    CHECK(ahi_starts == submissions + 1 && unit->eu_usingme == &second);
    CHECK(GetMsg(&fixture.reply) == NULL);
}
#endif

#ifdef FIXTURE_TEST_STOP_WAITCYCLE
static void test_stop_waitcycle(void)
{
    struct AudioFixture fixture = { 0 };
    EUNIT *unit = &fixture.units[0];
    struct IOAudio write = fixture_request(&fixture, CMD_WRITE, 1, ADIOF_PERVOL);
    struct IOAudio first = fixture_request(&fixture, ADCMD_WAITCYCLE, 1, IOF_QUICK);
    struct IOAudio second = fixture_request(&fixture, ADCMD_WAITCYCLE, 1, 0);
    struct IOAudio stop = fixture_request(&fixture, CMD_STOP, 1, IOF_QUICK);
    struct IOAudio start = fixture_request(&fixture, CMD_START, 1, IOF_QUICK);
    struct IOAudio flush = fixture_request(&fixture, CMD_FLUSH, 1, IOF_QUICK);

    init_fixture(&fixture);
    _CMD_WRITE(&write, &fixture.eta, unit);
    audio_WAITCYCLE(&first);
    audio_WAITCYCLE(&second);
    audio_STOP(&stop);
    CHECK(!CheckIO(&first.ioa_Request) && !CheckIO(&second.ioa_Request));
    CHECK(GetMsg(&fixture.reply) == NULL);
    audio_START(&start);
    CHECK(!CheckIO(&first.ioa_Request) && !CheckIO(&second.ioa_Request));
    CHECK(GetMsg(&fixture.reply) == NULL);
    complete_cycle(&fixture, 0);
    check_reply(&fixture.reply, &first, 0);
    check_reply(&fixture.reply, &second, 0);
    CHECK(!CheckIO(&write.ioa_Request) && GetMsg(&fixture.reply) == NULL);

    first = fixture_request(&fixture, ADCMD_WAITCYCLE, 1, IOF_QUICK);
    audio_WAITCYCLE(&first);
    audio_STOP(&stop);
    CHECK(!CheckIO(&first.ioa_Request));
    audio_FLUSH(&flush);
    check_reply(&fixture.reply, &write, IOERR_ABORTED);
    check_reply(&fixture.reply, &first, IOERR_ABORTED);
    CHECK(GetMsg(&fixture.reply) == NULL);
}
#endif

#ifdef FIXTURE_TEST_PERVOL
#include "test_audio_native_pervol_cases.inc"
#endif
#endif

int main(void)
{
#ifdef FIXTURE_TEST_CONTROLS
#if defined(FIXTURE_TEST_OPEN_NOWAIT)
    test_locked_nowait();
    test_open_nowait();
    test_lifecycle_acknowledgements(FALSE);
    test_lifecycle_acknowledgements(TRUE);
    test_overlapping_opens();
    test_worker_expunge();
#elif defined(FIXTURE_TEST_STOP_WAITCYCLE)
    test_stop_waitcycle();
#elif defined(FIXTURE_TEST_STOP_START)
    test_stop_start();
    test_stop_edge_cases();
#elif defined(FIXTURE_TEST_PERVOL)
    test_segmented_cycle();
    test_short_cycles();
    test_live_pervol();
    test_synccycle_segments();
    test_abort_segments();
    test_stop_segments();
    test_queued_pervol();
#else
    test_command_acknowledgements();
    test_finish();
    test_synccycle();
    test_lock();
#endif
    CHECK(invalid_links == 0);
#else
    test_waitcycle();
#endif
    printf("%u checks, %u failures\n", checks, failures);
    return failures ? EXIT_FAILURE : EXIT_SUCCESS;
}
