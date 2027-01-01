/*
    Copyright (C) 2026-2027, The AROS Development Team. All rights reserved.

    Host regression for device IORequest task-end draining and context teardown:
    - Departing task drains its own in-flight async IORequests with GIL released
      and bounded wait (AbortIO -> bounded Delay -> WaitIO -> NT_FREEMSG).
    - Idle requests are never aborted or waited on.
    - Live peer in m68k_WaitIO() (or with a non-waiting in-flight request) whose
      reply port targets the departing task is NOT aborted or double-removed.
    - Request submitted by departing task to a live peer's armed port is spared.
    - Device ignoring AbortIO() and io_Unit == NULL request hit the wait bound
      with GIL released, disarm their reply ports (PA_IGNORE, mp_SigTask NULL),
      and do not hang or free the live IORequest or its retired port twin.
    - m68k_devices_cleanup() drains/closes remaining open devices and lets
      m68k_port_twins_cleanup() free retired twins of closed devices while
      keeping retired twins of stuck devices allocated and disarmed.
*/
#define _POSIX_C_SOURCE 200809L
#include <assert.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef uint8_t UBYTE;
typedef int8_t BYTE;
typedef uint16_t UWORD;
typedef int16_t WORD;
typedef uint32_t ULONG;
typedef int32_t LONG;
typedef uintptr_t IPTR;
typedef IPTR BPTR;
typedef int BOOL;
typedef void *APTR;
typedef char *STRPTR;
typedef const char *CONST_STRPTR;

#define TRUE  1
#define FALSE 0
#define D(x)  ((void)0)

#define NT_TASK     1
#define NT_MSGPORT  4
#define NT_MESSAGE  5
#define NT_FREEMSG  6
#define NT_REPLYMSG 7
#define NT_PROCESS  13

#define PF_ACTION   3
#define PA_SIGNAL   0
#define PA_SOFTINT  1
#define PA_IGNORE   2

#define IOF_QUICK          (1 << 0)
#define ADIOF_WRITEMESSAGE (1 << 7)
#define CMD_READ           2
#define CMD_WRITE          3
#define CMD_UPDATE         4
#define CMD_CLEAR          5
#define ADCMD_ALLOCATE     32
#define ADCMD_FREE         9
#define IND_ADDHANDLER     9
#define IND_REMHANDLER     10
#define UNKNOWN_COMMAND    0x4567

#define IOERR_OPENFAIL (-1)
#define IOERR_ABORTED  (-2)
#define IOERR_BADLENGTH (-4)
#define IOERR_UNITBUSY (-6)
#define IOERR_NOCMD    (-3)
#define IOERR_BADLENGTH (-4)

#define MEMF_PUBLIC (1UL << 0)
#define MEMF_CLEAR  (1UL << 16)

struct __attribute__((__may_alias__)) Node {
    struct Node *ln_Succ;
    struct Node *ln_Pred;
    UBYTE ln_Type;
    BYTE  ln_Pri;
    char *ln_Name;
};

struct __attribute__((__may_alias__)) List {
    struct Node *lh_Head;
    struct Node *lh_Tail;
    struct Node *lh_TailPred;
};

#define NEWLIST(l) do { \
    (l)->lh_Head = (struct Node *)&(l)->lh_Tail; \
    (l)->lh_Tail = NULL; \
    (l)->lh_TailPred = (struct Node *)&(l)->lh_Head; \
} while (0)

struct MsgPort {
    struct Node mp_Node;
    UBYTE mp_Flags;
    UBYTE mp_SigBit;
    APTR  mp_SigTask;
    struct List mp_MsgList;
};

struct Message {
    struct Node mn_Node;
    struct MsgPort *mn_ReplyPort;
    UWORD mn_Length;
};

#define M68K_LIB_VERSION 20
#define M68K_LIB_REVISION 22
struct Device { struct { UWORD lib_Version, lib_Revision; } dd_Library; };
struct Unit { int dummy; };

struct IORequest {
    struct Message io_Message;
    struct Device *io_Device;
    struct Unit *io_Unit;
    UWORD io_Command;
    UBYTE io_Flags;
    BYTE  io_Error;
};

struct IOStdReq {
    struct Message io_Message;
    struct Device *io_Device;
    struct Unit *io_Unit;
    UWORD io_Command;
    UBYTE io_Flags;
    BYTE  io_Error;
    ULONG io_Actual;
    ULONG io_Length;
    APTR  io_Data;
    ULONG io_Offset;
};

#define timeval amiga_timeval
struct timeval { ULONG tv_secs, tv_micro; };
struct timerequest {
    struct IORequest tr_node;
    struct timeval tr_time;
};

struct IOAudio {
    struct IORequest ioa_Request;
    WORD  ioa_AllocKey;
    UBYTE *ioa_Data;
    ULONG ioa_Length;
    UWORD ioa_Period;
    UWORD ioa_Volume;
    UWORD ioa_Cycles;
    struct Message ioa_WriteMsg;
};

struct Task {
    struct Node tc_Node;
};

struct Process {
    struct Task pr_Task;
    struct MsgPort pr_MsgPort;
};

struct M68KEmuContext;
struct M68KChild;

struct M68KThunkEntry {
    ULONG lvo;
    IPTR (*fn)(struct M68KEmuContext *, void *);
};

struct M68KTaskState {
    struct Task *task;
    int nstash;
    void *stash[4];
    ULONG handler_port[2];   /* cleared by m68k_ts_drop() */
};

#include "constants.inc"
#include "iomap.inc"
#include "console_window.h"

struct M68KEmuContext {
    UBYTE *mem;
    ULONG mem_size;
    BOOL low_guard;
    struct { ULONG depth; } gil;
    BOOL input_control;
    APTR emu_task;
    struct Task *this_task;
    struct {
        ULONG m68k_addr;
        void *native_ptr;
        UWORD type;
    } shadow_map[M68KEMU_MAX_SHADOWS];
    UWORD num_shadows;
    struct MsgPort *owned_ports[M68KEMU_MAX_OWNED_PORTS];
    UWORD num_owned_ports;
    BOOL shadow_full_logged;
    UWORD num_libs;
    struct M68KIoMap ioreqs[M68KEMU_MAX_IOREQS];
    UWORD num_console_units;
    BOOL console_blocks[4];
    struct M68KChild *held_children;
    struct M68KHoldWaiter *hold_exiting;
    BOOL eng_kept;
    struct MsgPort *retired_twins;
    UWORD num_port_twins;
    struct M68KTaskState tasks[M68KEMU_MAX_TASKS];
    char program_name[64];
};

struct FakeCpu {
    ULONG d[8];
    ULONG a[8];
};

static ULONG M68KEmu_GetD(void *cpu, int n) { return ((struct FakeCpu *)cpu)->d[n]; }
static ULONG M68KEmu_GetA(void *cpu, int n) { return ((struct FakeCpu *)cpu)->a[n]; }

/* ---- Realistic native device & GIL harness ---- */

static struct Task *g_cur_task = NULL;
static BOOL g_gil_held = FALSE;
static int g_gil_violations = 0;

static struct Task *FindTask(CONST_STRPTR name) { (void)name; return g_cur_task; }

static void (*g_gil_obtain_hook)(void) = NULL;
static void (*g_gil_release_hook)(void) = NULL;
static void m68k_gil_obtain(struct M68KEmuContext *ctx)
{
    if (g_gil_obtain_hook)
    {
        void (*fn)(void) = g_gil_obtain_hook;
        g_gil_obtain_hook = NULL;
        fn();
    }
    ctx->gil.depth++;
    g_gil_held = TRUE;
}
static void m68k_gil_release(struct M68KEmuContext *ctx)
{
    if (ctx->gil.depth)
        ctx->gil.depth--;
    g_gil_held = ctx->gil.depth != 0;
    if (!g_gil_held && g_gil_release_hook)
    {
        void (*fn)(void) = g_gil_release_hook;
        g_gil_release_hook = NULL;
        fn();
    }
}
static void m68k_gil_publish_task(struct M68KEmuContext *ctx, struct Task *t, ULONG m)
{ (void)ctx; (void)t; (void)m; }
static void m68k_low_write_trap(struct M68KEmuContext *ctx, ULONG a, const char *w)
{ (void)ctx; (void)a; (void)w; assert(0); }
static unsigned port_refusals, audio_refusals;
static void m68k_log(const struct M68KEmuContext *ctx, const char *fmt, ...)
{
    if (strstr(fmt, "DeleteMsgPort"))
        port_refusals++;
    if (strstr(fmt, "audio.device: request reuse refused"))
        audio_refusals++;
}
static void m68k_chipset_irq_task_drop(struct M68KEmuContext *ctx, struct Task *t) { (void)ctx; (void)t; }
static void m68k_blitter_task_drop(struct M68KEmuContext *ctx, struct Task *t) { (void)ctx; (void)t; }
static void m68k_ts_timers_free(struct M68KTaskState *ts) { (void)ts; }
static void m68k_socket_task_end(struct M68KEmuContext *ctx, struct M68KTaskState *ts) { (void)ctx; (void)ts; }
static void M68KEmu_FreeNestCpus(struct M68KEmuContext *ctx, struct M68KTaskState *ts) { (void)ctx; (void)ts; }
static struct IORequest *g_paula_holder = NULL;
static void (*g_paula_free_hook)(struct M68KEmuContext *ctx) = NULL;
static void (*g_paula_holder_hook)(struct M68KEmuContext *ctx, struct IORequest *io) = NULL;

static BOOL m68k_paula_holder(struct M68KEmuContext *ctx, struct IORequest *io)
{
    if (!io || g_paula_holder != io)
        return FALSE;
    if (g_paula_holder_hook)
    {
        void (*fn)(struct M68KEmuContext *, struct IORequest *) = g_paula_holder_hook;
        g_paula_holder_hook = NULL;
        m68k_gil_release(ctx);
        fn(ctx, io);
        m68k_gil_obtain(ctx);
    }
    return g_paula_holder == io;
}
static void m68k_paula_attach(struct M68KEmuContext *ctx, struct IORequest *io)
{
    (void)ctx;
    if (!g_paula_holder)
        g_paula_holder = io;
}
static void m68k_paula_free(struct M68KEmuContext *ctx)
{
    if (!g_paula_holder)
        return;
    if (g_paula_free_hook)
    {
        void (*fn)(struct M68KEmuContext *) = g_paula_free_hook;
        g_paula_free_hook = NULL;
        m68k_gil_release(ctx);
        fn(ctx);
        m68k_gil_obtain(ctx);
    }
    g_paula_holder = NULL;
}
static ULONG m68k_bptr_out(struct M68KEmuContext *ctx, BPTR b) { (void)ctx; return (ULONG)(b ? 0x20000000u : 0); }
static ULONG M68KEmu_FindLibBase(struct M68KEmuContext *ctx, const char *n) { (void)ctx; (void)n; return 0x400; }
static ULONG M68KEmu_SetupDeviceOrResource(struct M68KEmuContext *ctx, const char *name,
                                           UWORD vectors, const struct M68KThunkEntry *tab,
                                           ULONG count)
{
    (void)ctx; (void)name;
    (void)vectors; (void)tab; (void)count;
    return 0x400;
}

static struct M68KTaskState *m68k_ts_find(struct M68KEmuContext *ctx, struct Task *task)
{
    for (int i = 0; i < M68KEMU_MAX_TASKS; i++)
        if (ctx->tasks[i].task == task)
            return &ctx->tasks[i];
    return NULL;
}

typedef struct {
    void *ptr;
    BOOL freed;
} AllocRec;

static AllocRec g_allocs[256];
static int g_nallocs = 0;

static APTR AllocVec(size_t sz, ULONG flags)
{
    void *p = (flags & MEMF_CLEAR) ? calloc(1, sz) : malloc(sz);
    assert(p && g_nallocs < 256);
    g_allocs[g_nallocs].ptr = p;
    g_allocs[g_nallocs].freed = FALSE;
    g_nallocs++;
    return p;
}

static void FreeVec(APTR p)
{
    if (!p) return;
    for (int i = 0; i < g_nallocs; i++)
        if (g_allocs[i].ptr == p)
        {
            assert(!g_allocs[i].freed);
            /* Keep addresses unique within a case so the ledger can
               distinguish a stale use from a subsequent allocation. */
            g_allocs[i].freed = TRUE;
            return;
        }
    free(p);
}

static BOOL is_freed(const void *p)
{
    for (int i = 0; i < g_nallocs; i++)
        if (g_allocs[i].ptr == p)
            return g_allocs[i].freed;
    return FALSE;
}

static void free_remaining_allocs(void)
{
    for (int i = 0; i < g_nallocs; i++)
        free(g_allocs[i].ptr);
    g_nallocs = 0;
}

static struct MsgPort *CreateMsgPort(void)
{
    struct MsgPort *p = AllocVec(sizeof(*p), MEMF_PUBLIC | MEMF_CLEAR);
    p->mp_Node.ln_Type = NT_MSGPORT;
    p->mp_Flags = PA_SIGNAL;
    p->mp_SigTask = FindTask(NULL);
    NEWLIST(&p->mp_MsgList);
    return p;
}

/* Native IORequest state tracking */
typedef struct {
    struct IORequest *io;
    BOOL in_flight;
    BOOL on_reply_queue;
    BOOL ignore_abort;
    int  abort_delay_ticks;   /* ticks after AbortIO before completing */
    int  ticks_left;
    int  aborts;
    int  waits;  /* collection attempts through WaitIO or direct Remove */
    int  double_removes;
    int  closes;
    BOOL open;
    BOOL is_copy;
    char dev_name[32];
} DevReqState;

static DevReqState g_reqs[32];
static int g_nreqs = 0;
static DevReqState *last_sent;
static int g_delay_calls = 0;
static BOOL g_check_gil_released_on_io = FALSE;
static BOOL g_check_gil_held_on_abortio = FALSE;
static BOOL g_check_gil_held_on_waitio = FALSE;
static void (*g_delay_hook)(void) = NULL;
static int g_delay_hook_at = 0;

static void list_addtail(struct List *l, struct Node *n)
{
    struct Node *pred = l->lh_TailPred;
    n->ln_Succ = (struct Node *)&l->lh_Tail;
    n->ln_Pred = pred;
    if (pred == (struct Node *)&l->lh_Head)
        l->lh_Head = n;
    else
        pred->ln_Succ = n;
    l->lh_TailPred = n;
}

static void list_remove(struct List *l, struct Node *n)
{
    struct Node *poison = (struct Node *)(uintptr_t)0xdeadbeefu;
    assert(n->ln_Succ != NULL && n->ln_Pred != NULL);
    assert(n->ln_Succ != poison && n->ln_Pred != poison);
    if (n->ln_Pred == (struct Node *)&l->lh_Head)
        l->lh_Head = n->ln_Succ;
    else
        n->ln_Pred->ln_Succ = n->ln_Succ;
    if (n->ln_Succ == (struct Node *)&l->lh_Tail)
        l->lh_TailPred = n->ln_Pred;
    else
        n->ln_Succ->ln_Pred = n->ln_Pred;
}

static BOOL list_is_empty(const struct List *l)
{
    return l->lh_Head == (struct Node *)&l->lh_Tail &&
           l->lh_TailPred == (struct Node *)&l->lh_Head;
}

static struct Message *native_getmsg(struct MsgPort *port)
{
    if (!port || list_is_empty(&port->mp_MsgList))
        return NULL;
    struct Node *n = port->mp_MsgList.lh_Head;
    list_remove(&port->mp_MsgList, n);
    /* Native Exec GetMsg leaves ln_Type as NT_REPLYMSG; poison links so
       any illegal second Remove() is caught immediately. */
    n->ln_Succ = (struct Node *)(uintptr_t)0xdeadbeefu;
    n->ln_Pred = (struct Node *)(uintptr_t)0xdeadbeefu;
    return (struct Message *)n;
}

static DevReqState *req_state(struct IORequest *io)
{
    for (int i = 0; i < g_nreqs; i++)
        if (g_reqs[i].io == io)
            return &g_reqs[i];
    return NULL;
}

static struct Device g_dev_timer, g_dev_console, g_dev_clip, g_dev_audio;
#include "console_heap.h"
#define M68KEmu_HeapAlloc console_heap_alloc
#define M68KEmu_HeapFree console_heap_free
static struct Unit g_unit_real;
static struct ConUnit console_units[32];
static int native_window;
static BOOL g_next_open_ignore_abort = FALSE;
static BOOL g_next_open_null_unit = FALSE;
static int  g_next_open_abort_delay = 0;
static BOOL g_next_copy_ignore_abort = FALSE;
static int  g_next_copy_abort_delay = 0;
static int  g_freed_io_ops = 0;
static int  g_total_opens = 0;
static int  g_total_closes = 0;
static int  g_close_without_open = 0;
static BOOL g_audio_close_wakes_caller;

/* Record the standard requests in the callback cases, without following
   any address provided by the program. */
static BOOL record_std;
static APTR open_data, submitted_data;
static unsigned submissions;

static void record_submission(struct IORequest *io)
{
    submissions++;
    submitted_data = ((struct IOStdReq *)io)->io_Data;
}

static BYTE OpenDevice(CONST_STRPTR name, ULONG unit, struct IORequest *io, ULONG flags)
{
    (void)unit; (void)flags;
    assert(g_nreqs < 32);
    DevReqState *s = &g_reqs[g_nreqs++];
    memset(s, 0, sizeof(*s));
    s->io = io;
    s->open = TRUE;
    s->is_copy = FALSE;
    g_total_opens++;
    s->ignore_abort = g_next_open_ignore_abort;
    s->abort_delay_ticks = g_next_open_abort_delay;
    snprintf(s->dev_name, sizeof(s->dev_name), "%s", name);
    if (record_std)
        open_data = ((struct IOStdReq *)io)->io_Data;
    if (!strcmp(name, "timer.device"))
        io->io_Device = &g_dev_timer;
    else if (!strcmp(name, "console.device"))
    {
        assert(!unit && ((struct IOStdReq *)io)->io_Data == &native_window);
        io->io_Device = &g_dev_console;
    }
    else if (!strcmp(name, "audio.device"))
        io->io_Device = &g_dev_audio;
    else
        io->io_Device = &g_dev_clip;
    io->io_Unit = g_next_open_null_unit ? NULL : &g_unit_real;
    if (io->io_Device == &g_dev_console)
        io->io_Unit = (struct Unit *)&console_units[g_nreqs - 1];
    io->io_Error = 0;
    g_next_open_ignore_abort = FALSE;
    g_next_open_null_unit = FALSE;
    g_next_open_abort_delay = 0;
    return 0;
}

static void CloseDevice(struct IORequest *io)
{
    if (is_freed(io))
    {
        g_freed_io_ops++;
        return;
    }
    g_total_closes++;
    if (io->io_Device == &g_dev_audio)
    {
        struct MsgPort *port = io->io_Message.mn_ReplyPort;

        g_audio_close_wakes_caller = port && (port->mp_Flags & PF_ACTION) == PA_SIGNAL &&
                                    port->mp_SigTask == FindTask(NULL);
    }
    DevReqState *s = req_state(io);
    if (!s || !s->open || s->is_copy)
    {
        g_close_without_open++;
        return;
    }
    s->open = FALSE;
    s->closes++;
}

static void complete_req(DevReqState *s, BYTE err)
{
    s->in_flight = FALSE;
    s->on_reply_queue = TRUE;
    s->io->io_Error = err;
    s->io->io_Message.mn_Node.ln_Type = NT_REPLYMSG;
    if (s->io->io_Message.mn_ReplyPort)
        list_addtail(&s->io->io_Message.mn_ReplyPort->mp_MsgList,
                     &s->io->io_Message.mn_Node);
}

static void SendIO(struct IORequest *io)
{
    if (is_freed(io))
    {
        g_freed_io_ops++;
        return;
    }
    DevReqState *s = req_state(io);
    if (!s)
    {
        /* Copied IOAudio requests allocate their own native IORequest without OpenDevice(). */
        assert(g_nreqs < 32);
        s = &g_reqs[g_nreqs++];
        memset(s, 0, sizeof(*s));
        s->io = io;
        s->open = TRUE;
        s->is_copy = TRUE;
        s->ignore_abort = g_next_copy_ignore_abort;
        s->abort_delay_ticks = g_next_copy_abort_delay;
        snprintf(s->dev_name, sizeof(s->dev_name), "audio.copy");
        g_next_copy_ignore_abort = FALSE;
        g_next_copy_abort_delay = 0;
    }
    assert(s->open);
    if (record_std)
    {
        record_submission(io);
        complete_req(s, 0);
        return;
    }
    last_sent = s;
    s->in_flight = TRUE;
    s->on_reply_queue = FALSE;
    s->ticks_left = -1;
    io->io_Flags &= (UBYTE)~IOF_QUICK;
    io->io_Message.mn_Node.ln_Type = NT_MESSAGE;
}

static int g_child_hold_clears = 0;
static ULONG g_child_hold_cleared_mask[2] = { 0, 0 };
static BOOL g_next_begin_quick = FALSE;
static BYTE DoIO(struct IORequest *io);
static BOOL doio_waits; /* the device does not complete it quickly */
static void BeginIO(struct IORequest *io)
{
    if (record_std && (io->io_Flags & IOF_QUICK))
    {
        record_submission(io);
        io->io_Error = 0;
        io->io_Message.mn_Node.ln_Type = NT_FREEMSG;
        return;
    }
    if (g_next_begin_quick)
    {
        g_next_begin_quick = FALSE;
        io->io_Flags |= IOF_QUICK;
        io->io_Error = 0;
        io->io_Message.mn_Node.ln_Type = NT_MESSAGE;
        g_child_hold_clears = 0;
        g_child_hold_cleared_mask[0] = 0;
        g_child_hold_cleared_mask[1] = 0;
        return;
    }
    /* Only DoIO() submits a quick request after it released the program lock. */
    if ((io->io_Flags & IOF_QUICK) && !g_gil_held && !doio_waits)
    {
        DoIO(io);
        return;
    }
    BOOL synchronous = io->io_Device == &g_dev_timer && (io->io_Flags & IOF_QUICK);
    SendIO(io);
    if (synchronous)
        complete_req(req_state(io), 0);
}

static BYTE DoIO(struct IORequest *io)
{
    if (record_std)
        record_submission(io);
    if (is_freed(io))
    {
        g_freed_io_ops++;
        return 0;
    }
    if (io->io_Command == UNKNOWN_COMMAND)
    {
        io->io_Flags = IOF_QUICK;
        io->io_Message.mn_Node.ln_Type = 0;
        /* trackdisk's unknown-command path leaves the count and data alone. */
        io->io_Error = IOERR_NOCMD;
        return io->io_Error;
    }
    io->io_Error = 0;
    io->io_Message.mn_Node.ln_Type = NT_FREEMSG;
    return 0;
}

static struct IORequest *CheckIO(struct IORequest *io)
{
    if (is_freed(io))
    {
        g_freed_io_ops++;
        return io;
    }
    DevReqState *s = req_state(io);
    if (!s) return io;
    return s->in_flight ? NULL : io;
}
/* The caller sleeps on its reply port: a peer runs, or the device replies. */
static void (*native_wait_hook)(void);
static ULONG Wait(ULONG mask)
{
    void (*hook)(void) = native_wait_hook;

    if (g_gil_held)
        abort();
    native_wait_hook = NULL;
    if (hook)
        hook();
    else if (last_sent && last_sent->in_flight)
        complete_req(last_sent, 0);
    else
        abort();
    return mask;
}

static void AbortIO(struct IORequest *io)
{
    if (is_freed(io))
    {
        g_freed_io_ops++;
        return;
    }
    DevReqState *s = req_state(io);
    if (g_check_gil_held_on_abortio)
    {
        if (!g_gil_held)
            g_gil_violations++;
    }
    else if (g_check_gil_released_on_io && g_gil_held)
        g_gil_violations++;
    if (!s) return;
    s->aborts++;
    if (!s->in_flight || s->ignore_abort)
        return;
    if (s->abort_delay_ticks > 0)
        s->ticks_left = s->abort_delay_ticks;
    else
        complete_req(s, IOERR_ABORTED);
}

static BYTE WaitIO(struct IORequest *io)
{
    if (is_freed(io))
    {
        g_freed_io_ops++;
        return 0;
    }
    DevReqState *s = req_state(io);
    if (g_check_gil_held_on_waitio && !g_gil_held)
        g_gil_violations++;
    if (!s) return 0;
    s->waits++;
    /* Realistic Exec WaitIO: if reply was already dequeued (not on_reply_queue)
       while ln_Type is still NT_REPLYMSG, that is a real double-Remove() bug! */
    if (io->io_Message.mn_Node.ln_Type == NT_REPLYMSG)
    {
        if (!s->on_reply_queue)
        {
            s->double_removes++;
        }
        else
        {
            if (io->io_Message.mn_ReplyPort)
                list_remove(&io->io_Message.mn_ReplyPort->mp_MsgList, &io->io_Message.mn_Node);
            s->on_reply_queue = FALSE;
        }
    }
    return io->io_Error;
}

