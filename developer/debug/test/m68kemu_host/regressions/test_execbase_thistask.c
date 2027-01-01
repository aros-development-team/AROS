/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    Drive the real GIL, Process lookup and FindTask thunk with two native
    task stand-ins. Each guest read follows the ExecBase pointer at address 4.
*/
#define _POSIX_C_SOURCE 200809L
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <exec/types.h>

#include "m68kemu_offsets.h"
#include "constants.inc"

#define SYSBASE 0x800u
#define MAIN_SHADOW 0x1000u
#define HEAP 0x1800u

struct Node { UBYTE ln_Type; };
struct Task { struct Node tc_Node; };
struct MsgPort { int unused; };
struct Process { struct Task pr_Task; IPTR pr_CLI; struct MsgPort pr_MsgPort; };
#ifdef FIXTURE_GIL_QUEUE
#include "gil_type.inc"
#else
struct SignalSemaphore { struct Task *ss_Owner; WORD ss_QueueCount; };
#endif
struct M68KStructLayout { UWORD shadow_type; };
struct M68KEngWaiter;
struct M68KTaskState
{
    struct Task *task;
    LONG forbid, disable;
    BYTE semsig;
    int nstash;
    APTR stash[1];
    ULONG handler_port[2];   /* cleared by m68k_ts_drop() */
};
struct M68KEmuContext
{
    UBYTE *mem;
    ULONG mem_size, m68k_sysbase, m68k_proc, m68k_argptr, seg_start;
    BOOL low_guard, shadow_full_logged;
    BOOL eng_active, eng_yield_needed, faulted;
    LONG forbid, disable;
    struct Task *emu_task, *this_task, *eng_caller;
    BOOL main_task_reused;
    struct M68KEngWaiter *eng_waiters;
#ifdef FIXTURE_GIL_QUEUE
    struct M68KGil gil;
#else
    struct SignalSemaphore gil;
#endif
    struct M68KTaskState tasks[M68KEMU_MAX_TASKS];
    char program_name[32];
    UWORD num_shadows;
    struct {
        ULONG m68k_addr; void *native_ptr; UWORD type;
        UBYTE saved_addr_only, exec_task;
    } shadow_map[M68KEMU_MAX_SHADOWS];
};

static UBYTE arena[0x4000];
static struct M68KEmuContext context;
static struct Process main_process, worker;
static struct Task *current;
static const struct M68KStructLayout task_layout = { 12 }, port_layout = { 4 };
static unsigned checks, failures, this_task_writes, syncs, allocations;
static ULONG heap_next = HEAP;
static BOOL heap_refused;

static void check(BOOL ok, const char *label)
{
    ++checks;
    if (!ok)
    {
        printf("FAIL: %s\n", label);
        ++failures;
    }
}

static void m68k_low_write_trap(struct M68KEmuContext *ctx, ULONG addr, const char *who)
{ (void)ctx; (void)addr; (void)who; abort(); }
#include "accessors.inc"

static void record_write32(struct M68KEmuContext *ctx, ULONG addr, ULONG value)
{
    if (addr == SYSBASE + M68K_EXECBASE_THISTASK)
        ++this_task_writes;
    m68k_write32(ctx, addr, value);
}

static struct Task *FindTask(CONST_STRPTR name) { assert(!name); return current; }
#define THUNK_PTR(n) (cpu)
#ifdef FIXTURE_GIL_QUEUE
/* This fixture switches native tasks after release. The contended path is
   exercised by test_execbase_private. */
static ULONG Wait(ULONG mask) { (void)mask; abort(); }
static void Signal(struct Task *task, ULONG mask) { (void)task; (void)mask; abort(); }
static void Forbid(void) {}
static void Permit(void) {}
#else
static void Forbid(void) { abort(); }
static void Permit(void) { abort(); }
static void InitSemaphore(struct SignalSemaphore *sem) { sem->ss_Owner = NULL; }
static void ObtainSemaphore(struct SignalSemaphore *sem)
{ assert(!sem->ss_Owner); sem->ss_Owner = current; }
static void ReleaseSemaphore(struct SignalSemaphore *sem)
{ assert(sem->ss_Owner == current); sem->ss_Owner = NULL; }
#endif

static unsigned task_slot(const struct M68KEmuContext *ctx, struct Task *task)
{
    if (task == &worker.pr_Task)
        return 1;
    return (ctx->main_task_reused) ? 2 : 0;
}

static struct M68KTaskState *m68k_ts_find(struct M68KEmuContext *ctx, struct Task *task)
{
    struct M68KTaskState *ts = &ctx->tasks[task_slot(ctx, task)];

