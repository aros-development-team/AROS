/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    Host regression for m68k_CloseDevice() on input.device when
    input_remove_handlers() releases the program lock:
      - drain that finishes: main opens input.device (request R), child W queues
        an IND_WRITEEVENT request on R that completes 2 ticks after AbortIO().
        Main calls CloseDevice(R); inside input_remove_handlers()'s lock drop,
        child W exits and starts io_drain_bounded(R) (setting R->draining and
        dropping the lock around AbortIO/Delay). Main must re-check R->draining
        after input_remove_handlers(), yield until W finishes draining R, and
        only then close and free R (zero CheckIO/AbortIO/WaitIO on freed memory).
      - drain that never finishes: if W's input drain outlasts IO_DRAIN_TICKS,
        CloseDevice(R) must defer safely (marking close_deferred so new submits
        are refused) without freeing R under W's active drain.
*/
#include <assert.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef uint8_t  UBYTE;
typedef int8_t   BYTE;
typedef uint16_t UWORD;
typedef int16_t  WORD;
typedef uint32_t ULONG;
typedef int32_t  LONG;
typedef uintptr_t IPTR;
typedef int BOOL;
typedef void *APTR;
typedef char *STRPTR;
typedef const char *CONST_STRPTR;
typedef IPTR BPTR;

#define TRUE  1
#define FALSE 0

#define MEMF_ANY    0
#define MEMF_PUBLIC 1
#define MEMF_CLEAR  (1UL << 16)

#define NT_TASK     1
#define NT_MSGPORT  4
#define NT_MESSAGE  5
#define NT_FREEMSG  6
#define NT_REPLYMSG 7
#define NT_PROCESS  13

#define PA_SIGNAL   0
#define PA_SOFTINT  1
#define PA_IGNORE   2
#define PF_ACTION   3

#define IOF_QUICK          1
#define IOERR_OPENFAIL    (-1)
#define IOERR_ABORTED (-2)
#define IOERR_BADLENGTH (-4)
#define IOERR_UNITBUSY (-6)
#define IOERR_NOCMD       (-3)
#define IOERR_BADLENGTH    (-4)

#define CMD_READ            2
#define CMD_WRITE           3
#define IND_ADDHANDLER      9
#define IND_REMHANDLER     10
#define IND_WRITEEVENT     11
#define ADCMD_ALLOCATE     32
#define ADCMD_FREE          9
#define ADIOF_WRITEMESSAGE (1U << 7)

#define D(x) ((void)0)
#define bug(...) ((void)0)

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

struct Task {
    struct Node tc_Node;
    ULONG signals;
};

struct MsgPort {
    struct Node mp_Node;
    UBYTE mp_Flags;
    UBYTE mp_SigBit;
    APTR  mp_SigTask;
    struct List mp_MsgList;
};

struct Process {
    struct Task pr_Task;
    struct MsgPort pr_MsgPort;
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
    struct Unit   *io_Unit;
    UWORD io_Command;
    UBYTE io_Flags;
    BYTE  io_Error;
};

struct IOStdReq {
    struct IORequest io_Req;
    ULONG io_Actual;
    ULONG io_Length;
    APTR  io_Data;
    ULONG io_Offset;
};

