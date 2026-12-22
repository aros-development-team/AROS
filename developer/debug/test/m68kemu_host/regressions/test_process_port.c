/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    The guest Process's own port: the actual m68k_process_of(), the guest
    port helper and the Override ThisTask block of shadow_init_execbase,
    extracted by run_process_port.py, with controlled native tasks and
    ports. A 68k program reads pr_MsgPort (offset 92) of its guest Process,
    above all mp_SigBit, to Wait() for messages put to the process port:
    every byte of that port is checked, for a child Process and for the
    main one. The heap does not clear what it gives out, as the real one
    does not. A startup case also uses the production message thunks
    with a single-message native queue model and no CPU or native SDK.
*/
#define _POSIX_C_SOURCE 200809L
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
typedef uint32_t ULONG;
typedef uint16_t UWORD;
typedef uint8_t UBYTE;
typedef int8_t BYTE;
typedef int32_t LONG;
typedef uint64_t IPTR;
typedef uint64_t BPTR;
typedef void *APTR;
typedef char *STRPTR;
typedef int BOOL;
#define TRUE 1
#define FALSE 0
#include "constants.inc"
struct Node { struct Node *ln_Succ, *ln_Pred; UBYTE ln_Type; BYTE ln_Pri; char *ln_Name; };
struct List { struct Node *lh_Head, *lh_Tail, *lh_TailPred; UBYTE lh_Type, l_pad; };
struct Task { struct Node tc_Node; };
struct MsgPort { struct Node mp_Node; UBYTE mp_Flags, mp_SigBit; void *mp_SigTask; struct List mp_MsgList; };
struct Process { struct Task pr_Task; struct MsgPort pr_MsgPort; BPTR pr_CLI; };
struct Message { struct Node mn_Node; struct MsgPort *mn_ReplyPort; };
struct WBArg { BPTR wa_Lock; STRPTR wa_Name; };
struct WBStartup {
    struct Message sm_Message;
    BPTR sm_Segment;
    LONG sm_NumArgs;
    STRPTR sm_ToolWindow;
    struct WBArg *sm_ArgList;
};
struct IntuiMessage { struct Message ExecMessage; ULONG Class; UWORD Code; };
struct NotifyMessage { ULONG nm_Class; UWORD nm_Code; };
struct M68KStructLayout { UWORD shadow_type; };
struct M68KTaskState {
    struct Task *task;
    BOOL running, process;
    UWORD nstash;
    APTR stash[1];
    ULONG handler_port[2];
};
struct M68KEmuContext {
    UBYTE mem[16384]; ULONG mem_size, bump, m68k_proc, seg_start, m68k_argptr;
    struct Task *emu_task, *this_task;
    BOOL main_task_reused;
    struct M68KTaskState tasks[M68KEMU_MAX_TASKS];
    BPTR *handles;
    ULONG num_handles;
    BOOL running, faulted, trace_calls, trace_end, wb_queued;
    struct Message *wb_startup;
    ULONG wb_m68k, wb_args, wb_argsize;
    unsigned num_shadows;
    struct {
        ULONG m68k_addr; void *native_ptr; UWORD type;
        UBYTE saved_addr_only, exec_task;
    } shadow_map[16];
    char program_name[108];
};
static struct Process kid, child2, mainp, setup;
static struct Node queued;
static struct Message inline_reply;
static ULONG inline_signals;
enum { INLINE_REPLY = 0x800 };
static struct Task *current;
static const struct M68KStructLayout task_layout = {1}, port_layout = {2}, startup_layout = {3};
static unsigned checks, failures;
static void check(int ok, const char *name)
{
    ++checks;
    if (!ok) { if (failures < 60) printf("FAIL: %s\n", name); ++failures; }
}
static ULONG m68k_read32(struct M68KEmuContext *ctx, ULONG a)
{
    assert(a <= sizeof(ctx->mem) - 4);
    return ((ULONG)ctx->mem[a] << 24) | ((ULONG)ctx->mem[a + 1] << 16) | ((ULONG)ctx->mem[a + 2] << 8) | ctx->mem[a + 3];
}
static void m68k_write16(struct M68KEmuContext *ctx, ULONG a, UWORD v)
{
    assert(a <= sizeof(ctx->mem) - 2);
    ctx->mem[a] = (UBYTE)(v >> 8); ctx->mem[a + 1] = (UBYTE)v;
}
static void m68k_write32(struct M68KEmuContext *ctx, ULONG a, ULONG v)
{
    assert(a <= sizeof(ctx->mem) - 4);
    ctx->mem[a] = (UBYTE)(v >> 24); ctx->mem[a + 1] = (UBYTE)(v >> 16);
    ctx->mem[a + 2] = (UBYTE)(v >> 8); ctx->mem[a + 3] = (UBYTE)v;
}
/* the heap gives out blocks with what was there before: not cleared */
static ULONG M68KEmu_HeapAlloc(struct M68KEmuContext *ctx, ULONG n, ULONG flags)
{
    ULONG a = ctx->bump; (void)flags; n = (n + 3) & ~3u; assert(a + n <= sizeof(ctx->mem));
    ctx->bump += n; memset(ctx->mem + a, 0xA5, n); return a;
}
static void M68KEmu_HeapFree(struct M68KEmuContext *ctx, ULONG a, ULONG n) { (void)ctx; (void)a; (void)n; }
static struct Task *FindTask(const void *name) { (void)name; return current; }
static const struct M68KStructLayout *shadow_find_layout(const char *name)
{
    if (!strcmp(name, "Task")) return &task_layout;
    if (!strcmp(name, "MsgPort")) return &port_layout;
    if (!strcmp(name, "WBStartup")) return &startup_layout;
    return NULL;
}
static ULONG shadow_register(struct M68KEmuContext *ctx, ULONG a, void *native, UWORD type)
{
    unsigned i = ctx->num_shadows++; assert(i < 16);
    ctx->shadow_map[i].m68k_addr = a; ctx->shadow_map[i].native_ptr = native; ctx->shadow_map[i].type = type; return a;
}
static void shadow_remove(struct M68KEmuContext *ctx, ULONG a)
{
    unsigned i;
    for (i = 0; i < ctx->num_shadows; i++)
        if (ctx->shadow_map[i].m68k_addr == a) { ctx->shadow_map[i] = ctx->shadow_map[--ctx->num_shadows]; return; }
}
static void *shadow_lookup(struct M68KEmuContext *ctx, ULONG a)
{
    unsigned i;
    for (i = 0; i < ctx->num_shadows; i++)
        if (ctx->shadow_map[i].m68k_addr == a) return ctx->shadow_map[i].native_ptr;
    return NULL;
}
/* The actual Task layout ends at 92, where pr_MsgPort starts. */
static void shadow_sync(struct M68KEmuContext *ctx, const struct M68KStructLayout *layout, ULONG a, void *native)
{
    (void)native; assert(layout == &task_layout && a + 92 <= sizeof(ctx->mem));
    memset(ctx->mem + a, 0, 92);
}
static void m68k_task_stack(struct M68KEmuContext *ctx, ULONG a, struct Task *task) { (void)ctx; (void)a; (void)task; }
static void m68k_process_streams(struct M68KEmuContext *ctx, ULONG a, struct Task *task) { (void)ctx; (void)a; (void)task; }
static void m68k_process_curdir(struct M68KEmuContext *ctx, ULONG a, struct Task *task) { (void)ctx; (void)a; (void)task; }
static void m68k_gil_publish_task(struct M68KEmuContext *ctx, struct Task *task, ULONG addr) { (void)ctx; (void)task; (void)addr; }
/* The guest pr_WindowPtr is checked by the windowptr regression. */
static void m68k_process_windowptr(struct M68KEmuContext *ctx, ULONG mproc, struct Process *proc)
{ (void)ctx; (void)mproc; (void)proc; }
static BOOL m68k_task_removed(struct M68KEmuContext *ctx)
{
    (void)ctx;
    return FALSE;
}