static struct M68KIoMap *g_stuck_draining_slot = NULL;
static BOOL g_stuck_draining_hang = FALSE;

static void Delay(ULONG ticks)
{
    (void)ticks;
    g_delay_calls++;
    if (g_check_gil_released_on_io && g_gil_held)
        g_gil_violations++;
    if (g_stuck_draining_slot && g_delay_calls > IO_DRAIN_TICKS + 5)
    {
        g_stuck_draining_hang = TRUE;
        g_stuck_draining_slot->draining = FALSE;
        g_stuck_draining_slot = NULL;
    }
    if (g_delay_hook && g_delay_calls == g_delay_hook_at)
    {
        void (*fn)(void) = g_delay_hook;
        g_delay_hook = NULL;
        fn();
    }
    for (int i = 0; i < g_nreqs; i++)
    {
        if (g_reqs[i].in_flight && g_reqs[i].ticks_left > 0)
        {
            g_reqs[i].ticks_left--;
            if (g_reqs[i].ticks_left == 0)
                complete_req(&g_reqs[i], IOERR_ABORTED);
        }
    }
}

static void ReplyMsg(struct Message *msg)
{
    DevReqState *s = req_state((struct IORequest *)msg);
    assert(s && !s->on_reply_queue);
    complete_req(s, s->io->io_Error);
}
static void Forbid(void) {}
static void Permit(void) {}
static void Disable(void) {}
static void Enable(void) {}
static void Remove(struct Node *n)
{
    DevReqState *s = req_state((struct IORequest *)n);
    assert(s && s->on_reply_queue);
    if (g_check_gil_held_on_waitio && !g_gil_held)
        g_gil_violations++;
    list_remove(&s->io->io_Message.mn_ReplyPort->mp_MsgList, n);
    s->on_reply_queue = FALSE;
    s->waits++; /* include direct collection in the dequeue tally */
}
/* Task exit moves a reply to another port. That does not collect it. */
static void AddTail(struct List *list, struct Node *n)
{
    DevReqState *s = req_state((struct IORequest *)n);

    assert(s && !s->on_reply_queue);
    list_addtail(list, n);
    s->on_reply_queue = TRUE;
    s->waits--;
}
static void FreeMem(APTR p, size_t sz) { (void)sz; free(p); }
static BOOL input_handler_command(const struct M68KIoMap *m);
static void input_handler_complete(struct M68KEmuContext *ctx, struct M68KIoMap *m, UBYTE flags);
static void input_control_obtain(struct M68KEmuContext *ctx)
{
    assert(!ctx->input_control);
    ctx->input_control = TRUE;
}
static void ReleaseSemaphore(BOOL *held)
{
    assert(*held);
    *held = FALSE;
}
static BYTE input_handler_request(struct M68KEmuContext *ctx, const struct M68KIoMap *m)
{
    assert(ctx->input_control && input_handler_command(m));
    return 0;
}
static BOOL input_request(struct M68KEmuContext *ctx, struct M68KIoMap *m, UBYTE flags)
{
    if (!input_handler_command(m))
        return FALSE;
    input_handler_complete(ctx, m, flags);
    return TRUE;
}
static void input_remove_handlers(struct M68KEmuContext *ctx, struct M68KIoMap *m, struct Task *task)
{ (void)ctx; (void)m; (void)task; }
static void audio_begin(struct M68KEmuContext *ctx, struct M68KIoMap *m, UBYTE flags)
{
    (void)ctx;
    (void)flags;
    m->pending = TRUE;
    m->queued = TRUE;
    m->submitter = FindTask(NULL);
    SendIO(m->native);
}
static void audio_discard_write_msg(struct Message *msg)
{
    if (msg->mn_ReplyPort && msg->mn_Node.ln_Type == NT_REPLYMSG)
    {
        list_remove(&msg->mn_ReplyPort->mp_MsgList, &msg->mn_Node);
        msg->mn_Node.ln_Type = NT_FREEMSG;
    }
}

static int g_child_holds_cleanups = 0;
static BOOL g_child_holds_cleanup_free_mem = FALSE;
static int g_hold_clear_closes_seen = -1;
static ULONG g_hold_clear_watch_addr = 0;
static struct Message *g_hold_clear_watch_msg = NULL;
static int g_hold_clear_msgtype_seen = -1;
static int g_hold_clear_native_type_seen = -1;

static void m68k_child_hold_clear(struct M68KEmuContext *ctx, ULONG slot)
{
    g_child_hold_clears++;
    g_child_hold_cleared_mask[slot / 32] |= 1UL << (slot & 31);
    g_hold_clear_closes_seen = g_total_closes;
    if (g_hold_clear_watch_addr)
        g_hold_clear_msgtype_seen = ctx->mem[g_hold_clear_watch_addr + IO_MSGTYPE];
    if (g_hold_clear_watch_msg)
        g_hold_clear_native_type_seen = g_hold_clear_watch_msg->mn_Node.ln_Type;
}

static void m68k_child_holds_cleanup(struct M68KEmuContext *ctx, BOOL free_mem)
{
    ctx->held_children = NULL;
    g_child_holds_cleanups++;
    g_child_holds_cleanup_free_mem = free_mem;
}

static BOOL m68k_guest_write_guarded(struct M68KEmuContext *ctx, ULONG addr, ULONG size)
{ (void)ctx; (void)addr; (void)size; return FALSE; }

static BOOL runner_removed;
static struct Task *removable_task;
static void stop_during_io(void)
{
    runner_removed = TRUE;
}

static BOOL m68k_wait_timer(struct M68KEmuContext *ctx, const struct M68KIoMap *m)
{
    (void)ctx;
    (void)m;
    return FALSE;  /* No running CPU in this fixture. */
}

static BOOL m68k_task_removed(struct M68KEmuContext *ctx)
{ (void)ctx; return runner_removed; }
static const BOOL *m68k_task_stop_flag(struct M68KEmuContext *ctx)
{ (void)ctx; return removable_task && g_cur_task == removable_task ? &runner_removed : NULL; }
static void m68k_gil_release_wait(struct M68KEmuContext *ctx)
{ m68k_gil_release(ctx); }
static void m68k_exec_detach(struct M68KEmuContext *ctx, struct Task *task)
{ (void)ctx; (void)task; abort(); }

/* One owned shadow. Alias handling has its own lifecycle fixture. */
static void DeleteMsgPort(struct MsgPort *port)
{
    assert(list_is_empty(&port->mp_MsgList));
    FreeVec(port);
}
static void msgport_invalidate_aliases(struct M68KEmuContext *ctx,
                                       const struct M68KStructLayout *layout,
                                       const struct MsgPort *port)
{
    for (UWORD i = 0; i < ctx->num_shadows; i++)
        if (ctx->shadow_map[i].native_ptr == port)
        {
            assert(ctx->shadow_map[i].type == layout->shadow_type);
            ctx->shadow_map[i] = ctx->shadow_map[--ctx->num_shadows];
            return;
        }
    abort();
}

static BOOL m68k_idcmp_delete(struct M68KEmuContext *ctx, struct MsgPort *port)
{ (void)ctx; (void)port; return FALSE; }

#include "production.inc"

/* ---- Test assertions ---- */

static int g_checks = 0;
static int g_fails = 0;

#define CHECK(cond, msg) do { \
    g_checks++; \
    if (!(cond)) { \
        fprintf(stderr, "FAIL line %d: %s\n", __LINE__, (msg)); \
        g_fails++; \
    } \
} while (0)

static UBYTE g_arena[65536];

static void setup_ctx(struct M68KEmuContext *ctx, struct Process *pA, struct Process *pB)
{
    free_remaining_allocs();
    memset(ctx, 0, sizeof(*ctx));
    ctx->gil.depth = 1;
    memset(g_arena, 0, sizeof(g_arena));
    memset(g_reqs, 0, sizeof(g_reqs));
    g_nreqs = 0;
    g_delay_calls = 0;
    g_gil_violations = 0;
    g_check_gil_released_on_io = FALSE;
    g_check_gil_held_on_abortio = FALSE;
    g_check_gil_held_on_waitio = FALSE;
    g_delay_hook = NULL;
    g_gil_obtain_hook = NULL;
    g_gil_release_hook = NULL;
    g_next_copy_ignore_abort = FALSE;
    g_next_copy_abort_delay = 0;
    g_freed_io_ops = 0;
    g_total_opens = 0;
    g_total_closes = 0;
    g_close_without_open = 0;
    g_audio_close_wakes_caller = FALSE;
    g_paula_holder = NULL;
    g_paula_free_hook = NULL;
    g_paula_holder_hook = NULL;
    g_stuck_draining_slot = NULL;
    g_stuck_draining_hang = FALSE;
    g_child_hold_clears = 0;
    g_child_hold_cleared_mask[0] = 0;
    g_child_hold_cleared_mask[1] = 0;
    g_child_holds_cleanups = 0;
    g_child_holds_cleanup_free_mem = FALSE;
    g_hold_clear_closes_seen = -1;
    g_hold_clear_watch_addr = 0;
    g_hold_clear_watch_msg = NULL;
    g_hold_clear_msgtype_seen = -1;
    g_hold_clear_native_type_seen = -1;
    g_next_begin_quick = FALSE;

    ctx->mem = g_arena;
    ctx->mem_size = sizeof(g_arena);

    memset(pA, 0, sizeof(*pA));
    pA->pr_Task.tc_Node.ln_Type = NT_PROCESS;
    pA->pr_MsgPort.mp_Node.ln_Type = NT_MSGPORT;
    pA->pr_MsgPort.mp_Flags = PA_SIGNAL;
    pA->pr_MsgPort.mp_SigTask = &pA->pr_Task;
    NEWLIST(&pA->pr_MsgPort.mp_MsgList);

    memset(pB, 0, sizeof(*pB));
    pB->pr_Task.tc_Node.ln_Type = NT_PROCESS;
    pB->pr_MsgPort.mp_Node.ln_Type = NT_MSGPORT;
    pB->pr_MsgPort.mp_Flags = PA_SIGNAL;
    pB->pr_MsgPort.mp_SigTask = &pB->pr_Task;
    NEWLIST(&pB->pr_MsgPort.mp_MsgList);

    ctx->tasks[0].task = &pA->pr_Task;
    ctx->tasks[1].task = &pB->pr_Task;
}

static ULONG make_68k_port(struct M68KEmuContext *ctx, ULONG addr, UBYTE sigbit)
{
    memset(ctx->mem + addr, 0, 34);
    ctx->mem[addr + 8] = NT_MSGPORT;
    ctx->mem[addr + 14] = PA_SIGNAL;
    ctx->mem[addr + 15] = sigbit;
    return addr;
}

static ULONG open_dev(struct M68KEmuContext *ctx, ULONG io_addr, ULONG port_addr, const char *name)
{
    ULONG name_addr = io_addr + 0x100;
    struct FakeCpu cpu;
    snprintf((char *)(ctx->mem + name_addr), 64, "%s", name);
    memset(ctx->mem + io_addr, 0, 64);
    m68k_write32(ctx, io_addr + IO_REPLYPORT, port_addr);
    if (!strcmp(name, "console.device"))
    {
        if (!shadow_lookup(ctx, 0xe000))
            shadow_register(ctx, 0xe000, &native_window, 1);
        m68k_write32(ctx, io_addr + IO_DATA, 0xe000);
    }
    memset(&cpu, 0, sizeof(cpu));
    cpu.a[0] = name_addr;
    cpu.a[1] = io_addr;
    return (ULONG)m68k_OpenDevice(ctx, &cpu);
}

static void send_io(struct M68KEmuContext *ctx, ULONG io_addr)
{
    struct FakeCpu cpu;
    memset(&cpu, 0, sizeof(cpu));
    cpu.a[1] = io_addr;
    m68k_SendIO(ctx, &cpu);
}

static BYTE wait_io(struct M68KEmuContext *ctx, ULONG io_addr)
{
    struct FakeCpu cpu;
    memset(&cpu, 0, sizeof(cpu));
    cpu.a[1] = io_addr;
    return (BYTE)m68k_WaitIO(ctx, &cpu);
}

static BYTE do_io(struct M68KEmuContext *ctx, ULONG io_addr)
{
    struct FakeCpu cpu;
    memset(&cpu, 0, sizeof(cpu));
    cpu.a[1] = io_addr;
    return (BYTE)m68k_DoIO(ctx, &cpu);
}

static void begin_io(struct M68KEmuContext *ctx, ULONG io_addr)
{
    struct FakeCpu cpu;
    memset(&cpu, 0, sizeof(cpu));
    cpu.a[1] = io_addr;
    dev_BeginIO(ctx, &cpu);
}

static void close_dev(struct M68KEmuContext *ctx, ULONG io_addr)
{
    struct FakeCpu cpu;
    memset(&cpu, 0, sizeof(cpu));
    cpu.a[1] = io_addr;
    m68k_CloseDevice(ctx, &cpu);
}

/* Callback for task A exiting while live peer B is in m68k_WaitIO */
static struct M68KEmuContext *g_race_ctx = NULL;
static struct Task *g_race_task_A = NULL;
static DevReqState *g_race_req_B = NULL;
static struct MsgPort *g_peer_getmsg_port = NULL;
static DevReqState *g_peer_getmsg_req = NULL;
static ULONG g_peer_getmsg_got = 0;

static void race_peer_getmsg_during_delay(void)
{
    /* Simulate the device completing the aborted request and peer B taking
       the GIL inside the Delay(1) window to GetMsg() from the port twin. */
    complete_req(g_peer_getmsg_req, IOERR_ABORTED);
    m68k_gil_obtain(g_race_ctx);
    struct Message *m = native_getmsg(g_peer_getmsg_port);
    if (m)
    {
        g_peer_getmsg_req->on_reply_queue = FALSE;
        g_peer_getmsg_got = m68k_ioreq_getmsg(g_race_ctx, m);
    }
    m68k_gil_release(g_race_ctx);
}

static struct M68KIoMap *g_close_wait_slot = NULL;
static struct M68KIoMap *g_drain_clear_slot = NULL;
static struct M68KIoMap *g_steal_slot = NULL;
static DevReqState      *g_steal_req = NULL;
static struct Task      *g_steal_peer = NULL;
static struct Task      *g_close_peer = NULL;
static ULONG             g_close_orig_addr = 0;
static struct M68KIoMap *g_vanish_slot = NULL;

static void race_close_audio_orig_during_copy_drain(void)
{
    struct Task *saved = g_cur_task;
    BOOL saved_chk = g_check_gil_released_on_io;
    g_cur_task = g_close_peer;
    m68k_gil_obtain(g_race_ctx);
    g_check_gil_released_on_io = FALSE;
    close_dev(g_race_ctx, g_close_orig_addr);
    m68k_gil_release(g_race_ctx);
    g_check_gil_released_on_io = saved_chk;
    g_cur_task = saved;
}

static void vanish_slot_before_relock(void)
{
    if (g_vanish_slot && g_vanish_slot->native)
        memset(g_vanish_slot, 0, sizeof(*g_vanish_slot));
}

static struct M68KIoMap *g_copy_slot_during_paula = NULL;
static BOOL g_saw_draining_during_paula = FALSE;
static struct M68KIoMap *g_check_slot_during_paula = NULL;
static ULONG g_peer_close_addr_during_paula = 0;
static struct M68KIoMap *g_vanish_slot_during_paula = NULL;
static struct M68KIoMap *g_rekey_copy_slot = NULL;
static ULONG g_rekey_close_owner_addr = 0;
static BOOL g_rekey_saw_draining = FALSE;

static void hook_copy_starts_draining_during_paula(struct M68KEmuContext *ctx)
{
    (void)ctx;
    /* Simulate exiting worker entering io_drain_bounded(copy) while main
       dropped the GIL inside m68k_paula_free(). */
    if (g_check_slot_during_paula)
        g_saw_draining_during_paula = g_check_slot_during_paula->draining;
    if (g_copy_slot_during_paula)
        g_copy_slot_during_paula->draining = TRUE;
}

static void hook_release_copy_race_during_paula(struct M68KEmuContext *ctx)
{
    (void)ctx;
    if (g_check_slot_during_paula)
    {
        g_saw_draining_during_paula = g_check_slot_during_paula->draining;
        /* Simulate a peer waiter racing in during the Paula lock drop. */
        g_check_slot_during_paula->waiting = TRUE;
    }
}

static void hook_peer_close_during_paula(struct M68KEmuContext *ctx)
{
    struct Task *saved = g_cur_task;
    BOOL saved_chk = g_check_gil_released_on_io;
    g_cur_task = g_close_peer;
    m68k_gil_obtain(ctx);
    g_check_gil_released_on_io = FALSE;
    close_dev(ctx, g_peer_close_addr_during_paula);
    g_check_gil_released_on_io = saved_chk;
    m68k_gil_release(ctx);
    g_cur_task = saved;
}

static void hook_vanish_during_paula(struct M68KEmuContext *ctx)
{
    (void)ctx;
    if (g_vanish_slot_during_paula && g_vanish_slot_during_paula->native)
    {
        FreeVec(g_vanish_slot_during_paula->native);
        if (g_vanish_slot_during_paula->ownport)
            FreeVec(g_vanish_slot_during_paula->ownport);
        memset(g_vanish_slot_during_paula, 0, sizeof(*g_vanish_slot_during_paula));
    }
}

static void hook_close_target_owner_during_paula(struct M68KEmuContext *ctx, struct IORequest *io)
{
    struct Task *saved = g_cur_task;
    (void)io;
    if (g_rekey_copy_slot)
        g_rekey_saw_draining = g_rekey_copy_slot->draining;
    /* Release Paula so m68k_paula_holder() returns FALSE, and close the second original. */
    g_paula_holder = NULL;
    g_cur_task = g_close_peer;
    m68k_gil_obtain(ctx);
    close_dev(ctx, g_rekey_close_owner_addr);
    m68k_gil_release(ctx);
    g_cur_task = saved;
}

static void clear_waiting_on_tick(void)
{
    if (g_close_wait_slot)
        g_close_wait_slot->waiting = FALSE;
}

static struct M68KIoMap *g_close_drain_slot = NULL;
static BOOL g_drain_wait_unlocked = FALSE;

static void clear_draining_on_tick(void)
{
    g_drain_wait_unlocked = !g_gil_held;
    if (g_close_drain_slot)
        g_close_drain_slot->draining = FALSE;
}

static void finish_drain_on_tick(void)
{
    if (g_drain_clear_slot)
        g_drain_clear_slot->draining = FALSE;
}

static void steal_slot_during_drain(void)
{
    /* Simulate a peer taking ownership of the slot during the drain window. */
    if (g_steal_slot && g_steal_req)
    {
        g_steal_req->in_flight = TRUE;
        g_steal_req->on_reply_queue = FALSE;
        g_steal_req->ticks_left = -1;
        g_steal_req->io->io_Message.mn_Node.ln_Type = NT_MESSAGE;
        g_steal_slot->pending = TRUE;
        g_steal_slot->queued = TRUE;
        g_steal_slot->submitter = g_steal_peer;
    }
}

static void race_task_A_exit_during_B_wait(void)
{
    struct Task *saved = g_cur_task;
    g_cur_task = g_race_task_A;
    m68k_gil_obtain(g_race_ctx);
    m68k_ts_drop(g_race_ctx);
    m68k_gil_release(g_race_ctx);
    g_cur_task = saved;
    /* Now device completes peer B's request naturally */
    complete_req(g_race_req_B, 0);
}

enum InputReplyState { INPUT_REPLY_LINKED, INPUT_REPLY_REOPENED, INPUT_REPLY_DEQUEUED };

static void test_input_reply_cleanup(enum InputReplyState scenario, BOOL process_port)
{
    struct M68KEmuContext ctx;
    struct Process owner, peer;
    const ULONG addr = 0x2000;

    setup_ctx(&ctx, &owner, &peer);
    g_cur_task = &peer.pr_Task;
    ULONG port = make_68k_port(&ctx, 0x1000, 17);
    if (process_port)
        shadow_register(&ctx, port, &owner.pr_MsgPort, SHADOW_PORT_TWIN);
    CHECK(open_dev(&ctx, addr, port, "input.device") == 0, "open input handler request");
    m68k_write16(&ctx, addr + IO_COMMAND, IND_REMHANDLER);
    if (scenario == INPUT_REPLY_REOPENED)
    {
        struct FakeCpu cpu = { .a = {addr + 0x100, addr} };

        CHECK(do_io(&ctx, addr) == 0, "finish a quick remove-handler command");
        close_dev(&ctx, addr);
        CHECK(m68k_OpenDevice(&ctx, &cpu) == 0, "reopen without clearing the input command");
    }
    else
        send_io(&ctx, addr);

    struct M68KIoMap *slot = io_find(&ctx, addr);
    struct IORequest *io = slot->native;
    struct MsgPort *reply = io->io_Message.mn_ReplyPort;
    struct Node *node = &io->io_Message.mn_Node;
    DevReqState *state = req_state(io);

    CHECK(io->io_Command == IND_REMHANDLER && node->ln_Type == NT_REPLYMSG,
          "handler command and native reply type do not establish queue membership");
    if (scenario == INPUT_REPLY_REOPENED)
        CHECK(!state->on_reply_queue && !node->ln_Succ && !node->ln_Pred &&
              list_is_empty(&reply->mp_MsgList),
              "the reopened request has the stale command and null links");
    else
    {
        CHECK(state->on_reply_queue && reply->mp_MsgList.lh_Head == node,
              "handler control publishes its native reply");
        if (scenario == INPUT_REPLY_DEQUEUED)
        {
            CHECK(native_getmsg(reply) == &io->io_Message, "native consumer takes the handler reply");
            state->on_reply_queue = FALSE;
            CHECK(node->ln_Type == NT_REPLYMSG && list_is_empty(&reply->mp_MsgList),
                  "native dequeue leaves the native reply type and stale links");
        }
    }
    CHECK(slot->queued == (scenario != INPUT_REPLY_REOPENED) && !m68k_devices_busy(&ctx),
          "only a posted handler reply awaits collection and it does not pin the arena");

    if (process_port)
    {
        const struct Node *succ = node->ln_Succ, *pred = node->ln_Pred;

        g_cur_task = &owner.pr_Task;
        m68k_ts_drop(&ctx);
        CHECK(list_is_empty(&reply->mp_MsgList) && io->io_Message.mn_ReplyPort != reply &&
              node->ln_Type == NT_REPLYMSG && state->waits == 0 && state->double_removes == 0,
              "task exit takes the handler reply off the Process port");
        reply = io->io_Message.mn_ReplyPort;
        if (scenario == INPUT_REPLY_LINKED)
            CHECK(reply->mp_MsgList.lh_Head == node, "the handler reply moves to the request's own port");
        else
            CHECK(node->ln_Succ == succ && node->ln_Pred == pred && list_is_empty(&reply->mp_MsgList),
                  "task exit leaves an unlinked handler reply untouched");
        CHECK(slot->lost_process_port && slot->close_deferred,
              "task exit quarantines the retained Process binding");
    }

    const struct Node *succ = node->ln_Succ, *pred = node->ln_Pred;
    const struct List before = reply->mp_MsgList;
    m68k_devices_cleanup(&ctx);
    CHECK(io_find(&ctx, addr) == slot && slot->native == io && !is_freed(io) &&
          io->io_Message.mn_ReplyPort == reply && !is_freed(reply) && state->closes == 0,
          "teardown preserves the native request and binding");
    CHECK(state->waits == 0 && state->double_removes == 0 && node->ln_Type == NT_REPLYMSG &&
          state->on_reply_queue == (scenario == INPUT_REPLY_LINKED) &&
          node->ln_Succ == succ && node->ln_Pred == pred &&
          reply->mp_MsgList.lh_Head == before.lh_Head && reply->mp_MsgList.lh_Tail == before.lh_Tail &&
          reply->mp_MsgList.lh_TailPred == before.lh_TailPred,
          "cleanup leaves the handler message and queue links untouched");
    free_remaining_allocs();
    g_cur_task = NULL;
}

/* A task sends a handler command with a peer's reply port and exits before
   the peer collects the reply. */
