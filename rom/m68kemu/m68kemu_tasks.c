/*
    Copyright (C) 2026-2027, The AROS Development Team. All rights reserved.

    m68kemu.library — more than one task in a 68k program: its processes,
    and the messages they and other programs send each other.

    Every task of the program runs its own CPU over the program's memory.
    The emulator's state is shared, so a CPU runs 68k code only while it
    holds the program's lock; it lets go in calls that wait, and now and
    then between instructions, so the tasks take turns as on AmigaOS. What
    a task keeps for its own calls (its CPUs, a thunk's tail call, the
    methods it passes on) is in its M68KTaskState. The program's own
    semaphores work on its SignalSemaphore structures, under the lock.

    A message the program makes lives in its memory in 68k layout. Sent to
    a port in its memory, it is queued there as exec queues it, and the
    port's task is signalled. Sent to a native port (CreateMsgPort, a
    process's pr_MsgPort), it travels in a small native carrier; GetMsg
    hands the program its own message again.
*/

#include <aros/debug.h>
#include <exec/types.h>
#include <exec/memory.h>
#include <exec/ports.h>
#include <exec/semaphores.h>
#include <exec/tasks.h>
#include <devices/timer.h>
#include <dos/dos.h>
#include <dos/dostags.h>
#include <dos/dosextens.h>
#include <workbench/startup.h>
#include <proto/exec.h>
#include <proto/dos.h>
#include <string.h>

#include "m68kemu_intern.h"
#include "m68kemu_shadow.h"
#include "m68kemu_thunks.h"
#include "m68kemu_offsets.h"
#include "m68kemu_chipset.h"

ULONG shadow_register(struct M68KEmuContext *ctx, ULONG m68k_addr, void *native, UWORD type);
void *shadow_lookup(struct M68KEmuContext *ctx, ULONG m68k_addr);
void shadow_remove(struct M68KEmuContext *ctx, ULONG m68k_addr);

/* ---------------------------------------------------------------------- */
/* the tasks of the program                                               */

struct M68KTaskState *m68k_ts_find(struct M68KEmuContext *ctx, struct Task *task)
{
    struct M68KTaskState *ts, *found = NULL;

    for (int i = 0; i < M68KEMU_MAX_TASKS; i++)
        if (ctx->tasks[i].task == task)
            return &ctx->tasks[i];
    Forbid();
    ForeachNode(&ctx->more_tasks, ts)
        if (ts->task == task)
        {
            found = ts;
            break;
        }
    Permit();
    return found;
}

struct M68KTaskState *m68k_ts(struct M68KEmuContext *ctx)
{
    struct Task *me = FindTask(NULL);
    struct M68KTaskState *ts;

    /* before the program runs, its setup (the libraries its startup opens)
       is done on behalf of its main task, whatever task does it */
    if (!ctx->emu_task && !ctx->main_task_reused)
        return &ctx->tasks[0];
    if ((ts = m68k_ts_find(ctx, me)))
        return ts;
    Forbid();
    for (int i = 1; i < M68KEMU_MAX_TASKS && !ts; i++)
        if (!ctx->tasks[i].task)
        {
            ts = &ctx->tasks[i];
            memset(ts, 0, sizeof(*ts));
            ts->task = me;
        }
    if (!ts && (ts = AllocMem(sizeof(*ts), MEMF_CLEAR)))
    {
        ts->task = me;
        AddTail((struct List *)&ctx->more_tasks, (struct Node *)ts);
    }
    Permit();
    if (!ts)
        return &ctx->orphan;
    ts->running = TRUE;
    return ts;
}

/* the main task takes over the state its setup used */
void m68k_ts_main(struct M68KEmuContext *ctx)
{
    ctx->emu_task = FindTask(NULL);
    ctx->tasks[0].task = ctx->emu_task;
    ctx->tasks[0].running = TRUE;
    ctx->tasks[0].process = TRUE;
    if (ctx->m68k_proc)
        m68k_process_curdir(ctx, ctx->m68k_proc, ctx->emu_task);
}

/* ── waiting: the native timer wakes the guest for chipset IRQs ── */
struct M68KChipsetWaiter
{
    struct M68KChipsetWaiter *next;
    struct Task *task;
};

/* The GIL protects the list and the stack records on it. Detach the list so
   each native Wait gets at most one notification until it recomputes. */
void m68k_chipset_wake_waiters(struct M68KEmuContext *ctx)
{
    struct M68KChipsetWaiter *waiter = ctx->chipset_waiters;

    ctx->chipset_waiters = NULL;
    for (; waiter; waiter = waiter->next)
    {
        Signal(waiter->task, SIGF_M68KEMU);
        waiter->task = NULL;
    }
}

/* Register under the GIL before releasing it. Exec retains a signal sent
   before Wait enters the kernel. The caller must finish with chipset_wait_end
   under the GIL before the waiter's stack frame goes away. */
static void chipset_wait_begin(struct M68KEmuContext *ctx, struct M68KChipsetWaiter *waiter)
{
    waiter->next = ctx->chipset_waiters;
    waiter->task = FindTask(NULL);
    ctx->chipset_waiters = waiter;
}

static BOOL chipset_wait_end(struct M68KEmuContext *ctx, struct M68KChipsetWaiter *waiter)
{
    struct M68KChipsetWaiter **at = &ctx->chipset_waiters;

    if (!waiter->task)
        return TRUE;
    while (*at != waiter)
        at = &(*at)->next;
    *at = waiter->next;
    return FALSE;
}

static BOOL cia_wait_req(struct M68KTaskState *ts)
{
    struct Task *task = FindTask(NULL);

    /* A timer port belongs to the task that blocks on it. The unbound
       startup state and the shared allocation-failure state cannot own one. */
    if (ts->task != task)
        return FALSE;
    if (ts->cia_req)
        return TRUE;
    ts->cia_port = AllocMem(sizeof(*ts->cia_port), MEMF_PUBLIC | MEMF_CLEAR);
    if (!ts->cia_port)
        return FALSE;
    ts->cia_port->mp_Node.ln_Type = NT_MSGPORT;
    ts->cia_port->mp_Flags = PA_SIGNAL;
    ts->cia_port->mp_SigBit = SIGB_M68KEMU;
    ts->cia_port->mp_SigTask = task;
    NEWLIST(&ts->cia_port->mp_MsgList);
    ts->cia_req = (struct timerequest *)CreateIORequest(ts->cia_port, sizeof(struct timerequest));
    ts->delay_req = (struct timerequest *)CreateIORequest(ts->cia_port, sizeof(struct timerequest));
    if (!ts->cia_req || !ts->delay_req ||
        OpenDevice((CONST_STRPTR)"timer.device", UNIT_MICROHZ, (struct IORequest *)ts->cia_req, 0))
    {
        if (ts->cia_req) DeleteIORequest((struct IORequest *)ts->cia_req);
        if (ts->delay_req) DeleteIORequest((struct IORequest *)ts->delay_req);
        FreeMem(ts->cia_port, sizeof(*ts->cia_port));
        ts->cia_req = ts->delay_req = NULL;
        ts->cia_port = NULL;
        return FALSE;
    }
    /* The device's open leaves the request marked as replied although it was
       never sent. timer_reap() takes a zero type for a request not in flight. */
    ts->cia_req->tr_node.io_Message.mn_Node.ln_Type = 0;
    ts->delay_req->tr_node.io_Device = ts->cia_req->tr_node.io_Device;
    ts->delay_req->tr_node.io_Unit = ts->cia_req->tr_node.io_Unit;
    return TRUE;
}

static void timer_reap(struct IORequest *io, BOOL cancel)
{
    if (!io->io_Message.mn_Node.ln_Type)
        return;
    if (cancel && !CheckIO(io))
        AbortIO(io);
    WaitIO(io);
    io->io_Message.mn_Node.ln_Type = 0;
}

void m68k_ts_timers_free(struct M68KTaskState *ts)
{
    if (!ts->cia_req)
        return;
    timer_reap(&ts->cia_req->tr_node, TRUE);
    timer_reap(&ts->delay_req->tr_node, TRUE);
    SetSignal(0, SIGF_M68KEMU);
    CloseDevice((struct IORequest *)ts->cia_req);
    DeleteIORequest((struct IORequest *)ts->cia_req);
    DeleteIORequest((struct IORequest *)ts->delay_req);
    FreeMem(ts->cia_port, sizeof(*ts->cia_port));
    ts->cia_req = ts->delay_req = NULL;
    ts->cia_port = NULL;
}

BOOL m68k_chipset_wait_armed(struct M68KEmuContext *ctx, void *cpu)
{
    return m68k_chipset_wait_us(ctx, M68KEmu_GetVBR(cpu), (M68KEmu_GetSR(cpu) >> 8) & 7) != 0xFFFFFFFFu;
}

BOOL m68k_task_removed(struct M68KEmuContext *ctx)
{
    const BOOL *stop = m68k_task_stop_flag(ctx);

    return stop && __atomic_load_n(stop, __ATOMIC_RELAXED);
}

/* One sleep with the waiter linked across the entire unlocked interval. */
static ULONG wait_cycle(struct M68KEmuContext *ctx, struct M68KTaskState *ts,
                        ULONG sigs, ULONG us)
{
    struct M68KChipsetWaiter waiter;
    BOOL timed = us != 0xFFFFFFFFu && cia_wait_req(ts);

    if (timed)
    {
        /* Even a pending IRQ goes through Wait so a reasserting source
           cannot spin with the program lock or starve a requested signal. */
        if (us == 0) us = 1;
        if (us > 2000000) us = 2000000;
        ts->cia_req->tr_node.io_Command = TR_ADDREQUEST;
        ts->cia_req->tr_time.tv_secs = us / 1000000;
        ts->cia_req->tr_time.tv_micro = us % 1000000;
        SendIO(&ts->cia_req->tr_node);
    }
    chipset_wait_begin(ctx, &waiter);
    m68k_gil_release_wait(ctx);
    ULONG r = Wait(sigs | SIGF_M68KEMU);
    if (timed)
        timer_reap(&ts->cia_req->tr_node, TRUE);
    SetSignal(0, SIGF_M68KEMU);
    m68k_gil_obtain(ctx);
    BOOL changed = chipset_wait_end(ctx, &waiter);
    if (!ctx->faulted && !m68k_task_removed(ctx) && (timed || changed))
        M68KEmu_ServiceWaitIRQs(ctx, ts->cur_cpu);
    return r;
}

/* The device owns this request. Only the private deadline goes to timer_reap().
   Return FALSE to leave native collection and stopped waits to the device bridge. */
BOOL m68k_wait_timer(struct M68KEmuContext *ctx, const struct M68KIoMap *m)
{
    struct M68KTaskState *ts = m68k_ts(ctx);
    struct IORequest *io = m->native;
    ULONG addr = m->m68k;
    struct MsgPort *port = io->io_Message.mn_ReplyPort;
    ULONG consumed = 0;

    if (!port || !ts->cur_cpu || ctx->gil.depth > 1 || ctx->faulted ||
        m68k_task_removed(ctx) || CheckIO(io) || !cia_wait_req(ts))
        return FALSE;

    ULONG vbr = M68KEmu_GetVBR(ts->cur_cpu);
    unsigned ipl = (M68KEmu_GetSR(ts->cur_cpu) >> 8) & 7;
    while (!ctx->faulted && !m68k_task_removed(ctx) && !CheckIO(io))
    {
        ULONG sigs = 0;
        ULONG us = m68k_chipset_wait_us(ctx, vbr, ipl);

        if ((port->mp_Flags & PF_ACTION) == PA_SIGNAL && port->mp_SigTask == ts->task &&
            port->mp_SigBit < 32)
            sigs = 1UL << port->mp_SigBit;
        /* Even a signalling twin can be disarmed during the lock drop. */
        if (us > 20000)
            us = 20000;
        consumed |= wait_cycle(ctx, ts, sigs, us) & sigs & ~SIGF_M68KEMU;
        /* DOS can reclaim an embedded Process port during the sleep. */
        if (m->native != io || m->m68k != addr || m->lost_process_port)
            return FALSE;
    }
    BOOL done = CheckIO(io) != NULL && !m68k_task_removed(ctx);
    /* GetMsg() can have taken the reply already, see io_collect(). */
    if (done && m->queued)
        WaitIO(io);
    if (consumed && !IsListEmpty(&port->mp_MsgList) &&
        (port->mp_Flags & PF_ACTION) == PA_SIGNAL && port->mp_SigTask == ts->task)
        SetSignal(consumed, consumed);
    return done;
}

/* Wait() for sigs, or until the request completes, serving the timers */
static ULONG wait_core(struct M68KEmuContext *ctx, ULONG sigs, struct IORequest *until)
{
    struct M68KTaskState *ts = m68k_ts(ctx);
    ULONG vbr = M68KEmu_GetVBR(ts->cur_cpu);
    unsigned ipl = (M68KEmu_GetSR(ts->cur_cpu) >> 8) & 7;

    if (ctx->faulted || m68k_task_removed(ctx))
    {
        if (until)
            timer_reap(until, TRUE);
        SetSignal(0, SIGF_M68KEMU);
        return 0;
    }
    sigs &= ~SIGF_M68KEMU;
    for (;;)
    {
        if (until && CheckIO(until))
        {
            timer_reap(until, FALSE);
            SetSignal(0, SIGF_M68KEMU);
            return 0;
        }
        ULONG us = m68k_chipset_wait_us(ctx, vbr, ipl);
        ULONG r = wait_cycle(ctx, ts, sigs, us);
        if (ctx->faulted || m68k_task_removed(ctx))
        {
            if (until)
                timer_reap(until, TRUE);
            return 0;
        }
        if (r & sigs)
            return r & sigs;
    }
}

ULONG m68k_wait_sigs(struct M68KEmuContext *ctx, ULONG sigs)
{
    return wait_core(ctx, sigs, NULL);
}

static void delay_native(struct M68KEmuContext *ctx, ULONG ticks, BOOL removable)
{
    do
    {
        m68k_gil_release_wait(ctx);
        if (removable && ticks)
            Delay(1);
        else
            Delay(ticks);
        m68k_gil_obtain(ctx);
    } while (removable && ticks && --ticks && !ctx->faulted && !m68k_task_removed(ctx));
}

void m68k_delay_ticks(struct M68KEmuContext *ctx, ULONG ticks)
{
    struct M68KTaskState *ts = m68k_ts(ctx);
    struct timerequest *req;
    BOOL nested = FALSE;

    if (m68k_task_removed(ctx))
        return;
    if ((!ts->exec_task && !m68k_chipset_wait_armed(ctx, ts->cur_cpu)) || !cia_wait_req(ts))
    {
        delay_native(ctx, ticks, ts->exec_task);
        return;
    }
    /* An outer wait may already have ts->delay_req in flight when an
       interrupt server it serviced calls Delay() with a higher-level
       source armed. Use a separate request so the outer one stays intact. */
    if (ts->delay_req->tr_node.io_Message.mn_Node.ln_Type)
    {
        req = (struct timerequest *)CreateIORequest(ts->cia_port, sizeof(*req));
        if (!req)
        {
            delay_native(ctx, ticks, ts->exec_task);
            return;
        }
        req->tr_node.io_Device = ts->cia_req->tr_node.io_Device;
        req->tr_node.io_Unit = ts->cia_req->tr_node.io_Unit;
        nested = TRUE;
    }
    else
        req = ts->delay_req;
    req->tr_node.io_Command = TR_ADDREQUEST;
    req->tr_time.tv_secs = ticks / 50;
    req->tr_time.tv_micro = (ticks % 50) * 20000;
    SendIO((struct IORequest *)req);
    wait_core(ctx, 0, (struct IORequest *)req);
    timer_reap((struct IORequest *)req, TRUE);
    if (nested)
        DeleteIORequest((struct IORequest *)req);
}