#include "port.inc"
#include "initial.inc"
#include "process.inc"

/* Only one native message can be pending on each port in this fixture. */
static BOOL IsListEmpty(const struct List *list) { return !list->lh_Head; }
static void PutMsg(struct MsgPort *port, struct Message *msg)
{
    assert(IsListEmpty(&port->mp_MsgList));
    port->mp_MsgList.lh_Head = &msg->mn_Node;
}
static struct Message *GetMsg(struct MsgPort *port)
{
    struct Message *msg = (struct Message *)port->mp_MsgList.lh_Head;
    port->mp_MsgList.lh_Head = NULL;
    return msg;
}
static void ReplyMsg(struct Message *msg) { PutMsg(msg->mn_ReplyPort, msg); }
static struct Message *WaitPort(struct MsgPort *port) { (void)port; abort(); }
static void m68k_wait_sigs(struct M68KEmuContext *ctx, ULONG mask)
{
    (void)ctx; (void)mask;
    check(FALSE, "startup: WaitPort would block with the message already queued");
    exit(EXIT_FAILURE);
}

static ULONG shadow_create(struct M68KEmuContext *ctx, const struct M68KStructLayout *layout, void *native)
{
    ULONG addr = M68KEmu_HeapAlloc(ctx, 40, 0);
    assert(layout == &startup_layout);
    memset(ctx->mem + addr, 0, 40);
    ctx->mem[addr + 8] = ((struct WBStartup *)native)->sm_Message.mn_Node.ln_Type;
    return shadow_register(ctx, addr, native, layout->shadow_type);
}
static void shadow_destroy(struct M68KEmuContext *ctx, const struct M68KStructLayout *layout, ULONG addr)
{
    assert(layout == &startup_layout);
    shadow_remove(ctx, addr);
}
static ULONG m68k_bptr_out(struct M68KEmuContext *ctx, BPTR value)
{ (void)ctx; return value ? (ULONG)value + 0x10000 : 0; }
static ULONG m68k_lock_borrowed(struct M68KEmuContext *ctx, BPTR lock)
{ return m68k_bptr_out(ctx, lock); }
static void m68k_lock_retire(struct M68KEmuContext *ctx, BPTR lock) { (void)ctx; (void)lock; }