static void test_input_reply_hold(BOOL child, BOOL with_getmsg)
{
    struct M68KEmuContext ctx;
    struct Process sender, peer;
    const ULONG addr = 0x2000;
    ULONG slots[2] = { 0, 0 };

    setup_ctx(&ctx, &sender, &peer);
    g_cur_task = &peer.pr_Task;
    ULONG port = make_68k_port(&ctx, 0x1000, 17);
    CHECK(open_dev(&ctx, addr, port, "input.device") == 0, "open for a child's handler command");
    m68k_write16(&ctx, addr + IO_COMMAND, IND_REMHANDLER);
    g_cur_task = &sender.pr_Task;
    send_io(&ctx, addr);
    struct M68KIoMap *m = io_find(&ctx, addr);
    const ULONG i = (ULONG)(m - ctx.ioreqs);
    struct M68KHoldWaiter hw = { NULL, &sender.pr_Task };
    ctx.hold_exiting = child ? &hw : NULL;
    g_gil_held = TRUE;
    m68k_ts_drop(&ctx);
    ctx.hold_exiting = NULL;
    const BOOL held = m68k_devices_take_hold(&ctx, &sender.pr_Task, slots);
    CHECK(held == child && slots[i / 32] == (child ? 1UL << (i & 31) : 0) && m->queued,
          "a child's storage stays while its handler reply waits on a peer's port");
    CHECK(!m->submitter && !m->departed, "the exit leaves no task address on the request");

    ctx.held_children = (struct M68KChild *)(IPTR)1;
    g_cur_task = &peer.pr_Task;
    const int before = g_child_hold_clears;
    if (with_getmsg)
    {
        struct Message *reply = native_getmsg(m->native->io_Message.mn_ReplyPort);
        req_state(m->native)->on_reply_queue = FALSE;
        CHECK(reply && m68k_ioreq_getmsg(&ctx, reply) == addr, "the peer takes the handler reply");
    }
    else
        CHECK(!wait_io(&ctx, addr), "the peer waits for the handler reply");
    CHECK(!m->queued && g_child_hold_clears == before + 1, "collecting the reply releases the storage");
    ctx.held_children = NULL;
    close_dev(&ctx, addr);
    CHECK(!io_find(&ctx, addr), "the open closes after the reply");
    free_remaining_allocs();
    g_cur_task = NULL;
}

static void test_audio_start_only(void)
{
    struct M68KEmuContext ctx;
    struct Process owner, peer;

    setup_ctx(&ctx, &owner, &peer);
    g_cur_task = &peer.pr_Task;
    ULONG port = make_68k_port(&ctx, 0x1000, 17);
    CHECK(open_dev(&ctx, 0x2000, port, "audio.device") == 0, "open audio on peer final port");
    send_io(&ctx, 0x2000);
    struct IORequest *io = io_find(&ctx, 0x2000)->native;
    DevReqState *state = req_state(io);
    struct Message *start = &((struct IOAudio *)io)->ioa_WriteMsg;
    start->mn_ReplyPort = &owner.pr_MsgPort;
    start->mn_Node.ln_Type = NT_REPLYMSG;
    list_addtail(&owner.pr_MsgPort.mp_MsgList, &start->mn_Node);
    complete_req(state, 0);

    g_cur_task = &owner.pr_Task;
    m68k_ts_drop(&ctx);
    CHECK(start->mn_ReplyPort == NULL && list_is_empty(&owner.pr_MsgPort.mp_MsgList),
          "task exit removes the audio start reply from the departing Process");
    CHECK(state->waits == 0 && state->on_reply_queue &&
          io->io_Message.mn_ReplyPort->mp_SigTask == &peer.pr_Task,
          "task exit leaves the final reply queued for the signaling peer");

    g_cur_task = &peer.pr_Task;
    CHECK(wait_io(&ctx, 0x2000) == 0 && state->waits == 1 && !state->on_reply_queue,
          "the peer still collects the final result once");
    free_remaining_allocs();
    g_cur_task = NULL;
}

static void finish_late_wait(void)
{
    complete_req(g_race_req_B, 0);
}

static struct M68KIoMap *g_m1_slot = NULL;
static DevReqState *g_m1_state = NULL;
static BOOL g_m1_is_doio = FALSE;
static BOOL g_m1c_closed_on_release = FALSE;

static void hook_m1_waiter_wakes_on_abort(void)
{
    if (g_m1_state && g_m1_state->aborts > 0 && !g_m1_state->in_flight)
    {
        if (g_m1_state->io->io_Message.mn_Node.ln_Type == NT_REPLYMSG)
            WaitIO(g_m1_state->io);
        g_m1_state->io->io_Message.mn_Node.ln_Type = NT_FREEMSG;
        g_m1_slot->waiting = FALSE;
        if (!g_m1_is_doio)
        {
            g_m1_slot->queued = FALSE;
            g_m1_slot->submitter = NULL;
        }
    }
}

static void hook_m1c_waiter_finishes_and_closes(void)
{
    struct Task *saved = g_cur_task;
    struct M68KIoMap *slot = g_m1_slot;

    g_cur_task = g_race_task_A;
    /* A device can also complete naturally in the lock release window. */
    if (g_m1_state->in_flight)
        complete_req(g_m1_state, 0);
    WaitIO(slot->native);
    m68k_gil_obtain(g_race_ctx);
    slot->native->io_Message.mn_Node.ln_Type = NT_FREEMSG;
    slot->queued = FALSE;
    slot->submitter = NULL;
    m68k_ioreq_out(g_race_ctx, slot->native);
    slot->waiting = FALSE;
    close_dev(g_race_ctx, slot->m68k);
    g_m1c_closed_on_release = is_freed(g_m1_state->io);
    m68k_gil_release(g_race_ctx);
    g_cur_task = saved;
}

static void test_m1c_waiter_closes_on_release(struct M68KEmuContext *ctx,
                                            struct Process *pA, struct Process *pB)
{
    setup_ctx(ctx, pA, pB);
    g_cur_task = &pA->pr_Task;
    ULONG port = make_68k_port(ctx, 0x1000, 29);
    CHECK(open_dev(ctx, 0x2000, port, "console.device") == 0,
          "M1c: open console.device for waiter close at lock release");
    g_m1_slot = io_find(ctx, 0x2000);
    DevReqState *s = req_state(g_m1_slot->native);
    m68k_write16(ctx, 0x2000 + IO_COMMAND, CMD_READ);
    send_io(ctx, 0x2000);
    g_m1_slot->waiting = TRUE;
    g_m1_state = s;
    g_race_ctx = ctx;
    g_race_task_A = &pA->pr_Task;
    g_m1c_closed_on_release = FALSE;
    g_gil_release_hook = hook_m1c_waiter_finishes_and_closes;
    g_cur_task = &pB->pr_Task;
    g_gil_held = TRUE;
    g_check_gil_released_on_io = TRUE;
    g_check_gil_held_on_abortio = TRUE;
    close_dev(ctx, 0x2000);
    g_check_gil_held_on_abortio = FALSE;
    g_check_gil_released_on_io = FALSE;
    CHECK(s->aborts == 1 && g_gil_violations == 0 && g_gil_held && g_freed_io_ops == 0 &&
          s->waits == 1 && !s->on_reply_queue && s->closes == 1 &&
          g_m1c_closed_on_release && !io_find(ctx, 0x2000),
          "M1c: abort precedes release and only the waiter collects and closes");
}

static void hook_m2b_peer_finishes_waitio(void)
{
    if (g_m1_state && !g_m1_state->in_flight)
    {
        if (g_m1_state->io->io_Message.mn_Node.ln_Type == NT_REPLYMSG)
            WaitIO(g_m1_state->io);
        g_m1_state->io->io_Message.mn_Node.ln_Type = NT_FREEMSG;
        g_m1_slot->waiting = FALSE;
        g_m1_slot->queued = FALSE;
        g_m1_slot->submitter = NULL;
    }
}

static void hook_m2b_peer_enters_waitio(void)
{
    g_m1_slot->waiting = TRUE;
    g_delay_hook = hook_m2b_peer_finishes_waitio;
    g_delay_hook_at = g_delay_calls + 1;
}

static void hook_l7_peer_collects_then_lost_port(void)
{
    complete_req(g_m1_state, IOERR_ABORTED);
    WaitIO(g_m1_state->io);
    g_m1_state->io->io_Message.mn_Node.ln_Type = NT_FREEMSG;
    g_m1_slot->queued = FALSE;
    g_m1_slot->submitter = NULL;
    g_m1_slot->lost_process_port = TRUE;
}

static void drop_task_during_close_drain(void)
{
    struct Task *saved = g_cur_task;

    g_cur_task = g_race_task_A;
    m68k_gil_obtain(g_race_ctx);
    m68k_ts_drop(g_race_ctx);
    m68k_gil_release(g_race_ctx);
    g_cur_task = saved;
    if (g_race_req_B)
        complete_req(g_race_req_B, IOERR_ABORTED);
}

static void test_close_in_flight(void)
{
    struct M68KEmuContext ctx;
    struct Process pA, pB;

    /* 1a. console.device CMD_READ in flight, completes immediately on AbortIO. */
    setup_ctx(&ctx, &pA, &pB);
    g_cur_task = &pA.pr_Task;
    ULONG portA = make_68k_port(&ctx, 0x1000, 16);
    CHECK(open_dev(&ctx, 0x2000, portA, "console.device") == 0,
          "close in-flight: open console.device (sync abort)");
    struct M68KIoMap *m = io_find(&ctx, 0x2000);
    DevReqState *s = req_state(m->native);
    m68k_write16(&ctx, 0x2000 + IO_COMMAND, CMD_READ);
    send_io(&ctx, 0x2000);
    g_delay_calls = 0;
    g_gil_held = TRUE;
    g_check_gil_released_on_io = TRUE;
    g_check_gil_held_on_waitio = TRUE;
    close_dev(&ctx, 0x2000);
    g_check_gil_released_on_io = FALSE;
    g_check_gil_held_on_waitio = FALSE;
    CHECK(s->aborts == 1 && s->waits == 1 && s->closes == 1 &&
          is_freed(s->io) && !io_find(&ctx, 0x2000) && !s->on_reply_queue &&
          s->double_removes == 0 && g_gil_violations == 0 && g_gil_held,
          "close in-flight (sync abort): aborted, collected and closed at CloseDevice");
    m68k_devices_cleanup(&ctx);
    CHECK(s->closes == 1,
          "close in-flight (sync abort): teardown does not close again");

    /* 1b. console.device CMD_READ in flight, completes 2 ticks after AbortIO. */
    setup_ctx(&ctx, &pA, &pB);
    g_cur_task = &pA.pr_Task;
    portA = make_68k_port(&ctx, 0x1000, 17);
    g_next_open_abort_delay = 2;
    CHECK(open_dev(&ctx, 0x2000, portA, "console.device") == 0,
          "close in-flight: open console.device (delayed abort)");
    m = io_find(&ctx, 0x2000);
    s = req_state(m->native);
    m68k_write16(&ctx, 0x2000 + IO_COMMAND, CMD_READ);
    send_io(&ctx, 0x2000);
    g_delay_calls = 0;
    g_gil_held = TRUE;
    g_check_gil_released_on_io = TRUE;
    g_check_gil_held_on_waitio = TRUE;
    close_dev(&ctx, 0x2000);
    g_check_gil_released_on_io = FALSE;
    g_check_gil_held_on_waitio = FALSE;
    CHECK(s->aborts == 1 && s->waits == 1 && s->closes == 1 &&
          g_delay_calls == 2 && is_freed(s->io) && !io_find(&ctx, 0x2000) &&
          !s->on_reply_queue && s->double_removes == 0 && g_gil_violations == 0 &&
          g_gil_held,
          "close in-flight (delayed abort): aborted, polled and closed at CloseDevice");

    /* 1c. timer.device unit 0 (io_Unit == NULL) in flight still aborts and closes. */
    setup_ctx(&ctx, &pA, &pB);
    g_cur_task = &pA.pr_Task;
    portA = make_68k_port(&ctx, 0x1000, 18);
    g_next_open_null_unit = TRUE;
    CHECK(open_dev(&ctx, 0x2000, portA, "timer.device") == 0,
          "close in-flight: open unit-0 timer.device");
    m = io_find(&ctx, 0x2000);
    s = req_state(m->native);
    send_io(&ctx, 0x2000);
    g_gil_held = TRUE;
    close_dev(&ctx, 0x2000);
    CHECK(s->aborts == 1 && s->waits == 1 && s->closes == 1 &&
          is_freed(s->io) && !io_find(&ctx, 0x2000),
          "close in-flight (timer unit 0): aborted and closed at CloseDevice");

    /* 2. Device that never completes: aborts once, polls to bound, defers, keeps submitter. */
    setup_ctx(&ctx, &pA, &pB);
    ctx.emu_task = &pB.pr_Task;
    g_cur_task = &pA.pr_Task;
    portA = make_68k_port(&ctx, 0x1000, 19);
    g_next_open_ignore_abort = TRUE;
    CHECK(open_dev(&ctx, 0x2000, portA, "console.device") == 0,
          "close in-flight: open stubborn console.device");
    m = io_find(&ctx, 0x2000);
    s = req_state(m->native);
    struct MsgPort *rpA = m->native->io_Message.mn_ReplyPort;
    send_io(&ctx, 0x2000);
    g_cur_task = &pB.pr_Task;
    g_delay_calls = 0;
    g_gil_held = TRUE;
    g_check_gil_released_on_io = TRUE;
    close_dev(&ctx, 0x2000);
    g_check_gil_released_on_io = FALSE;
    CHECK(s->aborts == 1 && s->waits == 0 && s->closes == 0 &&
          g_delay_calls == IO_DRAIN_TICKS && !is_freed(s->io) &&
          io_find(&ctx, 0x2000) == m && m->close_deferred &&
          io_submit_map(&ctx, 0x2000) == NULL && g_gil_violations == 0 &&
          g_gil_held,
          "close in-flight (never completes): deferred after bounded poll, binding refused");
    CHECK(m->submitter == &pA.pr_Task && rpA->mp_SigTask == &pA.pr_Task,
          "close in-flight (never completes): live submitter and its reply port preserved");
    /* When child A later exits, its reply port is disarmed and its hold is recorded. */
    g_cur_task = &pA.pr_Task;
    {
        struct M68KHoldWaiter hw = { ctx.hold_exiting, &pA.pr_Task };

        ctx.hold_exiting = &hw;
        m68k_ts_drop(&ctx);
        ctx.hold_exiting = hw.next;
    }
    ULONG held[2] = { 0, 0 };
    CHECK(rpA->mp_Flags == PA_IGNORE && rpA->mp_SigTask == NULL &&
          m68k_devices_take_hold(&ctx, &pA.pr_Task, held),
          "close in-flight (never completes): later child exit still disarms port and holds slot");

    /* 3a. Request with no unit (non-timer/non-audio) that never completes: no AbortIO, deferred. */
    setup_ctx(&ctx, &pA, &pB);
    g_cur_task = &pA.pr_Task;
    portA = make_68k_port(&ctx, 0x1000, 20);
    g_next_open_null_unit = TRUE;
    CHECK(open_dev(&ctx, 0x2000, portA, "clipboard.device") == 0,
          "close in-flight: open unitless clipboard.device (never completes)");
    m = io_find(&ctx, 0x2000);
    s = req_state(m->native);
    send_io(&ctx, 0x2000);
    g_delay_calls = 0;
    g_gil_held = TRUE;
    g_check_gil_released_on_io = TRUE;
    close_dev(&ctx, 0x2000);
    g_check_gil_released_on_io = FALSE;
    CHECK(s->aborts == 0 && s->waits == 0 && s->closes == 0 &&
          g_delay_calls == IO_DRAIN_TICKS && !is_freed(s->io) &&
          io_find(&ctx, 0x2000) == m && m->close_deferred &&
          g_gil_violations == 0 && g_gil_held,
          "close in-flight (unitless stuck): no AbortIO, polled to bound and deferred");

    /* 3b. Request with no unit that completes naturally within the bound: no AbortIO, closed. */
    setup_ctx(&ctx, &pA, &pB);
    g_cur_task = &pA.pr_Task;
    portA = make_68k_port(&ctx, 0x1000, 21);
    g_next_open_null_unit = TRUE;
    CHECK(open_dev(&ctx, 0x2000, portA, "clipboard.device") == 0,
          "close in-flight: open unitless clipboard.device (completes naturally)");
    m = io_find(&ctx, 0x2000);
    s = req_state(m->native);
    send_io(&ctx, 0x2000);
    s->ticks_left = 2;
    g_delay_calls = 0;
    g_gil_held = TRUE;
    g_check_gil_released_on_io = TRUE;
    close_dev(&ctx, 0x2000);
    g_check_gil_released_on_io = FALSE;
    CHECK(s->aborts == 0 && s->waits == 1 && s->closes == 1 &&
          g_delay_calls == 2 && is_freed(s->io) && !io_find(&ctx, 0x2000) &&
          !s->on_reply_queue && g_gil_violations == 0 && g_gil_held,
          "close in-flight (unitless completes): no AbortIO, collected and closed at CloseDevice");

    /* 4. Departing Process exits during CloseDevice drain GIL drop: no WaitIO on lost port. */
    setup_ctx(&ctx, &pA, &pB);
    g_cur_task = &pB.pr_Task;
    portA = make_68k_port(&ctx, 0x1000, 22);
    shadow_register(&ctx, portA, &pA.pr_MsgPort, SHADOW_PORT_TWIN);
    g_next_open_abort_delay = 5;
    CHECK(open_dev(&ctx, 0x2000, portA, "console.device") == 0,
          "close in-flight: open console on child Process port");
    m = io_find(&ctx, 0x2000);
    s = req_state(m->native);
    send_io(&ctx, 0x2000);
    g_race_ctx = &ctx;
    g_race_task_A = &pA.pr_Task;
    g_race_req_B = s;
    g_delay_hook = drop_task_during_close_drain;
    g_delay_hook_at = 1;
    g_gil_held = TRUE;
    close_dev(&ctx, 0x2000);
    CHECK(m->lost_process_port && m->close_deferred &&
          s->waits == 0 && s->closes == 0 && !is_freed(s->io) &&
          io_find(&ctx, 0x2000) == m,
          "close in-flight (Process exits during drain): skips WaitIO and defers safely");

    /* M1a. Another task in WaitIO on a console request that completes only on abort. */
    setup_ctx(&ctx, &pA, &pB);
    g_cur_task = &pA.pr_Task;
    portA = make_68k_port(&ctx, 0x1000, 23);
    CHECK(open_dev(&ctx, 0x2000, portA, "console.device") == 0,
          "M1a: open console.device for WaitIO busy-close");
    m = io_find(&ctx, 0x2000);
    s = req_state(m->native);
    m68k_write16(&ctx, 0x2000 + IO_COMMAND, CMD_READ);
    send_io(&ctx, 0x2000);
    m->waiting = TRUE;
    g_m1_slot = m;
    g_m1_state = s;
    g_m1_is_doio = FALSE;
    g_delay_calls = 0;
    g_delay_hook = hook_m1_waiter_wakes_on_abort;
    g_delay_hook_at = 1;
    g_cur_task = &pB.pr_Task;
    g_gil_held = TRUE;
    g_check_gil_released_on_io = TRUE;
    g_check_gil_held_on_abortio = TRUE;
    close_dev(&ctx, 0x2000);
    g_check_gil_held_on_abortio = FALSE;
    g_check_gil_released_on_io = FALSE;
    CHECK(s->aborts == 1 && s->closes == 1 && is_freed(s->io) &&
          !io_find(&ctx, 0x2000) && g_delay_calls < IO_DRAIN_TICKS &&
          g_gil_violations == 0 && g_gil_held,
          "M1a: CloseDevice aborts WaitIO-marked console request and closes within bound");

    /* M1b. Another task in DoIO (waiting=TRUE, queued=FALSE) completing only on abort. */
    setup_ctx(&ctx, &pA, &pB);
    g_cur_task = &pA.pr_Task;
    portA = make_68k_port(&ctx, 0x1000, 24);
    CHECK(open_dev(&ctx, 0x2000, portA, "console.device") == 0,
          "M1b: open console.device for DoIO busy-close");
    m = io_find(&ctx, 0x2000);
    s = req_state(m->native);
    m->waiting = TRUE;
    m->queued = FALSE;
    s->in_flight = TRUE;
    m->native->io_Flags &= (UBYTE)~IOF_QUICK;
    m->native->io_Message.mn_Node.ln_Type = NT_MESSAGE;
    g_m1_slot = m;
    g_m1_state = s;
    g_m1_is_doio = TRUE;
    g_delay_calls = 0;
    g_delay_hook = hook_m1_waiter_wakes_on_abort;
    g_delay_hook_at = 1;
    g_cur_task = &pB.pr_Task;
    g_gil_held = TRUE;
    g_check_gil_released_on_io = TRUE;
    g_check_gil_held_on_abortio = TRUE;
    close_dev(&ctx, 0x2000);
    g_check_gil_held_on_abortio = FALSE;
    g_check_gil_released_on_io = FALSE;
    CHECK(s->aborts == 1 && s->closes == 1 && is_freed(s->io) &&
          !io_find(&ctx, 0x2000) && g_delay_calls < IO_DRAIN_TICKS &&
          g_gil_violations == 0 && g_gil_held,
          "M1b: CloseDevice aborts DoIO-marked console request and closes within bound");

    test_m1c_waiter_closes_on_release(&ctx, &pA, &pB);

    /* M2(b). Peer enters WaitIO during close drain lock drop, collects reply next tick. */
    setup_ctx(&ctx, &pA, &pB);
    g_cur_task = &pA.pr_Task;
    portA = make_68k_port(&ctx, 0x1000, 25);
    g_next_open_abort_delay = 1;
    CHECK(open_dev(&ctx, 0x2000, portA, "console.device") == 0,
          "M2b: open console.device for peer WaitIO during close drain");
    m = io_find(&ctx, 0x2000);
    s = req_state(m->native);
    m68k_write16(&ctx, 0x2000 + IO_COMMAND, CMD_READ);
    send_io(&ctx, 0x2000);
    g_m1_slot = m;
    g_m1_state = s;
    g_delay_calls = 0;
    g_delay_hook = hook_m2b_peer_enters_waitio;
    g_delay_hook_at = 1;
    g_cur_task = &pB.pr_Task;
    g_gil_held = TRUE;
    g_check_gil_released_on_io = TRUE;
    close_dev(&ctx, 0x2000);
    g_check_gil_released_on_io = FALSE;
    CHECK(s->aborts == 1 && s->closes == 1 && is_freed(s->io) &&
          !io_find(&ctx, 0x2000) && g_delay_calls <= 3 && s->double_removes == 0 &&
          g_gil_violations == 0 && g_gil_held,
          "M2b: CloseDevice returns to mark poll after peer WaitIO and closes within bound");

    /* L1a. CloseDevice drain writes io_Error, io_Actual and IO_MSGTYPE to 68k request. */
    setup_ctx(&ctx, &pA, &pB);
    g_cur_task = &pA.pr_Task;
    portA = make_68k_port(&ctx, 0x1000, 26);
    CHECK(open_dev(&ctx, 0x2000, portA, "console.device") == 0,
          "L1a: open console.device for CloseDevice writeback");
    m = io_find(&ctx, 0x2000);
    s = req_state(m->native);
    m68k_write16(&ctx, 0x2000 + IO_COMMAND, CMD_READ);
    send_io(&ctx, 0x2000);
    ((struct IOStdReq *)m->native)->io_Actual = 42;
    ctx.mem[0x2000 + IO_ERROR] = 0x55;
    ctx.mem[0x2000 + IO_MSGTYPE] = NT_MESSAGE;
    m68k_write32(&ctx, 0x2000 + IO_ACTUAL, 0xDEADBEEFu);
    g_gil_held = TRUE;
    close_dev(&ctx, 0x2000);
    CHECK(s->closes == 1 && (BYTE)ctx.mem[0x2000 + IO_ERROR] == IOERR_ABORTED &&
          m68k_read32(&ctx, 0x2000 + IO_ACTUAL) == 42 &&
          ctx.mem[0x2000 + IO_MSGTYPE] == NT_FREEMSG,
          "L1a: CloseDevice drain writes io_Error, io_Actual and IO_MSGTYPE to 68k request");

    /* L1b. Teardown drain does NOT write back to 68k request memory. */
    setup_ctx(&ctx, &pA, &pB);
    g_cur_task = &pA.pr_Task;
    portA = make_68k_port(&ctx, 0x1000, 27);
    CHECK(open_dev(&ctx, 0x2000, portA, "console.device") == 0,
          "L1b: open console.device for teardown no-writeback");
    m = io_find(&ctx, 0x2000);
    s = req_state(m->native);
    m68k_write16(&ctx, 0x2000 + IO_COMMAND, CMD_READ);
    send_io(&ctx, 0x2000);
    ((struct IOStdReq *)m->native)->io_Actual = 99;
    ctx.mem[0x2000 + IO_ERROR] = 0x55;
    ctx.mem[0x2000 + IO_MSGTYPE] = NT_MESSAGE;
    m68k_write32(&ctx, 0x2000 + IO_ACTUAL, 0xDEADBEEFu);
    m68k_devices_cleanup(&ctx);
    CHECK(s->closes == 1 && ctx.mem[0x2000 + IO_ERROR] == 0x55 &&
          m68k_read32(&ctx, 0x2000 + IO_ACTUAL) == 0xDEADBEEFu &&
          ctx.mem[0x2000 + IO_MSGTYPE] == NT_MESSAGE,
          "L1b: teardown drain leaves 68k request fields untouched");

    /* L7. Peer collects reply during lock drop then Process exits -> no departed tag. */
    setup_ctx(&ctx, &pA, &pB);
    g_cur_task = &pA.pr_Task;
    portA = make_68k_port(&ctx, 0x1000, 28);
    g_next_open_abort_delay = 2;
    CHECK(open_dev(&ctx, 0x2000, portA, "console.device") == 0,
          "L7: open console.device for peer collect + lost_process_port order");
    m = io_find(&ctx, 0x2000);
    s = req_state(m->native);
    send_io(&ctx, 0x2000);
    g_m1_slot = m;
    g_m1_state = s;
    g_delay_calls = 0;
    g_delay_hook = hook_l7_peer_collects_then_lost_port;
    g_delay_hook_at = 1;
    g_gil_held = TRUE;
    {
        struct M68KHoldWaiter hw = { ctx.hold_exiting, &pA.pr_Task };

        ctx.hold_exiting = &hw;
        m68k_ts_drop(&ctx);
        ctx.hold_exiting = hw.next;
    }
    {
        ULONG l7_slots[2] = { 0, 0 };

        CHECK(!m->departed && !m68k_devices_take_hold(&ctx, &pA.pr_Task, l7_slots),
              "L7: peer collection before lost_process_port does not tag departed");
    }

    free_remaining_allocs();
    g_cur_task = NULL;
    g_race_ctx = NULL;
    g_race_task_A = NULL;
    g_race_req_B = NULL;
    g_m1_slot = NULL;
    g_m1_state = NULL;
    g_delay_hook = NULL;
}