    return ts->task == task ? ts : NULL;
}

static struct M68KTaskState *m68k_ts(struct M68KEmuContext *ctx)
{
    struct M68KTaskState *ts = m68k_ts_find(ctx, current);
    if (!ts)
    {
        ts = &ctx->tasks[task_slot(ctx, current)];
        memset(ts, 0, sizeof(*ts));
        ts->task = current;
        ts->semsig = -1;
    }
    return ts;
}

#ifdef FIXTURE_BLITTER
static void m68k_blitter_task_drop(struct M68KEmuContext *ctx, struct Task *task)
{
    assert(task == current);
    (void)ctx;
}
#endif

#ifdef FIXTURE_IRQ_DROP
static void m68k_chipset_irq_task_drop(struct M68KEmuContext *ctx, struct Task *task)
{
    assert(task == current);
    (void)ctx;
}
#endif

static void m68k_ts_timers_free(struct M68KTaskState *ts) { (void)ts; }
static void M68KEmu_FreeNestCpus(struct M68KEmuContext *ctx, struct M68KTaskState *ts)
{ (void)ctx; (void)ts; }
static void m68k_socket_task_end(struct M68KEmuContext *ctx, struct M68KTaskState *ts)
{ (void)ctx; (void)ts; }
#ifndef SIGF_M68KEMU
static void FreeSignal(BYTE signal) { (void)signal; abort(); }
#endif
static void FreeVec(APTR ptr) { (void)ptr; abort(); }
static void Remove(struct Node *node) { (void)node; abort(); }
static void FreeMem(APTR ptr, ULONG bytes) { (void)ptr; (void)bytes; abort(); }

static const struct M68KStructLayout *shadow_find_layout(const char *name)
{
    if (!strcmp(name, "Task"))
        return &task_layout;
    assert(!strcmp(name, "MsgPort"));
    return &port_layout;
}

static void m68k_log(struct M68KEmuContext *ctx, const char *format, ...)
{ (void)ctx; (void)format; abort(); }
static ULONG M68KEmu_HeapAlloc(const struct M68KEmuContext *ctx, ULONG bytes, ULONG flags)
{
    ULONG addr = heap_next;
    (void)flags;
    ++allocations;
    if (heap_refused)
        return 0;
    heap_next += (bytes + 3) & ~3u;
    assert(heap_next <= ctx->mem_size);
    return addr;
}

static void M68KEmu_HeapFree(struct M68KEmuContext *ctx, ULONG addr, ULONG bytes)
{ (void)ctx; (void)addr; (void)bytes; abort(); }
static void shadow_sync(struct M68KEmuContext *ctx, const struct M68KStructLayout *layout,
                        ULONG addr, APTR native)
{ (void)ctx; (void)layout; (void)addr; (void)native; ++syncs; }
static void m68k_task_stack(struct M68KEmuContext *ctx, ULONG addr, struct Task *task)
{ (void)ctx; (void)addr; (void)task; }
static void m68k_process_streams(struct M68KEmuContext *ctx, ULONG addr, struct Task *task)
{ (void)ctx; (void)addr; (void)task; }
void m68k_process_windowptr(struct M68KEmuContext *ctx, ULONG addr, struct Process *proc)
{ (void)ctx; (void)addr; (void)proc; }
static void m68k_process_curdir(struct M68KEmuContext *ctx, ULONG addr, struct Task *task)
{ (void)ctx; (void)addr; (void)task; }
static void m68k_devices_task_end(struct M68KEmuContext *ctx, struct Task *task,
                                  struct MsgPort *proc_port)
{ (void)ctx; (void)task; (void)proc_port; }

#define m68k_write32 record_write32
#include "nesting.inc"
static BOOL m68k_task_removed(struct M68KEmuContext *ctx)
{
    (void)ctx;
    return FALSE;
}

static void m68k_exec_wait_progress(struct M68KEmuContext *ctx, struct Task *task, BOOL bridge)
{
    (void)ctx;
    (void)task;
    (void)bridge;
}

#include "gil.inc"
/* The guest pr_MsgPort bytes are checked by the process port regression. */
static __attribute__((unused)) void m68k_process_port(struct M68KEmuContext *ctx, ULONG mproc, struct Task *task)
{ (void)ctx; (void)mproc; (void)task; }
#include "process.inc"
#include "lifetime.inc"
#undef m68k_write32

static ULONG guest_this_task(struct M68KEmuContext *ctx)
{
    return m68k_read32(ctx, m68k_read32(ctx, 4) + M68K_EXECBASE_THISTASK);
}