/* Other message classes and waits are outside this startup case. */
static void m68k_window_flags_in(struct M68KEmuContext *ctx) { (void)ctx; }
static void m68k_gil_release(struct M68KEmuContext *ctx) { (void)ctx; abort(); }
static void m68k_gil_obtain(struct M68KEmuContext *ctx) { (void)ctx; abort(); }
static ULONG m68k_ioreq_of(struct M68KEmuContext *ctx, struct Message *msg)
{ (void)ctx; (void)msg; return 0; }
static ULONG m68k_ioreq_getmsg(struct M68KEmuContext *ctx, const struct Message *msg)
{ (void)ctx; return (msg == &inline_reply) ? INLINE_REPLY : 0; }
static ULONG m68k_msg_from_native(struct M68KEmuContext *ctx, struct Message *msg)
{ (void)ctx; (void)msg; return 0; }
static ULONG imsg_to_m68k(struct M68KEmuContext *ctx, struct IntuiMessage *msg)
{ (void)ctx; (void)msg; abort(); }
static ULONG notifymsg_to_m68k(struct M68KEmuContext *ctx, struct NotifyMessage *msg)
{ (void)ctx; (void)msg; abort(); }
static void m68k_reply(struct M68KEmuContext *ctx, ULONG msg) { (void)ctx; (void)msg; abort(); }
static UWORD m68k_read16(struct M68KEmuContext *ctx, ULONG addr)
{ return (UWORD)(m68k_read32(ctx, addr) >> 16); }

#define THUNK_A(n) (((const ULONG *)cpu)[n])
#define bug(...) ((void)0)
static ULONG idcmp_head(struct M68KEmuContext *ctx, struct MsgPort *port, BOOL take)
{ (void)ctx; (void)port; (void)take; return 0; }
static BOOL idcmp_linked(struct M68KEmuContext *ctx, UWORD slot, BOOL take)
{ (void)ctx; (void)slot; (void)take; return FALSE; }
static void idcmp_collected(struct M68KEmuContext *ctx, ULONG mi) { (void)ctx; (void)mi; }

#include "startup.inc"
#undef bug
#undef THUNK_A