static void test_rejected_commands(void)
{
    struct M68KEmuContext ctx;
    struct Process owner, peer;
    const ULONG addr = 0x2000, data = 0x3000;
    UBYTE saved[32];

    setup_ctx(&ctx, &owner, &peer);
    g_cur_task = &owner.pr_Task;
    CHECK(open_dev(&ctx, addr, 0, "trackdisk.device") == 0, "open for query");
    struct IOStdReq *sr = (struct IOStdReq *)io_find(&ctx, addr)->native;
    sr->io_Actual = 512;
    memset(saved, 0xa5, sizeof(saved));
    memcpy(ctx.mem + data - 1, saved, sizeof(saved));
    m68k_write16(&ctx, addr + IO_COMMAND, NSCMD_DEVICEQUERY);
    m68k_write32(&ctx, addr + IO_DATA, data);
    m68k_write32(&ctx, addr + IO_LENGTH, 3);
    m68k_write32(&ctx, addr + IO_ACTUAL, 0);
    record_std = TRUE;
    submissions = 0;
    CHECK(do_io(&ctx, addr) == IOERR_NOCMD && (BYTE)ctx.mem[addr + IO_ERROR] == IOERR_NOCMD &&
          !submissions && m68k_read32(&ctx, addr + IO_ACTUAL) == 0,
          "an unsupported query cannot restore a previous transfer count");
    CHECK(!sr->io_Data && !memcmp(saved, ctx.mem + data - 1, sizeof(saved)),
          "the rejected query leaves the short buffer and guards untouched");
    record_std = FALSE;

    m68k_write16(&ctx, addr + IO_COMMAND, UNKNOWN_COMMAND);
    m68k_write32(&ctx, addr + IO_ACTUAL, 0x12345678);
    send_io(&ctx, addr);
    CHECK(sr->io_Actual == 0x12345678, "the native command sees the program's count");
    sr->io_Actual = 17;
    complete_req(req_state((struct IORequest *)sr), IOERR_NOCMD);
    CHECK(wait_io(&ctx, addr) == IOERR_NOCMD && m68k_read32(&ctx, addr + IO_ACTUAL) == 17,
          "an explicit native count on error still wins");

    m68k_write32(&ctx, addr + IO_ACTUAL, 0x89abcdefu);
    m68k_write32(&ctx, addr + IO_OFFSET, 42);
    CHECK(do_io(&ctx, addr) == IOERR_NOCMD && (BYTE)ctx.mem[addr + IO_ERROR] == IOERR_NOCMD &&
          ctx.mem[addr + IO_FLAGS] == IOF_QUICK && sr->io_Actual == 0x89abcdefu &&
          m68k_read32(&ctx, addr + IO_ACTUAL) == 0x89abcdefu,
          "another rejected command keeps the program's count instead of the previous result");
    CHECK(sr->io_Data == ctx.mem + data && sr->io_Length == 3 && sr->io_Offset == 42 &&
          !memcmp(saved, ctx.mem + data - 1, sizeof(saved)),
          "the rejected command leaves the buffer and guards untouched");
    close_dev(&ctx, addr);
    free_remaining_allocs();
    g_cur_task = NULL;
}

static void test_late_reply_port(ULONG stale)
{
    struct M68KEmuContext ctx;
    struct Process owner, peer;
    const ULONG addr = 0x2000;

    setup_ctx(&ctx, &owner, &peer);
    g_cur_task = &owner.pr_Task;
    g_next_open_null_unit = TRUE;
    ULONG result = open_dev(&ctx, addr, stale, "timer.device");
    struct M68KIoMap *m = io_find(&ctx, addr);
    CHECK(result == 0 && m && m->ownport && m->native->io_Message.mn_ReplyPort == m->ownport &&
          !shadow_lookup(&ctx, stale) && m68k_read32(&ctx, addr + IO_REPLYPORT) == stale,
          "OpenDevice uses a private queue without following or changing a stale port");
    if (!m)
        return;

    struct MsgPort *temporary = m->ownport;
    ULONG port = make_68k_port(&ctx, 0x1000, 17);
    m68k_write32(&ctx, addr + IO_REPLYPORT, port);
    send_io(&ctx, addr);
    DevReqState *state = req_state(m->native);
    struct MsgPort *twin = shadow_lookup(&ctx, port);
    if (state && state->in_flight)
        complete_req(state, 0);
    CHECK(is_freed(temporary) && !m->ownport && twin &&
          twin->mp_MsgList.lh_Head == &m->native->io_Message.mn_Node &&
          wait_io(&ctx, addr) == 0 && list_is_empty(&twin->mp_MsgList) && !m->pending,
          "SendIO releases the temporary queue and WaitIO collects from the new port");
    close_dev(&ctx, addr);
}

static void test_idle_request(void)
{
    struct M68KEmuContext ctx;
    struct Process owner, peer;
    const ULONG addr = 0x2000;
    struct FakeCpu cpu = {0};
    cpu.a[1] = addr;
    setup_ctx(&ctx, &owner, &peer);
    g_cur_task = &owner.pr_Task;
    CHECK(m68k_AbortIO(&ctx, &cpu) == 0 && wait_io(&ctx, addr) == IOERR_NOCMD,
          "an unmapped request has no native work");
    ULONG port = make_68k_port(&ctx, 0x1000, 17);
    CHECK(open_dev(&ctx, addr, port, "console.device") == 0, "open with a reply port");
    struct M68KIoMap *m = io_find(&ctx, addr);
    DevReqState *s = req_state(m->native);
    CHECK(wait_io(&ctx, addr) == 0 && m68k_AbortIO(&ctx, &cpu) == 0 &&
          !s->waits && !s->aborts && !s->double_removes,
          "an idle open has no reply to unlink");
    m68k_write32(&ctx, addr + IO_ACTUAL, 12345);
    CHECK(m68k_CheckIO(&ctx, &cpu) == addr && m68k_read32(&ctx, addr + IO_ACTUAL) == 12345,
          "an idle poll preserves the next command's count");

    send_io(&ctx, addr);
    complete_req(s, IOERR_ABORTED);
    CHECK(m68k_CheckIO(&ctx, &cpu) == addr && !m->pending && m->queued &&
          wait_io(&ctx, addr) == IOERR_ABORTED && s->waits == 1 && !s->on_reply_queue,
          "CheckIO leaves a completed reply for WaitIO");
    CHECK((LONG)m68k_WaitIO(&ctx, &cpu) == IOERR_ABORTED &&
          m68k_AbortIO(&ctx, &cpu) == 0 && s->waits == 1 && !s->aborts && !s->double_removes,
          "a second wait returns the signed error without another removal");

    send_io(&ctx, addr);
    complete_req(s, 0);
    struct Message *reply = native_getmsg(m->native->io_Message.mn_ReplyPort);
    s->on_reply_queue = FALSE;
    CHECK(reply && m68k_ioreq_getmsg(&ctx, reply) == addr &&
          wait_io(&ctx, addr) == 0 && s->waits == 1 && !s->double_removes,
          "WaitIO leaves the reply already taken by GetMsg alone");
    close_dev(&ctx, addr);
    free_remaining_allocs();
    g_cur_task = NULL;
}

enum { TAKE_POLL = 1, TAKE_ABORT = 2, TAKE_SPLIT = 4 };
static struct Process *taking_peer;
static struct Message *taken_reply;
static unsigned take_how, peer_takes;

static void peer_ends_getmsg(void)
{
    struct Task *waiter = g_cur_task;

    g_cur_task = &taking_peer->pr_Task;
    CHECK(m68k_ioreq_getmsg(g_race_ctx, taken_reply) == 0x2000, "the peer gets the request");
    m68k_gil_release(g_race_ctx);
    g_cur_task = waiter;
    peer_takes++;
}

/* The peer runs GetMsg() under the program lock while the waiter sleeps.
   The reply has woken the waiter, which can run before that call ends. */
static void peer_takes_reply(void)
{
    struct Task *waiter = g_cur_task;
    struct FakeCpu cpu = {0};

    cpu.a[1] = 0x2000;
    g_cur_task = &taking_peer->pr_Task;
    m68k_gil_obtain(g_race_ctx);
    if (take_how & TAKE_ABORT)
        m68k_AbortIO(g_race_ctx, &cpu);
    if (g_race_req_B->in_flight)
        complete_req(g_race_req_B, IOERR_UNITBUSY);
    if (take_how & TAKE_POLL)
        CHECK(m68k_CheckIO(g_race_ctx, &cpu) == 0x2000, "the peer polls the result first");
    taken_reply = native_getmsg(g_race_req_B->io->io_Message.mn_ReplyPort);
    g_race_req_B->on_reply_queue = FALSE;
    g_cur_task = waiter;
    if (take_how & TAKE_SPLIT)
        g_gil_obtain_hook = peer_ends_getmsg;
    else
        peer_ends_getmsg();
}

/* A peer takes the reply that another task waits for from the shared port. */
static void test_peer_takes_awaited_reply(const char *device, BOOL synchronous)
{
    struct M68KEmuContext ctx;
    struct Process owner, peer;
    const ULONG addr = 0x2000;

    setup_ctx(&ctx, &owner, &peer);
    g_cur_task = &owner.pr_Task;
    CHECK(!open_dev(&ctx, addr, make_68k_port(&ctx, 0x1000, 17), device), "open on a shared port");
    struct M68KIoMap *m = io_find(&ctx, addr);
    DevReqState *s = req_state(m->native);
    g_race_ctx = &ctx;
    g_race_req_B = s;
    taking_peer = &peer;
    for (take_how = 0; take_how < 8; take_how++)
    {
        LONG err;

        s->aborts = 0;
        peer_takes = 0;
        native_wait_hook = peer_takes_reply;
        if (synchronous)
        {
            doio_waits = TRUE;
            err = do_io(&ctx, addr);
            doio_waits = FALSE;
        }
        else
        {
            send_io(&ctx, addr);
            err = wait_io(&ctx, addr);
        }
        CHECK(peer_takes == 1 && !s->double_removes && err == (s->aborts ? IOERR_ABORTED : IOERR_UNITBUSY) &&
              (BYTE)ctx.mem[addr + IO_ERROR] == err,
              "the waiter returns the result without another removal");
        CHECK(!m->waiting && !m->queued && !m->pending && !m->submitter &&
              list_is_empty(&m->native->io_Message.mn_ReplyPort->mp_MsgList),
              "the request is idle on an empty port");
    }
    g_race_ctx = NULL;
    g_race_req_B = NULL;
    close_dev(&ctx, addr);
    free_remaining_allocs();
    g_cur_task = NULL;
}

/* The owner polls the result and exits before collecting the reply. */
static void test_polled_exit(void)
{
    struct M68KEmuContext ctx;
    struct Process owner, peer;
    const ULONG addr = 0x2000;
    struct FakeCpu cpu = {0};
    cpu.a[1] = addr;
    setup_ctx(&ctx, &owner, &peer);
    g_cur_task = &owner.pr_Task;
    ULONG port = make_68k_port(&ctx, 0x1000, 17);
    CHECK(open_dev(&ctx, addr, port, "console.device") == 0, "open with a reply port");
    struct M68KIoMap *m = io_find(&ctx, addr);
    send_io(&ctx, addr);
    complete_req(req_state(m->native), IOERR_ABORTED);
    CHECK(m68k_CheckIO(&ctx, &cpu) == addr && m->queued, "the owner polls the result");
    m68k_devices_task_end(&ctx, &owner.pr_Task, NULL);
    CHECK(!m->queued && !m->result_pending, "exit collects a reply that was already published");
    g_cur_task = &peer.pr_Task;
    ctx.mem[addr + IO_ERROR] = 0;
    m68k_write32(&ctx, addr + IO_ACTUAL, 12345);
    CHECK(m68k_CheckIO(&ctx, &cpu) == addr && !wait_io(&ctx, addr) &&
          !ctx.mem[addr + IO_ERROR] && m68k_read32(&ctx, addr + IO_ACTUAL) == 12345,
          "a peer's prepared fields survive");
    close_dev(&ctx, addr);
    free_remaining_allocs();
    g_cur_task = NULL;
}

static void inspect_doio_release(void)
{
    struct M68KIoMap *m = io_find(g_race_ctx, 0x2000);

    CHECK(!g_gil_held && m && m->waiting && m->native->io_Flags == IOF_QUICK &&
          !m->native->io_Message.mn_Node.ln_Type,
          "a peer close sees Exec's quick flag and cleared type before native DoIO");
}

static void test_doio_release(void)
{
    struct M68KEmuContext ctx;
    struct Process owner, peer;
    const ULONG addr = 0x2000;

    setup_ctx(&ctx, &owner, &peer);
    g_cur_task = &owner.pr_Task;
    CHECK(!open_dev(&ctx, addr, 0, "console.device"), "open for a quick write");
    struct M68KIoMap *m = io_find(&ctx, addr);
    m68k_write16(&ctx, addr + IO_COMMAND, CMD_WRITE);
    g_next_begin_quick = TRUE;
    begin_io(&ctx, addr);
    CHECK(m->native->io_Message.mn_Node.ln_Type == NT_FREEMSG && !m->queued,
          "quick completion left a free node");
    ctx.mem[addr + IO_FLAGS] = 0;
    g_race_ctx = &ctx;
    g_gil_release_hook = inspect_doio_release;
    CHECK(!do_io(&ctx, addr) && !g_gil_release_hook && !req_state(m->native)->aborts,
          "DoIO crossed the release point without aborting the old write");
    g_race_ctx = NULL;
    close_dev(&ctx, addr);
    free_remaining_allocs();
    g_cur_task = NULL;
}

static void test_port_deletion(void)
{
    struct M68KEmuContext ctx;
    struct Process owner, peer;
    const ULONG addr = 0x2000, audio = 0x2400, handle = 0x1000;

    setup_ctx(&ctx, &owner, &peer);
    g_cur_task = &owner.pr_Task;
    struct MsgPort *port = CreateMsgPort();
    ctx.owned_ports[ctx.num_owned_ports++] = port;
    shadow_register(&ctx, handle, port, shadow_find_layout("MsgPort")->shadow_type);
    CHECK(!open_dev(&ctx, addr, handle, "console.device") &&
          !open_dev(&ctx, audio, handle, "audio.device"), "share an owned port");
    struct M68KIoMap *m = io_find(&ctx, addr), *a = io_find(&ctx, audio);
    struct Message *start = &((struct IOAudio *)a->native)->ioa_WriteMsg;
    start->mn_ReplyPort = port;
    send_io(&ctx, addr);
    port_refusals = 0;
    m68k_msgport_destroy(&ctx, handle);
    CHECK(port_refusals == 1 && ctx.num_owned_ports == 1 && !is_freed(port) &&
          shadow_lookup(&ctx, handle) == port && start->mn_ReplyPort == port,
          "active request keeps the port and shadow with one diagnostic");
    complete_req(req_state(m->native), IOERR_ABORTED);
    start->mn_Node.ln_Type = NT_REPLYMSG;
    list_addtail(&port->mp_MsgList, &start->mn_Node);
    m68k_msgport_destroy(&ctx, handle);
    CHECK(port_refusals == 2 && m->queued && !is_freed(port),
          "an unread audio start reply prevents partial deletion");
    list_remove(&port->mp_MsgList, &start->mn_Node);
    start->mn_Node.ln_Type = NT_FREEMSG;
    m68k_msgport_destroy(&ctx, handle);
    CHECK(port_refusals == 2 && !ctx.num_owned_ports && is_freed(port) &&
          !shadow_lookup(&ctx, handle) && !m->native->io_Message.mn_ReplyPort &&
          !a->native->io_Message.mn_ReplyPort && !start->mn_ReplyPort &&
          wait_io(&ctx, addr) == IOERR_ABORTED,
          "idle audio releases both bindings and the ordinary result survives deletion");
    m68k_write32(&ctx, addr + IO_REPLYPORT, 0);
    CHECK(!do_io(&ctx, addr) && m->ownport && m->retry_reply_port,
          "DoIO obtains a private port after detach");
    send_io(&ctx, addr);
    complete_req(req_state(m->native), 0);
    CHECK(m->native->io_Message.mn_ReplyPort == m->ownport && !wait_io(&ctx, addr),
          "SendIO and WaitIO share the new queue");
    m68k_write32(&ctx, addr + IO_REPLYPORT, make_68k_port(&ctx, 0x1800, 18));
    CHECK(!do_io(&ctx, addr) && !m->ownport &&
          m->native->io_Message.mn_ReplyPort == shadow_lookup(&ctx, 0x1800),
          "a later program port replaces the private queue");
    close_dev(&ctx, audio);
    close_dev(&ctx, addr);
    free_remaining_allocs();
    g_cur_task = NULL;
}

static void test_unread_reuse(void)
{
    struct M68KEmuContext ctx;
    struct Process owner, peer;
    const ULONG addr = 0x2000;
    struct FakeCpu cpu = { .a = {0, addr} };

    setup_ctx(&ctx, &owner, &peer);
    g_cur_task = &owner.pr_Task;
    ULONG handle = make_68k_port(&ctx, 0x1000, 17);
    CHECK(!open_dev(&ctx, addr, handle, "console.device"), "open for reply reuse");
    struct M68KIoMap *m = io_find(&ctx, addr);
    DevReqState *s = req_state(m->native);
    struct MsgPort *port = m->native->io_Message.mn_ReplyPort;
    send_io(&ctx, addr);
    CHECK(!m68k_devices_detach_port(&ctx, port) && m->queued &&
          m->native->io_Message.mn_ReplyPort == port, "in-flight request prevents port deletion");
    struct Message first = {0}, last = {0};
    list_addtail(&port->mp_MsgList, &first.mn_Node);
    complete_req(s, IOERR_ABORTED);
    list_addtail(&port->mp_MsgList, &last.mn_Node);
    CHECK(m68k_CheckIO(&ctx, &cpu) == addr && m->queued, "poll leaves the old reply linked");
    send_io(&ctx, addr);
    CHECK(s->in_flight && !s->on_reply_queue && first.mn_Node.ln_Succ == &last.mn_Node &&
          last.mn_Node.ln_Pred == &first.mn_Node && native_getmsg(port) == &first &&
          native_getmsg(port) == &last && list_is_empty(&port->mp_MsgList),
          "SendIO retires only the middle reply and preserves both neighbours");
    complete_req(s, 0);
    CHECK(native_getmsg(port) == &m->native->io_Message, "remove the native node outside the bridge");
    s->on_reply_queue = FALSE;
    struct Message other = {0};
    list_addtail(&port->mp_MsgList, &other.mn_Node);
    other.mn_Node.ln_Succ = &other.mn_Node;
    CHECK(do_io(&ctx, addr) == IOERR_NOCMD && m->queued &&
          m->native->io_Message.mn_Node.ln_Type == NT_REPLYMSG &&
          other.mn_Node.ln_Succ == &other.mn_Node,
          "a cycle stops the search without reusing the request");
    other.mn_Node.ln_Succ = (struct Node *)&port->mp_MsgList.lh_Tail;
    send_io(&ctx, addr);
    CHECK(s->in_flight && native_getmsg(port) == &other && list_is_empty(&port->mp_MsgList),
          "stale links are ignored and an unrelated message survives");
    complete_req(s, IOERR_ABORTED);
    CHECK(m68k_devices_detach_port(&ctx, port) && !m->queued && !m->pending &&
          m->result_pending && !m->native->io_Message.mn_ReplyPort &&
          list_is_empty(&port->mp_MsgList) && wait_io(&ctx, addr) == IOERR_ABORTED &&
          !m->result_pending && !s->double_removes, "port deletion saves an unpolled completion");
    close_dev(&ctx, addr);
    free_remaining_allocs();
    g_cur_task = NULL;
}

static void test_audio_write_reuse(BOOL poll)
{
    struct M68KEmuContext ctx;
    struct Process owner, peer;
    const ULONG addr = 0x2000;
    struct FakeCpu cpu = { .a = {0, addr} };

    setup_ctx(&ctx, &owner, &peer);
    g_cur_task = &owner.pr_Task;
    ULONG handle = make_68k_port(&ctx, 0x1000, 17);
    CHECK(!open_dev(&ctx, addr, handle, "audio.device"), "open audio for two writes");
    struct M68KIoMap *m = io_find(&ctx, addr);
    DevReqState *s = req_state(m->native);
    struct Message *reply = &m->native->io_Message;
    struct List *list = &reply->mn_ReplyPort->mp_MsgList;
    m68k_write16(&ctx, addr + IO_COMMAND, CMD_WRITE);
    audio_refusals = 0;
    for (int i = 0; i < 2; i++)
    {
        if (poll)
            send_io(&ctx, addr);
        else
            begin_io(&ctx, addr);
        CHECK(s->in_flight && s->io->io_Command == CMD_WRITE && !s->on_reply_queue &&
              s->waits == i && list_is_empty(list), "each native write starts with a clear port");
        if (!s->in_flight)
            break;
        complete_req(s, 0);
        if (poll)
            CHECK(m68k_CheckIO(&ctx, &cpu) == addr, "CheckIO sees the completed write");
        CHECK(m->queued && s->on_reply_queue && list->lh_Head == &reply->mn_Node &&
              reply->mn_Node.ln_Succ == (struct Node *)&list->lh_Tail,
              "each write leaves exactly one reply on the port");
    }
    CHECK(!wait_io(&ctx, addr) && s->waits == 2 && !s->double_removes &&
          list_is_empty(list) && !audio_refusals, "only the second write remains to collect");
    close_dev(&ctx, addr);
    free_remaining_allocs();
    g_cur_task = NULL;
}

static void test_audio_pending_result(UWORD command)
{
    struct M68KEmuContext ctx;
    struct Process owner, peer;
    const ULONG addr = 0x2000;
    struct FakeCpu cpu = { .a = {0, addr} };

    setup_ctx(&ctx, &owner, &peer);
    g_cur_task = &owner.pr_Task;
    ULONG handle = make_68k_port(&ctx, 0x1000, 17);
    g_next_open_null_unit = command == ADCMD_ALLOCATE;
    CHECK(!open_dev(&ctx, addr, handle, "audio.device"), "open audio for a Paula result");
    struct M68KIoMap *m = io_find(&ctx, addr);
    DevReqState *s = req_state(m->native);
    m68k_write16(&ctx, addr + IO_COMMAND, command);
    send_io(&ctx, addr);
    if (command == ADCMD_ALLOCATE)
        m->native->io_Unit = &g_unit_real;
    complete_req(s, 0);
    m68k_write16(&ctx, addr + IO_COMMAND, CMD_WRITE);
    audio_refusals = 0;
    send_io(&ctx, addr);
    CHECK(audio_refusals == 1 && m->pending && m->queued && s->on_reply_queue &&
          !s->in_flight && m->native->io_Command == command && !s->waits,
          "reuse logs once and preserves the previous command and reply for Paula");
    CHECK(m68k_CheckIO(&ctx, &cpu) == addr && !m->pending && m->queued &&
          g_paula_holder == (command == ADCMD_ALLOCATE ? m->native : NULL),
          "polling applies the Paula result without collecting the reply");
    send_io(&ctx, addr);
    CHECK(s->in_flight && s->waits == 1 && !s->on_reply_queue && audio_refusals == 1,
          "the write can replace the published result");
    if (s->in_flight)
        complete_req(s, 0);
    CHECK(!wait_io(&ctx, addr) && !s->double_removes, "collect the replacement write");
    close_dev(&ctx, addr);
    free_remaining_allocs();
    g_cur_task = NULL;
}