/* whether a process of the program has this fh_Type port as its console
   or file system port (dos_handler_set()) */
BOOL m68k_port_remembered(struct M68KEmuContext *ctx, ULONG port)
{
    struct M68KTaskState *ts;
    BOOL found = ctx->orphan.handler_port[0] == port || ctx->orphan.handler_port[1] == port;

    for (int i = 0; i < M68KEMU_MAX_TASKS && !found; i++)
        found = ctx->tasks[i].handler_port[0] == port || ctx->tasks[i].handler_port[1] == port;
    Forbid();
    ForeachNode(&ctx->more_tasks, ts)
        if (!found && (ts->handler_port[0] == port || ts->handler_port[1] == port))
            found = TRUE;
    Permit();
    return found;
}

/* this task is done with the program: its CPUs and timers go */
void m68k_ts_drop(struct M68KEmuContext *ctx)
{
    struct Task *me = FindTask(NULL);
    struct M68KTaskState *ts = m68k_ts_find(ctx, me);

    m68k_devices_task_end(ctx, me, (me && me->tc_Node.ln_Type == NT_PROCESS)
                                   ? &((struct Process *)me)->pr_MsgPort : NULL);
    if (ctx->this_task == me)
        m68k_gil_publish_task(ctx, NULL, 0);
    m68k_chipset_irq_task_drop(ctx, me);
    if (!ts)
        return;
    m68k_blitter_task_drop(ctx, ts->task);
    m68k_ts_timers_free(ts);
    m68k_socket_task_end(ctx, ts);
    M68KEmu_FreeNestCpus(ctx, ts);
    for (int i = 0; i < ts->nstash; i++)
        FreeVec(ts->stash[i]);
    memset(ts->handler_port, 0, sizeof(ts->handler_port));   /* its ports may go to a new Open() */
    ts->task = NULL;
    if ((IPTR)ts < (IPTR)ctx->tasks || (IPTR)ts >= (IPTR)(ctx->tasks + M68KEMU_MAX_TASKS))
    {
        Forbid();
        Remove((struct Node *)ts);
        Permit();
        FreeMem(ts, sizeof(*ts));
    }
}

/* The context lives as long as any of the program's tasks, or a native
   program it started, still uses it; the last one frees it. The library
   stays open with them: a process of the program runs its code. */
void m68k_context_hold(struct M68KEmuContext *ctx)
{
    Forbid();
    ctx->alive++;
    ctx->emuBase->lib.lib_OpenCnt++;
    Permit();
}

void m68k_context_release(struct M68KEmuContext *ctx)
{
    struct Library *lib = &ctx->emuBase->lib;
    BOOL last;

    Forbid();
    last = --ctx->alive == 0;
    Permit();
    if (last)
        M68KEmu_DestroyContext(ctx);
    Forbid();
    lib->lib_OpenCnt--;
    Permit();
}

/* the program ends: on an error, its processes end with it */
void m68k_program_stop(struct M68KEmuContext *ctx, BOOL fault)
{
    ctx->running = FALSE;
    if (fault)
    {
        ctx->faulted = TRUE;
        m68k_chipset_wake_waiters(ctx);
    }
}

/* ---------------------------------------------------------------------- */
/* the program's lock                                                     */

struct M68KGilWaiter
{
    struct M68KGilWaiter *next;
    struct Task *task;
    BOOL granted;
};

struct M68KEngWaiter
{
    struct M68KEngWaiter *next;
    struct M68KGilWaiter gil;
};

/* Forbid keeps another task on this CPU from spinning on our guard.
   The atomic guard serializes the queue across CPUs. */
static void gil_lock(struct M68KGil *gil)
{
    Forbid();
    while (__atomic_exchange_n(&gil->guard, 1, __ATOMIC_ACQUIRE))
        ;
}

static void gil_unlock(struct M68KGil *gil)
{
    __atomic_store_n(&gil->guard, 0, __ATOMIC_RELEASE);
    Permit();
}

void m68k_gil_init(struct M68KEmuContext *ctx)
{
    ctx->gil = (struct M68KGil){0};
}

/* Publish a handoff, a new shadow of the current task, or a task's departure.
   The guest field stays in place across an ordinary release and reacquire. */
void m68k_gil_publish_task(struct M68KEmuContext *ctx, struct Task *task, ULONG shadow)
{
    if (!ctx->m68k_sysbase || !ctx->mem || (task && task != __atomic_load_n(&ctx->gil.owner, __ATOMIC_RELAXED)))
        return;
    m68k_write32(ctx, ctx->m68k_sysbase + M68K_EXECBASE_THISTASK, shadow);
    ctx->this_task = task;
}

/* Look up a task's 68k shadow without refreshing fields or allocating. */
ULONG m68k_task_shadow(struct M68KEmuContext *ctx, struct Task *task)
{
    if (!task)
        return 0;
    if (task == ctx->emu_task && ctx->m68k_proc)
        return ctx->m68k_proc;
    const struct M68KStructLayout *layout = shadow_find_layout("Task");
    for (UWORD i = 0; layout && i < ctx->num_shadows; i++)
        if (!ctx->shadow_map[i].saved_addr_only && ctx->shadow_map[i].native_ptr == task &&
            ctx->shadow_map[i].type == layout->shadow_type &&
            ((!ctx->emu_task && !ctx->main_task_reused) ||
             ctx->shadow_map[i].m68k_addr != ctx->m68k_proc))
            return ctx->shadow_map[i].m68k_addr;
    return 0;
}

static void gil_switch_task(struct M68KEmuContext *ctx)
{
    struct Task *owner = __atomic_load_n(&ctx->gil.owner, __ATOMIC_RELAXED);

    if (owner == ctx->this_task || !ctx->m68k_sysbase)
        return;
    /* A task without a shadow sees zero until it gets its own shadow. */
    m68k_gil_publish_task(ctx, owner, m68k_task_shadow(ctx, owner));
}

/* Called under the guard. gil_give unlinks this stack waiter before
   granting the lock, so the acquiring task can then leave its wait loop. */
static void gil_enqueue(struct M68KGil *gil, struct M68KGilWaiter *waiter)
{
    if (gil->tail)
        gil->tail->next = waiter;
    else
        gil->head = waiter;
    gil->tail = waiter;
}

/* As exec keeps a task's Forbid() and Disable() nesting while it waits, a
   task of the program that lets go of the lock takes its nesting with it:
   the tasks that run meanwhile are not forbidden by it, and it has its
   nesting back when it holds the lock again */
/* Take the lock itself: TRUE when this call made the task the owner, FALSE
   when the task already held it (the depth grows either way). */
static BOOL gil_take(struct M68KGil *gil, struct Task *me)
{
    gil_lock(gil);
    if (gil->owner == me)
    {
        gil->depth++;
        gil_unlock(gil);
        return FALSE;
    }
    if (!gil->owner)
        __atomic_store_n(&gil->owner, me, __ATOMIC_RELAXED);
    else
    {
        struct M68KGilWaiter waiter = { .task = me };

        gil_enqueue(gil, &waiter);
        while (!waiter.granted)
        {
            gil_unlock(gil);
            /* Timer replies and guest semaphore handovers can also wake us. */
            Wait(SIGF_M68KEMU);
            gil_lock(gil);
        }
    }
    gil->depth = 1;
    gil_unlock(gil);
    return TRUE;
}

/* Hand the lock to the next waiter, or leave it free */
static void gil_give(struct M68KGil *gil)
{
    struct M68KGilWaiter *waiter;

    gil_lock(gil);
    waiter = gil->head;
    if (waiter)
    {
        gil->head = waiter->next;
        if (!gil->head)
            gil->tail = NULL;
        __atomic_store_n(&gil->owner, waiter->task, __ATOMIC_RELAXED);
        waiter->granted = TRUE;
        /* Keep the waiter in the acquire path until Signal is issued. */
        Signal(waiter->task, SIGF_M68KEMU);
    }
    else
        __atomic_store_n(&gil->owner, NULL, __ATOMIC_RELAXED);
    gil_unlock(gil);
}

/* Move every task waiting for the active engine call directly onto the GIL's
   FIFO queue (preserving arrival order) so the caller's yield hands the lock
   to them before a tight MMIO loop can re-enter the engine. Called under the
   GIL right after ctx->eng_active is cleared. Returns TRUE if any waiter was
   moved. */
BOOL m68k_eng_wake_waiters(struct M68KEmuContext *ctx)
{
    struct M68KEngWaiter *waiter = ctx->eng_waiters, *fifo = NULL;

    if (!waiter)
        return FALSE;
    ctx->eng_waiters = NULL;
    while (waiter)
    {
        struct M68KEngWaiter *next = waiter->next;

        waiter->next = fifo;
        fifo = waiter;
        waiter = next;
    }
    gil_lock(&ctx->gil);
    while (fifo)
    {
        struct M68KEngWaiter *next = fifo->next;

        fifo->next = NULL;
        fifo->gil.next = NULL;
        gil_enqueue(&ctx->gil, &fifo->gil);
        fifo = next;
    }
    gil_unlock(&ctx->gil);
    return TRUE;
}

/* Put the record of a task at the head of the tasks that wait for the engine
   call. The record is on the stack of that task, which stays in the wait
   until m68k_eng_wake_waiters() has moved it to the queue of the lock and
   the lock was granted. */
static void eng_waiter_add(struct M68KEmuContext *ctx, struct M68KEngWaiter *waiter)
{
    waiter->next = ctx->eng_waiters;
    ctx->eng_waiters = waiter;
}

/* Called under the raw GIL (owner == me) before the task's saved
   Forbid()/Disable() counts are moved into ctx. Drops and retakes only the
   raw lock (preserving gil->depth), leaving ts->forbid/disable untouched and
   ctx->forbid/disable zero while another task can run. */
static void gil_wait_engine_raw(struct M68KEmuContext *ctx, struct Task *me)
{
    struct M68KGil *gil = &ctx->gil;
    ULONG depth = gil->depth;

    while (ctx->eng_active && ctx->eng_caller != me && !m68k_task_removed(ctx))
    {
        struct M68KEngWaiter waiter = { .gil = { .task = me } };

        m68k_exec_wait_progress(ctx, me, TRUE);
        eng_waiter_add(ctx, &waiter);
        ctx->eng_yield_needed = FALSE;
        gil->depth = 0;
        gil_give(gil);

        gil_lock(gil);
        while (!waiter.gil.granted)
        {
            gil_unlock(gil);
            Wait(SIGF_M68KEMU);
            gil_lock(gil);
        }
        gil->depth = depth;
        gil_unlock(gil);
    }
}

void m68k_gil_obtain(struct M68KEmuContext *ctx)
{
    struct Task *me = FindTask(NULL);
    struct M68KTaskState *ts;

    if (!gil_take(&ctx->gil, me))
        return;
    ts = m68k_ts(ctx);
    if ((ts->forbid || ts->disable) && ctx->eng_active && ctx->eng_caller != me)
        gil_wait_engine_raw(ctx, me);
    m68k_exec_wait_progress(ctx, me, TRUE);
    ctx->forbid = ts->forbid;
    ctx->disable = ts->disable;
    ts->forbid = ts->disable = 0;
    gil_switch_task(ctx);
    m68k_nest_counts(ctx);      /* the program's ExecBase shows the nesting of the task that runs */
}

static void gil_release(struct M68KEmuContext *ctx, BOOL bridge_wait)
{
    struct M68KGil *gil = &ctx->gil;
    struct Task *me = FindTask(NULL);
    struct M68KTaskState *ts;

    if (__atomic_load_n(&gil->owner, __ATOMIC_RELAXED) != me)
        return;
    if (--gil->depth)
        return;
    m68k_exec_wait_progress(ctx, me, bridge_wait);
    ctx->eng_yield_needed = FALSE;
    if ((ts = m68k_ts_find(ctx, me)))     /* none once the task has left */
    {
        ts->forbid = ctx->forbid;
        ts->disable = ctx->disable;
    }
    ctx->forbid = ctx->disable = 0;
    gil_give(gil);
}

void m68k_gil_release(struct M68KEmuContext *ctx)
{
    gil_release(ctx, FALSE);
}

/* A bridge wait can finish once its native task runs and retakes the GIL. */
void m68k_gil_release_wait(struct M68KEmuContext *ctx)
{
    gil_release(ctx, TRUE);
}

/* Wait until no other task is inside an engine call (run() or fpu_step()).
   The task inside the engine call takes the lock back before it leaves the
   engine and moves this list onto ctx->gil, so this wait gives up the full
   GIL depth. In a handler this is only a fallback after the handler has
   itself dropped the lock, or when guest code set its own IPL. Returns TRUE
   when idle, this task holds the GIL, and neither a fault nor removal is pending. */
BOOL m68k_eng_wait_idle(struct M68KEmuContext *ctx)
{
    struct Task *me = FindTask(NULL);
    struct M68KTaskState *ts;

    if (__atomic_load_n(&ctx->gil.owner, __ATOMIC_RELAXED) != me)
        return FALSE;
    if (!ctx->eng_active)
        return !ctx->faulted && !m68k_task_removed(ctx);
    if (ctx->eng_caller == me)
        return FALSE;
    ts = m68k_ts(ctx);
    ts->forbid = ctx->forbid;
    ts->disable = ctx->disable;
    ctx->forbid = ctx->disable = 0;
    gil_wait_engine_raw(ctx, me);
    m68k_exec_wait_progress(ctx, me, TRUE);
    ctx->forbid = ts->forbid;
    ctx->disable = ts->disable;
    ts->forbid = ts->disable = 0;
    gil_switch_task(ctx);
    m68k_nest_counts(ctx);
    return !ctx->faulted && !m68k_task_removed(ctx);
}

/* The lock alone, for a task that is leaving the program: no Forbid() or
   Disable() nesting is taken or given back and ThisTask is not published,
   as the task may already have dropped its state. Nested in a task that
   holds the lock, only the depth changes. */
void m68k_gil_hold(struct M68KEmuContext *ctx)
{
    gil_take(&ctx->gil, FindTask(NULL));
}

void m68k_gil_unhold(struct M68KEmuContext *ctx)
{
    struct M68KGil *gil = &ctx->gil;

    if (__atomic_load_n(&gil->owner, __ATOMIC_RELAXED) != FindTask(NULL))
        return;
    if (!--gil->depth)
    {
        ctx->eng_yield_needed = FALSE;
        gil_give(gil);
    }
}

/* The queue guard keeps the owner alive. Wait leaves tc_SigWait set.
   Count a ready task only while its wakeup is still pending. */
static BOOL gil_waiting_for_input(const struct Task *task)
{
    UBYTE state = __atomic_load_n(&task->tc_State, __ATOMIC_ACQUIRE);
    ULONG mask = __atomic_load_n(&task->tc_SigWait, __ATOMIC_RELAXED);
    BOOL waking = state == TS_READY &&
                  (__atomic_load_n(&task->tc_SigRecvd, __ATOMIC_RELAXED) & SIGF_INTUITION);

    return mask == SIGF_INTUITION && (state == TS_WAIT || waking);
}