static void guest_check_task(struct M68KEmuContext *ctx, ULONG expected, const char *label)
{
    ULONG direct = guest_this_task(ctx);
    ULONG found = (ULONG)thunk_exec_FindTask(ctx, NULL);

    check(direct == expected, label);
    check(found == expected, "FindTask(NULL) returns the expected shadow");
    check(direct == found, "the direct read agrees with FindTask(NULL)");
}

/* A callback on the main task waits while the worker runs and resumes
   under the same GIL handoff as its caller. */
static void callback_wait(struct M68KEmuContext *ctx, ULONG worker_shadow)
{
    unsigned writes = this_task_writes, before_sync = syncs, before_alloc = allocations;

    m68k_gil_release(ctx);
    current = &worker.pr_Task;
    m68k_gil_obtain(ctx);
    check(this_task_writes == writes + 1, "one write on main-to-worker handoff");
    check(syncs == before_sync && allocations == before_alloc, "handoff reuses the worker shadow");
    check(ctx->mem[SYSBASE + M68K_EXECBASE_TDNESTCNT] == 255, "worker has its own nesting");
    guest_check_task(ctx, worker_shadow, "worker reads its shadow before FindTask");
    m68k_write32(ctx, guest_this_task(ctx) + M68K_TC_USERDATA, 0x12345678);
    m68k_gil_release(ctx);

    current = &main_process.pr_Task;
    m68k_gil_obtain(ctx);
    check(this_task_writes == writes + 2, "one write on worker-to-main handoff");
    check(ctx->mem[SYSBASE + M68K_EXECBASE_TDNESTCNT] == 0, "main nesting returns with the lock");
    guest_check_task(ctx, MAIN_SHADOW, "resumed callback reads the main shadow");
}

static void check_first_task_handoff(struct M68KEmuContext *ctx)
{
    current = &main_process.pr_Task;
    m68k_gil_obtain(ctx);
    m68k_ts_drop(ctx);
    m68k_gil_release(ctx);

    current = &worker.pr_Task;
    m68k_gil_obtain(ctx);
    /* Stand in for the creation step that would provide the reused address. */
    m68k_process_forget(ctx, &main_process.pr_Task);
    m68k_gil_release(ctx);

    current = &main_process.pr_Task;
    m68k_gil_obtain(ctx);
    check(guest_this_task(ctx) == 0, "the replacement acquires the GIL with no published shadow");
    ULONG replacement = (ULONG)thunk_exec_FindTask(ctx, NULL);
    check(replacement && replacement != MAIN_SHADOW && guest_this_task(ctx) == replacement &&
          shadow_lookup(ctx, MAIN_SHADOW) == &main_process.pr_Task &&
          shadow_lookup(ctx, MAIN_SHADOW + M68K_PR_MSGPORT) == &main_process.pr_MsgPort,
          "the replacement's ThisTask is fresh and the saved first pair still translates");
    m68k_ts_drop(ctx);
    m68k_gil_release(ctx);
}