static void test_reopened_input_wait(UWORD command)
{
    struct M68KEmuContext ctx;
    struct Process owner, peer;
    const ULONG addr = 0x2000;
    struct FakeCpu cpu = { .a = {addr + 0x100, addr} };

    setup_ctx(&ctx, &owner, &peer);
    g_cur_task = &owner.pr_Task;
    ULONG port = make_68k_port(&ctx, 0x1000, 17);
    CHECK(open_dev(&ctx, addr, port, "input.device") == 0, "open input request");
    m68k_write16(&ctx, addr + IO_COMMAND, command);
    CHECK(do_io(&ctx, addr) == 0, "complete a quick handler command");
    close_dev(&ctx, addr);
    CHECK(m68k_OpenDevice(&ctx, &cpu) == 0, "reopen with the handler command still set");
    struct M68KIoMap *m = io_find(&ctx, addr);
    DevReqState *s = req_state(m->native);
    struct Node *node = &m->native->io_Message.mn_Node;
    CHECK(m->native->io_Command == command && node->ln_Type == NT_REPLYMSG &&
          !node->ln_Succ && !node->ln_Pred && !s->on_reply_queue,
          "the new native request has an old command and no linked reply");
    ctx.mem[addr + IO_ERROR] = (UBYTE)IOERR_ABORTED;
    CHECK((LONG)m68k_WaitIO(&ctx, &cpu) == IOERR_ABORTED && !s->waits && !s->double_removes,
          "an idle handler request returns the signed program error without native WaitIO");

    send_io(&ctx, addr);
    CHECK(m68k_CheckIO(&ctx, &cpu) == addr && m->queued && s->on_reply_queue &&
          wait_io(&ctx, addr) == 0 && !m->queued && !s->on_reply_queue && s->waits == 1,
          "a posted handler reply remains collectible after CheckIO");
    ctx.mem[addr + IO_ERROR] = (UBYTE)IOERR_NOCMD;
    CHECK(node->ln_Type == NT_FREEMSG && (LONG)m68k_WaitIO(&ctx, &cpu) == IOERR_NOCMD &&
          s->waits == 1 && !s->double_removes,
          "after handler collection WaitIO uses the program's current error");
    send_io(&ctx, addr);
    close_dev(&ctx, addr);
    CHECK(s->closes == 1 && s->waits == 2 && !s->on_reply_queue && !s->double_removes,
          "close collects a posted handler reply");

    CHECK(m68k_OpenDevice(&ctx, &cpu) == 0, "reopen for an idle close");
    s = req_state(io_find(&ctx, addr)->native);
    close_dev(&ctx, addr);
    CHECK(s->closes == 1 && !s->waits && !s->double_removes,
          "close leaves an idle handler request unlinked");

    CHECK(m68k_OpenDevice(&ctx, &cpu) == 0, "reopen for handler resubmission");
    m = io_find(&ctx, addr);
    s = req_state(m->native);
    send_io(&ctx, addr);
    CHECK(m68k_CheckIO(&ctx, &cpu) == addr && m->queued && s->on_reply_queue,
          "CheckIO leaves the handler reply linked before resubmission");
    send_io(&ctx, addr);
    CHECK(m->queued && s->on_reply_queue && s->waits == 1 && !s->double_removes,
          "resubmission collects the old handler reply before posting the next");
    struct Message *reply = native_getmsg(m->native->io_Message.mn_ReplyPort);
    s->on_reply_queue = FALSE;
    CHECK(reply == &m->native->io_Message && m68k_ioreq_getmsg(&ctx, reply) == addr &&
          !native_getmsg(m->native->io_Message.mn_ReplyPort) && !m->queued,
          "GetMsg collects exactly the replacement handler reply");
    close_dev(&ctx, addr);
    free_remaining_allocs();
    g_cur_task = NULL;
}

static void test_waitio_keeps_waiting(void)
{
    struct M68KEmuContext ctx;
    struct Process owner, peer;

    setup_ctx(&ctx, &owner, &peer);
    g_cur_task = &owner.pr_Task;
    CHECK(open_dev(&ctx, 0x2000, 0, "timer.device") == 0, "open timer on its private port");
    send_io(&ctx, 0x2000);
    DevReqState *state = req_state(io_find(&ctx, 0x2000)->native);
    g_race_req_B = state;
    g_delay_hook = finish_late_wait;
    g_delay_hook_at = IO_DRAIN_TICKS + 1;

    CHECK(wait_io(&ctx, 0x2000) == 0 && g_delay_calls == IO_DRAIN_TICKS + 1 &&
          !state->in_flight && !state->on_reply_queue && state->aborts == 0,
          "explicit WaitIO collects a normal completion past the cleanup poll budget");
    g_cur_task = NULL;
    g_delay_hook = NULL;
    g_race_req_B = NULL;
}