static struct M68KTaskState *m68k_ts_find(struct M68KEmuContext *ctx, const struct Task *task)
{ return (ctx->tasks[0].task == task) ? &ctx->tasks[0] : NULL; }
static void m68k_chipset_irq_task_drop(struct M68KEmuContext *ctx, struct Task *task)
{ (void)ctx; (void)task; }
static void m68k_blitter_task_drop(struct M68KEmuContext *ctx, struct Task *task)
{ (void)ctx; (void)task; }
static void m68k_ts_timers_free(struct M68KTaskState *ts) { (void)ts; }
static void m68k_devices_task_end(struct M68KEmuContext *ctx, struct Task *task,
                                  struct MsgPort *proc_port)
{ (void)ctx; (void)task; (void)proc_port; }
static void m68k_socket_task_end(struct M68KEmuContext *ctx, struct M68KTaskState *ts)
{ (void)ctx; (void)ts; }
static void M68KEmu_FreeNestCpus(struct M68KEmuContext *ctx, struct M68KTaskState *ts)
{ (void)ctx; (void)ts; }
static void FreeVec(APTR ptr) { (void)ptr; abort(); }
static void Forbid(void) { abort(); }
static void Permit(void) { abort(); }
static void Remove(struct Node *node) { (void)node; abort(); }
static void FreeMem(APTR ptr, ULONG bytes) { (void)ptr; (void)bytes; abort(); }
static void Signal(const struct Task *task, ULONG mask)
{
    if (task == &mainp.pr_Task)
        inline_signals |= mask;
}

#define THUNK_A(n) (((const ULONG *)cpu)[n])
#define THUNK_D(n) (((const ULONG *)cpu)[2 + (n)])
#include "inline-caller.inc"
#undef THUNK_D
#undef THUNK_A

static void native_process(struct Process *p, UBYTE flags, UBYTE sigbit)
{
    memset(p, 0, sizeof(*p));
    p->pr_Task.tc_Node.ln_Type = NT_PROCESS;
    p->pr_MsgPort.mp_Node.ln_Type = NT_MSGPORT;
    p->pr_MsgPort.mp_Flags = flags;
    p->pr_MsgPort.mp_SigBit = sigbit;
    p->pr_MsgPort.mp_SigTask = &p->pr_Task;
    /* a message waits at the native port: the guest list does not show it */
    p->pr_MsgPort.mp_MsgList.lh_Head = &queued;
    p->pr_MsgPort.mp_MsgList.lh_Tail = NULL;
    p->pr_MsgPort.mp_MsgList.lh_TailPred = &queued;
    p->pr_MsgPort.mp_MsgList.lh_Type = NT_MESSAGE;
}
static void reset(struct M68KEmuContext *ctx)
{
    memset(ctx, 0, sizeof(*ctx));
    memset(ctx->mem, 0xA5, sizeof(ctx->mem));
    ctx->mem_size = sizeof(ctx->mem);
    ctx->bump = 0x1000;
    native_process(&mainp, PA_SIGNAL, 13);
    native_process(&setup, PA_SIGNAL, 8);
    native_process(&kid, PA_SIGNAL, 11);
    native_process(&child2, PA_IGNORE, 8);
    current = &mainp.pr_Task; ctx->emu_task = current;
}
/* every field of the guest pr_MsgPort, each its own check */
static void expect_port(struct M68KEmuContext *ctx, ULONG proc, UBYTE flags, UBYTE sigbit, const char *who)
{
    ULONG mp = proc + M68K_PR_MSGPORT;
    char name[160];

#define EXPECT(cond, what) (snprintf(name, sizeof(name), "%s: %s", who, what), check(cond, name))
    EXPECT(ctx->mem[mp + 8] == NT_MSGPORT, "mp_Node.ln_Type is NT_MSGPORT");
    EXPECT(ctx->mem[mp + 14] == flags, "mp_Flags is the native mp_Flags");
    EXPECT(ctx->mem[mp + 15] == sigbit, "mp_SigBit is the native mp_SigBit");
    EXPECT(m68k_read32(ctx, mp + 16) == proc, "mp_SigTask is this guest Process");
    EXPECT(m68k_read32(ctx, mp + 20) == mp + 24, "mp_MsgList.lh_Head points to lh_Tail");
    EXPECT(m68k_read32(ctx, mp + 24) == 0, "mp_MsgList.lh_Tail is 0");
    EXPECT(m68k_read32(ctx, mp + 28) == mp + 20, "mp_MsgList.lh_TailPred points to lh_Head");
    EXPECT(ctx->mem[mp + 32] == NT_MESSAGE, "mp_MsgList.lh_Type is NT_MESSAGE");
#undef EXPECT
}