/* The lock alone for a native task outside the program, such as the one of
   input.device, that runs 68k code briefly on its behalf, only if the lock
   is free: TRUE when it is now held, to be given back with m68k_gil_unhold.
   A free lock has no waiters, as a release hands it to the first one. Never
   nested: a task that already holds it is also refused, as the callback it
   would run is already running. */
BOOL m68k_gil_try_hold(struct M68KEmuContext *ctx, struct M68KInputOwner *owner)
{
    struct M68KGil *gil = &ctx->gil;
    BOOL taken = FALSE;

    gil_lock(gil);
    if (!gil->owner)
    {
        __atomic_store_n(&gil->owner, FindTask(NULL), __ATOMIC_RELAXED);
        gil->depth = 1;
        taken = TRUE;
    }
    else
    {
        const struct Task *task = gil->owner;

        owner->waiting = gil_waiting_for_input(task);
        owner->lower = (IPTR)__atomic_load_n(&task->tc_SPLower, __ATOMIC_RELAXED);
        owner->upper = (IPTR)__atomic_load_n(&task->tc_SPUpper, __ATOMIC_RELAXED);
    }
    gil_unlock(gil);
    return taken;
}

/* Called under the guard: take a waiter that was not granted the lock out
   of the queue, before its stack goes away. */
static void gil_withdraw(struct M68KGil *gil, struct M68KGilWaiter *waiter)
{
    struct M68KGilWaiter **at = &gil->head, *prev = NULL;

    while (*at != waiter)
    {
        prev = *at;
        at = &prev->next;
    }
    *at = waiter->next;
    if (gil->tail == waiter)
        gil->tail = prev;
}

/* Wake the input task to sample the owner again without moving the deadline.
   Share the timer open and reply port. A stray signal can leave a poll pending. */
static void gil_input_poll(struct timerequest *poll, const struct IORequest *until)
{
    struct IORequest *io = &poll->tr_node;

    if (!io->io_Device)
    {
        io->io_Device = until->io_Device;
        io->io_Unit = until->io_Unit;
        io->io_Message.mn_ReplyPort = until->io_Message.mn_ReplyPort;
        io->io_Message.mn_Length = sizeof(*poll);
        io->io_Command = TR_ADDREQUEST;
    }
    else if (!CheckIO(io))
        return;
    else
        WaitIO(io);
    poll->tr_time.tv_secs = 0;
    poll->tr_time.tv_micro = 1000;
    SendIO(io);
}

/* As m68k_gil_try_hold, but a busy lock is waited for in its FIFO queue, so
   the owner's next m68k_gil_yield hands it over, until the request `until`
   completes or the owner waits for input. The caller has sent a UNIT_MICROHZ
   request `until` with a reply port that signals
   SIGB_M68KEMU on this task. TRUE when the lock is held. A grant that
   races the completion is handed on to the next waiter, as a release
   would: the bid either holds the lock or has left the queue, never both. */
BOOL m68k_gil_hold_until(struct M68KEmuContext *ctx, struct IORequest *until)
{
    struct M68KGil *gil = &ctx->gil;
    struct Task *me = FindTask(NULL);
    struct M68KGilWaiter waiter = { .task = me };
    struct timerequest poll = {0};
    BOOL late;

    gil_lock(gil);
    if (!gil->owner)
    {
        __atomic_store_n(&gil->owner, me, __ATOMIC_RELAXED);
        gil->depth = 1;
        gil_unlock(gil);
        return TRUE;
    }
    if (gil->owner == me || CheckIO(until))
    {
        gil_unlock(gil);
        return FALSE;
    }
    gil_enqueue(gil, &waiter);
    /* gil_give marks the grant under the guard; the deadline is read under
       it too, so the two cannot cross unseen */
    while (!(late = CheckIO(until) != NULL) && !waiter.granted)
    {
        /* input.device can preempt the sender in PutMsg before WaitIO. */
        if (gil->owner && gil_waiting_for_input(gil->owner))
            break;
        gil_unlock(gil);
        gil_input_poll(&poll, until);
        Wait(SIGF_M68KEMU);
        gil_lock(gil);
    }
    if (waiter.granted)
        gil->depth = 1;
    else
        gil_withdraw(gil, &waiter);
    gil_unlock(gil);
    timer_reap(&poll.tr_node, TRUE);
    if (!waiter.granted)
        return FALSE;
    if (late)
    {
        ctx->eng_yield_needed = FALSE;
        gil_give(gil);
        return FALSE;
    }
    return TRUE;
}

/* Between instructions, keep the current task through an Exec IRQ chain,
   or while it has forbidden task switching. */
void m68k_gil_yield(struct M68KEmuContext *ctx)
{
    BOOL queued;

    if (ctx->forbid || ctx->disable || m68k_chipset_irq_active_for(&ctx->chipset, FindTask(NULL)) ||
        ctx->gil.depth != 1)
        return;
    gil_lock(&ctx->gil);
    queued = ctx->gil.head != NULL;
    gil_unlock(&ctx->gil);
    if (!queued)
        return;
    m68k_gil_release_wait(ctx);
    m68k_gil_obtain(ctx);
}

/* ---------------------------------------------------------------------- */
/* native memory that stays with the program                              */

APTR m68k_gfx_own(struct M68KEmuContext *ctx, ULONG size)
{
    struct Node *n = AllocVec(sizeof(struct Node) + size, MEMF_CLEAR);

    if (!n)
        return NULL;
    AddTail(&ctx->gfx_owned, n);
    return n + 1;
}

/* an allocation made elsewhere that is to stay with the program */
APTR m68k_keep_forever(struct M68KEmuContext *ctx, APTR p)
{
    APTR *w = p ? m68k_gfx_own(ctx, sizeof(APTR)) : NULL;

    if (w)
    {
        *w = p;
        ((struct Node *)w - 1)->ln_Type = 1;    /* frees what it points to as well */
    }
    return p;
}

void m68k_gfx_disown(struct M68KEmuContext *ctx, APTR p)
{
    struct Node *n = (struct Node *)p - 1, *i;

    if (!p)
        return;
    ForeachNode(&ctx->gfx_owned, i)
        if (i == n)
        {
            Remove(n);
            FreeVec(n);
            return;
        }
}

/* ---------------------------------------------------------------------- */
/* the program's semaphores                                               */
/* struct SignalSemaphore in its memory: ss_Link 0, ss_NestCount 14,
   ss_WaitQueue 16, ss_MultipleLink 28, ss_Owner 40, ss_QueueCount 44;
   struct SemaphoreRequest: sr_Link 0, sr_Waiter 8. All of this runs under
   the program's lock, so the fields change as if in Forbid(). A waiter's
   sr_Waiter has bit 0 set for a shared request, and is cleared when the
   semaphore was handed to it. */

#define LN_TYPE       8
#define SS_NESTCOUNT  14
#define SS_WAITQUEUE  16
#define SS_OWNER      40
#define SS_QUEUECOUNT 44
#define SR_WAITER     8
#define SR_SIZE       12
#define SEM_SHADOW_BOBJ   31   /* SHADOW_BOBJ in m68kemu_boopsi.c: the shadow of a BOOPSI object */
#define SEM_SHADOW_BCLASS 32   /* SHADOW_BCLASS in m68kemu_boopsi.c: the shadow of a BOOPSI class */

static void list_addtail(struct M68KEmuContext *ctx, ULONG list, ULONG node);
static ULONG list_remhead(struct M68KEmuContext *ctx, ULONG list);

static WORD sem_count(struct M68KEmuContext *ctx, ULONG ss, ULONG off, WORD add)
{
    WORD v = (WORD)m68k_read16(ctx, ss + off) + add;
    m68k_write16(ctx, ss + off, (UWORD)v);
    return v;
}

static ULONG sem_me(struct M68KEmuContext *ctx)
{
    return m68k_process_of(ctx, FindTask(NULL));
}

/* the semaphore is handed to the requests at the head of the queue: one
   exclusive, or every shared one in a row */
static void sem_handover(struct M68KEmuContext *ctx, ULONG ss)
{
    ULONG head = m68k_read32(ctx, ss + SS_WAITQUEUE), req;
    WORD granted = 0;

    m68k_write32(ctx, ss + SS_OWNER, 0);
    if (!m68k_in_mem(ctx, head, SR_SIZE) || !m68k_read32(ctx, head))
    {
        m68k_write16(ctx, ss + SS_NESTCOUNT, 0);
        return;
    }
    while ((head = m68k_read32(ctx, ss + SS_WAITQUEUE)) && m68k_read32(ctx, head))
    {
        ULONG waiter = m68k_read32(ctx, head + SR_WAITER);
        BOOL shared = (waiter & 1) != 0;
        struct Task *t;

        if (granted && !shared)
            break;
        req = list_remhead(ctx, ss + SS_WAITQUEUE);
        if (!shared)
            m68k_write32(ctx, ss + SS_OWNER, waiter);
        m68k_write32(ctx, req + SR_WAITER, 0);
        granted++;
        if ((t = (struct Task *)shadow_lookup(ctx, waiter & ~1UL)))
            Signal(t, SIGF_M68KEMU);
        if (!shared)
            break;
    }
    m68k_write16(ctx, ss + SS_NESTCOUNT, (UWORD)granted);
}

static void sem_withdraw(struct M68KEmuContext *ctx, ULONG ss, ULONG req)
{
    ULONG next = m68k_read32(ctx, req);
    ULONG prev = m68k_read32(ctx, req + 4);

    m68k_write32(ctx, prev, next);
    m68k_write32(ctx, next + 4, prev);
    sem_count(ctx, ss, SS_QUEUECOUNT, -1);
}

/* queue a request and wait, letting the program's other tasks run */
static BOOL sem_wait(struct M68KEmuContext *ctx, ULONG ss, BOOL shared)
{
    ULONG req = M68KEmu_HeapAlloc(ctx, SR_SIZE, MEMF_CLEAR);
    BOOL acquired;

    if (!req)
        return TRUE;
    m68k_write32(ctx, req + SR_WAITER, sem_me(ctx) | (shared ? 1 : 0));
    list_addtail(ctx, ss + SS_WAITQUEUE, req);
    while (m68k_read32(ctx, req + SR_WAITER) && !m68k_task_removed(ctx))
    {
        m68k_gil_release_wait(ctx);
        /* A timer reply can share this wake bit. The field is the grant. */
        Wait(SIGF_M68KEMU);
        m68k_gil_obtain(ctx);
    }
    acquired = !m68k_read32(ctx, req + SR_WAITER);
    if (!acquired)
        sem_withdraw(ctx, ss, req);
    else if (m68k_task_removed(ctx))
    {
        /* A grant raced the stop, and was never returned to the program. */
        sem_count(ctx, ss, SS_QUEUECOUNT, -1);
        if (sem_count(ctx, ss, SS_NESTCOUNT, -1) == 0)
            sem_handover(ctx, ss);
        acquired = FALSE;
    }
    M68KEmu_HeapFree(ctx, req, SR_SIZE);
    return acquired;
}

/* the address of a BOOPSI object or class the program holds: the shadow
   m68k_to_host_or_shadow uses for it (the first one) is that object's or
   class's, whose 68k side is the program's memory, never a semaphore */
static BOOL sem_at_boopsi(struct M68KEmuContext *ctx, ULONG ss)
{
    for (UWORD i = 0; i < ctx->num_shadows; i++)
        if (ctx->shadow_map[i].m68k_addr == ss)
            return ctx->shadow_map[i].type == SEM_SHADOW_BOBJ || ctx->shadow_map[i].type == SEM_SHADOW_BCLASS;
    return FALSE;
}

/* a native semaphore the program found: the lock is let go while it waits.
   A BOOPSI object's or class's address is not one: a 68k class whose
   instance data starts at the object itself (offset 0 on rootclass) keeps
   its semaphore there, in the program's memory, where InitSemaphore put it. */
static BOOL sem_native(struct M68KEmuContext *ctx, ULONG ss, struct SignalSemaphore **out)
{
    if (m68k_in_mem(ctx, ss, 46) && (!shadow_lookup(ctx, ss) || sem_at_boopsi(ctx, ss)))
        return FALSE;
    *out = (struct SignalSemaphore *)m68k_to_host_or_shadow(ctx, ss);
    return TRUE;
}

void m68k_sem_init(struct M68KEmuContext *ctx, ULONG ss)
{
    if (!m68k_in_mem(ctx, ss, 46))
        return;
    ctx->mem[ss + LN_TYPE] = NT_SIGNALSEM;
    m68k_write16(ctx, ss + SS_NESTCOUNT, 0);
    m68k_write32(ctx, ss + SS_WAITQUEUE, ss + SS_WAITQUEUE + 4);
    m68k_write32(ctx, ss + SS_WAITQUEUE + 4, 0);
    m68k_write32(ctx, ss + SS_WAITQUEUE + 8, ss + SS_WAITQUEUE);
    m68k_write32(ctx, ss + SS_OWNER, 0);
    m68k_write16(ctx, ss + SS_QUEUECOUNT, (UWORD)-1);
}

/* ObtainSemaphore / ObtainSemaphoreShared; attempt: TRUE to give up instead of waiting */
BOOL m68k_sem_obtain(struct M68KEmuContext *ctx, ULONG ss, BOOL shared, BOOL attempt)
{
    struct SignalSemaphore *nss;
    ULONG me, owner, head;
    BOOL free, queued;

    if (sem_native(ctx, ss, &nss))
    {
        if (!nss)
            return FALSE;
        if (attempt)
            return shared ? AttemptSemaphoreShared(nss) : AttemptSemaphore(nss);
        m68k_gil_release(ctx);
        if (shared) ObtainSemaphoreShared(nss); else ObtainSemaphore(nss);
        m68k_gil_obtain(ctx);
        if (m68k_task_removed(ctx))
        {
            ReleaseSemaphore(nss);
            return FALSE;
        }
        return TRUE;
    }
    me = sem_me(ctx);
    owner = m68k_read32(ctx, ss + SS_OWNER);
    head = m68k_read32(ctx, ss + SS_WAITQUEUE);
    free = (WORD)m68k_read16(ctx, ss + SS_QUEUECOUNT) < 0;
    queued = m68k_in_mem(ctx, head, SR_SIZE) && m68k_read32(ctx, head) != 0;
    if (free || owner == me || (shared && !owner && !queued))
    {
        sem_count(ctx, ss, SS_QUEUECOUNT, 1);
        sem_count(ctx, ss, SS_NESTCOUNT, 1);
        if (free)
            m68k_write32(ctx, ss + SS_OWNER, shared ? 0 : me);
        return TRUE;
    }
    if (attempt)
        return FALSE;
    sem_count(ctx, ss, SS_QUEUECOUNT, 1);
    return sem_wait(ctx, ss, shared);
}

void m68k_sem_release(struct M68KEmuContext *ctx, ULONG ss)
{
    struct SignalSemaphore *nss;

    if (sem_native(ctx, ss, &nss))
    {
        if (nss)
            ReleaseSemaphore(nss);
        return;
    }
    if ((WORD)m68k_read16(ctx, ss + SS_QUEUECOUNT) < 0)
        return;
    sem_count(ctx, ss, SS_QUEUECOUNT, -1);
    if (sem_count(ctx, ss, SS_NESTCOUNT, -1) > 0)
        return;
    sem_handover(ctx, ss);
}

/* ObtainSemaphoreList / ReleaseSemaphoreList: the semaphores on a list of
   the program's, one after the other */