static void run_all_scenarios(void)
{
    struct M68KEmuContext ctx;
    struct Process pA, pB;

    /* ---- an abortable request in flight and an idle request on the ending task ---- */
    setup_ctx(&ctx, &pA, &pB);
    g_cur_task = &pA.pr_Task;
    ULONG portA = make_68k_port(&ctx, 0x1000, 16);
    CHECK(open_dev(&ctx, 0x1200, portA, "timer.device") == 0, "open timer.device");
    CHECK(open_dev(&ctx, 0x1400, portA, "clipboard.device") == 0, "open idle clipboard.device");
    DevReqState *s1 = req_state(io_find(&ctx, 0x1200)->native);
    DevReqState *s2 = req_state(io_find(&ctx, 0x1400)->native);
    send_io(&ctx, 0x1200);
    struct timerequest *timer = (struct timerequest *)s1->io;
    timer->tr_time.tv_secs = 7;
    timer->tr_time.tv_micro = 1234;
    /* Clipboard request: submit then WaitIO so it is idle */
    send_io(&ctx, 0x1400);
    complete_req(s2, 0);
    wait_io(&ctx, 0x1400);
    s2->waits = 0;

    g_gil_held = TRUE;
    g_check_gil_released_on_io = TRUE;
    g_check_gil_held_on_waitio = TRUE;
    m68k_ts_drop(&ctx);
    g_check_gil_released_on_io = FALSE;
    g_check_gil_held_on_waitio = FALSE;

    CHECK(s1->aborts == 1, "AbortIO called once on the ending task's in-flight request");
    CHECK(s1->waits == 1 && !s1->in_flight && !s1->on_reply_queue,
          "the drain dequeued the aborted reply cleanly");
    CHECK(s1->io->io_Message.mn_Node.ln_Type == NT_FREEMSG, "drained request marked NT_FREEMSG");
    CHECK(g_gil_violations == 0 && g_gil_held == TRUE,
          "GIL released around AbortIO/Delay and held for final dequeue");
    CHECK(s2->aborts == 0 && s2->waits == 0, "idle request untouched by task exit");
    CHECK(!ctx.mem[0x1200 + IO_ERROR] && !m68k_read32(&ctx, 0x1200 + IO_ACTUAL) &&
          !m68k_read32(&ctx, 0x1200 + IO_LENGTH) && !m68k_devices_busy(&ctx),
          "child exit leaves the program's timer fields alone without pinning the arena");
    g_cur_task = &pB.pr_Task;
    CHECK(wait_io(&ctx, 0x1200) == IOERR_ABORTED && (BYTE)ctx.mem[0x1200 + IO_ERROR] == IOERR_ABORTED &&
          m68k_read32(&ctx, 0x1200 + IO_ACTUAL) == 7 && m68k_read32(&ctx, 0x1200 + IO_LENGTH) == 1234 &&
          s1->waits == 1 && !s1->double_removes,
          "a peer gets the drained timer result without collecting a second reply");

    /* A peer can submit to the departing Process's embedded reply port. */
    setup_ctx(&ctx, &pA, &pB);
    g_cur_task = &pB.pr_Task;
    portA = make_68k_port(&ctx, 0x1000, 17);
    shadow_register(&ctx, portA, &pA.pr_MsgPort, SHADOW_PORT_TWIN);
    CHECK(open_dev(&ctx, 0x2000, portA, "timer.device") == 0,
          "peer opens a request on the departing Process port");
    send_io(&ctx, 0x2000);
    struct M68KIoMap *shared = io_find(&ctx, 0x2000);
    DevReqState *shared_state = req_state(shared->native);
    g_cur_task = &pA.pr_Task;
    g_gil_held = TRUE;
    m68k_ts_drop(&ctx);
    CHECK(shared_state->aborts == 1 && shared_state->waits == 1 &&
          shared->native->io_Message.mn_ReplyPort == NULL,
          "task exit drains a peer submission and forgets the completed Process reply");
    CHECK(!m68k_devices_busy(&ctx), "a drained request no longer pins the program arena");

    setup_ctx(&ctx, &pA, &pB);
    g_cur_task = &pA.pr_Task;
    portA = make_68k_port(&ctx, 0x1000, 17);
    CHECK(open_dev(&ctx, 0x2000, portA, "audio.device") == 0,
          "open audio for drain completion projection");
    m68k_write16(&ctx, 0x2000 + IO_COMMAND, ADCMD_ALLOCATE);
    send_io(&ctx, 0x2000);
    struct M68KIoMap *completed = io_find(&ctx, 0x2000);
    DevReqState *completed_state = req_state(completed->native);
    ((struct IOAudio *)completed->native)->ioa_AllocKey = 23;
    complete_req(completed_state, 0);
    g_gil_held = TRUE;
    m68k_ts_drop(&ctx);
    CHECK(m68k_read16(&ctx, 0x2000 + IOA_ALLOCKEY) == 23 &&
          ctx.mem[0x2000 + IO_MSGTYPE] == NT_FREEMSG,
          "task drain publishes the completed audio result");
    CHECK(g_paula_holder != completed->native,
          "task drain does not attach Paula while publishing the result");

    setup_ctx(&ctx, &pA, &pB);
    g_cur_task = &pB.pr_Task;
    portA = make_68k_port(&ctx, 0x1000, 17);
    shadow_register(&ctx, portA, &pA.pr_MsgPort, SHADOW_PORT_TWIN);
    CHECK(open_dev(&ctx, 0x2000, portA, "timer.device") == 0,
          "open request whose Process reply will outlast the drain");
    send_io(&ctx, 0x2000);
    struct M68KIoMap *orphaned = io_find(&ctx, 0x2000);
    DevReqState *orphaned_state = req_state(orphaned->native);
    orphaned_state->ignore_abort = TRUE;
    g_cur_task = &pA.pr_Task;
    g_gil_held = TRUE;
    m68k_ts_drop(&ctx);
    int prior_aborts = orphaned_state->aborts;
    g_cur_task = &pB.pr_Task;
    CHECK(wait_io(&ctx, 0x2000) == IOERR_NOCMD &&
          orphaned_state->in_flight && prior_aborts == 1,
          "a lost Process destination prevents a later bridge wait");
    m68k_devices_cleanup(&ctx);
    CHECK(orphaned_state->aborts == prior_aborts && !is_freed(orphaned_state->io),
          "teardown does not retry I/O through the departed Process port");

    /* ---- live peer B in m68k_WaitIO() on a request targeting A's port ---- */
    setup_ctx(&ctx, &pA, &pB);
    g_cur_task = &pA.pr_Task;
    portA = make_68k_port(&ctx, 0x1000, 17);
    /* Create port twin while A is current so mp_SigTask == A */
    BOOL own_tmp = FALSE;
    struct MsgPort *twinA = m68k_port_twin(&ctx, portA, &own_tmp);
    CHECK(twinA && twinA->mp_SigTask == &pA.pr_Task, "port twin owned by task A");

    /* Peer B opens and submits two requests using portA (submitter == B!) */
    g_cur_task = &pB.pr_Task;
    CHECK(open_dev(&ctx, 0x2000, portA, "timer.device") == 0, "peer B opens req1 on portA");
    CHECK(open_dev(&ctx, 0x2200, portA, "console.device") == 0, "peer B opens req2 on portA");
    DevReqState *sB1 = req_state(io_find(&ctx, 0x2000)->native);
    DevReqState *sB2 = req_state(io_find(&ctx, 0x2200)->native);
    send_io(&ctx, 0x2000);
    send_io(&ctx, 0x2200);

    /* Peer B calls WaitIO on req1; on first Delay(1) tick inside io_wait, A exits! */
    g_race_ctx = &ctx;
    g_race_task_A = &pA.pr_Task;
    g_race_req_B = sB1;
    g_delay_hook = race_task_A_exit_during_B_wait;
    g_delay_hook_at = 1;
    g_gil_held = TRUE;
    BYTE errB = wait_io(&ctx, 0x2000);
    CHECK(errB == 0, "peer B's WaitIO completed cleanly");
    CHECK(sB1->aborts == 0 && sB1->waits == 1 && sB1->double_removes == 0,
          "ending task A did not abort or double-remove peer B's WaitIO request");
    CHECK(sB2->aborts == 0 && sB2->waits == 0 && sB2->in_flight,
          "ending task A did not abort peer B's other in-flight request");

    /* ---- device ignoring AbortIO() and io_Unit == NULL request hit the wait bound ---- */
    setup_ctx(&ctx, &pA, &pB);
    g_cur_task = &pA.pr_Task;
    portA = make_68k_port(&ctx, 0x1000, 18);
    ULONG portA2 = make_68k_port(&ctx, 0x1040, 19);
    g_next_open_ignore_abort = TRUE;
    CHECK(open_dev(&ctx, 0x3000, portA, "console.device") == 0, "open stubborn console.device");
    g_next_open_null_unit = TRUE;
    g_next_open_ignore_abort = TRUE;
    CHECK(open_dev(&ctx, 0x3200, portA2, "clipboard.device") == 0, "open unitless clipboard.device");

    struct M68KIoMap *m4 = io_find(&ctx, 0x3000);
    struct M68KIoMap *m5 = io_find(&ctx, 0x3200);
    DevReqState *s4 = req_state(m4->native);
    DevReqState *s5 = req_state(m5->native);
    struct MsgPort *rp4 = m4->native->io_Message.mn_ReplyPort;
    struct MsgPort *rp5 = m5->native->io_Message.mn_ReplyPort;
    send_io(&ctx, 0x3000);
    send_io(&ctx, 0x3200);

    g_delay_calls = 0;
    g_gil_held = TRUE;
    g_check_gil_released_on_io = TRUE;
    m68k_ts_drop(&ctx);
    g_check_gil_released_on_io = FALSE;

    CHECK(s4->aborts == 1 && s4->waits == 0, "stubborn device got AbortIO once, no hanging WaitIO");
    CHECK(s5->aborts == 0 && s5->waits == 0, "unitless device skipped AbortIO, no hanging WaitIO");
    CHECK(g_delay_calls == 2 * IO_DRAIN_TICKS,
          "stubborn and unitless requests: bounded poll ran exactly IO_DRAIN_TICKS each");
    CHECK(g_gil_violations == 0 && g_gil_held == TRUE,
          "stubborn and unitless requests: GIL released across every Delay tick");
    CHECK(rp4->mp_Flags == PA_IGNORE && rp4->mp_SigTask == NULL, "stubborn console reply port disarmed after bound");
    CHECK(rp5->mp_Flags == PA_IGNORE && rp5->mp_SigTask == NULL, "unitless reply port disarmed after bound");

    /* Retire rp4's 68k block, then run m68k_devices_cleanup() + m68k_port_twins_cleanup():
       stuck requests MUST stay open/unfreed and keep rp4 alive! */
    m68k_port_twins_freed(&ctx, portA, portA + 34);
    g_delay_calls = 0;
    m68k_devices_cleanup(&ctx);
    m68k_port_twins_cleanup(&ctx);
    CHECK(g_delay_calls == 2 * IO_DRAIN_TICKS, "teardown: cleanup wait for the stuck requests is also bounded");
    CHECK(s4->closes == 0 && !is_freed(s4->io) && !is_freed(rp4),
          "teardown: stuck console request stays open/allocated and keeps retired twin alive");
    CHECK(s5->closes == 0 && !is_freed(s5->io),
          "teardown: stuck unitless request stays open/allocated");

    /* ---- the program closes a request whose drain at task exit timed out ---- */
    /* The ending task left a request in flight on a device that ignores
       AbortIO(); the main task then closes the device on that request.
       While the device still holds it, the close is left to teardown. */
    setup_ctx(&ctx, &pA, &pB);
    g_cur_task = &pA.pr_Task;
    portA = make_68k_port(&ctx, 0x1000, 18);
    g_next_open_ignore_abort = TRUE;
    CHECK(open_dev(&ctx, 0x3000, portA, "console.device") == 0,
          "open stubborn console.device that the program closes later");
    struct M68KIoMap *m_late = io_find(&ctx, 0x3000);
    DevReqState *s_late = req_state(m_late->native);
    send_io(&ctx, 0x3000);
    m68k_ts_drop(&ctx);
    g_cur_task = &pB.pr_Task;
    g_delay_calls = 0;
    close_dev(&ctx, 0x3000);
    CHECK(s_late->closes == 0 && !is_freed(s_late->io) && g_freed_io_ops == 0 &&
          g_delay_calls == IO_DRAIN_TICKS,
          "CloseDevice aborts, polls to the bound, and defers a request the device still holds");

    /* The request completes later, while nobody waits on it: its reply is
       queued on the disarmed reply port. Closing now takes the reply off
       that port before the request is freed. */
    complete_req(s_late, 0);
    close_dev(&ctx, 0x3000);
    CHECK(s_late->closes == 1 && is_freed(s_late->io) && !s_late->on_reply_queue &&
          s_late->double_removes == 0,
          "CloseDevice after the late completion dequeues the reply, then closes and frees");

    /* ---- A submits to live peer B's armed port -> spared ---- */
    setup_ctx(&ctx, &pA, &pB);
    g_cur_task = &pB.pr_Task;
    ULONG portB = make_68k_port(&ctx, 0x1080, 20);
    struct MsgPort *twinB = m68k_port_twin(&ctx, portB, &own_tmp);
    CHECK(twinB && twinB->mp_SigTask == &pB.pr_Task, "portB twin owned by live task B");
    g_cur_task = &pA.pr_Task;
    CHECK(open_dev(&ctx, 0x4000, portB, "timer.device") == 0, "A opens timer on live B's port");
    DevReqState *s6 = req_state(io_find(&ctx, 0x4000)->native);
    send_io(&ctx, 0x4000);
    g_gil_held = TRUE;
    m68k_ts_drop(&ctx);
    CHECK(s6->aborts == 0 && s6->waits == 0 && s6->in_flight,
          "request targeting live peer B's armed port is spared on A exit");

    /* ---- already-replied (NT_REPLYMSG) drained without AbortIO; GetMsg clears queued ---- */
    setup_ctx(&ctx, &pA, &pB);
    g_cur_task = &pA.pr_Task;
    portA = make_68k_port(&ctx, 0x1000, 21);
    ULONG portA7b = make_68k_port(&ctx, 0x1040, 22);
    CHECK(open_dev(&ctx, 0x5000, portA, "timer.device") == 0, "open timer whose reply is already queued");
    CHECK(open_dev(&ctx, 0x5200, portA7b, "console.device") == 0, "open console whose reply the program dequeues");
    DevReqState *s7a = req_state(io_find(&ctx, 0x5000)->native);
    DevReqState *s7b = req_state(io_find(&ctx, 0x5200)->native);
    send_io(&ctx, 0x5000);
    complete_req(s7a, 0);   /* already replied, still on queue */
    send_io(&ctx, 0x5200);
    complete_req(s7b, 0);
    /* The program dequeues s7b via GetMsg -> m68k_ioreq_getmsg clears queued */
    {
        struct Message *dm = native_getmsg(s7b->io->io_Message.mn_ReplyPort);
        CHECK(dm == &s7b->io->io_Message, "native_getmsg dequeued s7b");
        s7b->on_reply_queue = FALSE;
        m68k_ioreq_getmsg(&ctx, dm);
    }

    g_gil_held = TRUE;
    g_check_gil_released_on_io = TRUE;
    g_check_gil_held_on_waitio = TRUE;
    m68k_ts_drop(&ctx);
    g_check_gil_released_on_io = FALSE;
    g_check_gil_held_on_waitio = FALSE;
    CHECK(s7a->aborts == 0 && s7a->waits == 1 && !s7a->on_reply_queue &&
          s7a->io->io_Message.mn_Node.ln_Type == NT_FREEMSG,
          "already-replied queued request dequeued without AbortIO");
    CHECK(s7b->aborts == 0 && s7b->waits == 0,
          "request already dequeued via m68k_ioreq_getmsg() is not WaitIO'd again");

    /* ---- m68k_devices_cleanup() drains/closes open devices & lets twins free ---- */
    setup_ctx(&ctx, &pA, &pB);
    g_cur_task = &pA.pr_Task;
    portA = make_68k_port(&ctx, 0x1000, 22);
    CHECK(open_dev(&ctx, 0x6000, portA, "timer.device") == 0, "open abortable timer");
    CHECK(open_dev(&ctx, 0x6200, 0, "clipboard.device") == 0, "open idle ownport clipboard");
    struct M68KIoMap *m8a = io_find(&ctx, 0x6000);
    struct M68KIoMap *m8b = io_find(&ctx, 0x6200);
    DevReqState *s8a = req_state(m8a->native);
    DevReqState *s8b = req_state(m8b->native);
    struct MsgPort *rp8a = m8a->native->io_Message.mn_ReplyPort;
    struct MsgPort *own8b = m8b->ownport;
    send_io(&ctx, 0x6000);
    m68k_port_twins_freed(&ctx, portA, portA + 34);

    m68k_devices_cleanup(&ctx);
    CHECK(s8a->aborts == 1 && s8a->waits == 1 && s8a->closes == 1 && is_freed(s8a->io),
          "cleanup drains, closes, and frees in-flight non-audio device");
    CHECK(s8b->aborts == 0 && s8b->waits == 0 && s8b->closes == 1 &&
          is_freed(s8b->io) && is_freed(own8b),
          "cleanup closes and frees idle ownport device");
    m68k_port_twins_cleanup(&ctx);
    CHECK(is_freed(rp8a), "retired port twin freed once m68k_devices_cleanup() closed device");

    /* ---- peer GetMsg() during Delay() window -> no double dequeue ---- */
    setup_ctx(&ctx, &pA, &pB);
    g_cur_task = &pA.pr_Task;
    portA = make_68k_port(&ctx, 0x1000, 23);
    g_next_open_abort_delay = 5;
    CHECK(open_dev(&ctx, 0x7000, portA, "timer.device") == 0, "open timer on portA");
    struct M68KIoMap *m9 = io_find(&ctx, 0x7000);
    DevReqState *s9 = req_state(m9->native);
    struct MsgPort *rp9 = m9->native->io_Message.mn_ReplyPort;
    send_io(&ctx, 0x7000);

    g_race_ctx = &ctx;
    g_peer_getmsg_port = rp9;
    g_peer_getmsg_req = s9;
    g_peer_getmsg_got = 0;
    g_delay_hook = race_peer_getmsg_during_delay;
    g_delay_hook_at = 1;
    g_gil_held = TRUE;
    g_check_gil_released_on_io = TRUE;
    g_check_gil_held_on_waitio = TRUE;
    m68k_ts_drop(&ctx);
    g_check_gil_released_on_io = FALSE;
    g_check_gil_held_on_waitio = FALSE;

    CHECK(g_peer_getmsg_got == 0x7000, "peer GetMsg received 68k IORequest once");
    CHECK(s9->aborts == 1 && s9->waits == 0 && s9->double_removes == 0,
          "drain skipped WaitIO after peer GetMsg (no double Remove)");
    CHECK(list_is_empty(&rp9->mp_MsgList), "port reply list remains intact and empty");
    CHECK(!m9->pending && !m9->queued && !m9->waiting,
          "slot cleared cleanly (pending=FALSE, queued=FALSE, waiting=FALSE)");

    /* ---- unit-0 timer.device (io_Unit == NULL) 10 s request ---- */
    setup_ctx(&ctx, &pA, &pB);
    g_cur_task = &pA.pr_Task;
    portA = make_68k_port(&ctx, 0x1000, 24);
    g_next_open_null_unit = TRUE;
    g_next_open_abort_delay = 2;
    CHECK(open_dev(&ctx, 0x7400, portA, "timer.device") == 0, "open unit-0 timer.device");
    struct M68KIoMap *m10 = io_find(&ctx, 0x7400);
    DevReqState *s10 = req_state(m10->native);
    struct MsgPort *rp10 = m10->native->io_Message.mn_ReplyPort;
    CHECK(m10->native->io_Unit == NULL, "unit-0 timer has io_Unit == NULL");
    m68k_write32(&ctx, 0x7400 + 32, 10); /* 10 s TR_ADDREQUEST */
    send_io(&ctx, 0x7400);

    g_delay_calls = 0;
    g_gil_held = TRUE;
    g_check_gil_released_on_io = TRUE;
    g_check_gil_held_on_waitio = TRUE;
    m68k_ts_drop(&ctx);
    g_check_gil_released_on_io = FALSE;
    g_check_gil_held_on_waitio = FALSE;

    CHECK(s10->aborts == 1 && s10->waits == 1 && !s10->in_flight && !s10->on_reply_queue,
          "unit-0 timer request aborted and dequeued");
    CHECK(g_delay_calls < IO_DRAIN_TICKS,
          "unit-0 timer drain ended well before tick bound");
    CHECK(rp10->mp_Flags == PA_SIGNAL && rp10->mp_SigTask == &pA.pr_Task,
          "reply port not disarmed when drain succeeded");
    CHECK(!m10->pending && !m10->queued, "slot cleared");

    /* ---- CloseDevice() racing active m->waiting ---- */
    setup_ctx(&ctx, &pA, &pB);
    g_cur_task = &pA.pr_Task;
    portA = make_68k_port(&ctx, 0x1000, 25);
    CHECK(open_dev(&ctx, 0x7800, portA, "timer.device") == 0, "open timer for CloseDevice with a waiter that finishes");
    CHECK(open_dev(&ctx, 0x7a00, portA, "console.device") == 0, "open console for CloseDevice with a stuck waiter");
    struct M68KIoMap *m11a = io_find(&ctx, 0x7800);
    struct M68KIoMap *m11b = io_find(&ctx, 0x7a00);
    DevReqState *s11a = req_state(m11a->native);
    DevReqState *s11b = req_state(m11b->native);
    m11a->waiting = TRUE;
    g_close_wait_slot = m11a;
    g_delay_calls = 0;
    g_delay_hook = clear_waiting_on_tick;
    g_delay_hook_at = 3;
    g_gil_held = TRUE;
    g_check_gil_released_on_io = TRUE;
    close_dev(&ctx, 0x7800);
    g_check_gil_released_on_io = FALSE;
    CHECK(g_delay_calls == 3 && g_gil_violations == 0 && g_gil_held == TRUE,
          "CloseDevice yielded GIL for 3 ticks until waiting cleared");
    CHECK(s11a->closes == 1 && is_freed(s11a->io) && io_find(&ctx, 0x7800) == NULL,
          "CloseDevice completed close and freed slot once waiter finished");

    /* Console request: waiter stays stuck past IO_DRAIN_TICKS -> CloseDevice gives up safely */
    m11b->waiting = TRUE;
    g_close_wait_slot = NULL;
    g_delay_calls = 0;
    g_gil_held = TRUE;
    g_check_gil_released_on_io = TRUE;
    close_dev(&ctx, 0x7a00);
    g_check_gil_released_on_io = FALSE;
    CHECK(g_delay_calls == IO_DRAIN_TICKS && g_gil_violations == 0 && g_gil_held == TRUE,
          "CloseDevice waited bounded IO_DRAIN_TICKS with GIL released");
    CHECK(s11b->closes == 0 && !is_freed(s11b->io) && io_find(&ctx, 0x7a00) == m11b,
          "CloseDevice gave up at bound without freeing under active waiter");

    /* ---- peer arriving during m->draining yields in WaitIO/SendIO/DoIO/BeginIO/CloseDevice ---- */
    setup_ctx(&ctx, &pA, &pB);
    g_cur_task = &pA.pr_Task;
    portA = make_68k_port(&ctx, 0x1000, 27);
    CHECK(open_dev(&ctx, 0x7e00, portA, "timer.device") == 0, "open timer for peer calls during draining");
    struct M68KIoMap *m13 = io_find(&ctx, 0x7e00);
    DevReqState *s13 = req_state(m13->native);
    send_io(&ctx, 0x7e00);
    complete_req(s13, IOERR_ABORTED);

    wait_io(&ctx, 0x7e00);
    g_cur_task = &pB.pr_Task;

    /* Peer B submits or closes while the drain still owns the slot. */
    m13->draining = TRUE;
    g_drain_clear_slot = m13;
    g_delay_calls = 0;
    g_delay_hook = finish_drain_on_tick;
    g_delay_hook_at = 2;
    g_gil_held = TRUE;
    g_check_gil_released_on_io = TRUE;
    send_io(&ctx, 0x7e00);
    g_check_gil_released_on_io = FALSE;
    CHECK(g_delay_calls == 2 && s13->in_flight && m13->submitter == &pB.pr_Task && !m13->draining,
          "peer SendIO waited out draining before submitting");
    complete_req(s13, 0);
    wait_io(&ctx, 0x7e00);

    m13->draining = TRUE;
    g_drain_clear_slot = m13;
    g_delay_calls = 0;
    g_delay_hook = finish_drain_on_tick;
    g_delay_hook_at = 2;
    g_gil_held = TRUE;
    g_check_gil_released_on_io = TRUE;
    begin_io(&ctx, 0x7e00);
    g_check_gil_released_on_io = FALSE;
    CHECK(g_delay_calls == 2 && s13->in_flight && m13->submitter == &pB.pr_Task && !m13->draining,
          "peer BeginIO waited out draining before submitting");
    complete_req(s13, 0);
    wait_io(&ctx, 0x7e00);

    m13->draining = TRUE;
    g_drain_clear_slot = m13;
    g_delay_calls = 0;
    g_delay_hook = finish_drain_on_tick;
    g_delay_hook_at = 2;
    g_gil_held = TRUE;
    g_check_gil_released_on_io = TRUE;
    CHECK(do_io(&ctx, 0x7e00) == 0, "peer DoIO succeeded after draining cleared");
    g_check_gil_released_on_io = FALSE;
    CHECK(g_delay_calls == 2 && !m13->draining,
          "peer DoIO waited out draining before running");

    m13->draining = TRUE;
    g_drain_clear_slot = m13;
    g_delay_calls = 0;
    g_delay_hook = finish_drain_on_tick;
    g_delay_hook_at = 2;
    g_gil_held = TRUE;
    g_check_gil_released_on_io = TRUE;
    close_dev(&ctx, 0x7e00);
    g_check_gil_released_on_io = FALSE;
    CHECK(g_delay_calls == 2 && s13->closes == 1 && is_freed(s13->io),
          "CloseDevice waited out draining before closing");

    /* ---- submitter changed during drain window -> drain touches only draining ---- */
    setup_ctx(&ctx, &pA, &pB);
    g_cur_task = &pA.pr_Task;
    portA = make_68k_port(&ctx, 0x1000, 28);
    g_next_open_abort_delay = 5;
    CHECK(open_dev(&ctx, 0x8000, portA, "timer.device") == 0, "open timer for submitter change during drain");
    struct M68KIoMap *m13b = io_find(&ctx, 0x8000);
    DevReqState *s13b = req_state(m13b->native);
    send_io(&ctx, 0x8000);
    g_steal_slot = m13b;
    g_steal_req = s13b;
    g_steal_peer = &pB.pr_Task;
    g_delay_calls = 0;
    g_delay_hook = steal_slot_during_drain;
    g_delay_hook_at = 1;
    g_gil_held = TRUE;
    m68k_ts_drop(&ctx);
    CHECK(!m13b->draining && m13b->pending && m13b->queued &&
          m13b->submitter == &pB.pr_Task &&
          s13b->io->io_Message.mn_Node.ln_Type == NT_MESSAGE && s13b->waits == 0,
          "drain left peer-owned resubmitted request intact and cleared only draining");

    /* ---- private-queue (ownport) & already-disarmed PA_IGNORE spared at task exit ---- */
    setup_ctx(&ctx, &pA, &pB);
    g_cur_task = &pA.pr_Task;
    ULONG portIgn = make_68k_port(&ctx, 0x1080, 29);
    CHECK(open_dev(&ctx, 0x8200, 0, "timer.device") == 0, "open ownport timer");
    CHECK(open_dev(&ctx, 0x8400, portIgn, "console.device") == 0, "open console on portIgn");
    struct M68KIoMap *m14a = io_find(&ctx, 0x8200);
    struct M68KIoMap *m14b = io_find(&ctx, 0x8400);
    DevReqState *s14a = req_state(m14a->native);
    DevReqState *s14b = req_state(m14b->native);
    struct MsgPort *own14a = m14a->ownport;
    /* Disarm portIgn to PA_IGNORE / NULL before A submits and exits. */
    io_port_task(m14b->native->io_Message.mn_ReplyPort, NULL);
    send_io(&ctx, 0x8200);
    send_io(&ctx, 0x8400);

    g_gil_held = TRUE;
    m68k_ts_drop(&ctx);
    CHECK(s14a->aborts == 0 && s14a->waits == 0 && s14a->in_flight,
          "private-queue ownport request is spared at task exit");
    CHECK(s14b->aborts == 0 && s14b->waits == 0 && s14b->in_flight,
          "already-disarmed PA_IGNORE/NULL reply port request is spared at task exit");

    /* Live peer B still collects the console request's result, and teardown drains the ownport timer. */
    complete_req(s14b, 0);
    g_cur_task = &pB.pr_Task;
    CHECK(wait_io(&ctx, 0x8400) == 0,
          "live peer collected normal result (not IOERR_ABORTED)");
    m68k_devices_cleanup(&ctx);
    CHECK(s14a->aborts == 1 && s14a->waits == 1 && s14a->closes == 1 &&
          is_freed(s14a->io) && is_freed(own14a),
          "teardown still drains, closes, and frees in-flight ownport device");

    /* ---- CloseDevice(audio original) while worker drains an audio copy ---- */
    setup_ctx(&ctx, &pA, &pB);
    g_cur_task = &pB.pr_Task;
    portB = make_68k_port(&ctx, 0x1040, 20);
    portA = make_68k_port(&ctx, 0x1000, 21);
    CHECK(open_dev(&ctx, 0x9000, portB, "audio.device") == 0, "main opens audio.device for close during copy drain");
    struct M68KIoMap *close_orig = io_find(&ctx, 0x9000);
    CHECK(close_orig && close_orig->kind == DEV_AUDIO && !close_orig->audio_owner,
          "original recorded as DEV_AUDIO owner");

    /* Worker A prepares and sends a copied IOAudio naming A's own port. */
    g_cur_task = &pA.pr_Task;
    memset(ctx.mem + 0x9100, 0, IOA_SIZE);
    m68k_write32(&ctx, 0x9100 + IO_DEVICE, 0x400);
    m68k_write32(&ctx, 0x9100 + IO_REPLYPORT, portA);
    g_next_copy_abort_delay = 4;
    send_io(&ctx, 0x9100);
    struct M68KIoMap *close_copy = io_find(&ctx, 0x9100);
    CHECK(close_copy && close_copy->audio_owner == close_orig && !close_copy->ownport && close_copy->queued,
          "worker audio copy mapped to original with non-ownport reply port");
    struct IORequest *close_copy_io = close_copy->native;
    struct IORequest *close_orig_io = close_orig->native;

    /* Worker A exits; during its unlocked drain tick 1, main calls CloseDevice(original). */
    g_race_ctx = &ctx;
    g_close_peer = &pB.pr_Task;
    g_close_orig_addr = 0x9000;
    g_delay_calls = 0;
    g_delay_hook = race_close_audio_orig_during_copy_drain;
    g_delay_hook_at = 1;
    g_gil_held = TRUE;
    g_check_gil_released_on_io = TRUE;
    g_check_gil_held_on_waitio = TRUE;
    m68k_ts_drop(&ctx);
    g_check_gil_released_on_io = FALSE;
    g_check_gil_held_on_waitio = FALSE;

    CHECK(g_freed_io_ops == 0,
          "zero CheckIO/AbortIO/WaitIO on freed IOAudio when main closes original during copy drain");
    CHECK(!is_freed(close_copy_io) && !is_freed(close_orig_io) && io_find(&ctx, 0x9000) == close_orig,
          "CloseDevice(original) deferred close while copy stayed draining");
    CHECK(!close_copy->draining && !close_copy->queued && close_copy_io->io_Message.mn_Node.ln_Type == NT_FREEMSG,
          "worker exit drain completed cleanly on the intact audio copy");

    /* The corrected Paula close leaves the mark to the drain owner.
       Retry after that owner clears it. */
    g_cur_task = &pB.pr_Task;
    close_copy->draining = TRUE;
    g_delay_calls = 0;
    g_gil_held = TRUE;
    close_dev(&ctx, 0x9000);
    CHECK(g_delay_calls == 0 && g_gil_violations == 0 && g_gil_held &&
          ctx.gil.depth == 1 && close_copy->draining &&
          !is_freed(close_copy_io) && !is_freed(close_orig_io),
          "CloseDevice(original) defers immediately and preserves the foreign drain mark");
    close_copy->draining = FALSE;
    close_dev(&ctx, 0x9000);
    CHECK(is_freed(close_copy_io) && is_freed(close_orig_io) && !io_find(&ctx, 0x9000) && !io_find(&ctx, 0x9100),
          "CloseDevice(original) closed original and copy cleanly after drain cleared");

    /* ---- CloseDevice(audio original) respects copy->waiting ---- */
    setup_ctx(&ctx, &pA, &pB);
    g_cur_task = &pB.pr_Task;
    portB = make_68k_port(&ctx, 0x1040, 22);
    portA = make_68k_port(&ctx, 0x1000, 23);
    CHECK(open_dev(&ctx, 0x9200, portB, "audio.device") == 0, "open audio.device for close with a waiting copy");
    struct M68KIoMap *wait_orig = io_find(&ctx, 0x9200);
    g_cur_task = &pA.pr_Task;
    memset(ctx.mem + 0x9300, 0, IOA_SIZE);
    m68k_write32(&ctx, 0x9300 + IO_DEVICE, 0x400);
    m68k_write32(&ctx, 0x9300 + IO_REPLYPORT, portA);
    send_io(&ctx, 0x9300);
    struct M68KIoMap *wait_copy = io_find(&ctx, 0x9300);
    struct IORequest *wait_copy_io = wait_copy->native;
    struct IORequest *wait_orig_io = wait_orig->native;

    /* CloseDevice defers immediately while the copy is waiting. */
    g_cur_task = &pB.pr_Task;
    wait_copy->waiting = TRUE;
    g_close_wait_slot = NULL;
    g_delay_calls = 0;
    g_gil_held = TRUE;
    g_check_gil_released_on_io = TRUE;
    close_dev(&ctx, 0x9200);
    g_check_gil_released_on_io = FALSE;
    CHECK(g_delay_calls == 0 && g_gil_violations == 0 && wait_copy->waiting,
          "CloseDevice(original) defers without polling or clearing a copy's waiter");
    CHECK(!is_freed(wait_copy_io) && !is_freed(wait_orig_io) && io_find(&ctx, 0x9200) == wait_orig,
          "CloseDevice(original) deferred without freeing copy under WaitIO");

    complete_req(req_state(wait_copy_io), IOERR_ABORTED);
    wait_copy->waiting = FALSE;
    close_dev(&ctx, 0x9200);
    CHECK(is_freed(wait_copy_io) && is_freed(wait_orig_io),
          "CloseDevice(original) closes after completion and the copy's waiter clears");

    /* ---- m68k_release_copy() (DeleteIORequest) respects draining/waiting ---- */
    setup_ctx(&ctx, &pA, &pB);
    g_cur_task = &pB.pr_Task;
    portB = make_68k_port(&ctx, 0x1040, 24);
    portA = make_68k_port(&ctx, 0x1000, 25);
    CHECK(open_dev(&ctx, 0x9400, portB, "audio.device") == 0, "open audio.device for m68k_release_copy");
    g_cur_task = &pA.pr_Task;
    memset(ctx.mem + 0x9500, 0, IOA_SIZE);
    m68k_write32(&ctx, 0x9500 + IO_DEVICE, 0x400);
    m68k_write32(&ctx, 0x9500 + IO_REPLYPORT, portA);
    send_io(&ctx, 0x9500);
    struct M68KIoMap *rel_copy = io_find(&ctx, 0x9500);
    DevReqState *rel_copy_state = req_state(rel_copy->native);
    struct IORequest *rel_copy_io = rel_copy->native;
    /* Native reply lands (CheckIO != NULL) while drain/waiter has not re-acquired the GIL yet. */
    complete_req(rel_copy_state, IOERR_ABORTED);
    rel_copy->pending = FALSE;
    rel_copy_io->io_Message.mn_Node.ln_Type = NT_FREEMSG;

    rel_copy->draining = TRUE;
    CHECK(!audio_copy_idle(&ctx, rel_copy),
          "audio_copy_idle returns FALSE while copy is draining");
    rel_copy->draining = FALSE;

    rel_copy->waiting = TRUE;
    CHECK(!audio_copy_idle(&ctx, rel_copy),
          "audio_copy_idle returns FALSE while copy is waiting");
    CHECK(!m68k_release_copy(&ctx, rel_copy) && !is_freed(rel_copy_io) && rel_copy->native == rel_copy_io,
          "m68k_release_copy refuses to free a waiting copy even when CheckIO succeeds");
    rel_copy->waiting = FALSE;

    /* Another task holds draining across a call that releases the lock and
       drops it on tick 2: the release waits for it without the lock and then
       frees the copy. */
    rel_copy->draining = TRUE;
    g_close_drain_slot = rel_copy;
    g_delay_calls = 0;
    g_delay_hook = clear_draining_on_tick;
    g_delay_hook_at = 2;
    g_gil_held = TRUE;
    g_drain_wait_unlocked = FALSE;
    CHECK(m68k_release_copy(&ctx, rel_copy) && is_freed(rel_copy_io) && !io_find(&ctx, 0x9500),
          "m68k_release_copy waits out another task's draining mark, then releases the copy");
    CHECK(g_delay_calls == 2 && g_drain_wait_unlocked && g_gil_held,
          "m68k_release_copy waited with the program lock released until the mark dropped");
    g_close_drain_slot = NULL;

    /* ---- io_drain_bounded() never touches io after relock on slot mismatch ---- */
    setup_ctx(&ctx, &pA, &pB);
    g_cur_task = &pA.pr_Task;
    portA = make_68k_port(&ctx, 0x1000, 26);
    g_next_open_ignore_abort = TRUE;
    CHECK(open_dev(&ctx, 0x9600, portA, "console.device") == 0, "open stubborn console for slot mismatch after relock");
    struct M68KIoMap *vanish_map = io_find(&ctx, 0x9600);
    struct IORequest *vanish_io = vanish_map->native;
    struct MsgPort *vanish_rp = vanish_io->io_Message.mn_ReplyPort;
    send_io(&ctx, 0x9600);
    g_vanish_slot = vanish_map;
    g_gil_obtain_hook = vanish_slot_before_relock;
    g_gil_held = TRUE;
    m68k_ts_drop(&ctx);
    CHECK(vanish_rp->mp_Flags == PA_SIGNAL && vanish_rp->mp_SigTask == &pA.pr_Task,
          "io_drain_bounded did not touch io after relocking on slot mismatch");
    FreeVec(vanish_io);

    /* ---- CloseDevice(original) drops GIL in Paula free while worker starts draining copy ---- */
    setup_ctx(&ctx, &pA, &pB);
    g_cur_task = &pB.pr_Task;
    portB = make_68k_port(&ctx, 0x1040, 20);
    portA = make_68k_port(&ctx, 0x1000, 21);
    CHECK(open_dev(&ctx, 0x9800, portB, "audio.device") == 0, "main opens audio.device for close during Paula free");
    struct M68KIoMap *paula_orig = io_find(&ctx, 0x9800);
    struct IORequest *paula_orig_io = paula_orig->native;
    g_paula_holder = paula_orig_io;
    g_cur_task = &pA.pr_Task;
    memset(ctx.mem + 0x9900, 0, IOA_SIZE);
    m68k_write32(&ctx, 0x9900 + IO_DEVICE, 0x400);
    m68k_write32(&ctx, 0x9900 + IO_REPLYPORT, portA);
    g_next_copy_abort_delay = 4;
    send_io(&ctx, 0x9900);
    struct M68KIoMap *paula_copy = io_find(&ctx, 0x9900);
    struct IORequest *paula_copy_io = paula_copy->native;

    /* Main closes original; during m68k_paula_free() worker marks copy draining and stays draining past bound. */
    g_cur_task = &pB.pr_Task;
    g_check_slot_during_paula = paula_orig;
    g_copy_slot_during_paula = paula_copy;
    g_saw_draining_during_paula = FALSE;
    g_paula_free_hook = hook_copy_starts_draining_during_paula;
    g_delay_calls = 0;
    g_gil_held = TRUE;
    close_dev(&ctx, 0x9800);
    CHECK(g_saw_draining_during_paula, "original was marked draining across m68k_paula_free");
    CHECK(!is_freed(paula_copy_io) && !is_freed(paula_orig_io) && io_find(&ctx, 0x9800) == paula_orig,
          "audio_close saw copy draining after m68k_paula_free and deferred without freeing copy");
    CHECK(paula_copy->draining && !paula_orig->draining,
          "original draining cleared while copy stayed draining");
    /* Explicit close can start native abort but leaves a pending copy bound. */
    paula_copy->draining = FALSE;
    close_dev(&ctx, 0x9800);
    CHECK(g_delay_calls == 0 && !is_freed(paula_copy_io) && !is_freed(paula_orig_io),
          "explicit audio close leaves outstanding I/O allocated without polling");
    if (io_find(&ctx, 0x9900))
    {
        complete_req(req_state(paula_copy_io), IOERR_ABORTED);
        close_dev(&ctx, 0x9800);
    }
    CHECK(is_freed(paula_copy_io) && is_freed(paula_orig_io) && !io_find(&ctx, 0x9800) && !io_find(&ctx, 0x9900),
          "CloseDevice(original) succeeded once copy draining cleared");

    /* ---- m68k_release_copy marks draining across Paula drop and re-validates ---- */
    setup_ctx(&ctx, &pA, &pB);
    g_cur_task = &pB.pr_Task;
    portB = make_68k_port(&ctx, 0x1040, 22);
    portA = make_68k_port(&ctx, 0x1000, 23);
    CHECK(open_dev(&ctx, 0x9a00, portB, "audio.device") == 0, "open audio.device for copy release during Paula free");
    g_cur_task = &pA.pr_Task;
    memset(ctx.mem + 0x9b00, 0, IOA_SIZE);
    m68k_write32(&ctx, 0x9b00 + IO_DEVICE, 0x400);
    m68k_write32(&ctx, 0x9b00 + IO_REPLYPORT, portA);
    send_io(&ctx, 0x9b00);
    struct M68KIoMap *paula_rel_copy = io_find(&ctx, 0x9b00);
    DevReqState *paula_rel_state = req_state(paula_rel_copy->native);
    struct IORequest *paula_rel_io = paula_rel_copy->native;
    complete_req(paula_rel_state, 0);
    paula_rel_copy->pending = FALSE;
    paula_rel_io->io_Message.mn_Node.ln_Type = NT_FREEMSG;
    g_paula_holder = paula_rel_io;
    g_check_slot_during_paula = paula_rel_copy;
    g_saw_draining_during_paula = FALSE;
    g_paula_free_hook = hook_release_copy_race_during_paula;
    g_gil_held = TRUE;
    CHECK(!m68k_release_copy(&ctx, paula_rel_copy),
          "m68k_release_copy refused release when copy became waiting during Paula free");
    CHECK(g_saw_draining_during_paula && !paula_rel_copy->draining && !is_freed(paula_rel_io),
          "copy was marked draining across Paula free, cleared after, and not freed");
    paula_rel_copy->waiting = FALSE;
    CHECK(m68k_release_copy(&ctx, paula_rel_copy) && is_freed(paula_rel_io),
          "copy released cleanly once waiting cleared");

    /* ---- io_drain_bounded marks draining BEFORE Paula free: no use after free, no stuck draining ---- */
    setup_ctx(&ctx, &pA, &pB);
    g_cur_task = &pA.pr_Task;
    portA = make_68k_port(&ctx, 0x1000, 24);
    g_next_open_abort_delay = 3;
    CHECK(open_dev(&ctx, 0x9c00, portA, "audio.device") == 0, "worker opens audio.device");
    struct M68KIoMap *peer_close_map = io_find(&ctx, 0x9c00);
    struct IORequest *peer_close_io = peer_close_map->native;
    g_paula_holder = peer_close_io;
    send_io(&ctx, 0x9c00);
    /* Worker A exits; during m68k_paula_free() in io_drain_bounded(), peer B calls CloseDevice(0x9c00). */
    g_close_peer = &pB.pr_Task;
    g_peer_close_addr_during_paula = 0x9c00;
    g_paula_free_hook = hook_peer_close_during_paula;
    g_gil_held = TRUE;
    m68k_ts_drop(&ctx);
    CHECK(g_freed_io_ops == 0,
          "zero CheckIO/AbortIO on freed IOAudio when peer CloseDevices during Paula free");
    CHECK(!is_freed(peer_close_io) && io_find(&ctx, 0x9c00) == peer_close_map &&
          !peer_close_map->draining && !peer_close_map->queued,
          "peer CloseDevice saw draining=TRUE and deferred; worker drain finished cleanly");
    /* Now peer B closes 0x9c00, reopens the same 68k address, and DoIO completes with zero hang. */
    g_cur_task = &pB.pr_Task;
    close_dev(&ctx, 0x9c00);
    CHECK(is_freed(peer_close_io) && !io_find(&ctx, 0x9c00), "peer CloseDevice closed after drain");
    CHECK(g_audio_close_wakes_caller, "native audio close gets a queue that can wake the caller");
    g_next_open_abort_delay = 0;
    CHECK(open_dev(&ctx, 0x9c00, portA, "audio.device") == 0, "reopen same 68k address");
    struct M68KIoMap *peer_close_reopened = io_find(&ctx, 0x9c00);
    g_stuck_draining_slot = peer_close_reopened;
    g_stuck_draining_hang = FALSE;
    g_delay_calls = 0;
    CHECK(do_io(&ctx, 0x9c00) == 0 && !g_stuck_draining_hang && g_delay_calls == 0,
          "DoIO on reopened address returned immediately with no stuck draining spin");

    /* ---- slot vanishes during Paula free -> no stuck draining on the empty slot ---- */
    setup_ctx(&ctx, &pA, &pB);
    g_cur_task = &pA.pr_Task;
    portA = make_68k_port(&ctx, 0x1000, 25);
    g_next_open_abort_delay = 2;
    CHECK(open_dev(&ctx, 0x9d00, portA, "audio.device") == 0, "open audio.device for slot vanishing during Paula free");
    struct M68KIoMap *vanished_map = io_find(&ctx, 0x9d00);
    g_paula_holder = vanished_map->native;
    send_io(&ctx, 0x9d00);
    g_vanish_slot_during_paula = vanished_map;
    g_paula_free_hook = hook_vanish_during_paula;
    g_gil_held = TRUE;
    m68k_ts_drop(&ctx);
    CHECK(g_freed_io_ops == 0 && !vanished_map->draining && !vanished_map->native,
          "vanished slot during Paula free leaves no stuck draining flag and zero freed I/O ops");
    g_next_open_abort_delay = 0;
    CHECK(open_dev(&ctx, 0x9d00, portA, "audio.device") == 0, "reopen same address in slot 0");
    struct M68KIoMap *vanished_reopened = io_find(&ctx, 0x9d00);
    g_stuck_draining_slot = vanished_reopened;
    g_stuck_draining_hang = FALSE;
    g_delay_calls = 0;
    CHECK(do_io(&ctx, 0x9d00) == 0 && !g_stuck_draining_hang && g_delay_calls == 0,
          "DoIO on reused slot returned immediately (draining not stuck)");

    /* ---- io_submit_map copy re-key across Paula wait re-validates copy and owner ---- */
    setup_ctx(&ctx, &pA, &pB);
    g_cur_task = &pB.pr_Task;
    portB = make_68k_port(&ctx, 0x1040, 26);
    portA = make_68k_port(&ctx, 0x1000, 27);
    CHECK(open_dev(&ctx, 0x9e00, portB, "audio.device") == 0, "open first audio original for the re-key");
    CHECK(open_dev(&ctx, 0x9f00, portB, "audio.device") == 0, "open second audio original for the re-key");
    struct M68KIoMap *rekey_orig_first = io_find(&ctx, 0x9e00);
    struct M68KIoMap *rekey_orig_second = io_find(&ctx, 0x9f00);
    ((struct IOAudio *)rekey_orig_first->native)->ioa_AllocKey = 1;
    ((struct IOAudio *)rekey_orig_second->native)->ioa_AllocKey = 2;
    g_cur_task = &pA.pr_Task;
    memset(ctx.mem + 0xa000, 0, IOA_SIZE);
    m68k_write32(&ctx, 0xa000 + IO_DEVICE, 0x400);
    m68k_write32(&ctx, 0xa000 + IO_REPLYPORT, portA);
    m68k_write16(&ctx, 0xa000 + IOA_ALLOCKEY, 1);
    send_io(&ctx, 0xa000);
    struct M68KIoMap *rekey_copy = io_find(&ctx, 0xa000);
    DevReqState *rekey_copy_state = req_state(rekey_copy->native);
    complete_req(rekey_copy_state, 0);
    rekey_copy->pending = FALSE;
    rekey_copy->native->io_Message.mn_Node.ln_Type = NT_FREEMSG;
    CHECK(rekey_copy->audio_owner == rekey_orig_first, "re-key copy initially owned by the first original");

    /* Re-key copy to the second original while copy is Paula holder; during
       m68k_paula_holder() peer B closes that second original. */
    m68k_write16(&ctx, 0xa000 + IOA_ALLOCKEY, 2);
    g_paula_holder = rekey_copy->native;
    g_rekey_copy_slot = rekey_copy;
    g_rekey_close_owner_addr = 0x9f00;
    g_rekey_saw_draining = FALSE;
    g_close_peer = &pB.pr_Task;
    g_paula_holder_hook = hook_close_target_owner_during_paula;
    g_gil_held = TRUE;
    struct M68KIoMap *rekey_result = io_submit_map(&ctx, 0xa000);
    CHECK(g_rekey_saw_draining && !rekey_copy->draining,
          "audio_copy_idle marked copy draining across m68k_paula_holder and cleared it");
    CHECK(!io_find(&ctx, 0x9f00) && rekey_result == rekey_copy && rekey_copy->audio_owner == rekey_orig_first &&
          rekey_copy->native->io_Device == rekey_orig_first->native->io_Device,
          "io_submit_map re-resolved owner after Paula drop instead of dereferencing the freed second original");

    /* ---- teardown respects holds and never calls CloseDevice on copies ---- */
    setup_ctx(&ctx, &pA, &pB);
    g_cur_task = &pA.pr_Task;
    portA = make_68k_port(&ctx, 0x1000, 28);
    CHECK(open_dev(&ctx, 0x9e00, portA, "audio.device") == 0, "open audio original");
    struct M68KIoMap *teardown_orig = io_find(&ctx, 0x9e00);
    ((struct IOAudio *)teardown_orig->native)->ioa_AllocKey = 7;

    memset(ctx.mem + 0xa000, 0, IOA_SIZE);
    m68k_write32(&ctx, 0xa000 + IO_DEVICE, 0x400);
    m68k_write32(&ctx, 0xa000 + IO_REPLYPORT, portA);
    m68k_write16(&ctx, 0xa000 + IOA_ALLOCKEY, 7);
    send_io(&ctx, 0xa000);
    struct M68KIoMap *teardown_copy_first = io_find(&ctx, 0xa000);
    complete_req(req_state(teardown_copy_first->native), 0);
    teardown_copy_first->pending = FALSE;
    teardown_copy_first->queued = FALSE;
    teardown_copy_first->native->io_Message.mn_Node.ln_Type = NT_FREEMSG;

    memset(ctx.mem + 0xa100, 0, IOA_SIZE);
    m68k_write32(&ctx, 0xa100 + IO_DEVICE, 0x400);
    m68k_write32(&ctx, 0xa100 + IO_REPLYPORT, portA);
    m68k_write16(&ctx, 0xa100 + IOA_ALLOCKEY, 7);
    send_io(&ctx, 0xa100);
    struct M68KIoMap *teardown_copy_second = io_find(&ctx, 0xa100);
    complete_req(req_state(teardown_copy_second->native), 0);
    teardown_copy_second->pending = FALSE;
    teardown_copy_second->queued = FALSE;
    teardown_copy_second->native->io_Message.mn_Node.ln_Type = NT_FREEMSG;

    /* Even teardown does not invalidate a marked copy. */
    teardown_copy_first->waiting = TRUE;
    teardown_copy_second->draining = TRUE;
    g_delay_calls = 0;
    m68k_audio_cleanup(&ctx);
    m68k_devices_cleanup(&ctx);
    CHECK(g_total_closes == 0 && teardown_copy_first->waiting &&
          teardown_copy_second->draining && io_find(&ctx, 0x9e00) == teardown_orig,
          "teardown retains a marked copy and its original without waiting");
    teardown_copy_first->waiting = FALSE;
    teardown_copy_second->draining = FALSE;
    m68k_audio_cleanup(&ctx);
    m68k_devices_cleanup(&ctx);
    CHECK(g_total_opens == 1 && g_total_closes == 1 && g_close_without_open == 0,
          "teardown calls CloseDevice exactly once on original and never on copies");
    CHECK(g_delay_calls == 0,
          "teardown never polls to clear a mark");
    CHECK(!io_find(&ctx, 0x9e00) && !io_find(&ctx, 0xa000) && !io_find(&ctx, 0xa100),
          "original and both copies released cleanly after marks clear");

    /* Teardown retains audio still in flight after disarming its port. */
    setup_ctx(&ctx, &pA, &pB);
    g_cur_task = &pA.pr_Task;
    portA = make_68k_port(&ctx, 0x1000, 17);
    CHECK(open_dev(&ctx, 0x2000, portA, "audio.device") == 0,
          "open audio on a port that will lose its signal target");
    struct M68KIoMap *stalled = io_find(&ctx, 0x2000);
    DevReqState *stalled_state = req_state(stalled->native);
    send_io(&ctx, 0x2000);
    stalled_state->ignore_abort = TRUE;
    g_gil_held = TRUE;
    m68k_ts_drop(&ctx);
    m68k_audio_cleanup(&ctx);
    CHECK(!is_freed(stalled_state->io) && stalled_state->in_flight &&
          m68k_devices_busy(&ctx),
          "stalled audio survives teardown drain with its backing arena pinned");

    /* A copy can still own a native reply while idle-looking fields are
       visible. A refusal must leave that completion to the native side. */
    setup_ctx(&ctx, &pA, &pB);
    g_cur_task = &pA.pr_Task;
    portA = make_68k_port(&ctx, 0x1000, 17);
    CHECK(open_dev(&ctx, 0x2000, portA, "audio.device") == 0, "open audio for queued refusal");
    m68k_write32(&ctx, 0x2100 + IO_DEVICE, 0x400);
    m68k_write32(&ctx, 0x2100 + IO_REPLYPORT, portA);
    send_io(&ctx, 0x2100);
    struct M68KIoMap *queued_copy = io_find(&ctx, 0x2100);
    queued_copy->draining = TRUE;
    queued_copy->pending = FALSE;
    queued_copy->native->io_Message.mn_Node.ln_Type = NT_FREEMSG;
    req_state(queued_copy->native)->in_flight = FALSE;
    ctx.gil.depth = 2;
    send_io(&ctx, 0x2100);
    CHECK(queued_copy->queued && queued_copy->draining &&
          ctx.mem[0x2100 + IO_ERROR] == 0 && ctx.gil.depth == 2,
          "refused SendIO leaves the result and marks of a queued copy intact");
    ctx.gil.depth = 1;

    /* ---- deferred close refuses routing new requests or copies onto stale open ---- */
    setup_ctx(&ctx, &pA, &pB);
    g_cur_task = &pA.pr_Task;
    portA = make_68k_port(&ctx, 0x1000, 29);
    CHECK(open_dev(&ctx, 0x9e00, portA, "audio.device") == 0, "open the audio original whose close will be deferred");
    struct M68KIoMap *deferred_orig = io_find(&ctx, 0x9e00);
    ((struct IOAudio *)deferred_orig->native)->ioa_AllocKey = 11;

    memset(ctx.mem + 0xa000, 0, IOA_SIZE);
    m68k_write32(&ctx, 0xa000 + IO_DEVICE, 0x400);
    m68k_write32(&ctx, 0xa000 + IO_REPLYPORT, portA);
    m68k_write16(&ctx, 0xa000 + IOA_ALLOCKEY, 11);
    send_io(&ctx, 0xa000);
    struct M68KIoMap *deferred_copy = io_find(&ctx, 0xa000);
    complete_req(req_state(deferred_copy->native), 0);
    deferred_copy->pending = FALSE;
    deferred_copy->queued = FALSE;
    deferred_copy->native->io_Message.mn_Node.ln_Type = NT_FREEMSG;

    /* CloseDevice(original) defers while the copy holds a drain mark. */
    deferred_copy->draining = TRUE;
    g_gil_held = TRUE;
    close_dev(&ctx, 0x9e00);
    CHECK(io_find(&ctx, 0x9e00) == deferred_orig && g_total_closes == 0,
          "CloseDevice(original) deferred while its only copy stayed draining");

    /* Program reuses the deferred original's address or routes a new copy onto it -> refused! */
    CHECK(io_submit_map(&ctx, 0x9e00) == NULL,
          "io_submit_map refuses new request on deferred-close original address");
    memset(ctx.mem + 0xa100, 0, IOA_SIZE);
    m68k_write32(&ctx, 0xa100 + IO_DEVICE, 0x400);
    m68k_write32(&ctx, 0xa100 + IO_REPLYPORT, portA);
    m68k_write16(&ctx, 0xa100 + IOA_ALLOCKEY, 11);
    CHECK(io_submit_map(&ctx, 0xa100) == NULL,
          "new copy is not routed onto the deferred-close original");
    /* Simulate freeing and re-creating a zeroed request at the deferred
       original's address; OpenDevice() must refuse. */
    CHECK(open_dev(&ctx, 0x9e00, portA, "audio.device") == (ULONG)(LONG)IOERR_OPENFAIL,
          "OpenDevice on deferred-close original address returns IOERR_OPENFAIL");

    /* A fresh open at another address works and owns new copies without aliasing the deferred one. */
    CHECK(open_dev(&ctx, 0x9f00, portA, "audio.device") == 0, "open a fresh audio original at another address");
    struct M68KIoMap *fresh_orig = io_find(&ctx, 0x9f00);
    ((struct IOAudio *)fresh_orig->native)->ioa_AllocKey = 22;
    memset(ctx.mem + 0xa200, 0, IOA_SIZE);
    m68k_write32(&ctx, 0xa200 + IO_DEVICE, 0x400);
    m68k_write32(&ctx, 0xa200 + IO_REPLYPORT, portA);
    m68k_write16(&ctx, 0xa200 + IOA_ALLOCKEY, 22);
    struct M68KIoMap *fresh_copy = io_submit_map(&ctx, 0xa200);
    CHECK(fresh_copy != NULL && fresh_copy->audio_owner == fresh_orig,
          "fresh original accepts new copies while the deferred original stays open");

    /* Once the copy finishes draining, retrying CloseDevice closes the original and its copy. */
    deferred_copy->draining = FALSE;
    close_dev(&ctx, 0x9e00);
    CHECK(!io_find(&ctx, 0x9e00) && !io_find(&ctx, 0xa000) && g_total_closes == 1 &&
          g_close_without_open == 0,
          "retrying CloseDevice on the deferred original after drain closes it once and releases its copy");
    close_dev(&ctx, 0x9f00);
    CHECK(!io_find(&ctx, 0x9f00) && !io_find(&ctx, 0xa200) && g_total_closes == 2 &&
          g_close_without_open == 0,
          "closing the fresh original closes it once and releases its copy");

    /* ---- per-child storage hold follows only the departing child's requests ---- */
    setup_ctx(&ctx, &pA, &pB);
    ctx.emu_task = &pB.pr_Task;
    g_cur_task = &pB.pr_Task;
    portB = make_68k_port(&ctx, 0x1040, 20);
    CHECK(open_dev(&ctx, 0x2000, portB, "console.device") == 0,
          "main opens console.device for peer-in-flight check");
    send_io(&ctx, 0x2000);
    g_cur_task = &pA.pr_Task;
    portA = make_68k_port(&ctx, 0x1000, 21);
    g_next_open_ignore_abort = TRUE;
    CHECK(open_dev(&ctx, 0x2200, portA, "console.device") == 0,
          "child opens stubborn console.device");
    struct M68KIoMap *child_slot = io_find(&ctx, 0x2200);
    DevReqState *child_state = req_state(child_slot->native);
    ULONG child_idx = (ULONG)(child_slot - ctx.ioreqs);
    ULONG slots[2] = { 0, 0 };
    send_io(&ctx, 0x2200);
    g_gil_held = TRUE;
    {
        struct M68KHoldWaiter hw = { ctx.hold_exiting, &pA.pr_Task };

        ctx.hold_exiting = &hw;
        m68k_ts_drop(&ctx);
        ctx.hold_exiting = hw.next;
    }
    CHECK(m68k_devices_take_hold(&ctx, &pA.pr_Task, slots) &&
          slots[child_idx / 32] == (1UL << (child_idx & 31)) &&
          slots[1 - child_idx / 32] == 0 && !child_slot->departed,
          "child hold captures only the child's timed-out slot, not main's in-flight slot");
    CHECK(!m68k_devices_take_hold(&ctx, &pA.pr_Task, slots),
          "second take_hold for the same task address finds nothing after claim");
    /* Completing the child's request notifies child-hold release for that slot. */
    ctx.held_children = (struct M68KChild *)(IPTR)1;
    g_cur_task = &pB.pr_Task;
    complete_req(child_state, 0);
    CHECK(wait_io(&ctx, 0x2200) == 0 && g_child_hold_clears == 1 &&
          (g_child_hold_cleared_mask[child_idx / 32] & (1UL << (child_idx & 31))) != 0,
          "late completion of the child's request triggers child hold release for its slot");
    /* Teardown notifies m68k_child_holds_cleanup when held children remain. */
    ctx.held_children = (struct M68KChild *)(IPTR)1;
    m68k_devices_cleanup(&ctx);
    CHECK(g_child_holds_cleanups == 1 && g_child_holds_cleanup_free_mem == TRUE,
          "teardown invokes child hold cleanup with free_mem TRUE once all devices close");

    /* L3a: Resubmitting a completed, uncollected reply releases the child hold. */
    setup_ctx(&ctx, &pA, &pB);
    ctx.emu_task = &pB.pr_Task;
    g_cur_task = &pA.pr_Task;
    portA = make_68k_port(&ctx, 0x1000, 22);
    CHECK(open_dev(&ctx, 0x2400, portA, "console.device") == 0,
          "L3a: open console.device for completed uncollected resubmit");
    struct M68KIoMap *l3a_slot = io_find(&ctx, 0x2400);
    ULONG l3a_idx = (ULONG)(l3a_slot - ctx.ioreqs);
    send_io(&ctx, 0x2400);
    complete_req(req_state(l3a_slot->native), 0);
    ctx.held_children = (struct M68KChild *)(IPTR)1;
    g_child_hold_clears = 0;
    g_child_hold_cleared_mask[0] = g_child_hold_cleared_mask[1] = 0;
    g_cur_task = &pB.pr_Task;
    send_io(&ctx, 0x2400);
    CHECK(g_child_hold_clears == 1 &&
          (g_child_hold_cleared_mask[l3a_idx / 32] & (1UL << (l3a_idx & 31))) != 0,
          "L3a: io_submit_map releases child hold when resubmitting completed uncollected reply");

    /* L3b: Quick completion in dev_BeginIO releases the slot hold. */
    setup_ctx(&ctx, &pA, &pB);
    g_cur_task = &pA.pr_Task;
    portA = make_68k_port(&ctx, 0x1000, 23);
    CHECK(open_dev(&ctx, 0x2500, portA, "console.device") == 0,
          "L3b: open console.device for quick dev_BeginIO");
    struct M68KIoMap *l3b_slot = io_find(&ctx, 0x2500);
    ULONG l3b_idx = (ULONG)(l3b_slot - ctx.ioreqs);
    ctx.held_children = (struct M68KChild *)(IPTR)1;
    g_next_begin_quick = TRUE;
    {
        struct FakeCpu cpu = { .a = { 0, 0x2500 } };
        dev_BeginIO(&ctx, &cpu);
    }
    CHECK(g_child_hold_clears == 1 &&
          (g_child_hold_cleared_mask[l3b_idx / 32] & (1UL << (l3b_idx & 31))) != 0,
          "L3b: quick dev_BeginIO releases child hold after copy-out");

    /* L4a: m68k_ioreq_getmsg runs io_slot_done after the final message type writes. */
    setup_ctx(&ctx, &pA, &pB);
    g_cur_task = &pA.pr_Task;
    portA = make_68k_port(&ctx, 0x1000, 24);
    CHECK(open_dev(&ctx, 0x2600, portA, "audio.device") == 0,
          "L4a: open audio.device for getmsg write order");
    struct M68KIoMap *l4a_slot = io_find(&ctx, 0x2600);
    send_io(&ctx, 0x2600);
    complete_req(req_state(l4a_slot->native), 0);
    ctx.mem[0x2600 + IO_MSGTYPE] = NT_MESSAGE;
    ctx.held_children = (struct M68KChild *)(IPTR)1;
    g_hold_clear_watch_addr = 0x2600;
    g_hold_clear_watch_msg = &l4a_slot->native->io_Message;
    g_hold_clear_msgtype_seen = -1;
    g_hold_clear_native_type_seen = -1;
    CHECK(m68k_ioreq_getmsg(&ctx, &l4a_slot->native->io_Message) == 0x2600 &&
          g_child_hold_clears == 1 &&
          g_hold_clear_msgtype_seen == NT_REPLYMSG &&
          g_hold_clear_native_type_seen == NT_FREEMSG,
          "L4a: m68k_ioreq_getmsg clears child hold after writing guest and native msg types");

    /* L4b: audio_close_finish runs io_slot_done after native CloseDevice. */
    setup_ctx(&ctx, &pA, &pB);
    g_cur_task = &pA.pr_Task;
    portA = make_68k_port(&ctx, 0x1000, 25);
    CHECK(open_dev(&ctx, 0x2700, portA, "audio.device") == 0,
          "L4b: open audio.device for audio_close_finish order");
    ctx.held_children = (struct M68KChild *)(IPTR)1;
    g_hold_clear_closes_seen = -1;
    g_child_hold_clears = 0;
    close_dev(&ctx, 0x2700);
    CHECK(g_child_hold_clears == 1 && g_hold_clear_closes_seen == 1,
          "L4b: audio_close_finish clears child hold once, after native CloseDevice");

    /* L5: Non-child task ends with outstanding request: no departed tag, later child
       at the same Task address holds nothing. */
    setup_ctx(&ctx, &pA, &pB);
    ctx.emu_task = &pB.pr_Task;
    g_cur_task = &pA.pr_Task;
    portA = make_68k_port(&ctx, 0x1000, 26);
    g_next_open_ignore_abort = TRUE;
    CHECK(open_dev(&ctx, 0x2800, portA, "console.device") == 0,
          "L5: non-child task opens stubborn console.device");
    struct M68KIoMap *l5_slot = io_find(&ctx, 0x2800);
    send_io(&ctx, 0x2800);
    g_gil_held = TRUE;
    m68k_ts_drop(&ctx);
    ULONG l5_slots[2] = { 0, 0 };
    CHECK(!l5_slot->departed && !m68k_devices_take_hold(&ctx, &pA.pr_Task, l5_slots),
          "L5: non-child exit leaves no departed tag and a later child at same address holds none");

    /* L6: Teardown with eng_kept set keeps 68k arena untouched (free_mem FALSE). */
    setup_ctx(&ctx, &pA, &pB);
    ctx.eng_kept = TRUE;
    ctx.held_children = (struct M68KChild *)(IPTR)1;
    m68k_devices_cleanup(&ctx);
    CHECK(g_child_holds_cleanups == 1 && g_child_holds_cleanup_free_mem == FALSE,
          "L6: teardown with eng_kept passes free_mem FALSE even when no devices are busy");

    free_remaining_allocs();

    /* ctx, pA and pB are locals: forget them before they go out of scope. */
    g_cur_task = NULL;
    g_race_ctx = NULL;
    g_race_task_A = NULL;
    g_stuck_draining_slot = NULL;
    g_close_wait_slot = NULL;
    g_drain_clear_slot = NULL;
    g_steal_slot = NULL;
    g_steal_peer = NULL;
    g_close_peer = NULL;
    g_vanish_slot = NULL;
    g_copy_slot_during_paula = NULL;
    g_check_slot_during_paula = NULL;
    g_vanish_slot_during_paula = NULL;
    g_rekey_copy_slot = NULL;
}