static void test_child(void)
{
    struct M68KEmuContext *ctx = calloc(1, sizeof(*ctx));
    unsigned before = failures;
    ULONG c, d, mp;

    assert(ctx);
    reset(ctx);
    c = m68k_process_of(ctx, &kid.pr_Task);
    check(c != 0 && shadow_lookup(ctx, c + M68K_PR_MSGPORT) == &kid.pr_MsgPort, "child: Process copy and its port registered");
    expect_port(ctx, c, PA_SIGNAL, 11, "child, signal bit 11");
    d = m68k_process_of(ctx, &child2.pr_Task);
    check(d != 0 && d != c, "second child: its own Process copy");
    expect_port(ctx, d, PA_IGNORE, 8, "second child, PA_IGNORE, signal bit 8");
    /* the program changes its own port; a later lookup leaves that alone */
    mp = c + M68K_PR_MSGPORT;
    ctx->mem[mp + 15] = 30;
    kid.pr_MsgPort.mp_SigBit = 12;
    check(m68k_process_of(ctx, &kid.pr_Task) == c, "child: a second lookup returns the same address");
    check(ctx->mem[mp + 15] == 30, "child: a second lookup keeps the mp_SigBit the program wrote");
    free(ctx);
    printf("GROUP child process port: %u failed\n", failures - before);
}

static void test_main(void)
{
    struct M68KEmuContext *ctx = calloc(1, sizeof(*ctx));
    unsigned before = failures;
    ULONG a, mp;

    assert(ctx);
    reset(ctx);
    strcpy(ctx->program_name, "port-fixture");
    initial_process_projection(ctx, 0x100);
    a = ctx->m68k_proc;
    check(a != 0 && m68k_read32(ctx, 0x100 + M68K_EXECBASE_THISTASK) == a, "main: initial Process published as ThisTask");
    expect_port(ctx, a, PA_SIGNAL, 13, "main as set up");
    check(m68k_process_of(ctx, &mainp.pr_Task) == a, "main: taken over at the first lookup");
    check(shadow_lookup(ctx, a + M68K_PR_MSGPORT) == &mainp.pr_MsgPort, "main: its port registered");
    expect_port(ctx, a, PA_SIGNAL, 13, "main taken over");
    mp = a + M68K_PR_MSGPORT;
    ctx->mem[mp + 15] = 29;
    check(m68k_process_of(ctx, &mainp.pr_Task) == a, "main: a second lookup returns the same address");
    check(ctx->mem[mp + 15] == 29, "main: a second lookup keeps the mp_SigBit the program wrote");
    free(ctx);

    /* the program runs in a process of its own: the Process set up by the
       caller is taken over by that one, whose port is the program's */
    ctx = calloc(1, sizeof(*ctx));
    assert(ctx);
    reset(ctx);
    current = &setup.pr_Task;
    initial_process_projection(ctx, 0x100);
    a = ctx->m68k_proc;
    check(a != 0, "main in its own process: initial Process set up");
    current = &mainp.pr_Task; ctx->emu_task = current;
    check(m68k_process_of(ctx, &mainp.pr_Task) == a, "main in its own process: taken over");
    expect_port(ctx, a, PA_SIGNAL, 13, "main in its own process, taken over");
    free(ctx);
    printf("GROUP main process port: %u failed\n", failures - before);
}