void m68k_sem_list(struct M68KEmuContext *ctx, ULONG list, BOOL obtain)
{
    ULONG n, guard = 0;

    if (!m68k_in_mem(ctx, list, 12))
        return;
    for (n = m68k_read32(ctx, list);
         (!obtain || !m68k_task_removed(ctx)) && m68k_in_mem(ctx, n, 46) &&
         m68k_read32(ctx, n) && guard++ < 1024; n = m68k_read32(ctx, n))
        if (obtain)
            m68k_sem_obtain(ctx, n, FALSE, FALSE);
        else
            m68k_sem_release(ctx, n);
}

/* ---------------------------------------------------------------------- */
/* exec lists in the program's memory                                     */
/* struct List: lh_Head 0, lh_Tail 4, lh_TailPred 8; struct MsgPort:
   mp_Flags 14, mp_SigBit 15, mp_SigTask 16, mp_MsgList 20 */

#define MP_FLAGS   14
#define MP_SIGBIT  15
#define MP_SIGTASK 16
#define MP_LIST    20
#define MN_REPLY   14

static void list_addtail(struct M68KEmuContext *ctx, ULONG list, ULONG node)
{
    ULONG pred = m68k_read32(ctx, list + 8);

    m68k_write32(ctx, node, list + 4);
    m68k_write32(ctx, node + 4, pred);
    m68k_write32(ctx, pred, node);
    m68k_write32(ctx, list + 8, node);
}

static ULONG list_remhead(struct M68KEmuContext *ctx, ULONG list)
{
    ULONG head = m68k_read32(ctx, list), succ;

    if (!m68k_in_mem(ctx, head, 8) || !(succ = m68k_read32(ctx, head)))
        return 0;
    m68k_write32(ctx, list, succ);
    m68k_write32(ctx, succ + 4, list);
    return head;
}

/* a port in the program's memory: one without a native port behind it */
BOOL m68k_port_is_68k(struct M68KEmuContext *ctx, ULONG mport)
{
    return m68k_in_mem(ctx, mport, 34) && !shadow_lookup(ctx, mport);
}

ULONG m68k_port_getmsg(struct M68KEmuContext *ctx, ULONG mport)
{
    return list_remhead(ctx, mport + MP_LIST);
}

/* WaitPort on a port in the program's memory */
ULONG m68k_port_wait(struct M68KEmuContext *ctx, ULONG mport)
{
    while (!ctx->faulted && !m68k_task_removed(ctx))
    {
        ULONG head = m68k_read32(ctx, mport + MP_LIST);
        if (head && m68k_read32(ctx, head))
            return head;
        UBYTE bit = ctx->mem[mport + MP_SIGBIT];
        m68k_wait_sigs(ctx, 1UL << (bit & 31));
    }
    return 0;
}

/* ---------------------------------------------------------------------- */
/* sending                                                                */

static const char carrier_name[] = "m68kemu carrier";

struct M68KCarrier
{
    struct Message msg;
    ULONG mmsg;
    UBYTE type;
};

/* A WBStartup for a native program the program started from a seglist, as
   Workbench replacements start the WBStartup drawer and icons: the native
   program reads it, and replies to the twin of the program's reply port.
   m68k struct WBStartup: sm_Process 20, sm_Segment 24, sm_NumArgs 28,
   sm_ToolWindow 32, sm_ArgList 36; struct WBArg: wa_Lock 0, wa_Name 4 */
static const char wbcarrier_name[] = "m68kemu wbstartup";

struct M68KWBCarrier
{
    struct WBStartup wbs;
    ULONG mmsg;
    UBYTE type;
    struct WBArg args[];
};

static BOOL deliver_wbstartup(struct M68KEmuContext *ctx, struct MsgPort *port, ULONG mmsg)
{
    struct M68KWBCarrier *c;
    struct MsgPort *reply = NULL;
    ULONG nargs, margs, i, mreply;
    BOOL own = FALSE;
    int k;

    for (k = 0; k < 8; k++)
        if (ctx->native_procs[k] && &((struct Process *)ctx->native_procs[k])->pr_MsgPort == port)
            break;
    if (k == 8 || !m68k_in_mem(ctx, mmsg, 40))
        return FALSE;
    nargs = m68k_read32(ctx, mmsg + 28);
    margs = m68k_read32(ctx, mmsg + 36);
    if (nargs > 64 || (nargs && !m68k_in_mem(ctx, margs, nargs * 8)))
        nargs = 0;
    if (!(c = AllocVec(sizeof(*c) + nargs * sizeof(struct WBArg), MEMF_PUBLIC | MEMF_CLEAR)))
        return FALSE;
    if ((mreply = m68k_read32(ctx, mmsg + MN_REPLY)))
    {
        reply = m68k_port_twin(ctx, mreply, &own);
        m68k_port_twin_pin(ctx, reply);
    }
    c->wbs.sm_Message.mn_Node.ln_Type = NT_MESSAGE;
    c->wbs.sm_Message.mn_Node.ln_Name = (STRPTR)wbcarrier_name;
    c->wbs.sm_Message.mn_Length = sizeof(struct WBStartup);
    c->wbs.sm_Message.mn_ReplyPort = reply;
    c->wbs.sm_Process = port;
    c->wbs.sm_Segment = m68k_bptr_in(ctx, m68k_read32(ctx, mmsg + 24));
    c->wbs.sm_NumArgs = nargs;
    c->wbs.sm_ToolWindow = m68k_read32(ctx, mmsg + 32) ? (char *)m68k_to_host(ctx, m68k_read32(ctx, mmsg + 32)) : NULL;
    c->wbs.sm_ArgList = nargs ? c->args : NULL;
    for (i = 0; i < nargs; i++)
    {
        ULONG name = m68k_read32(ctx, margs + i * 8 + 4);
        c->args[i].wa_Lock = m68k_bptr_in(ctx, m68k_read32(ctx, margs + i * 8));
        c->args[i].wa_Name = name ? (STRPTR)m68k_to_host(ctx, name) : NULL;
    }
    c->mmsg = mmsg;
    c->type = NT_REPLYMSG;
    ctx->native_procs[k] = NULL;
    PutMsg(port, &c->wbs.sm_Message);
    return TRUE;
}

static BOOL deliver_carrier(struct MsgPort *port, ULONG mmsg, UBYTE type, ULONG flags)
{
    struct M68KCarrier *c = AllocVec(sizeof(*c), MEMF_PUBLIC | MEMF_CLEAR | flags);

    if (!c)
        return FALSE;
    c->msg.mn_Node.ln_Name = (STRPTR)carrier_name;
    c->msg.mn_Length = sizeof(*c);
    c->mmsg = mmsg;
    c->type = type;
    PutMsg(port, &c->msg);
    return TRUE;
}

void m68k_deliver(struct M68KEmuContext *ctx, ULONG mport, ULONG mmsg, UBYTE type)
{
    struct MsgPort *port;

    if (!m68k_in_mem(ctx, mmsg, 20))
        return;
    ctx->mem[mmsg + LN_TYPE] = type;
    if ((port = (struct MsgPort *)shadow_lookup(ctx, mport)))
    {
        if (type != NT_MESSAGE || !deliver_wbstartup(ctx, port, mmsg))
            deliver_carrier(port, mmsg, type, 0);
        return;
    }
    if (!m68k_in_mem(ctx, mport, 34))
        return;
    list_addtail(ctx, mport + MP_LIST, mmsg);
    if ((ctx->mem[mport + MP_FLAGS] & PF_ACTION) == PA_SIGNAL)
    {
        struct Task *t = (struct Task *)shadow_lookup(ctx, m68k_read32(ctx, mport + MP_SIGTASK));
        if (t)
            Signal(t, 1UL << (ctx->mem[mport + MP_SIGBIT] & 31));
    }
}

static BOOL fh_reply_port_valid(struct M68KEmuContext *ctx, ULONG port, ULONG msg)
{
    ULONG pred;

    if (m68k_fh_port(ctx, port) || (port & 1) ||
        !m68k_in_mem(ctx, port, M68K_SIZEOF_MSGPORT) ||
        m68k_guest_write_guarded(ctx, port, M68K_SIZEOF_MSGPORT))
        return FALSE;
    /* a port of the program's that served as a device reply port */
    if (m68k_port_has_twin(ctx, port))
        return TRUE;
    for (UWORD i = 0; i < ctx->num_shadows; i++)
        if (ctx->shadow_map[i].m68k_addr == port)
        {
            const struct M68KStructLayout *layout = shadow_find_layout("MsgPort");
            struct MsgPort *native = ctx->shadow_map[i].native_ptr;

            if (!native ||
                (ctx->shadow_map[i].type != 4 &&    /* Intuition UserPort */
                 (!layout || ctx->shadow_map[i].type != layout->shadow_type)))
                return FALSE;
            /* A native port that would signal a task outside the program,
               such as a handler's pr_MsgPort reached through
               GetDeviceProc(), is not a reply port of the program: that task
               would take the carrier for one of its own messages (dopacket()
               in rom/dos/dopkt.c takes the first message on the port as its
               reply). A task of the program is one the bridge runs it on
               (m68k_ts_find()), a child process only while it runs. A port
               that signals no task (no mp_SigTask, PA_IGNORE, PA_SOFTINT) is
               accepted, as before. */
            if ((native->mp_Flags & PF_ACTION) == PA_SIGNAL && native->mp_SigTask &&
                !m68k_ts_find(ctx, native->mp_SigTask))
            {
                m68k_log(ctx, "%s: a port that signals a task outside the program cannot take the reply to a file packet",
                         ctx->program_name[0] ? ctx->program_name : "68k program");
                return FALSE;
            }
            return TRUE;
        }
    pred = m68k_read32(ctx, port + MP_LIST + 8);
    return pred != msg && !(pred & 1) && m68k_in_mem(ctx, pred, 4) &&
           m68k_write_allowed(ctx, pred) &&
        m68k_read32(ctx, pred) == port + MP_LIST + 4;
}

/* The caller owns the packet, buffer and reply port until it receives the
   message again. Native I/O completes on this task, with the other 68k
   tasks free to run meanwhile. */
BOOL m68k_fh_putmsg(struct M68KEmuContext *ctx, ULONG port, ULONG msg)
{
    struct M68KFileHandle *file = m68k_fh_port(ctx, port);
    ULONG packet, reply, token, arg2;
    LONG action, arg3, res1 = -1, res2;
    BOOL transfer;

    if (!file)
        return FALSE;
    if ((msg & 1) || !m68k_in_mem(ctx, msg, M68K_SIZEOF_MESSAGE) ||
        m68k_guest_write_guarded(ctx, msg, M68K_SIZEOF_MESSAGE))
        return TRUE;
    packet = m68k_read32(ctx, msg + 10);   /* mn_Node.ln_Name */
    if ((packet & 1) || !m68k_in_mem(ctx, packet, M68K_SIZEOF_DOSPACKET) ||
        m68k_guest_write_guarded(ctx, packet, M68K_SIZEOF_DOSPACKET) ||
        (packet < msg + M68K_SIZEOF_MESSAGE && msg < packet + M68K_SIZEOF_DOSPACKET) ||
        m68k_read32(ctx, packet + M68K_DP_LINK) != msg)
        return TRUE;
    reply = m68k_read32(ctx, packet + M68K_DP_PORT);
    if (!fh_reply_port_valid(ctx, reply, msg))
        return TRUE;

    action = (LONG)m68k_read32(ctx, packet + M68K_DP_TYPE);
    token = m68k_read32(ctx, packet + M68K_DP_ARG1);
    arg2 = m68k_read32(ctx, packet + M68K_DP_ARG2);
    arg3 = (LONG)m68k_read32(ctx, packet + M68K_DP_ARG3);
    transfer = action == ACTION_READ || action == ACTION_WRITE;

    if (!transfer && action != ACTION_SEEK && action != ACTION_SET_FILE_SIZE)
    {
        res1 = DOSFALSE;
        res2 = ERROR_ACTION_NOT_KNOWN;
    }
    else if (!file->native || file->token != token)
        res2 = ERROR_INVALID_LOCK;
    else if (file->busy)
        res2 = ERROR_OBJECT_IN_USE;
    else if (transfer && (arg3 < 0 ||
             (arg3 && (!m68k_in_mem(ctx, arg2, arg3) ||
                       (action == ACTION_READ && m68k_guest_write_guarded(ctx, arg2, arg3))))))
        res2 = ERROR_BAD_NUMBER;
    else if (transfer && !arg3)
        res1 = res2 = 0;
    else
    {
        LONG saved_err = IoErr();
        BPTR native = file->native;

        file->busy = TRUE;
        m68k_gil_release(ctx);
        SetIoErr(0);
        switch (action)
        {
        case ACTION_READ:  res1 = Read(native, ctx->mem + arg2, arg3); break;
        case ACTION_WRITE: res1 = Write(native, ctx->mem + arg2, arg3); break;
        case ACTION_SEEK:  res1 = Seek(native, (LONG)arg2, arg3); break;
        case ACTION_SET_FILE_SIZE:
            res1 = SetFileSize(native, (LONG)arg2, arg3);
            break;
        }
        res2 = IoErr();
        SetIoErr(saved_err);
        m68k_gil_obtain(ctx);
        file->busy = FALSE;
    }
    m68k_write32(ctx, packet + M68K_DP_RES1, (ULONG)res1);
    m68k_write32(ctx, packet + M68K_DP_RES2, (ULONG)res2);
    m68k_write32(ctx, packet + M68K_DP_PORT, port);
    if (fh_reply_port_valid(ctx, reply, msg))
        m68k_deliver(ctx, reply, msg, NT_REPLYMSG);
    return TRUE;
}

/* The spans have already been checked for address wrap. */
static BOOL sendpkt_overlap(ULONG a, ULONG asize, ULONG b, ULONG bsize)
{
    return a < b + bsize && b < a + asize;
}

/* A packet, message or port of the program's own lies above the vectors
   and library bases, and outside the ranges kept for the emulated chipset
   and ROM. */
static BOOL sendpkt_span_valid(struct M68KEmuContext *ctx, ULONG addr, ULONG size)
{
    return !(addr & 1) && addr >= M68KEMU_HEAP_BASE && m68k_in_mem(ctx, addr, size) &&
        !sendpkt_overlap(addr, size, M68KEMU_CIA_BASE, M68KEMU_CIA_END - M68KEMU_CIA_BASE) &&
        !sendpkt_overlap(addr, size, M68KEMU_CUSTOM_BASE, M68KEMU_CUSTOM_END - M68KEMU_CUSTOM_BASE) &&
        !sendpkt_overlap(addr, size, M68KEMU_ROM_BASE, M68KEMU_ROM_SIZE);
}

/* A port that may take this message: the ones fh_reply_port_valid()
   accepts as the reply port of a FileHandle packet. A copy of a native
   port takes the message in a carrier, so its 68k bytes are not written.
   On a port in program memory the message is linked in through the
   queue's tail predecessor, which must be the empty-list sentinel or a
   node outside the packet, the message and both ports. */