static void test_timer_collector(void)
{
    struct M68KEmuContext ctx;
    struct Process owner, peer;
    const ULONG addr = 0x2000;

    setup_ctx(&ctx, &owner, &peer);
    g_cur_task = &owner.pr_Task;
    if (open_dev(&ctx, addr, make_68k_port(&ctx, 0x1000, 17), "timer.device"))
        abort();
    send_io(&ctx, addr);
    struct M68KIoMap *m = io_find(&ctx, addr);
    DevReqState *state = req_state(m->native);
    m->waiting = TRUE;
    CHECK(wait_io(&ctx, addr) == IOERR_NOCMD && m->waiting && m->queued && !state->waits,
          "nested timer WaitIO leaves the collector and request in place");
    m->waiting = FALSE;

    g_race_ctx = &ctx;
    g_peer_getmsg_req = state;
    g_peer_getmsg_port = m->native->io_Message.mn_ReplyPort;
    g_peer_getmsg_got = 0;
    g_gil_release_hook = race_peer_getmsg_during_delay;
    CHECK(wait_io(&ctx, addr) == IOERR_ABORTED && g_peer_getmsg_got == addr &&
          !state->double_removes && !m->waiting && !m->queued && !m->pending,
          "GetMsg during timer WaitIO removes the reply only once");
    g_peer_getmsg_req = NULL;
    g_peer_getmsg_port = NULL;
    g_race_ctx = NULL;
    close_dev(&ctx, addr);
    g_cur_task = NULL;
}

