/*
 * Copyright (C) 2026, The AROS Development Team. All rights reserved.
 */

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef void VOID;
typedef void *APTR;
typedef uintptr_t IPTR;
typedef int32_t LONG;
typedef uint32_t ULONG;
typedef uint16_t UWORD;
typedef uint8_t UBYTE;
typedef int8_t BYTE;
typedef int16_t WORD;
typedef uint64_t UQUAD;
typedef bool BOOL;
typedef LONG Fixed;
typedef const UBYTE *CONST_STRPTR;
typedef char *STRPTR;
typedef ULONG Tag;

#define TRUE true
#define FALSE false
#define D(log)

struct Task { ULONG signals, allocated; };
struct SignalSemaphore { struct Task *owner; unsigned depth; };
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
struct Message { struct Node mn_Node; struct MsgPort *mn_ReplyPort; UWORD mn_Length; };
struct Unit { IPTR number; };
struct Device
{
    struct { unsigned lib_Version, lib_OpenCnt, lib_Flags; } dd_Library;
};
struct Library;
struct GfxBase { ULONG DisplayFlags; };
struct Process { struct Task pr_Task; };

#define timeval AudioModelTimeval
struct timeval { ULONG tv_secs, tv_micro; };

#include "audio_worker_config.inc"
#include "audio_io_types.inc"
#include "audio_worker_types.inc"

ETASK *global_eta;
ESYS emasys0;
TSYS ematsys0;

static struct Task caller, recipient, worker;
static struct Task *current = &caller;
static struct Device ahi_device, timer_device;
static struct Unit ahi_unit = { AHI_DEFAULT_UNIT }, timer_unit = { UNIT_MICROHZ };
static struct GfxBase graphics = { PAL };
static unsigned invalid_links, checks, failures;
static BOOL interrupt_wait, worker_leaving;

#define MODEL_PCM_FRAMES (AUDIO_PRIMER_FRAMES + 32 * AUDIO_MIX_FRAMES)
static struct
{
    UQUAD now, alarm, end[2];
    struct timerequest *timer;
    struct AHIRequest *queue[2];
    unsigned pending, sent, aborts, waits, timer_aborts, timer_waits;
    unsigned freed_mask, freed_lockmask;
    WORD freed_key;
    unsigned ports, requests, opened;
    ULONG frames;
    LONG pcm[MODEL_PCM_FRAMES][2];
    BOOL held, fail_timer, miss_abort;
} model;

static struct IORequest *watched_control;
static void (*before_dispatch)(void);
#ifdef FIXTURE_TEST_OPEN_NOWAIT
struct Hook;
typedef IPTR (*HOOKFUNC)(struct Hook *, struct Task *, struct TaskNotifyMsg *);
struct Hook { HOOKFUNC h_Entry; };
static struct Hook *task_hook;
static BOOL worker_live, start_pending, break_on_close, seed_open;
static unsigned worker_starts, worker_shutdowns, free_commands;
static void (*after_dev_unlock)(void);
static void (*before_exit)(void);
#endif