static void test_workbench_startup(void)
{
    static char name[] = "program", tool_window[] = "CON:";
    static struct MsgPort reply_port;
    static struct WBArg arg = { .wa_Lock = 0x20, .wa_Name = name };
    static struct WBStartup startup = {
        .sm_Message = { .mn_Node = { .ln_Type = NT_MESSAGE }, .mn_ReplyPort = &reply_port },
        .sm_Segment = 0x40, .sm_NumArgs = 1, .sm_ToolWindow = tool_window, .sm_ArgList = &arg,
    };
    struct M68KEmuContext *ctx = calloc(1, sizeof(*ctx));
    ULONG regs[2] = {0};
    ULONG proc, port, msg;

    assert(ctx);
    reset(ctx);
    ctx->emu_task = NULL;
    ctx->wb_startup = &startup.sm_Message;
    current = &setup.pr_Task;
    initial_process_projection(ctx, 0x100);
    m68k_write32(ctx, 4, 0x100);

    current = &mainp.pr_Task;
    mainp.pr_MsgPort.mp_MsgList.lh_Head = NULL;
    m68k_ts_main(ctx);
    ctx->running = TRUE;
    queue_at_entry(ctx);

    /* A 68k program reads address 4 and ThisTask without a task lookup. */
    proc = m68k_read32(ctx, m68k_read32(ctx, 4) + M68K_EXECBASE_THISTASK);
    check(proc != 0 && proc == ctx->m68k_proc, "startup: ThisTask names the initial Process");
    port = proc + M68K_PR_MSGPORT;
    check(shadow_lookup(ctx, proc) == &mainp.pr_Task, "startup: the running task owns the Process shadow");
    expect_port(ctx, proc, PA_SIGNAL, 13, "startup from ThisTask");
    check(mainp.pr_MsgPort.mp_MsgList.lh_Head == &startup.sm_Message.mn_Node,
          "startup: the native running process has the message");

    regs[0] = port;
    check(thunk_exec_WaitPort(ctx, regs) == port, "startup: WaitPort finds the pending message");
    msg = (ULONG)thunk_exec_GetMsg(ctx, regs);
    check(msg != 0 && shadow_lookup(ctx, msg) == &startup, "startup: GetMsg projects the original message");
    if (m68k_in_mem(ctx, msg, 40))
    {
        ULONG args = m68k_read32(ctx, msg + 36);
        ULONG window = m68k_read32(ctx, msg + 32);
        ULONG arg_name = m68k_in_mem(ctx, args, 8) ? m68k_read32(ctx, args + 4) : 0;

        check(m68k_read32(ctx, msg + 14) == 0 && m68k_read32(ctx, msg + 20) == port,
              "startup: the 68k message names the same Process port");
        check(m68k_read32(ctx, msg + 24) == 0x10040 && m68k_read32(ctx, msg + 28) == 1,
              "startup: the 68k message carries the segment and argument count");
        check(m68k_in_mem(ctx, window, sizeof(tool_window)) &&
              !memcmp(ctx->mem + window, tool_window, sizeof(tool_window)),
              "startup: the 68k tool window string is copied");
        check(m68k_in_mem(ctx, args, 8) && m68k_read32(ctx, args) == 0x10020 &&
              m68k_in_mem(ctx, arg_name, sizeof(name)) &&
              !memcmp(ctx->mem + arg_name, name, sizeof(name)),
              "startup: the 68k argument carries the lock handle and copied name");
        regs[1] = msg;
        thunk_exec_ReplyMsg(ctx, regs);
    }
    check(thunk_exec_GetMsg(ctx, regs) == 0, "startup: GetMsg removed the message");
    check(GetMsg(&reply_port) == &startup.sm_Message && !ctx->wb_startup && !shadow_lookup(ctx, msg),
          "startup: ReplyMsg returns the original message and clears its shadow");
    free(ctx);
}

static void test_inline_caller(void)
{
    struct M68KEmuContext *ctx = calloc(1, sizeof(*ctx));
    ULONG regs[3], proc, port;

    assert(ctx);
    reset(ctx);
    initial_process_projection(ctx, 0x100);
    m68k_ts_main(ctx);
    proc = m68k_process_of(ctx, current);
    port = proc + M68K_PR_MSGPORT;
    mainp.pr_MsgPort.mp_MsgList.lh_Head = NULL;
    inline_reply.mn_ReplyPort = &mainp.pr_MsgPort;
    ReplyMsg(&inline_reply);
    m68k_ts_drop(ctx);

    current = &kid.pr_Task;
    const unsigned rows = ctx->num_shadows;
    regs[0] = port;
    regs[1] = proc;
    regs[2] = 1U << 13;
    thunk_exec_Signal(ctx, regs);
    check(inline_signals == regs[2] && thunk_exec_GetMsg(ctx, regs) == INLINE_REPLY &&
          !mainp.pr_MsgPort.mp_MsgList.lh_Head && m68k_process_of(ctx, &mainp.pr_Task) == proc &&
          ctx->num_shadows == rows && shadow_lookup(ctx, port) == &mainp.pr_MsgPort,
          "the live inline caller keeps its saved Task and queued reply after slot drop");
    free(ctx);
}

int main(void)
{
    test_child(); test_main();
    test_workbench_startup();
    test_inline_caller();
    printf("process port: %u checks, %u failed\n", checks, failures);
    return failures ? 1 : 0;
}