static void test_stopped_waitio(void)
{
    struct M68KEmuContext ctx;
    struct Process owner, peer;
    const ULONG addr = 0x2000;

    setup_ctx(&ctx, &owner, &peer);
    g_cur_task = &owner.pr_Task;
    CHECK(open_dev(&ctx, addr, 0, "console.device") == 0, "open on a private polling port");
    struct M68KIoMap *m = io_find(&ctx, addr);
    DevReqState *s = req_state(m->native);
    ctx.mem[addr + IO_ERROR] = (UBYTE)IOERR_NOCMD;
    CHECK(wait_io(&ctx, addr) == IOERR_NOCMD && !s->waits,
          "an idle private request returns the program error without a native wait");
    ctx.mem[addr + IO_ERROR] = 0;
    send_io(&ctx, addr);
    ctx.mem[addr + IO_FLAGS] = IOF_QUICK;
    ((struct IOStdReq *)m->native)->io_Actual = 23;
    removable_task = g_cur_task;
    g_gil_release_hook = stop_during_io;
    CHECK(wait_io(&ctx, addr) == IOERR_ABORTED && runner_removed &&
          s->aborts == 1 && s->waits == 1 && !s->on_reply_queue &&
          m->native->io_Message.mn_Node.ln_Type == NT_FREEMSG &&
          !m->pending && !m->queued && !m->waiting && !m->submitter &&
          !ctx.mem[addr + IO_ERROR] && ctx.mem[addr + IO_FLAGS] == IOF_QUICK &&
          !m68k_read32(&ctx, addr + IO_ACTUAL),
          "a stopped WaitIO cancels and collects without copying out");
    removable_task = NULL;
    runner_removed = FALSE;
    g_cur_task = &peer.pr_Task;
    CHECK(wait_io(&ctx, addr) == IOERR_ABORTED && (BYTE)ctx.mem[addr + IO_ERROR] == IOERR_ABORTED &&
          !ctx.mem[addr + IO_FLAGS] && m68k_read32(&ctx, addr + IO_ACTUAL) == 23 &&
          s->waits == 1 && !s->double_removes,
          "a peer receives the stopped waiter's error, flags and count without another removal");
    ctx.mem[addr + IO_ERROR] = 0;
    CHECK(wait_io(&ctx, addr) == 0 && s->waits == 1,
          "after copy-out the program owns the result again");
    close_dev(&ctx, addr);
    g_cur_task = NULL;
}

static void poll_and_stop(void)
{
    struct FakeCpu cpu = {0};
    cpu.a[1] = 0x2000;
    complete_req(g_race_req_B, IOERR_ABORTED);
    CHECK(m68k_CheckIO(g_race_ctx, &cpu) == 0x2000, "a peer polls the result of a waiting task");
    stop_during_io();
}

/* A peer has the result before the waiter collects the reply and stops. */
static void test_polled_wait_stopped(void)
{
    struct M68KEmuContext ctx;
    struct Process owner, peer;
    const ULONG addr = 0x2000;

    setup_ctx(&ctx, &owner, &peer);
    g_cur_task = &owner.pr_Task;
    CHECK(open_dev(&ctx, addr, 0, "console.device") == 0, "open on a private polling port");
    struct M68KIoMap *m = io_find(&ctx, addr);
    send_io(&ctx, addr);
    g_race_ctx = &ctx;
    g_race_req_B = req_state(m->native);
    removable_task = g_cur_task;
    g_gil_release_hook = poll_and_stop;
    CHECK(wait_io(&ctx, addr) == IOERR_ABORTED && runner_removed && !m->result_pending &&
          (BYTE)ctx.mem[addr + IO_ERROR] == IOERR_ABORTED,
          "a stopped waiter does not save a published result again");
    g_race_ctx = NULL;
    g_race_req_B = NULL;
    removable_task = NULL;
    runner_removed = FALSE;
    g_cur_task = &peer.pr_Task;
    ctx.mem[addr + IO_ERROR] = 0;
    CHECK(wait_io(&ctx, addr) == 0, "the peer's fields survive its next wait");
    close_dev(&ctx, addr);
    g_cur_task = NULL;
}

static void stop_with_audio_reply(void)
{
    complete_req(g_race_req_B, IOERR_ABORTED);
    stop_during_io();
}

static void test_stopped_audio(BOOL synchronous)
{
    struct M68KEmuContext ctx;
    struct Process owner, peer;
    const ULONG addr = 0x2000;

    setup_ctx(&ctx, &owner, &peer);
    g_cur_task = &owner.pr_Task;
    CHECK(open_dev(&ctx, addr, 0, "audio.device") == 0, "open an original audio request");
    DevReqState *s = req_state(io_find(&ctx, addr)->native);
    if (!synchronous)
        send_io(&ctx, addr);
    g_race_req_B = s;
    removable_task = g_cur_task;
    g_gil_release_hook = stop_with_audio_reply;
    BYTE err = synchronous ? do_io(&ctx, addr) : wait_io(&ctx, addr);
    CHECK(err == IOERR_ABORTED && runner_removed && !ctx.mem[addr + IO_ERROR] &&
          s->waits == 1 && !s->on_reply_queue,
          "stopped audio caller collects the reply without publishing the result");
    g_race_req_B = NULL;
    removable_task = NULL;
    runner_removed = FALSE;
    g_cur_task = &peer.pr_Task;
    CHECK(wait_io(&ctx, addr) == IOERR_ABORTED && !ctx.mem[addr + IO_ERROR] &&
          s->waits == 1 && !s->double_removes,
          "the peer gets the original audio error without repeating audio copy-out");
    close_dev(&ctx, addr);
    g_cur_task = NULL;
}

static void test_polled_doio_stopped(void)
{
    struct M68KEmuContext ctx;
    struct Process owner, peer;
    const ULONG addr = 0x2000;

    setup_ctx(&ctx, &owner, &peer);
    g_cur_task = &owner.pr_Task;
    if (open_dev(&ctx, addr, make_68k_port(&ctx, 0x1000, 17), "timer.device"))
        abort();
    struct M68KIoMap *m = io_find(&ctx, addr);
    g_race_ctx = &ctx;
    g_race_req_B = req_state(m->native);
    removable_task = g_cur_task;
    g_gil_release_hook = poll_and_stop;
    CHECK(do_io(&ctx, addr) == IOERR_ABORTED && runner_removed && !m->result_pending &&
          (BYTE)ctx.mem[addr + IO_ERROR] == IOERR_ABORTED,
          "a stopped timer DoIO does not save a published result again");
    g_race_ctx = NULL;
    g_race_req_B = NULL;
    removable_task = NULL;
    runner_removed = FALSE;
    g_cur_task = &peer.pr_Task;
    ctx.mem[addr + IO_ERROR] = 0;
    CHECK(wait_io(&ctx, addr) == 0 && !ctx.mem[addr + IO_ERROR], "the peer's fields survive its next wait");
    close_dev(&ctx, addr);
    g_cur_task = NULL;
}

static void test_stopped_doio(void)
{
    struct M68KEmuContext ctx;
    struct Process owner, peer;
    const ULONG addr = 0x2000;

    setup_ctx(&ctx, &owner, &peer);
    g_cur_task = &owner.pr_Task;
    ULONG port = make_68k_port(&ctx, 0x1000, 17);
    if (open_dev(&ctx, addr, port, "timer.device"))
        abort();
    struct M68KIoMap *m = io_find(&ctx, addr);
    ctx.mem[addr + IO_ERROR] = 0x5a;
    g_gil_release_hook = stop_during_io;
    CHECK(do_io(&ctx, addr) == 0 && runner_removed && ctx.mem[addr + IO_ERROR] == 0x5a &&
          m && !m->waiting && !m->queued && !m->pending && !m->submitter,
          "stopped DoIO retires the native request without writing the program result");
    runner_removed = FALSE;
    g_cur_task = &peer.pr_Task;
    struct IORequest *io = m ? m->native : NULL;
    DevReqState *s = io ? req_state(io) : NULL;
    CHECK(io && s && io->io_Message.mn_Node.ln_Type == NT_REPLYMSG && !s->on_reply_queue &&
          wait_io(&ctx, addr) == 0 && !ctx.mem[addr + IO_ERROR] &&
          s->waits == 1 && !s->double_removes,
          "a peer gets the stopped timer result even when the unlinked node retains its reply type");
    close_dev(&ctx, addr);
    g_cur_task = NULL;
}

/* A successful add normally stays pending until the program removes it
   with the same request. The program need never look for an add reply. */
static void test_changeint_reuse(BOOL private_port)
{
    enum { REQUEST = 0x2000, DATA = 0x3000 };
    struct M68KEmuContext ctx;
    struct Process owner, peer;
    struct FakeCpu cpu = { .a = {0, REQUEST} };

    setup_ctx(&ctx, &owner, &peer);
    g_cur_task = &owner.pr_Task;
    ULONG reply = private_port ? 0 : make_68k_port(&ctx, 0x1000, 17);
    if (open_dev(&ctx, REQUEST, reply, "trackdisk.device"))
        abort();
    struct M68KIoMap *slot = io_find(&ctx, REQUEST);
    struct IORequest *io = slot->native;
    struct MsgPort *port = io->io_Message.mn_ReplyPort;
    DevReqState *state = req_state(io);
    CHECK(port && (private_port ? slot->ownport == port : !slot->ownport),
          "trackdisk uses the expected reply port");
    struct Message other = {0};
    if (!private_port)
        list_addtail(&port->mp_MsgList, &other.mn_Node);
    submissions = 0;
    m68k_write16(&ctx, REQUEST + IO_COMMAND, TD_ADDCHANGEINT);
    m68k_write32(&ctx, REQUEST + IO_DATA, DATA);
    m68k_write32(&ctx, REQUEST + IO_LENGTH, 22);
    send_io(&ctx, REQUEST);
    if (private_port)
        CHECK(m68k_CheckIO(&ctx, &cpu) == REQUEST, "polling sees the private reply");
    CHECK(!submissions && ctx.mem[REQUEST + IO_ERROR] == (UBYTE)IOERR_NOCMD &&
          slot->queued && state->on_reply_queue && !state->waits &&
          port->mp_MsgList.lh_TailPred == &io->io_Message.mn_Node,
          "the refused add has an unread reply");

    m68k_write16(&ctx, REQUEST + IO_COMMAND, TD_REMCHANGEINT);
    ctx.mem[REQUEST + IO_ERROR] = 0;
    CHECK(do_io(&ctx, REQUEST) == IOERR_NOCMD && !submissions &&
          io->io_Command == TD_REMCHANGEINT && ctx.mem[REQUEST + IO_ERROR] == (UBYTE)IOERR_NOCMD &&
          io->io_Message.mn_Node.ln_Type == NT_FREEMSG && state->waits == 1 &&
          !slot->queued && !slot->submitter && !state->on_reply_queue,
          "remove collects the add reply and gets its own quick refusal");

    m68k_write16(&ctx, REQUEST + IO_COMMAND, TD_CHANGENUM);
    m68k_write32(&ctx, REQUEST + IO_DATA, 0);
    m68k_write32(&ctx, REQUEST + IO_LENGTH, 0);
    CHECK(!do_io(&ctx, REQUEST) && submissions == 1 && io->io_Command == TD_CHANGENUM &&
          !ctx.mem[REQUEST + IO_ERROR] && state->waits == 1 && !state->double_removes,
          "ordinary I/O proceeds without a program WaitIO or GetMsg");
    if (!private_port)
        CHECK(native_getmsg(port) == &other, "reuse preserves an earlier message on the shared port");
    CHECK(list_is_empty(&port->mp_MsgList), "no add reply remains on the port");
    close_dev(&ctx, REQUEST);
    g_cur_task = NULL;
}

static void test_callback_commands(void)
{
    enum { REQUEST = 0x2000, DATA = 0x3000, NAME = 0x4000 };
    static const struct {
        const char *device;
        UWORD command;
        ULONG length, data;
        BOOL refuse;
    } cases[] = {
        { "clipboard.device", CBD_CHANGEHOOK, 1, DATA, TRUE },
        { "clipboard.device", CBD_CHANGEHOOK, 0, DATA, TRUE },
        { "clipboard.device", CBD_POST, 0, DATA, TRUE },
        { "clipboard.device", CBD_POST, 0, 0, TRUE },
        { "trackdisk.device", TD_ADDCHANGEINT, 22, DATA, TRUE },
        { "trackdisk.device", TD_REMCHANGEINT, 22, DATA, TRUE },
        { "trackdisk.device", TD_REMOVE, 22, DATA, TRUE },
        { "trackdisk.device", ETD_READ, 512, DATA, TRUE },
        { "trackdisk.device", ETD_CLEAR, 0, 0, TRUE },
        { "keyboard.device", KBD_ADDRESETHANDLER, 22, DATA, TRUE },
        { "keyboard.device", KBD_REMRESETHANDLER, 22, DATA, TRUE },
        { "keyboard.device", KBD_RESETHANDLERDONE, 22, DATA, TRUE },
        { "keyboard.device", KBD_RESETHANDLERDONE, 0, 0, TRUE },
        { "trackdisk.device", TD_REMOVE, 0, 0xffffffffu, TRUE },
        { "trackdisk.device", TD_REMOVE, 0, 0, FALSE },
        { "gameport.device", GPD_READEVENT, 44, DATA, TRUE },
        { "gameport.device", GPD_ASKTRIGGER, 8, DATA, TRUE },
        { "gameport.device", GPD_SETTRIGGER, 8, DATA, TRUE },
        { "gameport.device", NSCMD_DEVICEQUERY, 32, DATA, TRUE },
        { "gameport.device", GPD_ASKCTYPE, 1, DATA, FALSE },
        { "gameport.device", GPD_SETCTYPE, 1, DATA, FALSE },
        { "keyboard.device", KBD_READEVENT, 44, DATA, TRUE },
        { "trackdisk.device", TD_GETGEOMETRY, 32, DATA, TRUE },
        { "trackdisk.device", TD_MOTOR, 0, DATA, FALSE },
        { "trackdisk.device", TD_FORMAT, 512, DATA, FALSE },
        { "trackdisk.device", TD_CHANGENUM, 0, DATA, FALSE },
        { "clipboard.device", CBD_CURRENTWRITEID, 0, DATA, FALSE },
        { "keyboard.device", KBD_READMATRIX, 16, DATA, FALSE },
    };
    static UBYTE expected[sizeof(g_arena)];
    struct M68KEmuContext ctx;
    struct Process owner, peer;
    struct FakeCpu cpu = { .a = {NAME, REQUEST} };

    record_std = TRUE;
    test_changeint_reuse(FALSE);
    test_changeint_reuse(TRUE);
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++)
    {
        setup_ctx(&ctx, &owner, &peer);
        g_cur_task = &owner.pr_Task;
        strcpy((char *)ctx.mem + NAME, cases[i].device);
        memset(ctx.mem + DATA, 0xa5, 64);
        if (cases[i].command == CBD_POST && !strcmp(cases[i].device, "clipboard.device") &&
            cases[i].data)
            make_68k_port(&ctx, DATA, 18);
        m68k_write32(&ctx, REQUEST + IO_REPLYPORT, make_68k_port(&ctx, 0x1000, 17));
        m68k_write16(&ctx, REQUEST + IO_MSGLENGTH, IO_CLIPID + 4);  /* an ID query needs the field */
        m68k_write16(&ctx, REQUEST + IO_COMMAND, cases[i].command);
        m68k_write32(&ctx, REQUEST + IO_LENGTH, cases[i].length);
        m68k_write32(&ctx, REQUEST + IO_DATA, cases[i].data);
        m68k_write32(&ctx, REQUEST + IO_ACTUAL, 0xabcdef01);
        m68k_write32(&ctx, REQUEST + IO_OFFSET, 0x12345678);
        CHECK(!m68k_OpenDevice(&ctx, &cpu), cases[i].device);
        struct M68KIoMap *slot = io_find(&ctx, REQUEST);
        if (!slot)
            continue;
        struct IORequest *io = slot->native;
        struct MsgPort *port = io->io_Message.mn_ReplyPort;
        DevReqState *state = req_state(io);
        /* Identity must survive changes to the name and the 68k base. */
        strcpy((char *)ctx.mem + NAME, "gameport.device");
        m68k_write32(&ctx, REQUEST + IO_DEVICE, 0);
        if (cases[i].refuse)
            CHECK(!open_data, "prefilled command data does not reach OpenDevice");
        for (unsigned route = 0; route < 4; route++)
        {
            UBYTE flags = route == 0 ? IOF_QUICK : route == 1 ? 0 :
                          route == 2 ? (0x80 | IOF_QUICK) : 0x80;
            submissions = 0;
            submitted_data = NULL;
            ctx.mem[REQUEST + IO_FLAGS] = cases[i].refuse && route < 2 ? 0xff : flags;
            ctx.mem[REQUEST + IO_ERROR] = 0;
            ULONG data = cases[i].data;
            if (cases[i].refuse)
            {
                memcpy(expected, ctx.mem, sizeof(expected));
                expected[REQUEST + IO_FLAGS] = flags;
                expected[REQUEST + IO_ERROR] = (UBYTE)IOERR_NOCMD;
                expected[REQUEST + IO_MSGTYPE] = (flags & IOF_QUICK) ? NT_FREEMSG : NT_REPLYMSG;
            }
            else if (data)
            {
                /* Change buffers so a stale pointer from DoIO cannot pass. */
                data += route * 512;
                m68k_write32(&ctx, REQUEST + IO_DATA, data);
            }
            IPTR result = route == 0 ? m68k_DoIO(&ctx, &cpu) :
                          route == 1 ? m68k_SendIO(&ctx, &cpu) : dev_BeginIO(&ctx, &cpu);
            if (!cases[i].refuse)
            {
                CHECK(!result && submissions == 1 && io->io_Command == cases[i].command &&
                      ((struct IOStdReq *)io)->io_Length == cases[i].length &&
                      submitted_data == (data ? ctx.mem + data : NULL),
                      "ordinary command reaches its own device with the current buffer");
                if (!(flags & IOF_QUICK))
                    CHECK(state->on_reply_queue && !wait_io(&ctx, REQUEST),
                          "ordinary asynchronous command has a collectable reply");
                CHECK(!slot->pending && !slot->queued && !slot->submitter &&
                      !state->on_reply_queue && !state->double_removes &&
                      list_is_empty(&port->mp_MsgList),
                      "ordinary command leaves no outstanding operation or extra reply");
                continue;
            }
            if (submissions)
                fprintf(stderr, "%s command %u length %lu route %u reached native I/O\n",
                        cases[i].device, (unsigned)cases[i].command,
                        (unsigned long)cases[i].length, route);
            CHECK(!submissions && !submitted_data && m68k_read32(&ctx, REQUEST + IO_ACTUAL) == 0xabcdef01,
                  "a local refusal preserves the count without submitting the request");
            CHECK(result == (route ? 0 : (IPTR)(LONG)IOERR_NOCMD) &&
                  io->io_Error == IOERR_NOCMD && !((struct IOStdReq *)io)->io_Data &&
                  !((struct IOStdReq *)io)->io_Offset,
                  "local error before io_in copies any payload fields");
            CHECK(m68k_CheckIO(&ctx, &cpu) == REQUEST &&
                  !memcmp(expected, ctx.mem, sizeof(expected)),
                  "only the completion fields change");
            if (route == 1)
            {
                CHECK(slot->queued && state->on_reply_queue && wait_io(&ctx, REQUEST) == IOERR_NOCMD,
                      "SendIO posts an error for WaitIO");
                expected[REQUEST + IO_MSGTYPE] = NT_FREEMSG;
            }
            if (route == 3)
            {
                struct Message *msg = native_getmsg(port);
                state->on_reply_queue = FALSE;
                CHECK(msg == &io->io_Message && m68k_ioreq_getmsg(&ctx, msg) == REQUEST,
                      "non-quick BeginIO replies with the original request");
            }
            CHECK(!slot->pending && !slot->queued && !slot->submitter &&
                  list_is_empty(&port->mp_MsgList) && !state->double_removes &&
                  !memcmp(expected, ctx.mem, sizeof(expected)),
                  "no outstanding operation or extra reply");
        }
        if (!cases[i].refuse)
        {
            close_dev(&ctx, REQUEST);
            continue;
        }
        /* Reuse the same binding for ordinary I/O, then leave another
           refusal queued for close or context destruction. */
        UWORD ordinary = !strcmp(cases[i].device, "trackdisk.device") ? TD_CHANGENUM :
                         !strcmp(cases[i].device, "keyboard.device") ? KBD_READMATRIX :
                         !strcmp(cases[i].device, "gameport.device") ? GPD_ASKCTYPE :
                         CBD_CURRENTWRITEID;
        m68k_write16(&ctx, REQUEST + IO_COMMAND, ordinary);
        if (slot->kind == DEV_GAMEPORT)
            m68k_write32(&ctx, REQUEST + IO_LENGTH, 1);
        m68k_write32(&ctx, REQUEST + IO_DATA, DATA);
        ((struct IOStdReq *)io)->io_Actual = 17;
        submissions = 0;
        CHECK(!do_io(&ctx, REQUEST) && submissions == 1 && submitted_data == ctx.mem + DATA &&
              !slot->refused && ((struct IOStdReq *)io)->io_Actual == 0xabcdef01 &&
              m68k_read32(&ctx, REQUEST + IO_ACTUAL) == 0xabcdef01 && state->waits == 1 &&
              !state->double_removes,
              "reuse leaves replies already taken by WaitIO or GetMsg alone");
        m68k_write16(&ctx, REQUEST + IO_COMMAND, cases[i].command);
        if (slot->kind == DEV_GAMEPORT)
            m68k_write32(&ctx, REQUEST + IO_LENGTH, cases[i].length);
        m68k_write32(&ctx, REQUEST + IO_DATA, cases[i].data);
        send_io(&ctx, REQUEST);
        CHECK(submissions == 1 && state->on_reply_queue && !((struct IOStdReq *)io)->io_Data,
              "a refusal clears the previous native buffer");
        if (i & 1)
            m68k_devices_cleanup(&ctx);
        else
            close_dev(&ctx, REQUEST);
        CHECK(!io_find(&ctx, REQUEST) && list_is_empty(&port->mp_MsgList) &&
              !state->on_reply_queue && !state->double_removes && !state->aborts,
              "close or teardown collects an unread refusal without aborting the device");
    }
    record_std = FALSE;
    g_cur_task = NULL;
    free_remaining_allocs();
}

int main(void)
{
    test_rejected_commands();
    test_callback_commands();
    test_timer_collector();
    test_stopped_waitio();
    test_polled_wait_stopped();
    test_stopped_doio();
    test_polled_doio_stopped();
    test_stopped_audio(FALSE);
    test_stopped_audio(TRUE);
    test_input_reply_cleanup(INPUT_REPLY_LINKED, FALSE);
    test_input_reply_cleanup(INPUT_REPLY_LINKED, TRUE);
    test_input_reply_cleanup(INPUT_REPLY_REOPENED, FALSE);
    test_input_reply_cleanup(INPUT_REPLY_REOPENED, TRUE);
    test_input_reply_cleanup(INPUT_REPLY_DEQUEUED, FALSE);
    test_input_reply_cleanup(INPUT_REPLY_DEQUEUED, TRUE);
    for (int i = 0; i < 4; i++)
        test_input_reply_hold(i & 1, i >= 2);
    test_audio_start_only();
    test_idle_request();
    test_peer_takes_awaited_reply("console.device", FALSE);
    test_peer_takes_awaited_reply("console.device", TRUE);
    test_peer_takes_awaited_reply("audio.device", FALSE);
    test_peer_takes_awaited_reply("audio.device", TRUE);
    test_polled_exit();
    test_doio_release();
    test_port_deletion();
    test_unread_reuse();
    test_audio_write_reuse(TRUE);
    test_audio_write_reuse(FALSE);
    test_audio_pending_result(ADCMD_ALLOCATE);
    test_audio_pending_result(ADCMD_FREE);
    test_reopened_input_wait(IND_ADDHANDLER);
    test_reopened_input_wait(IND_REMHANDLER);
    test_waitio_keeps_waiting();
    test_late_reply_port(sizeof(g_arena) + 1);
    test_late_reply_port(sizeof(g_arena) - 16);
    test_close_in_flight();
    run_all_scenarios();
    printf("device_ioreqs_cleanup: %d checks, %d failures\n", g_checks, g_fails);
    return g_fails ? 1 : 0;
}