#define CHECK(test) do { \
    checks++; \
    if (!(test)) { fprintf(stderr, "%d: %s\n", __LINE__, #test); failures++; } \
} while (0)

static void NewList(struct List *list)
{
    *list = (struct List){ .lh_Head = &list->tail };
}

static BOOL IsListEmpty(const struct List *list)
{
    return list->lh_Head == &list->tail;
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

    if (IsListEmpty(list))
        return NULL;
    Remove(node);
    return node;
}

static struct Message *GetMsg(struct MsgPort *port)
{
    return (struct Message *)RemHead(&port->messages);
}

static void Signal(struct Task *task, ULONG mask) { task->signals |= mask; }

static struct Task *FindTask(CONST_STRPTR name)
{
    (void)name;
    return current;
}

static ULONG GetETaskID(const struct Task *task) { return (task == &worker) ? 1 : 0; }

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
    BYTE first = (requested < 0) ? 16 : requested;
    BYTE end = (requested < 0) ? 32 : first + 1;

    for (BYTE bit = first; bit < end; bit++)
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

static struct IORequest *CheckIO(struct IORequest *io)
{
    return ((io->io_Flags & IOF_QUICK) || io->io_Message.mn_Node.ln_Type != NT_MESSAGE) ? io : NULL;
}

static void ReplyMsg(struct Message *msg)
{
    struct MsgPort *port = msg->mn_ReplyPort;

    if (watched_control && current == &worker)
    {
        CHECK(!CheckIO(watched_control));
        if (msg == &watched_control->io_Message)
            watched_control = NULL;
    }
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

static APTR AllocMem(IPTR size, ULONG flags)
{
    CHECK(flags & MEMF_CLEAR);
    return calloc(1, size);
}

static void FreeMem(APTR mem, IPTR size)
{
    ETASK *eta = mem;

    CHECK(size == sizeof(*eta));
    CHECK(!model.timer && !model.pending && !model.ports && !model.requests && !model.opened);
    model.freed_mask = eta->et_unitmask;
    model.freed_lockmask = eta->et_heldlocks;
    model.freed_key = eta->et_units[0].eu_allockey;
    free(mem);
}

static struct MsgPort *CreateMsgPort(void)
{
    struct MsgPort *port = calloc(1, sizeof(*port));
    BYTE bit = AllocSignal(-1);

    if (!port || bit < 0)
        exit(EXIT_FAILURE);
    port->mp_SigTask = current;
    port->mp_SigBit = bit;
    NewList(&port->messages);
    model.ports++;
    return port;
}

static void DeleteMsgPort(struct MsgPort *port)
{
    CHECK(IsListEmpty(&port->messages));
    FreeSignal(port->mp_SigBit);
    model.ports--;
    free(port);
}

static APTR CreateIORequest(struct MsgPort *port, ULONG size)
{
    struct IORequest *io = calloc(1, size);

    if (!io)
        exit(EXIT_FAILURE);
    io->io_Message.mn_ReplyPort = port;
    io->io_Message.mn_Length = size;
    io->io_Message.mn_Node.ln_Type = NT_FREEMSG;
    model.requests++;
    return io;
}

static void DeleteIORequest(APTR mem)
{
    CHECK(CheckIO(mem));
    model.requests--;
    free(mem);
}

static LONG OpenDevice(CONST_STRPTR name, IPTR unit, struct IORequest *io, ULONG flags)
{
    CHECK(!flags);
    if (strcmp((const char *)name, TIMERNAME) == 0)
    {
        CHECK(unit == UNIT_MICROHZ && io->io_Message.mn_Length == sizeof(struct timerequest));
        if (model.fail_timer)
            return IOERR_OPENFAIL;
        io->io_Device = &timer_device;
        io->io_Unit = &timer_unit;
    }
    else
    {
        CHECK(strcmp((const char *)name, "ahi.device") == 0 && unit == AHI_DEFAULT_UNIT);
        CHECK(io->io_Message.mn_Length == sizeof(struct AHIRequest));
        CHECK(((struct AHIRequest *)io)->ahir_Version == 6);
        io->io_Device = &ahi_device;
        io->io_Unit = &ahi_unit;
    }
    model.opened++;
    return 0;
}

static void CloseDevice(struct IORequest *io)
{
    CHECK(!model.timer && !model.pending && CheckIO(io));
    model.opened--;
}

static struct Library *OpenLibrary(CONST_STRPTR name, ULONG version)
{
    CHECK(strcmp((const char *)name, "graphics.library") == 0 && !version);
    return (struct Library *)&graphics;
}

static void CloseLibrary(const struct Library *lib) { CHECK(lib == (struct Library *)&graphics); }

static void model_uptime(const struct Device *timer, struct timeval *time)
{
    CHECK(timer == &timer_device);
    time->tv_secs = model.now / AUDIO_US_PER_SEC;
    time->tv_micro = model.now % AUDIO_US_PER_SEC;
}
#define GetUpTime(time) model_uptime(TimerBase, time)

static UQUAD frame_time(UQUAD frame)
{
    return (frame * AUDIO_US_PER_SEC + AUDIO_MIX_RATE - 1) / AUDIO_MIX_RATE;
}

static void begin_timer(struct timerequest *timer)
{
    struct IORequest *io = &timer->tr_node;

    CHECK(!model.timer && !io->io_Message.mn_Node.list && io->io_Command == TR_ADDREQUEST);
    CHECK(io->io_Unit == &timer_unit && !(io->io_Flags & IOF_QUICK));
    CHECK(io->io_Message.mn_ReplyPort != global_eta->et_portahi);
    model.timer = timer;
    model.alarm = model.now + (UQUAD)timer->tr_time.tv_secs * AUDIO_US_PER_SEC
                            + timer->tr_time.tv_micro;
    CHECK(model.alarm > model.now);
}

static void begin_ahi(struct AHIRequest *ahi)
{
    struct IOStdReq *io = &ahi->ahir_Std;
    ULONG frames = io->io_Length / sizeof(model.pcm[0]);
    unsigned slot = model.pending;
    UQUAD start;

    if (slot >= 2)
        exit(EXIT_FAILURE);
    start = (slot) ? model.end[slot - 1] : model.now;
    CHECK(io->io_Device == &ahi_device && io->io_Unit == &ahi_unit && io->io_Command == CMD_WRITE);
    CHECK(ahi->ahir_Volume == 0x10000 && ahi->ahir_Position == 0x8000);
    CHECK(ahi->ahir_Type == AHIST_S32S && ahi->ahir_Frequency == AUDIO_MIX_RATE);
    CHECK(!io->io_Offset && io->io_Length % sizeof(model.pcm[0]) == 0);
    CHECK(frames == AUDIO_PRIMER_FRAMES || frames == AUDIO_MIX_FRAMES);
    CHECK(ahi->ahir_Link == ((slot) ? model.queue[slot - 1] : NULL));
    model.queue[slot] = ahi;
    model.end[slot] = start + frame_time(frames);
    model.pending++;
    model.sent++;
}

static void BeginIO(struct IORequest *io)
{
    CHECK(!io->io_Message.mn_Node.list);
    io->io_Message.mn_Node.ln_Type = NT_MESSAGE;
    if (io->io_Device == &timer_device)
        begin_timer((struct timerequest *)io);
    else
        begin_ahi((struct AHIRequest *)io);
}

static void finish_model_timer(BYTE error)
{
    struct timerequest *timer = model.timer;

    model.timer = NULL;
    timer->tr_node.io_Error = error;
    ReplyMsg(&timer->tr_node.io_Message);
}

static void finish_model_ahi(BYTE error)
{
    struct AHIRequest *ahi = model.queue[0];
    struct IOStdReq *io = &ahi->ahir_Std;
    ULONG frames = io->io_Length / sizeof(model.pcm[0]);

    if (!error && model.frames + frames <= MODEL_PCM_FRAMES)
    {
        memcpy(&model.pcm[model.frames], io->io_Data, io->io_Length);
        model.frames += frames;
    }
    model.pending--;
    model.queue[0] = model.queue[1];
    model.end[0] = model.end[1];
    io->io_Error = error;
    ReplyMsg(&io->io_Message);
}

static LONG AbortIO(const struct IORequest *io)
{
    if (io->io_Device == &timer_device)
    {
        CHECK(model.timer && io == &model.timer->tr_node);
        model.timer_aborts++;
        finish_model_timer(IOERR_ABORTED);
    }
    else
    {
        CHECK(model.pending && io == (struct IORequest *)model.queue[0]);
        model.aborts++;
        if (model.miss_abort)
        {
            model.miss_abort = FALSE;
            return 0;
        }
        /* AHI also aborts its held successor. */
        while (model.pending)
            finish_model_ahi(IOERR_ABORTED);
    }
    return 0;
}

static LONG WaitIO(struct IORequest *io)
{
    CHECK(CheckIO(io));
    if (io->io_Device == &timer_device)
        model.timer_waits++;
    else
        model.waits++;
    if (io->io_Message.mn_Node.ln_Type == NT_REPLYMSG)
        Remove(&io->io_Message.mn_Node);
    return io->io_Error;
}

#ifdef FIXTURE_TEST_OPEN_NOWAIT
static void notify_removal(struct Task *task)
{
    struct TaskNotifyMsg msg = { .tnm_Action = TNA_REMOVED, .tnm_Task = task };
    struct Task *previous = current;

    current = task;
    task_hook->h_Entry(task_hook, task, &msg);
    current = previous;
}
#endif

static void PutMsg(struct MsgPort *port, struct Message *msg);
static void Delay(ULONG ticks);
static ULONG Wait(ULONG mask);

#include "audio_worker.inc"

static void device_submit(struct IOAudio *ioreq)
{
#include "audio_begin.inc"
}

static void PutMsg(struct MsgPort *port, struct Message *msg)
{
    CHECK(emasys0.es_submitsem.owner == current && global_eta->et_portunits == port);
    msg->mn_Node.ln_Type = NT_MESSAGE;
    AddTail(&port->messages, &msg->mn_Node);
    Signal(port->mp_SigTask, 1UL << port->mp_SigBit);
#ifdef FIXTURE_TEST_OPEN_NOWAIT
    UWORD command = ((struct AudioControl *)msg)->command;

    if (command == ADCMD_FREE)
        free_commands++;
    if (command == CMD_CLOSE && break_on_close)
    {
        break_on_close = FALSE;
        interrupt_wait = TRUE;
    }
#endif
}

static UQUAD next_model_event(void)
{
    UQUAD next = UINT64_MAX;

    if (model.timer)
        next = model.alarm;
    if (model.pending && !model.held && model.end[0] < next)
        next = model.end[0];
    return next;
}

static void model_events_at(UQUAD time)
{
    CHECK(time >= model.now);
    model.now = time;
    while (model.pending && !model.held && model.end[0] <= time)
        finish_model_ahi(0);
    if (model.timer && model.alarm <= time)
        finish_model_timer(0);
}

static void seed_allocation(ETASK *eta)
{
    eta->et_unitmask = 3;
    eta->et_key = 10;
    for (unsigned ch = 0; ch < 2; ch++)
    {
        eta->et_units[ch].eu_allockey = 9;
        eta->et_units[ch].eu_pri = 0;
    }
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
    if (before_dispatch)
        before_dispatch();

    current = &worker;
    worker.signals = 0;
#ifdef FIXTURE_TEST_OPEN_NOWAIT
    if (start_pending)
    {
        ETASK *eta = init_ETask();

        start_pending = FALSE;
        if (eta && seed_open)
            seed_allocation(eta);
        seed_open = FALSE;
        publish_audio_worker(eta);
        worker_leaving = !eta;
    }
    else
#endif
    if (!service_audio_commands(global_eta))
    {
        worker_leaving = TRUE;
        global_eta = NULL;
#ifdef FIXTURE_TEST_OPEN_NOWAIT
        worker_shutdowns++;
#endif
    }
    if (worker_leaving)
        CHECK(current == &worker);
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

static ULONG Wait(ULONG mask)
{
    ULONG ready;

    while (!(current->signals & mask))
    {
        if (current == &worker)
        {
            UQUAD next = next_model_event();

            if (next == UINT64_MAX)
                exit(EXIT_FAILURE);
            model_events_at(next);
        }
        else
            pump_worker();
    }
    ready = current->signals & mask;
    current->signals &= ~mask;
    return ready;
}

static void Delay(ULONG ticks)
{
    (void)ticks;
    pump_worker();
}

static void advance_to(UQUAD frame)
{
    UQUAD time = frame_time(frame);

    while (next_model_event() <= time)
    {
        model_events_at(next_model_event());
        pump_worker();
    }
    model_events_at(time);
    pump_worker();
}

struct AudioFixture
{
    struct MsgPort reply, starts;
    UBYTE sample[16];
};

static void init_fixture_ports(struct AudioFixture *fixture)
{
    CHECK(!global_eta && !model.opened);
    memset(&model, 0, sizeof(model));
    caller.signals = recipient.signals = worker.signals = 0;
    fixture->reply.mp_SigTask = &caller;
    fixture->reply.mp_SigBit = 3;
    fixture->starts.mp_SigTask = &caller;
    fixture->starts.mp_SigBit = 4;
    NewList(&fixture->reply.messages);
    NewList(&fixture->starts.messages);
    for (unsigned i = 0; i < sizeof(fixture->sample); i++)
        fixture->sample[i] = i + 1;
}

static ETASK *init_fixture(struct AudioFixture *fixture)
{
    init_fixture_ports(fixture);
    current = &worker;
    global_eta = init_ETask();
    current = &caller;
    if (!global_eta)
        exit(EXIT_FAILURE);
    seed_allocation(global_eta);
    emasys0.es_accepting = TRUE;
    return global_eta;
}

static void end_fixture(void)
{
    emasys0.es_accepting = FALSE;
    audio_CLOSE();
    CHECK(worker_leaving && !global_eta);
    pump_worker();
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

static void check_reply(struct MsgPort *port, struct IOAudio *audio, BYTE error)
{
    CHECK(GetMsg(port) == &audio->ioa_Request.io_Message);
    CHECK(audio->ioa_Request.io_Error == error);
}

static ULONG ref_rate(UWORD period)
{
    return AUDIO_PAL_CLOCK / ((period < AUDIO_MIN_PERIOD) ? AUDIO_MIN_PERIOD : period);
}

static ULONG ref_frames(const struct IOAudio *audio, unsigned cycles)
{
    ULONG rate = ref_rate(audio->ioa_Period);

    return ((UQUAD)cycles * audio->ioa_Length * AUDIO_MIX_RATE + rate - 1) / rate;
}

static LONG ref_level(BYTE sample, UWORD volume)
{
    return sample * volume * (INT32_MIN / (2 * -128 * 64));
}

static LONG ref_sample(const struct IOAudio *audio, UQUAD frame)
{
    ULONG index = (frame * ref_rate(audio->ioa_Period) / AUDIO_MIX_RATE) % audio->ioa_Length;

    return ref_level((BYTE)audio->ioa_Data[index], audio->ioa_Volume);
}

static LONG output_sample(ULONG frame, unsigned side)
{
    ULONG index = AUDIO_PRIMER_FRAMES + frame;

    CHECK(index < model.frames);
    return (index < model.frames) ? model.pcm[index][side] : 0;
}

static void enqueue_control(struct AudioControl *control, UWORD cmd, struct IOAudio *audio)
{
    *control = (struct AudioControl){ .target = audio, .command = cmd, .ack.signal = -1 };
    if (cmd != CMD_ABORTIO)
    {
        audio->ioa_Request.io_Error = 0;
        audio->ioa_Request.io_Message.mn_Node.ln_Type = NT_MESSAGE;
    }
    ObtainSemaphore(&emasys0.es_submitsem);
    queue_audio_control(global_eta, control);
    ReleaseSemaphore(&emasys0.es_submitsem);
}

static void test_waitcycle(void)
{
    struct AudioFixture fixture = { 0 };
    struct IOAudio active = fixture_request(&fixture, CMD_WRITE, 1, ADIOF_PERVOL);
    struct IOAudio cycle = fixture_request(&fixture, ADCMD_WAITCYCLE, 1, IOF_QUICK);
    struct IOAudio cached = fixture_request(&fixture, CMD_WRITE, 1, ADIOF_PERVOL);
    struct IOAudio queued = fixture_request(&fixture, CMD_WRITE, 1, ADIOF_PERVOL);
    struct IOAudio incoming = fixture_request(&fixture, CMD_WRITE, 1, IOF_QUICK);
    struct IOAudio reset = fixture_request(&fixture, CMD_RESET, 1, IOF_QUICK);
    struct IOAudio idle = fixture_request(&fixture, ADCMD_WAITCYCLE, 1, IOF_QUICK);
    struct AudioControl pending_write, pending_reset;
    EUNIT *unit = &init_fixture(&fixture)->et_units[0];

    device_submit(&active);
    fixture.reply.mp_SigTask = &recipient;
    interrupt_wait = TRUE;
    device_submit(&cycle);
    CHECK(!interrupt_wait && (caller.signals & SIGBREAKF_CTRL_C));
    CHECK(cycle.ioa_Request.io_Message.mn_Node.list == &unit->eu_waitcyclelist);
    CHECK(!CheckIO(&cycle.ioa_Request) && GetMsg(&fixture.reply) == NULL);
    advance_to(ref_frames(&active, 1));
    check_reply(&fixture.reply, &cycle, 0);
    CHECK(recipient.signals & (1UL << fixture.reply.mp_SigBit));

    device_submit(&queued);
    CHECK(audio_ABORTIO(&queued) == 0);
    check_reply(&fixture.reply, &queued, IOERR_ABORTED);
    CHECK(audio_ABORTIO(&active) == 0);
    check_reply(&fixture.reply, &active, IOERR_ABORTED);
    CHECK(active.ioa_Request.io_Command == CMD_WRITE && !model.aborts);

    cycle = fixture_request(&fixture, ADCMD_WAITCYCLE, 1, 0);
    device_submit(&active);
    device_submit(&cached);
    device_submit(&queued);
    device_submit(&cycle);
    enqueue_control(&pending_write, CMD_WRITE, &incoming);
    enqueue_control(&pending_reset, CMD_RESET, &reset);
    pump_worker();
    CHECK(pending_write.ack.done && pending_reset.ack.done);
    check_reply(&fixture.reply, &active, IOERR_ABORTED);
    check_reply(&fixture.reply, &cached, IOERR_ABORTED);
    check_reply(&fixture.reply, &queued, IOERR_ABORTED);
    check_reply(&fixture.reply, &incoming, IOERR_ABORTED);
    check_reply(&fixture.reply, &cycle, IOERR_ABORTED);
    CHECK(!(incoming.ioa_Request.io_Flags & IOF_QUICK) && !unit->eu_usingme);

    device_submit(&idle);
    CHECK(CheckIO(&idle.ioa_Request) && idle.ioa_Request.io_Error == 0);
    CHECK(GetMsg(&fixture.reply) == NULL);
    idle = fixture_request(&fixture, ADCMD_WAITCYCLE, 0, 0);
    device_submit(&idle);
    check_reply(&fixture.reply, &idle, ADIOERR_NOALLOCATION);
    CHECK(GetMsg(&fixture.reply) == NULL);
    end_fixture();
}

static void read_from_callback(struct MsgPort *port)
{
    struct IOAudio read = request(NULL, CMD_READ, IOF_QUICK);

    CHECK(port->messages.last && current == &caller);
    port->callbacks++;
    if (current == &caller)
    {
        device_submit(&read);
        CHECK(read.ioa_Request.io_Error == 0);
    }
}

static struct AudioControl flush_control;
static struct IOAudio *flush_request;

static void enqueue_flush_control(void)
{
    before_dispatch = NULL;
    enqueue_control(&flush_control, flush_request->ioa_Request.io_Command, flush_request);
}

static void test_incoming_write_callback(UWORD command)
{
    struct AudioFixture fixture = { 0 };
    struct IOAudio stop = fixture_request(&fixture, CMD_STOP, 2, IOF_QUICK);
    struct IOAudio write = fixture_request(&fixture, CMD_WRITE, 2, 0);
    struct IOAudio flush = fixture_request(&fixture, command, 2, IOF_QUICK);

    init_fixture(&fixture);
    fixture.reply.mp_Flags = PA_CALL;
    fixture.reply.callback = read_from_callback;
    device_submit(&stop);
    flush_request = &flush;
    before_dispatch = enqueue_flush_control;
    device_submit(&write);
    flush_request = NULL;
    check_reply(&fixture.reply, &write, IOERR_ABORTED);
    end_fixture();
}

static struct AudioControl *waiting_write;

static void signal_flushed_write(struct MsgPort *port)
{
    CHECK(current == &recipient);
    port->callbacks++;
    Signal(&worker, 1UL << port->mp_SigBit);
}

static void finish_waiting_write(void)
{
    struct Task *previous = current;

    current = &recipient;
    WaitAudioAck(&waiting_write->ack);
    if (waiting_write->reply)
        ReplyMsg(&waiting_write->target->ioa_Request.io_Message);
    current = previous;
}

static void wait_for_flushed_write(struct MsgPort *port)
{
    const struct AudioAck *ack = &waiting_write->ack;
    ULONG mask = 1UL << port->mp_SigBit;
    BOOL ready = ack->done && ack->signal >= 0 && (recipient.signals & (1UL << ack->signal));

    CHECK(current == &worker && port->messages.last);
    CHECK(ready);
    if (!ready)
        return; /* Report the deadlock without blocking the model. */

    finish_waiting_write();
    CHECK(worker.signals & mask);
    if (worker.signals & mask)
        Wait(mask);
}

static void test_flush_reply_order(void)
{
    struct AudioFixture fixture = { 0 };
    struct IOAudio stop = fixture_request(&fixture, CMD_STOP, 1, IOF_QUICK);
    struct IOAudio write = fixture_request(&fixture, CMD_WRITE, 1, 0);
    struct IOAudio flush = request(&fixture.starts, CMD_FLUSH, 0);
    struct AudioControl control = { .target = &write, .command = CMD_WRITE };

    init_fixture(&fixture);
    fixture.reply.mp_Flags = fixture.starts.mp_Flags = PA_CALL;
    fixture.reply.callback = signal_flushed_write;
    fixture.starts.callback = wait_for_flushed_write;
    fixture.starts.mp_SigBit = fixture.reply.mp_SigBit;
    device_submit(&stop);

    current = &recipient;
    InitAudioAck(&control.ack);
    ObtainSemaphore(&emasys0.es_submitsem);
    queue_audio_control(global_eta, &control);
    ReleaseSemaphore(&emasys0.es_submitsem);
    current = &caller;
    waiting_write = &control;
    device_submit(&flush);
    if (!fixture.reply.callbacks)
        finish_waiting_write();
    waiting_write = NULL;

    check_reply(&fixture.reply, &write, IOERR_ABORTED);
    check_reply(&fixture.starts, &flush, 0);
    CHECK(fixture.reply.callbacks == 1 && GetMsg(&fixture.reply) == NULL);
    end_fixture();
}

static void test_command_acknowledgements(void)
{
    struct AudioFixture fixture = { 0 };
    struct IOAudio write = fixture_request(&fixture, CMD_WRITE, 1, 0);
    struct IOAudio incoming = fixture_request(&fixture, CMD_WRITE, 2, 0);
    struct IOAudio clear = fixture_request(&fixture, CMD_CLEAR, 1, 0);
    struct IOAudio update = fixture_request(&fixture, CMD_UPDATE, 1, 0);
    struct IOAudio release = fixture_request(&fixture, ADCMD_FREE, 2, IOF_QUICK);
    ULONG reply_signal;

    init_fixture(&fixture);
    fixture.reply.mp_Flags = PA_CALL;
    fixture.reply.callback = read_from_callback;
    write.ioa_AllocKey = 0;
    interrupt_wait = TRUE;
    device_submit(&write);
    CHECK(!interrupt_wait && (caller.signals & SIGBREAKF_CTRL_C));
    check_reply(&fixture.reply, &write, ADIOERR_NOALLOCATION);

    device_submit(&release);
    device_submit(&incoming);
    check_reply(&fixture.reply, &incoming, ADIOERR_NOALLOCATION);

    reply_signal = 1UL << fixture.reply.mp_SigBit;
    Signal(&caller, reply_signal);
    device_submit(&clear);
    check_reply(&fixture.reply, &clear, 0);
    device_submit(&update);
    check_reply(&fixture.reply, &update, 0);
    CHECK((caller.signals & reply_signal) && fixture.reply.callbacks == 4);
    CHECK(GetMsg(&fixture.reply) == NULL);
    end_fixture();
}

static void test_finish(void)
{
    struct AudioFixture fixture = { 0 };
    struct IOAudio first = fixture_request(&fixture, CMD_WRITE, 1, ADIOF_PERVOL);
    struct IOAudio next = fixture_request(&fixture, CMD_WRITE, 1, ADIOF_PERVOL);
    struct IOAudio finish = fixture_request(&fixture, ADCMD_FINISH, 1, IOF_QUICK);
    EUNIT *unit = &init_fixture(&fixture)->et_units[0];

    device_submit(&first);
    device_submit(&next);
    device_submit(&finish);
    CHECK(CheckIO(&finish.ioa_Request) && finish.ioa_Request.io_Error == 0);
    check_reply(&fixture.reply, &first, IOERR_ABORTED);
    CHECK(unit->eu_usingme == &next && GetMsg(&fixture.reply) == NULL);

    finish = fixture_request(&fixture, ADCMD_FINISH, 1, IOF_QUICK | ADIOF_SYNCCYCLE);
    device_submit(&finish);
    CHECK(CheckIO(&finish.ioa_Request) && finish.ioa_Request.io_Error == 0);
    advance_to(ref_frames(&next, 1) - 1);
    CHECK(unit->eu_usingme == &next && GetMsg(&fixture.reply) == NULL);
    advance_to(ref_frames(&next, 1));
    check_reply(&fixture.reply, &next, IOERR_ABORTED);
    CHECK(!unit->eu_usingme && GetMsg(&fixture.reply) == NULL);
    end_fixture();
}

static void test_synccycle(void)
{
    struct AudioFixture fixture = { 0 };
    struct IOAudio first = fixture_request(&fixture, CMD_WRITE, 1, ADIOF_PERVOL);
    struct IOAudio second = fixture_request(&fixture, CMD_WRITE, 2, ADIOF_PERVOL);
    struct IOAudio pervol = fixture_request(&fixture, ADCMD_PERVOL, 3,
                                            IOF_QUICK | ADIOF_SYNCCYCLE);
    struct IOAudio flush = fixture_request(&fixture, CMD_FLUSH, 3, 0);
    ETASK *eta = init_fixture(&fixture);

    second.ioa_Period *= 2;
    device_submit(&first);
    device_submit(&second);
    pervol.ioa_Period = AUDIO_MIN_PERIOD - 1;
    pervol.ioa_Volume = 40;
    device_submit(&pervol);
    CHECK(CheckIO(&pervol.ioa_Request) && pervol.ioa_Request.io_Error == 0);
    CHECK((IPTR)pervol.ioa_Request.io_Unit == 3);
    CHECK(eta->et_units[0].eu_step == ref_rate(first.ioa_Period));
    CHECK(eta->et_units[1].eu_step == ref_rate(second.ioa_Period));

    pervol.ioa_Volume = 57;
    advance_to(ref_frames(&first, 1));
    CHECK(eta->et_units[0].eu_step == ref_rate(AUDIO_MIN_PERIOD));
    CHECK(eta->et_units[0].eu_volume == 40);
    CHECK(eta->et_units[1].eu_step == ref_rate(second.ioa_Period));
    advance_to(ref_frames(&second, 1));
    CHECK(eta->et_units[1].eu_volume == 40 && GetMsg(&fixture.reply) == NULL);

    pervol = fixture_request(&fixture, ADCMD_PERVOL, 3, ADIOF_SYNCCYCLE);
    device_submit(&pervol);
    check_reply(&fixture.reply, &pervol, 0);
    device_submit(&flush);
    check_reply(&fixture.reply, &first, IOERR_ABORTED);
    check_reply(&fixture.reply, &second, IOERR_ABORTED);
    check_reply(&fixture.reply, &flush, 0);
    first = fixture_request(&fixture, CMD_WRITE, 1, 0);
    device_submit(&first);
    CHECK(eta->et_units[0].eu_volume == 40);
    audio_ABORTIO(&first);
    check_reply(&fixture.reply, &first, IOERR_ABORTED);
    CHECK(GetMsg(&fixture.reply) == NULL);
    end_fixture();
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

    ETASK *eta = init_fixture(&fixture);
    steal.ioa_AllocKey = nowait.ioa_AllocKey = 0;
    steal.ioa_Data = nowait.ioa_Data = &combination;
    steal.ioa_Length = nowait.ioa_Length = 1;
    steal.ioa_Request.io_Message.mn_Node.ln_Pri = 10;
    nowait.ioa_Request.io_Message.mn_Node.ln_Pri = 10;

    device_submit(&lock);
    CHECK(!CheckIO(&lock.ioa_Request));
    CHECK(GetMsg(&fixture.reply) == NULL);
    device_submit(&steal);
    check_reply(&fixture.reply, &lock, ADIOERR_CHANNELSTOLEN);
    CHECK((IPTR)lock.ioa_Request.io_Unit == 3);
    CHECK(!CheckIO(&steal.ioa_Request) && eta->et_units[0].eu_allockey == 9);
    device_submit(&nowait);
    CHECK(CheckIO(&nowait.ioa_Request) && nowait.ioa_Request.io_Error == ADIOERR_ALLOCFAILED);
    CHECK(eta->et_allocated == 1);
    CHECK(eta->et_units[0].eu_allockey == 9 && GetMsg(&fixture.reply) == NULL);
    device_submit(&release);
    check_reply(&fixture.reply, &steal, 0);
    CHECK(GetMsg(&fixture.reply) == NULL);
    CHECK(eta->et_unitmask == 3 && eta->et_units[0].eu_allockey != 9);

    lock = fixture_request(&fixture, ADCMD_LOCK, 2, IOF_QUICK);
    device_submit(&lock);
    audio_ABORTIO(&lock);
    check_reply(&fixture.reply, &lock, IOERR_ABORTED);
    lock = fixture_request(&fixture, ADCMD_LOCK, 2, IOF_QUICK);
    device_submit(&lock);
    release = fixture_request(&fixture, ADCMD_FREE, 2, IOF_QUICK);
    device_submit(&release);
    check_reply(&fixture.reply, &lock, 0);
    CHECK((IPTR)lock.ioa_Request.io_Unit == 0);
    lock = fixture_request(&fixture, ADCMD_LOCK, 3, 0);
    device_submit(&lock);
    check_reply(&fixture.reply, &lock, ADIOERR_NOALLOCATION);
    CHECK(GetMsg(&fixture.reply) == NULL);
    end_fixture();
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

    ETASK *eta = init_fixture(&fixture);
    NewList(&lock_reply.messages);
    recipient.signals = 0;
    lock.ioa_Request.io_Message.mn_ReplyPort = &lock_reply;
    allocate.ioa_AllocKey = 0;
    allocate.ioa_Data = &combination;
    allocate.ioa_Length = 1;
    io->io_Message.mn_Node.ln_Pri = eta->et_units[0].eu_pri + 1;

    /* With no lock, this priority would let the request steal channel 0. */
    device_submit(&lock);
    CHECK(!CheckIO(&lock.ioa_Request) && GetMsg(&lock_reply) == NULL);
    device_submit(&allocate);

    CHECK(CheckIO(io) == io && (io->io_Flags & IOF_QUICK));
    CHECK(io->io_Error == ADIOERR_ALLOCFAILED && io->io_Unit == NULL);
    CHECK(io->io_Message.mn_Node.list == NULL && eta->et_allocated == 0);
    CHECK(eta->et_units[0].eu_allockey == 9 && eta->et_heldlocks == 1);
    CHECK(GetMsg(&fixture.reply) == NULL);
    check_reply(&lock_reply, &lock, ADIOERR_CHANNELSTOLEN);
    CHECK(recipient.signals & (1UL << lock_reply.mp_SigBit));
    CHECK(GetMsg(&lock_reply) == NULL);
    end_fixture();
}

#define GM_UNIQUENAME(name) fixture_##name
typedef struct audiobase *LIBBASETYPEPTR;
static unsigned blocked_open_waits;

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

BOOL InitESYS(void) { return OKEY; }
VOID FreeESYS(void) {}

#include "audio_lifecycle.inc"

static void device_begin_io(struct IORequest *io)
{
    CHECK(emasys0.es_devsem.depth != 0);
    device_submit((struct IOAudio *)io);
}

static LONG device_wait_io(struct IORequest *io)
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
    init_fixture_ports(fixture);
    emasys0.es_accepting = FALSE;
    seed_open = TRUE;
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
    unsigned shutdowns = worker_shutdowns;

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
    device_submit(&lock);
    CHECK(!open_device(&base, (struct IORequest *)&opening));
    CHECK(blocked_open_waits == 0 && emasys0.es_devsem.depth == 0);
    CHECK(opening.ioa_Request.io_Error == ADIOERR_ALLOCFAILED);
    CHECK(opening.ioa_Request.io_Command == CMD_READ);
    CHECK(opening.ioa_Request.io_Flags == ADIOF_PERVOL);
    CHECK(opening.ioa_Request.io_Unit == NULL && opening.ioa_AllocKey == 9);
    CHECK(free_commands == 0 && global_eta->et_units[0].eu_allockey == 9);
    CHECK(worker_shutdowns == shutdowns);
    CHECK(global_eta->et_heldlocks == 1 && global_eta->et_allocated == 0);
    check_reply(&fixture.reply, &lock, ADIOERR_CHANNELSTOLEN);
    CHECK(GetMsg(&fixture.reply) == NULL);

    device_submit(&poll);
    CHECK(global_eta->et_allocated == 0);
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
    CHECK(model.freed_mask == 0 && model.freed_lockmask == 0 && model.freed_key == 0);
    CHECK(worker_shutdowns == shutdowns + 1);

    opening.ioa_Data = NULL;
    CHECK(!open_device(&base, (struct IORequest *)&opening));
    CHECK(opening.ioa_Request.io_Error == IOERR_BADADDRESS);
    CHECK(worker_shutdowns == shutdowns + 2 && free_commands == 1);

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
    CHECK(worker_starts == starts + 2 && worker_live && global_eta);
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
    struct AudioControl *head = (struct AudioControl *)port->messages.lh_Head;
    struct IOAudio completed = request(NULL, CMD_READ, IOF_QUICK);
    struct IOAudio late = request(NULL, CMD_READ, IOF_QUICK);
    struct Task *previous = current;

    if (!port->messages.last || head->command != CMD_CLOSE)
        return;

    before_dispatch = NULL;
    completed.ioa_Request.io_Message.mn_Node.ln_Type = NT_REPLYMSG;
    current = &recipient;
    CHECK(audio_ABORTIO(&completed) == IOERR_ABORTED);
    device_submit(&late);
    CHECK(late.ioa_Request.io_Error == IOERR_ABORTED && late.ioa_Data == NULL &&
          port->messages.last == &head->message.mn_Node);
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
    NewList(&port.messages);
    port.mp_SigTask = &port;
    if (exhaust_signals)
        caller.allocated = UINT32_MAX;
    Signal(&caller, SIGBREAKF_CTRL_C);
    interrupt_wait = TRUE;
    CHECK(open_device(&base, &opening.ioa_Request) && !start_pending);
    CHECK(global_eta && (caller.signals & SIGBREAKF_CTRL_C));

    caller.signals = 0;
    break_on_close = TRUE;
    before_dispatch = reject_during_stop;
    close_device(&base, &opening.ioa_Request);
    CHECK(!before_dispatch);
    caller.allocated = 0;
    CHECK((caller.signals & SIGBREAKF_CTRL_C) && worker_shutdowns == shutdowns + 1 &&
          !global_eta && opening.ioa_Request.io_Command == CMD_READ);
    CHECK(opening.ioa_Request.io_Message.mn_Node.ln_Type == NT_MESSAGE &&
          opening.ioa_Request.io_Message.mn_ReplyPort == &port && GetMsg(&port) == NULL &&
          port.softints == 0);

    model.fail_timer = TRUE;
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

static void test_stop_start(void)
{
    struct AudioFixture fixture = { 0 };
    struct IOAudio first = fixture_request(&fixture, CMD_WRITE, 1,
                                            ADIOF_PERVOL | ADIOF_WRITEMESSAGE);
    struct IOAudio next = fixture_request(&fixture, CMD_WRITE, 1, ADIOF_PERVOL);
    struct IOAudio last = fixture_request(&fixture, CMD_WRITE, 1, ADIOF_PERVOL);
    struct IOAudio stop = fixture_request(&fixture, CMD_STOP, 1, IOF_QUICK);
    struct IOAudio start = fixture_request(&fixture, CMD_START, 1, 0);
    struct IOAudio wait = fixture_request(&fixture, ADCMD_WAITCYCLE, 1, IOF_QUICK);
    struct IOAudio read = fixture_request(&fixture, CMD_READ, 1, IOF_QUICK);
    EUNIT *unit = &init_fixture(&fixture)->et_units[0];
    ULONG cut = ref_frames(&first, 1) + 5, resume = cut + 50;
    ULONG end = ref_frames(&first, 2) + resume - cut;
    ULONG index, phase;

    first.ioa_Cycles = 2;
    next.ioa_Cycles = last.ioa_Cycles = 1;
    device_submit(&first);
    device_submit(&next);
    CHECK(GetMsg(&fixture.starts) == &first.ioa_WriteMsg);
    advance_to(cut);
    device_submit(&wait);
    device_submit(&stop);
    index = unit->eu_index;
    phase = unit->eu_fraction;
    CHECK(unit->eu_usingme == &first && (unit->eu_status & UNIT_STOP));
    CHECK(!CheckIO(&first.ioa_Request) && unit->eu_cycles == 1 && !CheckIO(&wait.ioa_Request));
    device_submit(&read);
    CHECK(read.ioa_Data == NULL);
    device_submit(&stop);
    device_submit(&last);
    advance_to(resume);
    CHECK(unit->eu_index == index && unit->eu_fraction == phase && !model.aborts);

    device_submit(&start);
    check_reply(&fixture.reply, &start, 0);
    device_submit(&read);
    CHECK(read.ioa_Data == (UBYTE *)&first && GetMsg(&fixture.starts) == NULL);
    start = fixture_request(&fixture, CMD_START, 1, IOF_QUICK);
    device_submit(&start);
    advance_to(end);
    check_reply(&fixture.reply, &first, 0);
    check_reply(&fixture.reply, &wait, 0);
    CHECK(unit->eu_usingme == &next);
    advance_to(ref_frames(&first, 3) + resume - cut);
    check_reply(&fixture.reply, &next, 0);
    CHECK(unit->eu_usingme == &last);
    advance_to(ref_frames(&first, 4) + resume - cut);
    check_reply(&fixture.reply, &last, 0);
    CHECK(!unit->eu_usingme && GetMsg(&fixture.reply) == NULL);

    end_fixture();
    CHECK(output_sample(cut - 1, 0) == ref_sample(&first, cut - 1));
    CHECK(output_sample(cut, 0) == 0 && output_sample(resume - 1, 0) == 0);
    CHECK(output_sample(resume, 0) == ref_sample(&first, cut));
}

static void test_stop_edge_cases(void)
{
    struct AudioFixture fixture = { 0 };
    struct IOAudio first = fixture_request(&fixture, CMD_WRITE, 1, ADIOF_PERVOL);
    struct IOAudio second = fixture_request(&fixture, CMD_WRITE, 1, ADIOF_PERVOL);
    struct IOAudio stop = fixture_request(&fixture, CMD_STOP, 1, IOF_QUICK);
    struct IOAudio start = fixture_request(&fixture, CMD_START, 1, IOF_QUICK);
    EUNIT *unit = &init_fixture(&fixture)->et_units[0];

    first.ioa_Cycles = second.ioa_Cycles = 1;
    device_submit(&stop);
    device_submit(&first);
    device_submit(&second);
    CHECK(!model.sent && !unit->eu_usingme);
    device_submit(&start);
    CHECK(model.sent == 1 && unit->eu_usingme == &first);
    device_submit(&stop);
    audio_ABORTIO(&first);
    check_reply(&fixture.reply, &first, IOERR_ABORTED);
    CHECK(model.sent == 1 && !model.aborts && !unit->eu_usingme);
    device_submit(&start);
    CHECK(model.sent == 1 && unit->eu_usingme == &second);
    CHECK(GetMsg(&fixture.reply) == NULL);
    advance_to(ref_frames(&second, 1));
    check_reply(&fixture.reply, &second, 0);
    end_fixture();
}

static void test_stop_waitcycle(void)
{
    struct AudioFixture fixture = { 0 };
    struct IOAudio write = fixture_request(&fixture, CMD_WRITE, 1, ADIOF_PERVOL);
    struct IOAudio first = fixture_request(&fixture, ADCMD_WAITCYCLE, 1, IOF_QUICK);
    struct IOAudio second = fixture_request(&fixture, ADCMD_WAITCYCLE, 1, 0);
    struct IOAudio stop = fixture_request(&fixture, CMD_STOP, 1, IOF_QUICK);
    struct IOAudio start = fixture_request(&fixture, CMD_START, 1, IOF_QUICK);
    struct IOAudio flush = fixture_request(&fixture, CMD_FLUSH, 1, IOF_QUICK);
    ULONG boundary = ref_frames(&write, 1), pause = 50;

    init_fixture(&fixture);
    device_submit(&write);
    device_submit(&first);
    device_submit(&second);
    advance_to(boundary - 1);
    device_submit(&stop);
    CHECK(!CheckIO(&first.ioa_Request) && !CheckIO(&second.ioa_Request));
    CHECK(GetMsg(&fixture.reply) == NULL);
    advance_to(boundary - 1 + pause);
    device_submit(&start);
    CHECK(!CheckIO(&first.ioa_Request) && !CheckIO(&second.ioa_Request));
    CHECK(GetMsg(&fixture.reply) == NULL);
    advance_to(boundary + pause);
    check_reply(&fixture.reply, &first, 0);
    check_reply(&fixture.reply, &second, 0);
    CHECK(!CheckIO(&write.ioa_Request) && GetMsg(&fixture.reply) == NULL);

    first = fixture_request(&fixture, ADCMD_WAITCYCLE, 1, IOF_QUICK);
    device_submit(&first);
    device_submit(&stop);
    CHECK(!CheckIO(&first.ioa_Request));
    device_submit(&flush);
    check_reply(&fixture.reply, &write, IOERR_ABORTED);
    check_reply(&fixture.reply, &first, IOERR_ABORTED);
    CHECK(GetMsg(&fixture.reply) == NULL);
    end_fixture();
}

#ifdef FIXTURE_TEST_PERVOL
#include "test_audio_native_pervol_cases.inc"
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
    test_mixer_cases();
#else
    test_command_acknowledgements();
    test_incoming_write_callback(CMD_RESET);
    test_incoming_write_callback(CMD_FLUSH);
    test_incoming_write_callback(ADCMD_FREE);
    test_flush_reply_order();
    test_finish();
    test_synccycle();
    test_lock();
#endif
#else
    test_waitcycle();
#endif
    CHECK(invalid_links == 0 && !global_eta && !model.opened);
    printf("%u checks, %u failures\n", checks, failures);
    return (failures) ? EXIT_FAILURE : EXIT_SUCCESS;
}