static BOOL sendpkt_queue_valid(struct M68KEmuContext *ctx, ULONG port, ULONG other,
                               ULONG packet, ULONG msg)
{
    ULONG list = port + MP_LIST;
    ULONG pred;

    if (!fh_reply_port_valid(ctx, port, msg))
        return FALSE;
    if (shadow_lookup(ctx, port))
        return TRUE;
    pred = m68k_read32(ctx, list + 8);
    return sendpkt_span_valid(ctx, pred, 4) &&
        (pred == list ||
         (!sendpkt_overlap(pred, 4, port, M68K_SIZEOF_MSGPORT) &&
          !sendpkt_overlap(pred, 4, other, M68K_SIZEOF_MSGPORT) &&
          !sendpkt_overlap(pred, 4, packet, M68K_SIZEOF_DOSPACKET) &&
          !sendpkt_overlap(pred, 4, msg, M68K_SIZEOF_MESSAGE)));
}

/* a copy of a native port that is the program's own: one it made with
   CreateMsgPort(), or the twin of a port in its memory */
static BOOL sendpkt_port_owned(struct M68KEmuContext *ctx, ULONG port, struct MsgPort *native)
{
    if (m68k_port_has_twin(ctx, port))
        return TRUE;
    for (UWORD i = 0; i < ctx->num_owned_ports; i++)
        if (ctx->owned_ports[i] == native)
            return TRUE;
    return FALSE;
}

/* Match Signal's task and private-bit restrictions before touching a queue. */
static BOOL input_port_signal(struct M68KEmuContext *ctx, struct Task *task, UBYTE bit)
{
    return bit < 32 && bit != SIGB_M68KEMU && task && m68k_ts_find(ctx, task);
}

BOOL m68k_input_putmsg(struct M68KEmuContext *ctx, ULONG port, ULONG msg)
{
    if (!sendpkt_span_valid(ctx, msg, M68K_SIZEOF_MESSAGE) || shadow_lookup(ctx, msg) ||
        !sendpkt_span_valid(ctx, port, M68K_SIZEOF_MSGPORT) || m68k_fh_port(ctx, port) ||
        sendpkt_overlap(msg, M68K_SIZEOF_MESSAGE, port, M68K_SIZEOF_MSGPORT))
        return FALSE;

    struct MsgPort *native = shadow_lookup(ctx, port);
    if (native)
    {
        if (!sendpkt_port_owned(ctx, port, native) || (native->mp_Flags & PF_ACTION) != PA_SIGNAL ||
            !input_port_signal(ctx, native->mp_SigTask, native->mp_SigBit) ||
            !deliver_carrier(native, msg, NT_MESSAGE, MEMF_NO_EXPUNGE))
            return FALSE;
        ctx->mem[msg + LN_TYPE] = NT_MESSAGE;
        return TRUE;
    }

    struct Task *task = shadow_lookup(ctx, m68k_read32(ctx, port + MP_SIGTASK));
    UBYTE bit = ctx->mem[port + MP_SIGBIT];
    ULONG list = port + MP_LIST, pred = m68k_read32(ctx, list + 8);

    if ((ctx->mem[port + MP_FLAGS] & PF_ACTION) != PA_SIGNAL ||
        !input_port_signal(ctx, task, bit) || !sendpkt_span_valid(ctx, pred, 4) ||
        sendpkt_overlap(pred, 4, msg, M68K_SIZEOF_MESSAGE) ||
        (pred != list && sendpkt_overlap(pred, 4, port, M68K_SIZEOF_MSGPORT)) ||
        m68k_read32(ctx, pred) != list + 4)
        return FALSE;
    ctx->mem[msg + LN_TYPE] = NT_MESSAGE;
    list_addtail(ctx, list, msg);
    Signal(task, 1UL << bit);
    return TRUE;
}

/* SendPkt() of a packet in program memory. Everything read from the
   program is checked before the packet is touched; on a refusal FALSE
   comes back and nothing has been written. Otherwise the packet is
   prepared as internal_SendPkt() prepares it (dp_Port and mn_ReplyPort
   name the reply port) and goes on as PutMsg() of its message would.

   The reply port may be any port fh_reply_port_valid() accepts: one in
   program memory, one with a native twin, or the copy of a CreateMsgPort()
   port or of an Intuition UserPort. A process's pr_MsgPort is refused as
   reply port and as destination: WaitPkt() on it would take the carrier
   and hand the program the carrier's name as its DosPacket. The
   destination may be the port of a FileHandle the bridge made, a port in
   program memory, or a copy of a native port that is the program's own
   (sendpkt_port_owned()). Any other native port is refused: a DOS
   handler would not understand a carrier.

   Native SendPkt() returns at once and the handler answers later. A
   packet for a bridged FileHandle is instead served on the caller, as
   m68k_fh_putmsg() serves PutMsg(), and its reply is queued before
   SendPkt() returns: a read from a console blocks the caller until a line
   is typed. The program's other tasks run meanwhile. A packet one of them
   sends for the same FileHandle while that I/O is in progress is answered
   at once with ERROR_OBJECT_IN_USE, where a handler would queue it. */
BOOL m68k_sendpkt_program(struct M68KEmuContext *ctx, ULONG packet, ULONG port, ULONG reply)
{
    struct MsgPort *native_port;
    ULONG msg;

    if (!sendpkt_span_valid(ctx, packet, M68K_SIZEOF_DOSPACKET))
        return FALSE;
    msg = m68k_read32(ctx, packet + M68K_DP_LINK);
    /* internal_SendPkt() neither sets nor checks mn_Node.ln_Name; the
       bridge requires it to name the packet, as m68k_fh_putmsg() finds the
       packet through it. */
    if (!sendpkt_span_valid(ctx, msg, M68K_SIZEOF_MESSAGE) || shadow_lookup(ctx, msg) ||
        sendpkt_overlap(packet, M68K_SIZEOF_DOSPACKET, msg, M68K_SIZEOF_MESSAGE) ||
        m68k_read32(ctx, msg + 10) != packet)
        return FALSE;
    if (!sendpkt_span_valid(ctx, port, M68K_SIZEOF_MSGPORT) ||
        !sendpkt_span_valid(ctx, reply, M68K_SIZEOF_MSGPORT) ||
        sendpkt_overlap(packet, M68K_SIZEOF_DOSPACKET, port, M68K_SIZEOF_MSGPORT) ||
        sendpkt_overlap(packet, M68K_SIZEOF_DOSPACKET, reply, M68K_SIZEOF_MSGPORT) ||
        sendpkt_overlap(msg, M68K_SIZEOF_MESSAGE, port, M68K_SIZEOF_MSGPORT) ||
        sendpkt_overlap(msg, M68K_SIZEOF_MESSAGE, reply, M68K_SIZEOF_MSGPORT) ||
        (port != reply && sendpkt_overlap(port, M68K_SIZEOF_MSGPORT, reply, M68K_SIZEOF_MSGPORT)))
        return FALSE;
    if (msgport_is_embedded_proc_port(ctx, port) || msgport_is_embedded_proc_port(ctx, reply))
        return FALSE;
    native_port = (struct MsgPort *)shadow_lookup(ctx, port);
    if ((native_port && !sendpkt_port_owned(ctx, port, native_port)) ||
        !sendpkt_queue_valid(ctx, reply, port, packet, msg) ||
        (!m68k_fh_port(ctx, port) && !sendpkt_queue_valid(ctx, port, reply, packet, msg)))
        return FALSE;

    m68k_write32(ctx, packet + M68K_DP_PORT, reply);
    m68k_write32(ctx, msg + MN_REPLY, reply);
    if (!m68k_fh_putmsg(ctx, port, msg))
        m68k_deliver(ctx, port, msg, NT_MESSAGE);
    return TRUE;
}

/* a native message from a native port: the program's own, if it came in a carrier */
ULONG m68k_msg_from_native(struct M68KEmuContext *ctx, struct Message *m)
{
    struct M68KCarrier *c = (struct M68KCarrier *)m;
    ULONG mmsg;

    if (m && (const char *)m->mn_Node.ln_Name == wbcarrier_name)
    {
        struct M68KWBCarrier *w = (struct M68KWBCarrier *)m;

        mmsg = w->mmsg;
        ctx->mem[mmsg + LN_TYPE] = NT_REPLYMSG;
        FreeVec(w);
        return mmsg;
    }
    if (!m || (const char *)m->mn_Node.ln_Name != carrier_name)
        return 0;
    mmsg = c->mmsg;
    ctx->mem[mmsg + LN_TYPE] = c->type;
    FreeVec(c);
    return mmsg;
}

/* Queue the Workbench startup message on the running process's pr_MsgPort
   right before the 68k execution loop starts, once host setup has no
   further DOS calls to make on this process. */
void m68k_wbstartup_queue(struct M68KEmuContext *ctx)
{
    if (ctx->wb_startup && !ctx->wb_queued)
    {
        struct Process *me = (struct Process *)FindTask(NULL);
        ctx->wb_queued = TRUE;
        PutMsg(&me->pr_MsgPort, ctx->wb_startup);
    }
}

/* Workbench started the program: the startup message RunHunk took from the
   process port, in the program's layout, locks and names in its memory */
ULONG m68k_wbstartup_in(struct M68KEmuContext *ctx, struct Message *msg)
{
    struct WBStartup *wbs = (struct WBStartup *)msg;
    const struct M68KStructLayout *layout = shadow_find_layout("WBStartup");
    ULONG m = 0, args = 0, size, pos, proc, i, nargs = wbs->sm_NumArgs;

    size = nargs * 8 + (wbs->sm_ToolWindow ? strlen(wbs->sm_ToolWindow) + 1 : 0);
    for (i = 0; i < nargs; i++)
        if (wbs->sm_ArgList[i].wa_Name)
            size += strlen(wbs->sm_ArgList[i].wa_Name) + 1;
    if (!layout || !(m = shadow_create(ctx, layout, wbs)) || (size && !(args = M68KEmu_HeapAlloc(ctx, size, 0))))
    {
        if (m)
            shadow_destroy(ctx, layout, m);
        ReplyMsg(msg);
        ctx->wb_startup = NULL;
        ctx->wb_queued = FALSE;
        return 0;
    }
    pos = args + nargs * 8;
    for (i = 0; i < nargs; i++)
    {
        STRPTR name = wbs->sm_ArgList[i].wa_Name;

        m68k_write32(ctx, args + i * 8, m68k_lock_borrowed(ctx, wbs->sm_ArgList[i].wa_Lock));   /* Workbench's, until its message goes back (wbstartup_forget) */
        m68k_write32(ctx, args + i * 8 + 4, name ? pos : 0);
        if (name)
        {
            strcpy((char *)ctx->mem + pos, name);
            pos += strlen(name) + 1;
        }
    }
    proc = m68k_process_of(ctx, FindTask(NULL));
    m68k_write32(ctx, m + 10, 0);                                   /* ln_Name */
    m68k_write32(ctx, m + 14, 0);                                   /* mn_ReplyPort */
    m68k_write32(ctx, m + 20, proc ? proc + M68K_PR_MSGPORT : 0);   /* sm_Process */
    m68k_write32(ctx, m + 24, m68k_bptr_out(ctx, wbs->sm_Segment));
    m68k_write32(ctx, m + 28, nargs);
    m68k_write32(ctx, m + 32, 0);
    if (wbs->sm_ToolWindow)
    {
        strcpy((char *)ctx->mem + pos, wbs->sm_ToolWindow);
        m68k_write32(ctx, m + 32, pos);
    }
    m68k_write32(ctx, m + 36, nargs ? args : 0);
    ctx->wb_queued = FALSE;
    ctx->wb_m68k = m;
    ctx->wb_args = args;
    ctx->wb_argsize = size;
    return m;
}

/* A process of the program (its main process or a child it started,
   until its end; never a native task that only ran the program's code)
   has b as its program directory, or as a current directory it holds
   itself: its first one, or the caller's when the program runs in the
   caller's process. A lock the program put in with CurrentDir() is held
   by the program's holds and goes with the last, unless native DOS took
   that hold (taken) */
static BOOL lock_used_by(struct M68KEmuContext *ctx, struct M68KTaskState *ts, BPTR b, BOOL taken)
{
    struct Process *pr = (struct Process *)ts->task;

    if (!ts->process || !pr || pr->pr_Task.tc_Node.ln_Type != NT_PROCESS)
        return FALSE;
    if (pr->pr_HomeDir == b)
        return TRUE;
    return pr->pr_CurrentDir == b &&
           (taken || ts->curdir_put != b || (&pr->pr_Task == ctx->curdir_caller_task && b == ctx->curdir_kept));
}

/* Native DOS still uses b, so a handle for it must stay valid when the
   program's holds on the same lock go: a handler can return one lock
   structure for all shared locks on an object (RAM: does). Users are a
   process of the program and the Workbench arguments the program was
   given and has not given back */
BOOL m68k_lock_in_use(struct M68KEmuContext *ctx, BPTR b, BOOL taken)
{
    struct M68KTaskState *ts;
    BOOL used = FALSE;

    if (b == BNULL)
        return FALSE;
    for (int i = 0; i < M68KEMU_MAX_TASKS && !used; i++)
        used = lock_used_by(ctx, &ctx->tasks[i], b, taken);
    if (!used && !IsListEmpty((struct List *)&ctx->more_tasks))
    {
        Forbid();
        ForeachNode(&ctx->more_tasks, ts)
            if (lock_used_by(ctx, ts, b, taken))
            {
                used = TRUE;
                break;
            }
        Permit();
    }
    if (!used && ctx->wb_startup && ctx->wb_m68k)
    {
        struct WBStartup *wbs = (struct WBStartup *)ctx->wb_startup;

        for (LONG i = 0; wbs->sm_ArgList && i < wbs->sm_NumArgs && !used; i++)
            used = wbs->sm_ArgList[i].wa_Lock == b;
    }
    return used;
}

/* A process of the program ends (a child, or the emulator's own
   process): DosEntry frees the program directory it has then and a current
   directory it frees (PRF_FREECURRDIR). A program directory the process put
   in from a value it did not own (foreign: its M68KTaskState's
   home_borrowed) is not the process's to free: it is taken out, so DosEntry
   frees nothing there, and its slot stays for its owner. Otherwise DosEntry
   frees a hold that is counted for nobody (one native DOS put in, a
   NP_CurrentDir or NP_HomeDir whose hold CreateNewProc took, a program
   directory SetProgramDir() took a hold for), unless the program put the
   current directory in with CurrentDir(): that hold is still counted in its
   handle and goes now. A borrowed or unmarked slot of a lock DosEntry frees
   goes; a slot the program owns for the same lock (a handler that shares
   one lock structure) is the program's and stays. Under the program's
   lock: children that outlive the program may run. */
void m68k_home_done(struct M68KEmuContext *ctx, BPTR foreign)
{
    struct Process *me = (struct Process *)FindTask(NULL);
    struct M68KTaskState *ts;

    if (!me || me->pr_Task.tc_Node.ln_Type != NT_PROCESS)
        return;
    m68k_gil_hold(ctx);
    /* the emulator's own process ends after its state went: slot 0 keeps it */
    ts = (APTR)me == ctx->emu_task ? &ctx->tasks[0] : m68k_ts_find(ctx, &me->pr_Task);
    if (ts)
        ts->process = FALSE;   /* DosEntry frees its directories next: they are not in use by it */
    if (me->pr_HomeDir && me->pr_HomeDir == foreign)
        SetProgramDir(BNULL);
    else
        m68k_lock_native_freed(ctx, me->pr_HomeDir);
    if ((me->pr_Flags & PRF_FREECURRDIR) && me->pr_CurrentDir && ts && me->pr_CurrentDir == ts->curdir_put)
    {
        if (!m68k_lock_take_owned(ctx, me->pr_CurrentDir))
            CurrentDir(BNULL);
    }
    else if (me->pr_Flags & PRF_FREECURRDIR)
        m68k_lock_native_freed(ctx, me->pr_CurrentDir);
    m68k_gil_unhold(ctx);
}