int main(void)
{
    struct M68KEmuContext *ctx = &context;
    ULONG worker_shadow, replacement;
    unsigned writes, before_alloc;

    ctx->mem = arena;
    ctx->mem_size = sizeof(arena);
    ctx->m68k_sysbase = SYSBASE;
    ctx->m68k_proc = MAIN_SHADOW;
    ctx->emu_task = &main_process.pr_Task;
    main_process.pr_Task.tc_Node.ln_Type = NT_PROCESS;
    worker.pr_Task.tc_Node.ln_Type = NT_PROCESS;
    current = ctx->emu_task;
    shadow_register(ctx, MAIN_SHADOW, current, task_layout.shadow_type);
    shadow_register(ctx, MAIN_SHADOW + M68K_PR_MSGPORT, &main_process.pr_MsgPort, port_layout.shadow_type);
    shadow_register(ctx, 0x1400, &worker.pr_Task, port_layout.shadow_type);
    m68k_write32(ctx, 4, SYSBASE);
    m68k_write32(ctx, SYSBASE + M68K_EXECBASE_THISTASK, MAIN_SHADOW);
    m68k_write32(ctx, MAIN_SHADOW + M68K_TC_USERDATA, 0xaabbccdd);

    m68k_gil_init(ctx);
    m68k_gil_obtain(ctx);
    guest_check_task(ctx, MAIN_SHADOW, "main reads its startup shadow");
    writes = this_task_writes;
    worker_shadow = m68k_process_of(ctx, &worker.pr_Task);
    check(worker_shadow == HEAP, "worker shadow created while main holds the lock");
    check(this_task_writes == writes, "creating another task leaves ThisTask alone");
    check(guest_this_task(ctx) == MAIN_SHADOW, "main remains current after creating the worker");

    m68k_gil_release(ctx);
    m68k_gil_obtain(ctx);
    check(this_task_writes == writes, "uncontended reacquire does not rewrite ThisTask");

    ctx->forbid = 2;
    ctx->disable = 1;
    callback_wait(ctx, worker_shadow);
    callback_wait(ctx, worker_shadow);
    check(m68k_read32(ctx, MAIN_SHADOW + M68K_TC_USERDATA) == 0xaabbccdd, "main UserData is intact");
    check(m68k_read32(ctx, worker_shadow + M68K_TC_USERDATA) == 0x12345678, "worker owns its UserData");
    m68k_gil_release(ctx);

    current = &worker.pr_Task;
    m68k_gil_obtain(ctx);
    guest_check_task(ctx, worker_shadow, "worker exit callback still reads the worker shadow");
#ifdef HAVE_GIL_HOLD
    ctx->forbid = 3;
    ctx->disable = 1;
    m68k_nest_counts(ctx);
    writes = this_task_writes;
    m68k_gil_hold(ctx);
    check(ctx->gil.owner == current && ctx->gil.depth == 2, "exit hold nests under the worker's guest lock");
    m68k_gil_unhold(ctx);
    check(ctx->gil.owner == current && ctx->gil.depth == 1, "exit unhold leaves the worker's outer lock owned");
    check(ctx->forbid == 3 && ctx->disable == 1 &&
          ctx->mem[SYSBASE + M68K_EXECBASE_TDNESTCNT] == 1 &&
          ctx->mem[SYSBASE + M68K_EXECBASE_IDNESTCNT] == 0,
          "nested exit hold preserves guest nesting");
    check(guest_this_task(ctx) == worker_shadow && this_task_writes == writes,
          "nested exit hold preserves the worker's ThisTask");
#endif
    m68k_ts_drop(ctx);
    check(guest_this_task(ctx) == 0, "retiring owner clears ThisTask before release");
    m68k_gil_release(ctx);

#ifdef HAVE_GIL_HOLD
    /* A native exit helper can take the GIL after dropping its task state. */
    writes = this_task_writes;
    m68k_gil_hold(ctx);
    check(ctx->gil.owner == current && ctx->gil.depth == 1, "retired worker can take an unowned GIL");
    m68k_gil_unhold(ctx);
    check(!ctx->gil.owner && !ctx->gil.depth && !m68k_ts_find(ctx, current),
          "exit unhold frees the lock with no guest task state");
    check(guest_this_task(ctx) == 0 && this_task_writes == writes, "lock-only exit never publishes ThisTask");
    check(!ctx->forbid && !ctx->disable &&
          ctx->mem[SYSBASE + M68K_EXECBASE_TDNESTCNT] == 1 &&
          ctx->mem[SYSBASE + M68K_EXECBASE_IDNESTCNT] == 0,
          "lock-only exit leaves the guest ExecBase counts alone");
#endif

    current = &main_process.pr_Task;
    m68k_gil_obtain(ctx);
    guest_check_task(ctx, MAIN_SHADOW, "main reads its shadow after worker exit");
    m68k_process_forget(ctx, &worker.pr_Task);
    m68k_gil_release(ctx);

    /* A new task at the same native address has no Task shadow yet. */
    current = &worker.pr_Task;
    before_alloc = allocations;
    m68k_gil_obtain(ctx);
    check(guest_this_task(ctx) == 0, "owner without a Task shadow inherits no pointer");
    check(allocations == before_alloc, "acquire alone does not allocate a shadow");
    writes = this_task_writes;
    heap_refused = TRUE;
    guest_check_task(ctx, 0, "failed shadow allocation leaves ThisTask clear");
    check(this_task_writes == writes, "failed allocation does not publish a shadow");
    heap_refused = FALSE;
    replacement = (ULONG)thunk_exec_FindTask(ctx, NULL);
    check(replacement && replacement != worker_shadow, "new task gets its own shadow");
    check(this_task_writes == writes + 1, "late creation publishes exactly once");
    guest_check_task(ctx, replacement, "direct read immediately sees the new shadow");
    check(m68k_read32(ctx, replacement + M68K_TC_USERDATA) == 0, "new task has fresh UserData");
    m68k_ts_drop(ctx);
    m68k_gil_release(ctx);

    check_first_task_handoff(ctx);
    printf("execbase thistask: %u checks, %u failed\n", checks, failures);
    return failures != 0;
}