struct aros_timeval { ULONG tv_secs; ULONG tv_micro; };
struct timerequest {
    struct IORequest tr_node;
    struct aros_timeval tr_time;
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

struct M68KThunkEntry {
    UWORD lvo;
    IPTR (*fn)(void *, void *);
};

#include "constants.inc"
#include "iomap.inc"

struct M68KChild;
struct M68KEmuContext {
    UBYTE *mem;
    ULONG mem_size;
    struct { ULONG depth; } gil;
    char program_name[32];
    ULONG num_libs;
    struct {
        ULONG m68k_addr;
        APTR native_ptr;
        UWORD type;
    } shadow_map[M68KEMU_MAX_SHADOWS];
    UWORD num_shadows;
    BOOL shadow_full_logged;
    struct M68KIoMap ioreqs[M68KEMU_MAX_IOREQS];
    struct M68KChild *held_children;
};

struct FakeCpu {
    ULONG d[8];
    ULONG a[8];
};

static ULONG M68KEmu_GetD(void *cpu, int n) { return ((struct FakeCpu *)cpu)->d[n]; }
static ULONG M68KEmu_GetA(void *cpu, int n) { return ((struct FakeCpu *)cpu)->a[n]; }

static BOOL m68k_in_mem(struct M68KEmuContext *ctx, ULONG addr, ULONG len)
{
    return addr != 0 && addr < ctx->mem_size && len <= ctx->mem_size - addr;
}

static APTR m68k_to_host(struct M68KEmuContext *ctx, ULONG addr)
{
    return m68k_in_mem(ctx, addr, 1) ? ctx->mem + addr : NULL;
}

static UWORD m68k_read16(struct M68KEmuContext *ctx, ULONG addr)
{
    if (!m68k_in_mem(ctx, addr, 2)) return 0;
    return ((UWORD)ctx->mem[addr] << 8) | ctx->mem[addr + 1];
}

static ULONG m68k_read32(struct M68KEmuContext *ctx, ULONG addr)
{
    if (!m68k_in_mem(ctx, addr, 4)) return 0;
    return ((ULONG)ctx->mem[addr] << 24) | ((ULONG)ctx->mem[addr + 1] << 16) |
           ((ULONG)ctx->mem[addr + 2] << 8) | ctx->mem[addr + 3];
}

static void m68k_write16(struct M68KEmuContext *ctx, ULONG addr, UWORD val)
{
    if (!m68k_in_mem(ctx, addr, 2)) return;
    ctx->mem[addr]     = (UBYTE)(val >> 8);
    ctx->mem[addr + 1] = (UBYTE)val;
}

static void m68k_write32(struct M68KEmuContext *ctx, ULONG addr, ULONG val)
{
    if (!m68k_in_mem(ctx, addr, 4)) return;
    ctx->mem[addr]     = (UBYTE)(val >> 24);
    ctx->mem[addr + 1] = (UBYTE)(val >> 16);
    ctx->mem[addr + 2] = (UBYTE)(val >> 8);
    ctx->mem[addr + 3] = (UBYTE)val;
}

static void m68k_log(struct M68KEmuContext *ctx, const char *fmt, ...)
{
    (void)ctx; (void)fmt;
}

static ULONG m68k_bptr_out(struct M68KEmuContext *ctx, BPTR b)
{
    (void)ctx;
    return (ULONG)b;
}

static ULONG M68KEmu_FindLibBase(struct M68KEmuContext *ctx, const char *name)
{
    (void)ctx;
    if (!strcmp(name, "input.device")) return 0x500;
    return 0;
}

static ULONG M68KEmu_SetupDeviceOrResource(struct M68KEmuContext *ctx, const char *name,
                                           UWORD vectors, const struct M68KThunkEntry *tab,
                                           ULONG count)
{
    (void)vectors; (void)tab; (void)count;
    return M68KEmu_FindLibBase(ctx, name);
}

static void *g_allocs[128];
static BOOL g_alloc_freed[128];
static int g_nallocs = 0;
static int g_freed_io_ops = 0;
static int g_close_calls = 0;
static int g_remove_handler_calls = 0;
static int g_delay_calls = 0;

static BOOL is_freed(const void *p)
{
    if (!p) return FALSE;
    for (int i = g_nallocs - 1; i >= 0; i--)
        if (g_allocs[i] == p)
            return g_alloc_freed[i];
    return FALSE;
}

static APTR AllocVec(ULONG size, ULONG flags)
{
    (void)flags;
    void *p = calloc(1, size ? size : 1);
    assert(p && g_nallocs < 128);
    g_allocs[g_nallocs] = p;
    g_alloc_freed[g_nallocs] = FALSE;
    g_nallocs++;
    return p;
}

static void FreeVec(APTR p)
{
    if (!p) return;
    for (int i = g_nallocs - 1; i >= 0; i--)
        if (g_allocs[i] == p)
        {
            g_alloc_freed[i] = TRUE;
            break;
        }
}

static void free_all_tracked(void)
{
    for (int i = 0; i < g_nallocs; i++)
        free(g_allocs[i]);
    g_nallocs = 0;
}

static struct Task *g_cur_task = NULL;
static BOOL g_gil_held = TRUE;
static struct Task *FindTask(CONST_STRPTR name) { (void)name; return g_cur_task; }
static void m68k_gil_release(struct M68KEmuContext *ctx) { ctx->gil.depth = 0; g_gil_held = FALSE; }
static void m68k_gil_obtain(struct M68KEmuContext *ctx) { ctx->gil.depth = 1; g_gil_held = TRUE; }

static struct MsgPort *CreateMsgPort(void)
{
    struct MsgPort *p = (struct MsgPort *)AllocVec(sizeof(*p), MEMF_CLEAR);
    p->mp_Node.ln_Type = NT_MSGPORT;
    p->mp_Flags = PA_SIGNAL;
    p->mp_SigTask = g_cur_task;
    NEWLIST(&p->mp_MsgList);
    return p;
}

static struct MsgPort g_twin_ports[4];
static ULONG g_twin_port_addrs[4];
static int g_ntwin_ports = 0;

static struct MsgPort *m68k_port_twin(struct M68KEmuContext *ctx, ULONG mport, BOOL *own)
{
    (void)ctx;
    *own = FALSE;
    if (!mport)
    {
        *own = TRUE;
        return CreateMsgPort();
    }
    for (int i = 0; i < g_ntwin_ports; i++)
        if (g_twin_port_addrs[i] == mport)
            return &g_twin_ports[i];
    assert(g_ntwin_ports < 4);
    struct MsgPort *p = &g_twin_ports[g_ntwin_ports];
    g_twin_port_addrs[g_ntwin_ports++] = mport;
    memset(p, 0, sizeof(*p));
    p->mp_Node.ln_Type = NT_MSGPORT;
    p->mp_Flags = PA_SIGNAL;
    p->mp_SigTask = g_cur_task;
    NEWLIST(&p->mp_MsgList);
    return p;
}

static struct Device g_dev_input;
static struct Unit g_unit_real;
static BOOL g_req_in_flight = FALSE;
static BOOL g_req_stuck = FALSE;
static int g_abort_ticks_left = 0;
static void (*g_delay_hook)(void) = NULL;
static void (*g_input_remove_hook)(struct M68KEmuContext *ctx, struct M68KIoMap *m) = NULL;

static BYTE OpenDevice(CONST_STRPTR name, ULONG unit, struct IORequest *io, ULONG flags)
{
    (void)name; (void)unit; (void)flags;
    io->io_Device = &g_dev_input;
    io->io_Unit = &g_unit_real;
    io->io_Error = 0;
    return 0;
}

static void CloseDevice(struct IORequest *io)
{
    if (is_freed(io))
    {
        g_freed_io_ops++;
        return;
    }
    g_close_calls++;
}

static void SendIO(struct IORequest *io)
{
    if (is_freed(io))
    {
        g_freed_io_ops++;
        return;
    }
    g_req_in_flight = TRUE;
    io->io_Flags &= (UBYTE)~IOF_QUICK;
    io->io_Message.mn_Node.ln_Type = NT_MESSAGE;
}

static void BeginIO(struct IORequest *io) { SendIO(io); }

static struct IORequest *CheckIO(struct IORequest *io)
{
    if (is_freed(io))
    {
        g_freed_io_ops++;
        return NULL;
    }
    return g_req_in_flight ? NULL : io;
}
static ULONG Wait(ULONG mask) { (void)mask; abort(); }

static void AbortIO(struct IORequest *io)
{
    if (is_freed(io))
    {
        g_freed_io_ops++;
        return;
    }
    if (!g_req_stuck && g_abort_ticks_left <= 0)
    {
        g_req_in_flight = FALSE;
        io->io_Message.mn_Node.ln_Type = NT_REPLYMSG;
    }
}

static void Disable(void) {}
static void Enable(void) {}
static void Remove(struct Node *node) { (void)node; abort(); }

static BYTE WaitIO(struct IORequest *io)
{
    if (is_freed(io))
    {
        g_freed_io_ops++;
        return 0;
    }
    io->io_Message.mn_Node.ln_Type = NT_FREEMSG;
    return io->io_Error;
}

static void Delay(ULONG ticks)
{
    (void)ticks;
    g_delay_calls++;
    if (g_delay_hook)
        g_delay_hook();
}

static BOOL m68k_paula_holder(struct M68KEmuContext *ctx, struct IORequest *io)
{ (void)ctx; (void)io; return FALSE; }
static void m68k_paula_free(struct M68KEmuContext *ctx) { (void)ctx; }
static void m68k_paula_attach(struct M68KEmuContext *ctx, struct IORequest *io)
{ (void)ctx; (void)io; }
static void audio_begin(struct M68KEmuContext *ctx, struct M68KIoMap *m, UBYTE flags)
{ (void)ctx; (void)m; (void)flags; }
static void ReplyMsg(struct Message *msg) { (void)msg; abort(); }
static void audio_close(struct M68KEmuContext *ctx, struct M68KIoMap *m, BOOL teardown)
{ (void)ctx; (void)m; (void)teardown; }
static void audio_discard_write_msg(struct Message *msg) { (void)msg; }
static BOOL input_request(struct M68KEmuContext *ctx, struct M68KIoMap *m, UBYTE flags)
{ (void)ctx; (void)m; (void)flags; return FALSE; }

static void input_remove_handlers(struct M68KEmuContext *ctx, struct M68KIoMap *m, struct Task *task)
{
    (void)task;
    g_remove_handler_calls++;
    if (g_input_remove_hook)
    {
        void (*fn)(struct M68KEmuContext *, struct M68KIoMap *) = g_input_remove_hook;
        g_input_remove_hook = NULL;
        fn(ctx, m);
    }
}

static const struct M68KThunkEntry dev_std_tab[2] = {{0, NULL}, {0, NULL}};
static const struct M68KThunkEntry dev_console_tab[3] = {{0, NULL}, {0, NULL}, {0, NULL}};
static const struct M68KThunkEntry dev_timer_tab[7] = {{0, NULL}};

static void m68k_child_hold_clear(struct M68KEmuContext *ctx, ULONG slot)
{ (void)ctx; (void)slot; }
static BOOL m68k_guest_write_guarded(struct M68KEmuContext *ctx, ULONG addr, ULONG size)
{ (void)ctx; (void)addr; (void)size; return FALSE; }

/* These tasks can leave the program but are not AddTask runners. */
static BOOL m68k_task_removed(struct M68KEmuContext *ctx)
{ (void)ctx; return FALSE; }
static const BOOL *m68k_task_stop_flag(struct M68KEmuContext *ctx)
{ (void)ctx; return NULL; }
static void m68k_gil_release_wait(struct M68KEmuContext *ctx)
{ m68k_gil_release(ctx); }
static void m68k_exec_detach(struct M68KEmuContext *ctx, struct Task *task)
{ (void)ctx; (void)task; abort(); }

#include "no_console_window.h"
#include "production.inc"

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

static void setup_ctx(struct M68KEmuContext *ctx, struct Process *pMain, struct Process *pChild)
{
    free_all_tracked();
    memset(ctx, 0, sizeof(*ctx));
    memset(g_arena, 0, sizeof(g_arena));
    g_ntwin_ports = 0;
    g_freed_io_ops = 0;
    g_close_calls = 0;
    g_remove_handler_calls = 0;
    g_delay_calls = 0;
    g_req_in_flight = FALSE;
    g_req_stuck = FALSE;
    g_abort_ticks_left = 0;
    g_delay_hook = NULL;
    g_input_remove_hook = NULL;
    g_gil_held = TRUE;

    ctx->gil.depth = 1;
    ctx->mem = g_arena;
    ctx->mem_size = sizeof(g_arena);

    memset(pMain, 0, sizeof(*pMain));
    pMain->pr_Task.tc_Node.ln_Type = NT_PROCESS;
    memset(pChild, 0, sizeof(*pChild));
    pChild->pr_Task.tc_Node.ln_Type = NT_PROCESS;
}

static ULONG make_port(struct M68KEmuContext *ctx, ULONG addr, UBYTE sigbit)
{
    memset(ctx->mem + addr, 0, 34);
    ctx->mem[addr + 8] = NT_MSGPORT;
    ctx->mem[addr + 14] = PA_SIGNAL;
    ctx->mem[addr + 15] = sigbit;
    return addr;
}

static ULONG open_input(struct M68KEmuContext *ctx, ULONG io_addr, ULONG port_addr)
{
    ULONG name_addr = 0x200;
    struct FakeCpu cpu;
    snprintf((char *)(ctx->mem + name_addr), 64, "%s", "input.device");
    memset(ctx->mem + io_addr, 0, 64);
    m68k_write32(ctx, io_addr + IO_REPLYPORT, port_addr);
    memset(&cpu, 0, sizeof(cpu));
    cpu.a[0] = name_addr;
    cpu.a[1] = io_addr;
    return (ULONG)m68k_OpenDevice(ctx, &cpu);
}

/* Simulated two-phase child drain interleaved with main's CloseDevice():
   Phase 1 runs inside input_remove_handlers()'s GIL drop: child W starts
   io_drain_bounded(R) (setting R->draining = TRUE and starting AbortIO).
   Phase 2 runs when main yields Delay(1) (or after CloseDevice returns if
   the close did not yield): child W polls CheckIO(io), completes after
   2 ticks, and finishes io_drain_bounded(R). */
static struct M68KIoMap *g_race_slot = NULL;
static struct IORequest *g_race_io = NULL;
static ULONG g_race_addr = 0;
static BOOL g_child_drain_started = FALSE;
static BOOL g_child_drain_finished = FALSE;

static void step_child_drain_poll(void)
{
    if (!g_child_drain_started || g_child_drain_finished)
        return;

    /* Child W is polling CheckIO(io) with the GIL released! If main already
       freed io (the old behaviour), CheckIO(io) hits freed memory right here! */
    if (!g_req_stuck && g_abort_ticks_left > 0)
    {
        g_abort_ticks_left--;
        if (g_abort_ticks_left == 0)
        {
            g_req_in_flight = FALSE;
            if (!is_freed(g_race_io))
                g_race_io->io_Message.mn_Node.ln_Type = NT_REPLYMSG;
        }
    }

    if (CheckIO(g_race_io) != NULL)
    {
        /* Child W retakes the GIL and finishes io_drain_bounded() dequeue. */
        if (g_race_slot->native == g_race_io && g_race_slot->m68k == g_race_addr)
        {
            g_race_slot->draining = FALSE;
            if (g_race_io->io_Message.mn_Node.ln_Type == NT_REPLYMSG)
                WaitIO(g_race_io);
            g_race_io->io_Message.mn_Node.ln_Type = NT_FREEMSG;
            g_race_slot->pending = FALSE;
            g_race_slot->queued = FALSE;
            g_race_slot->submitter = NULL;
        }
        g_child_drain_finished = TRUE;
    }
}

static void hook_child_starts_drain_during_remove_handlers(struct M68KEmuContext *ctx,
                                                           struct M68KIoMap *m)
{
    /* Simulates input_remove_handlers() dropping the GIL in input_control_obtain()
       or input_handler_io(): exiting child W runs m68k_devices_task_end() ->
       io_drain_bounded(m), which marks m->draining = TRUE, drops GIL, and calls
       AbortIO(io) before entering its Delay(1) poll loop. */
    g_gil_held = FALSE;
    m->draining = TRUE;
    AbortIO(m->native);
    g_child_drain_started = TRUE;
    g_child_drain_finished = FALSE;
    g_race_slot = m;
    g_race_io = m->native;
    g_race_addr = m->m68k;
    g_gil_held = TRUE;
}

static void finish_case(void)
{
    for (int i = 0; i < g_ntwin_ports; i++)
        g_twin_ports[i].mp_SigTask = NULL;
    free_all_tracked();
    g_delay_hook = NULL;
    g_race_io = NULL;
    g_race_slot = NULL;
    g_cur_task = NULL;
}

static void test_close_waits_after_input_remove_handlers(void)
{
    struct M68KEmuContext ctx;
    struct Process pMain, pChild;
    struct FakeCpu cpu;

    setup_ctx(&ctx, &pMain, &pChild);
    g_cur_task = &pChild.pr_Task;
    ULONG portChild = make_port(&ctx, 0x1000, 16);

    g_cur_task = &pMain.pr_Task;
    CHECK(open_input(&ctx, 0x4000, portChild) == 0, "main opens input.device, drain finishes");
    struct M68KIoMap *m = io_find(&ctx, 0x4000);
    struct IORequest *orig_io = m->native;

    /* Child W queues an IND_WRITEEVENT request on R. */
    g_cur_task = &pChild.pr_Task;
    m68k_write16(&ctx, 0x4000 + IO_COMMAND, IND_WRITEEVENT);
    memset(&cpu, 0, sizeof(cpu));
    cpu.a[1] = 0x4000;
    m68k_SendIO(&ctx, &cpu);
    CHECK(g_req_in_flight && !m->draining,
          "child W queued IND_WRITEEVENT on input.device request R");

    /* Main calls CloseDevice(R): before input_remove_handlers(), R is not busy;
       during input_remove_handlers()'s lock drop, child W starts draining R
       (completing 2 ticks later). */
    g_cur_task = &pMain.pr_Task;
    g_req_stuck = FALSE;
    g_abort_ticks_left = 2;
    g_child_drain_started = FALSE;
    g_child_drain_finished = FALSE;
    g_input_remove_hook = hook_child_starts_drain_during_remove_handlers;
    g_delay_hook = step_child_drain_poll;

    memset(&cpu, 0, sizeof(cpu));
    cpu.a[1] = 0x4000;
    m68k_CloseDevice(&ctx, &cpu);

    /* If main closed prematurely without waiting (the old behaviour), finish W's poll
       so the UAF on freed orig_io is triggered deterministically! */
    if (!g_child_drain_finished)
    {
        step_child_drain_poll();
        step_child_drain_poll();
    }

    CHECK(g_child_drain_started && g_child_drain_finished,
          "child W's input drain started during input_remove_handlers() and finished");
    CHECK(g_freed_io_ops == 0,
          "zero CheckIO/AbortIO/WaitIO on freed input IORequest under active drain");
    CHECK(g_delay_calls >= 2 && g_remove_handler_calls >= 2,
          "CloseDevice yielded after input_remove_handlers() and re-checked handlers");
    CHECK(g_close_calls == 1 && io_find(&ctx, 0x4000) == NULL && is_freed(orig_io),
          "CloseDevice completed once cleanly after child W finished draining");

    finish_case();
}

static void test_close_defers_when_input_drain_stuck(void)
{
    struct M68KEmuContext ctx;
    struct Process pMain, pChild;
    struct FakeCpu cpu;

    setup_ctx(&ctx, &pMain, &pChild);
    g_cur_task = &pChild.pr_Task;
    ULONG portChild = make_port(&ctx, 0x1000, 17);

    g_cur_task = &pMain.pr_Task;
    CHECK(open_input(&ctx, 0x4000, portChild) == 0, "main opens input.device, drain stuck");
    struct M68KIoMap *m = io_find(&ctx, 0x4000);
    struct IORequest *orig_io = m->native;

    g_cur_task = &pChild.pr_Task;
    m68k_write16(&ctx, 0x4000 + IO_COMMAND, IND_WRITEEVENT);
    memset(&cpu, 0, sizeof(cpu));
    cpu.a[1] = 0x4000;
    m68k_SendIO(&ctx, &cpu);

    /* Child W's drain never completes within IO_DRAIN_TICKS. */
    g_cur_task = &pMain.pr_Task;
    g_req_stuck = TRUE;
    g_child_drain_started = FALSE;
    g_child_drain_finished = FALSE;
    g_input_remove_hook = hook_child_starts_drain_during_remove_handlers;
    g_delay_hook = step_child_drain_poll;

    memset(&cpu, 0, sizeof(cpu));
    cpu.a[1] = 0x4000;
    m68k_CloseDevice(&ctx, &cpu);

    /* Simulate child W still polling after CloseDevice returns. */
    (void)CheckIO(orig_io);

    CHECK(g_freed_io_ops == 0,
          "stuck input drain sees zero CheckIO on freed IORequest");
    CHECK(g_close_calls == 0 && io_find(&ctx, 0x4000) == m && !is_freed(orig_io),
          "CloseDevice deferred safely without freeing input request under stuck drain");
    CHECK(g_delay_calls == IO_DRAIN_TICKS,
          "CloseDevice yielded exactly IO_DRAIN_TICKS before deferring");
    CHECK(io_submit_map(&ctx, 0x4000) == NULL,
          "io_submit_map refuses new requests on deferred-close input slot");

    finish_case();
}

static void replace_request_after_drain(void)
{
    step_child_drain_poll();
    if (!g_child_drain_finished)
        return;

    FreeVec(g_race_io);
    g_race_slot->native = AllocVec(sizeof(struct IOStdReq), MEMF_PUBLIC | MEMF_CLEAR);
}

static void test_close_leaves_replacement(void)
{
    struct M68KEmuContext ctx;
    struct Process main_task, child;
    struct FakeCpu cpu = { .a = { 0, 0x4000 } };

    setup_ctx(&ctx, &main_task, &child);
    g_cur_task = &main_task.pr_Task;
    ULONG port = make_port(&ctx, 0x1000, 18);
    CHECK(open_input(&ctx, 0x4000, port) == 0, "open request for close rebinding");
    struct M68KIoMap *slot = io_find(&ctx, 0x4000);
    struct IORequest *first = slot->native;

    g_cur_task = &child.pr_Task;
    m68k_write16(&ctx, 0x4000 + IO_COMMAND, IND_WRITEEVENT);
    m68k_SendIO(&ctx, &cpu);
    g_cur_task = &main_task.pr_Task;
    g_abort_ticks_left = 1;
    g_input_remove_hook = hook_child_starts_drain_during_remove_handlers;
    g_delay_hook = replace_request_after_drain;
    m68k_CloseDevice(&ctx, &cpu);

    CHECK(g_delay_calls == 1 && g_child_drain_finished && is_freed(first),
          "the peer finishes the drain and replaces the old request during the delay");
    CHECK(io_find(&ctx, 0x4000) == slot && slot->native != first &&
          !is_freed(slot->native) && g_close_calls == 0 && g_freed_io_ops == 0,
          "CloseDevice leaves the replacement at the same program address untouched");

    finish_case();
}

int main(void)
{
    test_close_waits_after_input_remove_handlers();
    test_close_defers_when_input_drain_stuck();
    test_close_leaves_replacement();
    printf("input_close_drain_race: %d checks, %d failures\n", g_checks, g_fails);
    return g_fails ? 1 : 0;
}