/* The main task's home_borrowed, read after M68KEmu_Execute()
   dropped its state: slot 0 is the main task's alone (m68k_ts() gives
   other tasks slots from 1), and m68k_ts_drop() clears only its task */
BPTR m68k_main_home_borrowed(struct M68KEmuContext *ctx)
{
    return ctx->tasks[0].home_borrowed;
}

/* The program runs in the caller's process (RunHunk without a
   stack): the program directory and current directory it starts with are
   the caller's. The caller keeps both valid, whatever the program exchanges,
   so SetProgramDir() and CurrentDir() never give them to the program as its
   own, and the caller's current directory is restored on exit. */
void m68k_home_caller_set(struct M68KEmuContext *ctx, BPTR homeDir)
{
    struct Process *me = (struct Process *)FindTask(NULL);
    BOOL is_proc = me && me->pr_Task.tc_Node.ln_Type == NT_PROCESS;

    ctx->home_kept = homeDir ? homeDir : (is_proc ? me->pr_HomeDir : BNULL);
    ctx->curdir_kept = is_proc ? me->pr_CurrentDir : BNULL;
    ctx->curdir_caller_task = is_proc ? &me->pr_Task : NULL;
}

/* The program ended in the caller's process. RunHunk frees homeDir,
   the one it put in, next: its slot goes (under the program's lock, for
   children that outlive the program), unless the program owns the same
   lock (a handler that shares one lock structure). A directory RunHunk
   did not put in is left as it is: its owner still holds it. Restore the
   caller's starting current directory if the program changed it, and free
   the program's own installed directory if it still holds an owned reference
   so it does not leak when the handle table ends. */
void m68k_home_caller_done(struct M68KEmuContext *ctx, BPTR homeDir)
{
    struct Process *me = (struct Process *)FindTask(NULL);

    m68k_gil_hold(ctx);
    if (homeDir)
        m68k_lock_native_freed(ctx, homeDir);
    if (ctx->curdir_caller_task && me && &me->pr_Task == ctx->curdir_caller_task &&
        me->pr_Task.tc_Node.ln_Type == NT_PROCESS && me->pr_CurrentDir != ctx->curdir_kept)
    {
        BPTR cur = me->pr_CurrentDir;
        BOOL free_cur = (cur != BNULL && cur == ctx->tasks[0].curdir_put &&
                         m68k_lock_take_owned(ctx, cur));
        CurrentDir(ctx->curdir_kept);
        if (free_cur)
            UnLock(cur);
    }
    ctx->home_kept = BNULL;
    ctx->curdir_kept = BNULL;
    ctx->curdir_caller_task = NULL;
    m68k_gil_unhold(ctx);
}

static void wbstartup_forget(struct M68KEmuContext *ctx)
{
    struct WBStartup *wbs = (struct WBStartup *)ctx->wb_startup;
    ULONG m = ctx->wb_m68k;

    /* The argument locks go back to Workbench with its message: from here
       m68k_lock_in_use() does not count them */
    ctx->wb_m68k = 0;
    if (wbs && wbs->sm_ArgList && m)
        for (LONG i = 0; i < wbs->sm_NumArgs; i++)
            m68k_lock_retire(ctx, wbs->sm_ArgList[i].wa_Lock);
    if (m)
        shadow_destroy(ctx, shadow_find_layout("WBStartup"), m);
    if (ctx->wb_args)
        M68KEmu_HeapFree(ctx, ctx->wb_args, ctx->wb_argsize);
    ctx->wb_startup = NULL;
    ctx->wb_queued = FALSE;
    ctx->wb_m68k = ctx->wb_args = ctx->wb_argsize = 0;
}

/* ReplyMsg of the startup message: Workbench gets its own message back */
BOOL m68k_wbstartup_reply(struct M68KEmuContext *ctx, ULONG mmsg)
{
    struct Message *msg = ctx->wb_startup;

    if (!msg || !ctx->wb_m68k || mmsg != ctx->wb_m68k)
        return FALSE;
    wbstartup_forget(ctx);
    ReplyMsg(msg);
    return TRUE;
}

/* the program ended with the startup message untaken or unreplied */
void m68k_wbstartup_done(struct M68KEmuContext *ctx)
{
    struct Message *msg;

    m68k_gil_hold(ctx);   /* hold the program's lock: children that outlive it may still run */
    if (!(msg = ctx->wb_startup))   /* read under it, so a child's reply meanwhile is not replied again */
    {
        m68k_gil_unhold(ctx);
        return;
    }
    if (ctx->wb_queued)
    {
        Forbid();
        Remove(&msg->mn_Node);
        Permit();
    }
    wbstartup_forget(ctx);
    m68k_gil_unhold(ctx);
    ReplyMsg(msg);
}

/* ReplyMsg of a message in the program's memory */
void m68k_reply(struct M68KEmuContext *ctx, ULONG mmsg)
{
    ULONG rp;

    if (!m68k_in_mem(ctx, mmsg, 20))
        return;
    if (ctx->trace_calls)
        bug("[m68kemu] ReplyMsg %08lx to port %08lx (%s)\n", (unsigned long)mmsg, (unsigned long)m68k_read32(ctx, mmsg + MN_REPLY),
            shadow_lookup(ctx, m68k_read32(ctx, mmsg + MN_REPLY)) ? "native" : "in memory");
    if ((rp = m68k_read32(ctx, mmsg + MN_REPLY)))
        m68k_deliver(ctx, rp, mmsg, NT_REPLYMSG);
    else
        ctx->mem[mmsg + LN_TYPE] = NT_FREEMSG;
}

/* ---------------------------------------------------------------------- */
/* the program's processes                                                */

struct M68KChild
{
    struct M68KEmuContext *ctx;
    struct M68KChild *next;     /* ctx->held_children while this child's own I/O is outstanding */
    ULONG hold_slots[2];        /* ctx->ioreqs[] bits keeping this child's storage alive */
    ULONG entry, stack, stacksize, exitcode, exitdata;
    ULONG copy;         /* a seglist copied for this child that it gives back at its end, or 0 */
    struct M68KGuestSeg seg;   /* a LoadSeg() copy it took with NP_FreeSeglist, given back at its end by its record */
    struct Task *parent;
    ULONG handler_port[2];              /* the creator's pair (M68KTaskState), which native copies with pr_ConsoleTask and pr_FileSystemTask */
    struct MsgPort *handler_native[2];
};

static void child_free_storage(struct M68KEmuContext *ctx,
                               struct M68KChild *ch, BOOL free_mem)
{
    if (free_mem)
    {
        if (ch->copy)
            M68KEmu_FreeHunks(ctx, ch->copy);
        M68KEmu_SegListFreeOwned(ctx, &ch->seg);
        M68KEmu_HeapFree(ctx, ch->stack, ch->stacksize);
    }
    else if (ch->seg.blocks)
    {
        FreeVec(ch->seg.blocks);
        UnLoadSeg(ch->seg.native);
    }
    FreeVec(ch);
}

void m68k_child_hold_clear(struct M68KEmuContext *ctx, ULONG slot)
{
    ULONG word = slot / 32;
    ULONG mask = ~(1UL << (slot & 31));
    struct M68KChild **link = &ctx->held_children;

    while (*link)
    {
        struct M68KChild *ch = *link;

        ch->hold_slots[word] &= mask;
        if (!ch->hold_slots[0] && !ch->hold_slots[1])
        {
            *link = ch->next;
            child_free_storage(ctx, ch, TRUE);
        }
        else
            link = &ch->next;
    }
}

void m68k_child_holds_cleanup(struct M68KEmuContext *ctx, BOOL free_mem)
{
    while (ctx->held_children)
    {
        struct M68KChild *ch = ctx->held_children;

        ctx->held_children = ch->next;
        child_free_storage(ctx, ch, free_mem);
    }
}

static LONG child_entry(void)
{
    struct Process *me = (struct Process *)FindTask(NULL);
    struct M68KChild *ch = (struct M68KChild *)me->pr_Task.tc_UserData;
    struct M68KEmuContext *ctx = ch->ctx;
    ULONG regs[15] = { 0 };
    ULONG mproc = 0;
    LONG rc = 0;

    m68k_gil_obtain(ctx);
    /* create_proc() cancelled this child: it has no m68k Process and the
       program was told that there is no child. Nothing of the program runs
       here then; the child only gives back what was made for it. */
    if (ch->entry)
    {
        struct M68KTaskState *ts = m68k_ts(ctx);

        ts->process = TRUE;
        for (int i = 0; i < 2; i++)
        {
            ts->handler_port[i] = ch->handler_port[i];
            ts->handler_native[i] = ch->handler_native[i];
        }
        mproc = m68k_process_of(ctx, &me->pr_Task);
        regs[14] = ctx->m68k_sysbase;              /* A6 */
        rc = (LONG)M68KEmu_RunTask(ctx, ch->entry, ch->stack + ch->stacksize, regs);
        if (ch->exitcode && !ctx->faulted)
        {
            regs[0] = rc;
            regs[1] = ch->exitdata;
            M68KEmu_RunTask(ctx, ch->exitcode, ch->stack + ch->stacksize, regs);
        }
    }
    m68k_input_task_end(ctx);
    ctx->num_children--;
    {
        struct M68KTaskState *ts = m68k_ts_find(ctx, FindTask(NULL));

        m68k_home_done(ctx, ts ? ts->home_borrowed : BNULL);   /* DosEntry frees this child's pr_HomeDir (and pr_CurrentDir) next */
    }
    {
        struct M68KHoldWaiter hw = { ctx->hold_exiting, &me->pr_Task };
        struct M68KHoldWaiter **hw_link;

        m68k_set_child_stack(ctx, mproc, &me->pr_Task, 0, 0);
        ctx->hold_exiting = &hw;
        m68k_ts_drop(ctx);
        for (hw_link = &ctx->hold_exiting; *hw_link; hw_link = &(*hw_link)->next)
            if (*hw_link == &hw)
            {
                *hw_link = hw.next;
                break;
            }
    }
    /* Hold this child's code, owned seglist and stack only while requests
       it left outstanding can still use them. */
    if (m68k_devices_take_hold(ctx, &me->pr_Task, ch->hold_slots))
    {
        ch->next = ctx->held_children;
        ctx->held_children = ch;
        ch = NULL;
    }
    else
    {
        if (ch->copy)
            M68KEmu_FreeHunks(ctx, ch->copy);
        M68KEmu_SegListFreeOwned(ctx, &ch->seg);
        M68KEmu_HeapFree(ctx, ch->stack, ch->stacksize);
    }
    m68k_gil_release(ctx);
    if (ch)
        FreeVec(ch);
    m68k_context_release(ctx);
    return rc;
}

/* a native program the program started ended: its slot and its hold go */
void m68k_native_proc_exit(IPTR rc, IPTR data)
{
    struct M68KEmuContext *ctx = (struct M68KEmuContext *)data;
    struct Task *me = FindTask(NULL);

    (void)rc;
    for (int k = 0; k < 8; k++)
        if (ctx->native_procs[k] == me)
            ctx->native_procs[k] = NULL;
    m68k_context_release(ctx);
}

static char *proc_name(struct M68KEmuContext *ctx, ULONG data)
{
    ULONG len;
    char *name;

    if (!m68k_in_mem(ctx, data, 1))
        return NULL;
    len = strnlen((char *)ctx->mem + data, ctx->mem_size - data);
    if ((name = AllocVec(len + 1, MEMF_ANY)))
    {
        memcpy(name, ctx->mem + data, len);
        name[len] = 0;
    }
    return name;
}

/* shadow_remove() takes the first entry with a guest address: only when
   that is the entry meant, by its native pointer and its type */
static void m68k_forget_entry(struct M68KEmuContext *ctx, ULONG addr, void *native,
                              UWORD type, BOOL saved_addr_only)
{
    for (UWORD i = 0; i < ctx->num_shadows; i++)
        if (ctx->shadow_map[i].m68k_addr == addr)
        {
            if (ctx->shadow_map[i].native_ptr == native && ctx->shadow_map[i].type == type)
            {
                if (saved_addr_only)
                    ctx->shadow_map[i].saved_addr_only = TRUE;
                else
                    shadow_remove(ctx, addr);
            }
            return;
        }
}

/* A process just created has nothing in the registry yet. What is there
   for its native address was left by an ended process that had the same
   one: its Process and its port. Keep the first pair for saved 68k
   addresses only. Forget later pairs so native lookup finds the new
   process's own shadows. The ended structures stay in the program's memory. */
static void m68k_process_forget(struct M68KEmuContext *ctx, struct Task *task)
{
    BOOL reused = task == ctx->emu_task;

    if (!task || (reused && ctx->tasks[0].task))
        return;
    if (reused)
    {
        ctx->emu_task = NULL;
        ctx->main_task_reused = TRUE;
    }

    const struct M68KStructLayout *tl = shadow_find_layout("Task");
    const struct M68KStructLayout *pl = shadow_find_layout("MsgPort");

    for (UWORD i = 0; tl && i < ctx->num_shadows; i++)
    {
        if (ctx->shadow_map[i].saved_addr_only || ctx->shadow_map[i].native_ptr != task ||
            ctx->shadow_map[i].type != tl->shadow_type)
            continue;

        ULONG old = ctx->shadow_map[i].m68k_addr;
        if (!reused && (!pl || old == ctx->m68k_proc))
            return;
        if (pl)
            m68k_forget_entry(ctx, old + M68K_PR_MSGPORT,
                              &((struct Process *)task)->pr_MsgPort, pl->shadow_type, reused);
        m68k_forget_entry(ctx, old, task, tl->shadow_type, reused);
        return;
    }
}

/* A native child cannot be cancelled if projection fails. Keep the first
   Process as the result unless there is room for the fresh pair. The program
   lock keeps the registry and heap stable until the projection. */
static void m68k_native_process_forget(struct M68KEmuContext *ctx, struct Task *task)
{
    if (task == ctx->emu_task && !ctx->tasks[0].task)
    {
        if (ctx->num_shadows > M68KEMU_MAX_SHADOWS - 2)
            return;
        ULONG block = M68KEmu_HeapAlloc(ctx, M68K_SIZEOF_PROCESS, 0);
        if (!block)
            return;
        M68KEmu_HeapFree(ctx, block, M68K_SIZEOF_PROCESS);
    }
    m68k_process_forget(ctx, task);
}

struct M68KExecTask
{
    struct M68KEmuContext *ctx;
    ULONG task, entry, final, sp;
    BOOL stopped;                       /* read atomically by the unlocked I/O poller */
    BOOL entered, removal_safe, done;   /* under the program lock */
    ULONG removers;
    struct Task *native;               /* set on detachment until teardown */
    struct M68KExecTask *next;
};

static struct M68KExecTask *exec_task_record(struct M68KEmuContext *ctx, struct Task *task)
{
    struct M68KTaskState *ts;

    if (!task || task == ctx->emu_task || !task->tc_UserData)
        return NULL;
    ts = m68k_ts_find(ctx, task);
    if (ts && ts->exec_task)
        return (struct M68KExecTask *)task->tc_UserData;

    /* The CPU can still be running with the orphan state. */
    for (struct M68KExecTask *run = ctx->detached; run; run = run->next)
        if (run->native == task)
            return run;
    for (UWORD i = 0; i < ctx->num_shadows; i++)
        if (ctx->shadow_map[i].exec_task && ctx->shadow_map[i].native_ptr == task)
            return (struct M68KExecTask *)task->tc_UserData;
    return NULL;
}

/* The current runner owns this record until its entry wrapper tears it down. */
const BOOL *m68k_task_stop_flag(struct M68KEmuContext *ctx)
{
    struct M68KExecTask *run = exec_task_record(ctx, FindTask(NULL));

    if (run)
        return &run->stopped;
    return NULL;
}

/* Safe while holding the lock or in a wait the bridge can finish. */
void m68k_exec_wait_progress(struct M68KEmuContext *ctx, struct Task *task, BOOL safe)
{
    struct M68KExecTask *run = exec_task_record(ctx, task);

    if (run)
        run->removal_safe = safe;
}

struct M68KExecMemSpan
{
    ULONG addr;
    ULONG len;
};

static BOOL exec_mementry_push(struct M68KExecMemSpan **spans, ULONG *nspans, ULONG *cap,
                               struct M68KExecMemSpan *local_spans, ULONG max_spans,
                               ULONG addr, ULONG len)
{
    if (*nspans >= max_spans)
        return FALSE;
    if (*nspans == *cap)
    {
        ULONG next_cap = *cap * 2;
        struct M68KExecMemSpan *grown;

        if (next_cap > max_spans)
            next_cap = max_spans;
        grown = (struct M68KExecMemSpan *)AllocVec(next_cap * sizeof(**spans), MEMF_ANY);
        if (!grown)
            return FALSE;
        memcpy(grown, *spans, *nspans * sizeof(**spans));
        if (*spans != local_spans)
            FreeVec(*spans);
        *spans = grown;
        *cap = next_cap;
    }
    (*spans)[*nspans].addr = addr;
    (*spans)[*nspans].len = len;
    (*nspans)++;
    return TRUE;
}

/* Free validated tc_MemEntry spans for an exiting AddTask runner.
   Two-phase snapshot-then-free so the Task structure and stack (which
   typically live in tc_MemEntry) are never read after being freed, and
   host-verified exact heap lookup rejects forged counts, interior pointers,
   and non-heap blocks. Any structural list corruption or cycle (caught by
   the ln_Pred back-link check) aborts without freeing anything. On a
   structurally valid Exec List, an individual MemList that fails count or
   exact-allocation validation is skipped without discarding other valid
   MemLists; once EXEC_MEMENTRY_MAX_SPANS is reached, collection stops and
   the collected spans are still freed after the rest of the list validates. */
static void exec_task_free_mementry(struct M68KEmuContext *ctx, ULONG task_addr)
{
    enum {
        EXEC_MEMENTRY_MAX_LISTS = 64,
        EXEC_MEMENTRY_MAX_ENTRIES = 256,
        EXEC_MEMENTRY_MAX_SPANS = 512
    };
    struct M68KExecMemSpan local_spans[32];
    struct M68KExecMemSpan *spans = local_spans;
    ULONG cap = 32, nspans = 0, nlists = 0;
    ULONG list, head, tail, tail_addr, tailpred, prev, ml;
    BOOL valid_list = FALSE, span_capped = FALSE;

    if (!m68k_in_mem(ctx, task_addr, M68K_SIZEOF_TASK))
        return;
    list = task_addr + M68K_TC_MEMENTRY;
    head = m68k_read32(ctx, list + 0);
    tail = m68k_read32(ctx, list + 4);
    tailpred = m68k_read32(ctx, list + 8);
    tail_addr = list + 4;
    if (tail != 0 || !head || head == tail_addr)
        return;
    if (!tailpred || (tailpred & 1) || !m68k_in_mem(ctx, tailpred, 16))
        return;

    prev = list;
    ml = head;
    for (;;)
    {
        ULONG succ, n, ml_size;

        if (ml == tail_addr)
        {
            valid_list = (prev == tailpred);
            break;
        }
        if (nlists >= EXEC_MEMENTRY_MAX_LISTS || !ml || (ml & 1) ||
            !m68k_in_mem(ctx, ml, 16))
            break;
        if (m68k_read32(ctx, ml + 4) != prev)
            break;
        nlists++;

        succ = m68k_read32(ctx, ml + 0);
        n = m68k_read16(ctx, ml + 14);
        ml_size = 16u + n * 8u;
        if (n <= EXEC_MEMENTRY_MAX_ENTRIES && m68k_in_mem(ctx, ml, ml_size) &&
            M68KEmu_HeapIsExact(ctx, ml, ml_size))
        {
            for (ULONG i = 0; i < n && !span_capped; i++)
            {
                ULONG e = ml + 16u + i * 8u;
                ULONG addr = m68k_read32(ctx, e);
                ULONG len = m68k_read32(ctx, e + 4);

                if (!addr || !len || !M68KEmu_HeapIsExact(ctx, addr, len))
                    continue;
                if (!exec_mementry_push(&spans, &nspans, &cap, local_spans,
                                        EXEC_MEMENTRY_MAX_SPANS, addr, len))
                    span_capped = TRUE;
            }
            if (!span_capped &&
                !exec_mementry_push(&spans, &nspans, &cap, local_spans,
                                    EXEC_MEMENTRY_MAX_SPANS, ml, ml_size))
                span_capped = TRUE;
        }

        prev = ml;
        ml = succ;
    }

    if (valid_list)
        for (ULONG i = 0; i < nspans; i++)
            M68KEmu_HeapFreeExact(ctx, spans[i].addr, spans[i].len);
    if (spans != local_spans)
        FreeVec(spans);
}

static void exec_task_forget(struct M68KEmuContext *ctx, ULONG addr, struct Task *task)
{
    for (UWORD i = 0; i < ctx->num_shadows; i++)
        if (ctx->shadow_map[i].exec_task && ctx->shadow_map[i].m68k_addr == addr &&
            ctx->shadow_map[i].native_ptr == task)
        {
            ctx->shadow_map[i] = ctx->shadow_map[--ctx->num_shadows];
            return;
        }
}

/* Both deadlines expire under the program lock. Keep the native identity
   for stop checks, but give up all claims on the Task and its MemLists. */
void m68k_exec_detach(struct M68KEmuContext *ctx, struct Task *task)
{
    struct M68KExecTask *run = exec_task_record(ctx, task);

    if (!run || !run->task)
        return;
    exec_task_forget(ctx, run->task, task);
    run->task = 0;
    run->native = task;
    run->next = ctx->detached;
    ctx->detached = run;
}

static void exec_task_unlink(struct M68KEmuContext *ctx, struct M68KExecTask *run)
{
    struct M68KExecTask **link = &ctx->detached;

    while (*link && *link != run)
        link = &(*link)->next;
    if (*link)
        *link = run->next;
}

static LONG exec_task_entry(void)
{
    struct Task *me = FindTask(NULL);
    struct M68KExecTask *run = (struct M68KExecTask *)me->tc_UserData;
    struct M68KEmuContext *ctx = run->ctx;
    struct M68KTaskState *ts;
    ULONG regs[15] = { 0 };

    m68k_gil_obtain(ctx);
    regs[14] = ctx->m68k_sysbase;   /* A6, as for DOS children */
    ts = m68k_ts_find(ctx, me);
    if (ts && run->task)
        ts->exec_task = TRUE;
    if (run->task && !__atomic_load_n(&run->stopped, __ATOMIC_RELAXED) && !ctx->faulted)
    {
        run->entered = TRUE;
        M68KEmu_RunExecTask(ctx, run->entry, run->final, run->sp, regs);
        run->entered = FALSE;
    }
    m68k_input_task_end(ctx);
    m68k_home_done(ctx, ts ? ts->home_borrowed : BNULL);
    m68k_ts_drop(ctx);
    if (run->task)
    {
        exec_task_forget(ctx, run->task, me);
        exec_task_free_mementry(ctx, run->task);
    }
    else if (run->native)
        exec_task_unlink(ctx, run);
    ctx->num_children--;
    me->tc_UserData = NULL;
    run->done = TRUE;
    if (!run->removers)
        FreeVec(run);
    m68k_gil_release(ctx);
    m68k_context_release(ctx);
    return 0;
}

/* An engine waiter normally joins the GIL queue when the engine returns.
   Move a stopped runner there now so it can unwind without the engine. */
static void exec_task_wake(struct M68KEmuContext *ctx, struct Task *task)
{
    struct M68KEngWaiter **at = &ctx->eng_waiters;

    while (*at && (*at)->gil.task != task)
        at = &(*at)->next;
    if (*at)
    {
        struct M68KEngWaiter *waiter = *at;

        *at = waiter->next;
        gil_lock(&ctx->gil);
        gil_enqueue(&ctx->gil, &waiter->gil);
        gil_unlock(&ctx->gil);
    }
    Signal(task, SIGF_M68KEMU);
}

/* A native call can have returned while its runner is queued for the GIL. */
static BOOL exec_task_waiting_for_gil(struct M68KEmuContext *ctx, struct Task *target)
{
    struct M68KGil *gil = &ctx->gil;
    struct M68KGilWaiter *waiter;

    gil_lock(gil);
    for (waiter = gil->head; waiter && waiter->task != target; waiter = waiter->next)
        ;
    gil_unlock(gil);
    return waiter != NULL;
}

/* Pin the runner, not its address. Another remover or the I/O poller
   can detach it while the lock is released. */
static void exec_task_wait_removal(struct M68KEmuContext *ctx, struct M68KExecTask *run,
                                  struct Task *target)
{
    LONG forbid = ctx->forbid, disable = ctx->disable;
    unsigned ticks = 0;

    /* Saved nesting must not park the remover behind an active engine call. */
    ctx->forbid = ctx->disable = 0;
    run->removers++;
    while (!run->done && run->task && !ctx->faulted && !m68k_task_removed(ctx))
    {
        if (!run->entered || run->removal_safe ||
            exec_task_waiting_for_gil(ctx, target))
            ticks = 0;
        else if (ticks++ == EXEC_REMOVE_WAIT_TICKS)
        {
            m68k_log(ctx, "%s: AddTask runner %08lx did not leave a native call, detaching",
                     (ctx->program_name[0]) ? ctx->program_name : "68k program",
                     (unsigned long)run->task);
            m68k_exec_detach(ctx, target);
            break;
        }
        m68k_gil_release_wait(ctx);
        Delay(1);
        m68k_gil_obtain(ctx);
    }
    if (!--run->removers && run->done)
        FreeVec(run);
    if ((forbid || disable) && !ctx->faulted && !m68k_task_removed(ctx))
        m68k_eng_wait_idle(ctx);
    ctx->forbid = forbid;
    ctx->disable = disable;
    m68k_nest_counts(ctx);
}

/* With the program lock held, the registry identifies the native Task.
   Stopping is ordered before the next 68k instruction. */
BOOL m68k_exec_RemTask(struct M68KEmuContext *ctx, void *cpu, ULONG addr)
{
    struct Task *me = FindTask(NULL);
    struct M68KTaskState *ts = m68k_ts_find(ctx, me);
    struct Task *target = m68k_exec_task_at(ctx, addr);
    struct M68KExecTask *run;

    if (!target)
        return FALSE;
    if (!ts || ts->nest_depth || __atomic_load_n(&ctx->gil.owner, __ATOMIC_RELAXED) != me ||
        ctx->gil.depth != 1 || (M68KEmu_GetSR(cpu) & 0x0700) ||
        m68k_chipset_irq_active_for(&ctx->chipset, me))
    {
        m68k_log(ctx, "%s: RemTask of another AddTask task refused. The target is left as it is",
                 (ctx->program_name[0]) ? ctx->program_name : "68k program");
        return TRUE;
    }

    run = (struct M68KExecTask *)target->tc_UserData;

    __atomic_store_n(&run->stopped, TRUE, __ATOMIC_RELAXED);
    ts = m68k_ts_find(ctx, target);
    if (ts)
        ts->running = FALSE;
    exec_task_wake(ctx, target);
    exec_task_wait_removal(ctx, run, target);
    return TRUE;
}

/* The task and stack must occupy RAM, including the space for the
   return address. The end of the range is exclusive. */
static BOOL exec_task_ram(struct M68KEmuContext *ctx, ULONG addr, ULONG end)
{
    return addr >= M68KEMU_VECTORS_SIZE && end > addr &&
        m68k_in_mem(ctx, addr, end - addr) &&
        (end <= M68KEMU_CIA_BASE || addr >= M68KEMU_CIA_END) &&
        (end <= M68KEMU_CUSTOM_BASE || addr >= M68KEMU_CUSTOM_END) &&
        (end <= M68KEMU_ROM_BASE || addr >= M68KEMU_ROM_END);
}

/* The caller holds the program's lock. The new process waits for it
   before executing 68k code, so the parent publishes the task first. */
IPTR m68k_exec_AddTask(struct M68KEmuContext *ctx, ULONG task, ULONG entry, ULONG final)
{
    const struct M68KStructLayout *layout = shadow_find_layout("Task");
    struct M68KExecTask *run;
    struct Process *p;
    ULONG lower, upper, sp, name;

    UBYTE type;

    if (!layout || ctx->faulted || (task & 1) || (entry & 1) || (final & 1) ||
        !exec_task_ram(ctx, task, task + M68K_SIZEOF_TASK) ||
        !m68k_in_mem(ctx, entry, 2) || (final && !m68k_in_mem(ctx, final, 2)) ||
        ctx->num_shadows >= M68KEMU_MAX_SHADOWS)
        return 0;
    /* Native NewAddTask() defaults a cleared ln_Type (0) to NT_TASK; keep
       refusing NT_PROCESS and other node types so a Process is not run as a Task. */
    type = ctx->mem[task + M68K_TASK_TYPE];
    if (type != 0 && type != NT_TASK)
        return 0;
    for (UWORD i = 0; i < ctx->num_shadows; i++)
        if (ctx->shadow_map[i].m68k_addr == task)
            return 0;

    lower = m68k_read32(ctx, task + M68K_TC_SPLOWER);
    upper = m68k_read32(ctx, task + M68K_TC_SPUPPER);
    sp = m68k_read32(ctx, task + M68K_TC_SPREG);
    name = m68k_read32(ctx, task + M68K_TASK_NAME);
    if (!exec_task_ram(ctx, lower, upper))
    {
        m68k_log(ctx, "%s: AddTask refused: invalid tc_SPLower/tc_SPUpper (%08lx..%08lx)",
                 ctx->program_name[0] ? ctx->program_name : "68k program",
                 (unsigned long)lower, (unsigned long)upper);
        return 0;
    }
    if ((sp & 1) || sp > upper || sp < lower || sp - lower < 4)
    {
        m68k_log(ctx, "%s: AddTask refused: invalid tc_SPReg (%08lx for stack %08lx..%08lx)",
                 ctx->program_name[0] ? ctx->program_name : "68k program",
                 (unsigned long)sp, (unsigned long)lower, (unsigned long)upper);
        return 0;
    }
    if (task < upper && lower < task + M68K_SIZEOF_TASK)
    {
        m68k_log(ctx, "%s: AddTask refused: stack %08lx..%08lx overlaps Task %08lx",
                 ctx->program_name[0] ? ctx->program_name : "68k program",
                 (unsigned long)lower, (unsigned long)upper, (unsigned long)task);
        return 0;
    }
    if (name && (!m68k_in_mem(ctx, name, 1) ||
                 !memchr(ctx->mem + name, 0, ctx->mem_size - name)))
        return 0;

    run = (struct M68KExecTask *)AllocVec(sizeof(*run), MEMF_CLEAR);
    if (!run)
        return 0;
    run->ctx = ctx;
    run->entry = entry;
    run->final = final;
    run->sp = sp;

    /* FindTask resolves the 68k task name through the registry. The wrapper
       keeps a DOS name through its own exit, after the registry is gone. */
    struct TagItem tags[] = {
        { NP_Entry, (IPTR)exec_task_entry },
        { NP_UserData, (IPTR)run },
        { NP_Name, (IPTR)"68k Exec task" },
        { NP_Priority, (IPTR)(LONG)(BYTE)ctx->mem[task + M68K_TASK_PRI] },
        { NP_StackSize, 65536 },
        { TAG_DONE, 0 }
    };
    ctx->num_children++;
    m68k_context_hold(ctx);
    p = CreateNewProc(tags);
    if (!p)
    {
        ctx->num_children--;
        FreeVec(run);
        m68k_context_release(ctx);
        return 0;
    }
    m68k_process_forget(ctx, &p->pr_Task);
    ULONG trap_code_addr = task + M68K_TC_TRAPCODE, eb = ctx->m68k_sysbase;
    if (!m68k_read32(ctx, trap_code_addr))
        m68k_write32(ctx, trap_code_addr, m68k_read32(ctx, eb + M68K_EXECBASE_TASKTRAPCODE));
    m68k_write16(ctx, task + M68K_TC_TRAPALLOC, m68k_read16(ctx, eb + M68K_EXECBASE_TASKTRAPALLOC));
    m68k_write16(ctx, task + M68K_TC_TRAPABLE, 0);
    if (!shadow_register(ctx, task, &p->pr_Task, layout->shadow_type))
        return 0;
    ctx->mem[task + M68K_TASK_TYPE] = NT_TASK;
    run->task = task;
    ctx->shadow_map[ctx->num_shadows - 1].exec_task = TRUE;
    return task;
}

/* A process of the program: from CreateNewProc tags, or CreateProc's name,
   priority, seglist and stack; NP_Entry or the seglist is 68k code.
   freeseg: NP_FreeSeglist when the program does not give it, as dos has
   it: TRUE for CreateNewProc, FALSE for CreateProc */
static IPTR create_proc(struct M68KEmuContext *ctx, void *cpu, ULONG state,
                        ULONG name68k, LONG pri, ULONG seglist, ULONG stacksize,
                        BOOL freeseg)
{
    ULONG ti, tags = state;
    struct M68KChild *ch;
    struct TagItem t[20];
    struct Process *p;
    char *name = NULL;
    ULONG copy = 0;     /* the entry of a seglist copied here for this process */
    BPTR dir_b = BNULL, home_b = BNULL;     /* owned locks transferred to the child on start */
    BPTR dir_dup = BNULL, home_dup = BNULL; /* DupLock() copies made for borrowed/unmarked handles */
    BOOL dir_given = FALSE, home_given = FALSE;
    BOOL freeseg_given = FALSE;
    int n = 0;

    if (!(ch = AllocVec(sizeof(*ch), MEMF_CLEAR)))
        return 0;
    ch->ctx = ctx;
    ch->stacksize = 16384;
    if (stacksize > ch->stacksize)
        ch->stacksize = (stacksize + 15) & ~15;
    if (name68k && (name = proc_name(ctx, name68k)))
    {
        t[n].ti_Tag = NP_Name; t[n++].ti_Data = (IPTR)name;
    }
    if (pri)
    {
        t[n].ti_Tag = NP_Priority; t[n++].ti_Data = (IPTR)pri;
    }
    /* Match native CreateProc() (rom/dos/createproc.c): no inherited current
       or home directory (PRF_FREECURRDIR stays clear) and no NIL: streams. */
    if (!freeseg)
    {
        t[n].ti_Tag = NP_CurrentDir;  t[n++].ti_Data = 0;
        t[n].ti_Tag = NP_HomeDir;     t[n++].ti_Data = 0;
        t[n].ti_Tag = NP_Input;       t[n++].ti_Data = 0;
        t[n].ti_Tag = NP_Output;      t[n++].ti_Data = 0;
        t[n].ti_Tag = NP_CloseInput;  t[n++].ti_Data = FALSE;
        t[n].ti_Tag = NP_CloseOutput; t[n++].ti_Data = FALSE;
    }
    while (state && (ti = m68k_next_tag(ctx, &state)) && n < 12)
    {
        ULONG tag = m68k_read32(ctx, ti), data = m68k_read32(ctx, ti + 4);

        switch (tag)
        {
        case NP_Entry:      ch->entry = data; break;
        case NP_Seglist:    seglist = data; break;
        case NP_StackSize:  if (data > ch->stacksize) ch->stacksize = (data + 15) & ~15; break;
        case NP_ExitCode:   ch->exitcode = data; break;
        case NP_ExitData:   ch->exitdata = data; break;
        case NP_Priority:   t[n].ti_Tag = tag; t[n++].ti_Data = (IPTR)(LONG)data; break;
        case NP_Name:
            if ((name = proc_name(ctx, data)))
            {
                t[n].ti_Tag = tag; t[n++].ti_Data = (IPTR)name;
            }
            break;
        case NP_Input:
        case NP_Output:
        case NP_Error:
            t[n].ti_Tag = tag; t[n++].ti_Data = (IPTR)m68k_fh_in(ctx, data, "CreateNewProc");
            break;
        case NP_CurrentDir:
        case NP_HomeDir:
            if (tag == NP_CurrentDir ? !dir_given : !home_given)
            {
                BOOL is_dir = (tag == NP_CurrentDir);
                BPTR b = BNULL;

                if (is_dir) dir_given = TRUE;
                else        home_given = TRUE;

                if (data != 0)
                {
                    BOOL ok;

                    b = m68k_lock_in(ctx, data, &ok);
                    if (ok)
                    {
                        if (is_dir) dir_b = b;
                        else        home_b = b;
                    }
                    else
                    {
                        BPTR src = m68k_lock_read(ctx, data, &ok);

                        if (ok && src != BNULL)
                        {
                            b = DupLock(src);
                            if (!b)
                                m68k_log(ctx, "%s(%08lx): DupLock failed; child gets no directory",
                                         is_dir ? "NP_CurrentDir" : "NP_HomeDir", (unsigned long)data);
                            if (is_dir) dir_dup = b;
                            else        home_dup = b;
                        }
                        else
                        {
                            m68k_lock_read_refused(ctx, data, is_dir ? "NP_CurrentDir" : "NP_HomeDir");
                            b = BNULL;
                        }
                    }
                }
                t[n].ti_Tag = tag; t[n++].ti_Data = (IPTR)b;
            }
            break;
        case NP_FreeSeglist:
            /* passed on as before, every one; a copy made below follows
               the first, the one dos goes by (FindTagItem) */
            if (!freeseg_given)
            {
                freeseg = data != 0;
                freeseg_given = TRUE;
            }
            t[n].ti_Tag = tag; t[n++].ti_Data = data;
            break;
        case NP_CloseInput:
        case NP_CloseOutput:
        case NP_CloseError:
        case NP_Cli:
            t[n].ti_Tag = tag; t[n++].ti_Data = data;
            break;
        case NP_WindowPtr:
            t[n].ti_Tag = tag; t[n++].ti_Data = (IPTR)m68k_windowptr_in(ctx, data);
            break;
        }
    }
    /* a segment of the program itself, its code after the link (a program
       that detaches its second hunk): run here; a program LoadSeg() gave
       it: a 68k one runs in this one's memory, a native one (Directory
       Opus starting the WBStartup programs) natively */
    if (!ch->entry && seglist && seglist < (M68KEMU_HANDLE_BASE >> 2) && m68k_in_mem(ctx, seglist << 2, 8))
        ch->entry = (seglist << 2) + 4;
    else if (!ch->entry && seglist)
    {
        BPTR seg = m68k_bptr_in(ctx, seglist);
        IPTR hunk = 0;
        struct TagItem gt[] = { { GSLI_68KHUNK, (IPTR)&hunk }, { TAG_DONE, 0 } };

        if (seg && (!GetSegListInfo(seg, gt) || !hunk))
        {
            ULONG stack = ch->stacksize > 65536 ? ch->stacksize : 65536;
            int k;

            FreeVec(ch);
            for (k = 0; k < 8 && ctx->native_procs[k]; k++)
                ;
            if (k == 8)
            {
                if (dir_dup)  UnLock(dir_dup);
                if (home_dup) UnLock(home_dup);
                FreeVec(name);
                return 0;
            }
            t[n].ti_Tag = NP_Seglist;   t[n++].ti_Data = (IPTR)seg;
            t[n].ti_Tag = NP_StackSize; t[n++].ti_Data = stack;
            t[n].ti_Tag = NP_ExitCode;  t[n++].ti_Data = (IPTR)m68k_native_proc_exit;
            t[n].ti_Tag = NP_ExitData;  t[n++].ti_Data = (IPTR)ctx;
            t[n].ti_Tag = TAG_DONE;
            m68k_context_hold(ctx);
            Forbid();
            p = CreateNewProc(t);
            if (p)
            {
                m68k_bptr_drop_native(ctx, dir_b);   /* the new process owns these locks now */
                m68k_bptr_drop_native(ctx, home_b);
                ctx->native_procs[k] = p;
                /* while nothing else runs: it does not wait for the lock */
                m68k_native_process_forget(ctx, &p->pr_Task);
            }
            Permit();
            FreeVec(name);
            if (!p)
            {
                if (dir_dup)  UnLock(dir_dup);
                if (home_dup) UnLock(home_dup);
                m68k_context_release(ctx);
                return 0;
            }
            return m68k_process_of(ctx, &p->pr_Task);
        }
        if (seg)
        {
            ULONG ep = ctx->entry_point, ss = ctx->seg_start;
            ch->entry = copy = M68KEmu_LoadHunks(ctx, seg);
            ctx->entry_point = ep;
            ctx->seg_start = ss;
        }
    }
    if (!ch->entry || !m68k_in_mem(ctx, ch->entry, 2) || !(ch->stack = M68KEmu_HeapAlloc(ctx, ch->stacksize, 0)))
    {
        if (ctx->trace_calls || ctx->trace_end)
        {
            ULONG st = tags, t2;
            bug("[m68kemu] CreateNewProc: no 68k entry (%08lx), not started; tags:\n", (unsigned long)ch->entry);
            while (st && (t2 = m68k_next_tag(ctx, &st)))
                bug("[m68kemu]   %08lx = %08lx\n", (unsigned long)m68k_read32(ctx, t2), (unsigned long)m68k_read32(ctx, t2 + 4));
        }
        /* a seglist copied for a process that is not started */
        if (copy)
            M68KEmu_FreeHunks(ctx, copy);
        if (dir_dup)  UnLock(dir_dup);
        if (home_dup) UnLock(home_dup);
        FreeVec(ch);
        FreeVec(name);
        return 0;
    }
    ch->parent = FindTask(NULL);
    {
        /* native gives the child its creator's pr_ConsoleTask and
           pr_FileSystemTask (NP_ConsoleTask is not passed on) */
        struct M68KTaskState *pts = m68k_ts_find(ctx, ch->parent);

        for (int i = 0; pts && i < 2; i++)
        {
            ch->handler_port[i] = pts->handler_port[i];
            ch->handler_native[i] = pts->handler_native[i];
        }
    }
    t[n].ti_Tag = NP_Entry;     t[n++].ti_Data = (IPTR)child_entry;
    t[n].ti_Tag = NP_UserData;  t[n++].ti_Data = (IPTR)ch;
    t[n].ti_Tag = NP_StackSize; t[n++].ti_Data = 65536;
    t[n].ti_Tag = TAG_DONE;
    /* counted before it runs: the parent may return first */
    ctx->num_children++;
    m68k_context_hold(ctx);
    p = CreateNewProc(t);
    FreeVec(name);
    if (p)   /* the new process owns these locks now, even if it is cancelled below (its native exit frees them) */
    {
        m68k_bptr_drop_native(ctx, dir_b);
        m68k_bptr_drop_native(ctx, home_b);
    }
    if (!p)
    {
        ctx->num_children--;
        m68k_context_release(ctx);
        if (dir_dup)  UnLock(dir_dup);
        if (home_dup) UnLock(home_dup);
        M68KEmu_HeapFree(ctx, ch->stack, ch->stacksize);
        if (copy)
            M68KEmu_FreeHunks(ctx, copy);
        FreeVec(ch);
        return 0;
    }
    /* the child waits for the program's lock before it does anything */
    m68k_process_forget(ctx, &p->pr_Task);
    ULONG mproc = m68k_process_of(ctx, &p->pr_Task);
    m68k_set_child_stack(ctx, mproc, &p->pr_Task, ch->stack, ch->stack + ch->stacksize);
    /* A copy of a seglist that dos would unload when the process ends
       (NP_FreeSeglist TRUE) belongs to the child from here, which gives it
       back after its last use; set while the parent holds the lock, before
       the child can run. With NP_FreeSeglist FALSE, as CreateProc has it,
       the program keeps the seglist and whatever it published of it (an
       interrupt, a timer vector, a semaphore) after the process: the copy
       stays in the program's memory then, as before. */
    if (mproc && copy && freeseg)
        ch->copy = copy;
    /* a seglist LoadSeg() copied for the program and given here with
       NP_FreeSeglist goes to the child the same way, now that it exists:
       the program may not UnLoadSeg() it any more, as dos has it. A process
       that is not started leaves it with the program. */
    else if (mproc && !copy && freeseg && seglist)
        M68KEmu_SegListTake(ctx, seglist, &ch->seg);
    /* No m68k Process for it: the program is told that there is no child.
       The native process exists already, so it is cancelled while it still
       waits for the lock: it will run neither its entry nor its exit code,
       and gives back its stack, its count and its hold itself. */
    if (!mproc)
    {
        ch->entry = ch->exitcode = 0;
        /* a seglist copied for a process that is cancelled: it is not
           going to be run, so it is given back now, while the child still
           waits for the lock */
        if (copy)
            M68KEmu_FreeHunks(ctx, copy);
    }
    return mproc;
}

/* dos -498: CreateNewProc(D1=tags) */
IPTR m68k_dos_CreateNewProc(struct M68KEmuContext *ctx, void *cpu)
{
    return create_proc(ctx, cpu, M68KEmu_GetD(cpu, 1), 0, 0, 0, 0, TRUE);
}

/* dos -138: CreateProc(D1=name, D2=pri, D3=seglist, D4=stack) -> the process's port */
IPTR m68k_dos_CreateProc(struct M68KEmuContext *ctx, void *cpu)
{
    IPTR proc = create_proc(ctx, cpu, 0, M68KEmu_GetD(cpu, 1), (LONG)M68KEmu_GetD(cpu, 2),
                            M68KEmu_GetD(cpu, 3), M68KEmu_GetD(cpu, 4), FALSE);
    return proc ? proc + M68K_PR_MSGPORT : 0;
}

/* dos -492: Cli(): return the guest byte address encoded in pr_CLI. */
IPTR m68k_dos_Cli(struct M68KEmuContext *ctx, void *cpu)
{
    ULONG mp = m68k_process_of(ctx, FindTask(NULL));
    (void)cpu;
    return (mp && !m68k_is_exec_task(ctx, mp)) ? m68k_read32(ctx, mp + M68K_PR_CLI) << 2 : 0;
}
