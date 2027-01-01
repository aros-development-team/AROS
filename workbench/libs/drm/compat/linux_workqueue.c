/*
    Copyright 2026-2027, The AROS Development Team. All rights reserved.
*/

#include <aros/debug.h>
#include <aros/symbolsets.h>
#include <proto/exec.h>
#include <proto/dos.h>
#include <exec/ports.h>

#include <linux/kernel.h>
#include <linux/workqueue.h>
#include <linux/timer.h>
#include <linux/slab.h>
#include <linux/sched.h>
#include <linux/interrupt.h>
#include <linux/delay.h>
#include <linux/spinlock_types.h>
#include <proto/kernel.h>

/* Helper-process start-up handshake (linux_sched.c). */
struct compat_startup {
    struct Task *parent;
    LONG sig;
    volatile BOOL ready;
};
void compat_startup_prepare(struct compat_startup *s);
void compat_startup_signal(struct compat_startup *s);
void compat_startup_wait(struct compat_startup *s, const char *what);

/*
 * A workqueue is a list of work items and the worker processes that run
 * them. Queued items are linked on the queue's list under the queue's
 * kernel spinlock (Disable() alone is per-CPU on SMP: two CPUs queueing at
 * once, or one queueing while a worker pops, tore the exec list); a worker
 * pops and runs them. Delayed work parks on a kernel timer whose expiry
 * queues the item.
 *
 * A queue has one worker, which also keeps its items in order, unless it
 * was created with WQ_MAX_ACTIVE: its creator then relies on items running
 * side by side, and it gets a second worker. The GPU scheduler does: a
 * job's clean-up item may sleep on a reservation lock whose holder is
 * waiting for a job that only the run item, queued behind it, can start.
 *
 * As in Linux, a work item belongs to its function once that runs: the
 * function may re-queue it or free the memory it lives in
 * (ttm_bo_delayed_delete frees the buffer object that embeds it), so the
 * worker never touches *work after func() returns: a write into it
 * afterwards lands in freed memory.
 */

enum {
    WORK_IDLE = 0,
    WORK_QUEUED,
    WORK_RUNNING,
};

#define WQ_WORKERS  2

struct workqueue_struct;

struct wq_worker {
    struct workqueue_struct *wq;
    struct Process *proc;
    ULONG sigbit;
    volatile struct work_struct *running;
    struct compat_startup su;
};

struct workqueue_struct {
    char name[32];
    struct MinList items;
    struct drm_compat_krnspin lock;    /* guards items and the work states */
    struct wq_worker w[WQ_WORKERS];
    int nworkers;
    int users;                      /* the creator and each worker process */
    struct Task *creator;
    volatile ULONG generation;
    volatile ULONG done_generation;
    struct SignalSemaphore flush_lock;
    volatile BOOL stopping;
};

/* TRUE when the caller is one of the queue's workers */
static BOOL wq_is_worker(struct workqueue_struct *wq, struct Task *task)
{
    int i;

    for (i = 0; i < wq->nworkers; i++)
        if ((struct Task *)wq->w[i].proc == task)
            return TRUE;
    return FALSE;
}

/* TRUE while a worker runs this item (any item when work is NULL) */
static BOOL wq_is_running(struct workqueue_struct *wq, struct work_struct *work)
{
    int i;

    for (i = 0; i < wq->nworkers; i++)
        if (work ? (wq->w[i].running == work) : (wq->w[i].running != NULL))
            return TRUE;
    return FALSE;
}

static void wq_wake(struct workqueue_struct *wq)
{
    int i;

    for (i = 0; i < wq->nworkers; i++)
        Signal((struct Task *)wq->w[i].proc, 1UL << wq->w[i].sigbit);
}

static inline void wq_lock(struct workqueue_struct *wq)
{
    Disable();
    if (KernelBase)
        KrnSpinLock((void *)&wq->lock, NULL, SPINLOCK_MODE_WRITE);
}

static inline void wq_unlock(struct workqueue_struct *wq)
{
    if (KernelBase)
        KrnSpinUnLock((void *)&wq->lock);
    Enable();
}

struct workqueue_struct *system_wq = NULL;
struct workqueue_struct *system_highpri_wq = NULL;
struct workqueue_struct *system_long_wq = NULL;
struct workqueue_struct *system_unbound_wq = NULL;
struct workqueue_struct *system_freezable_wq = NULL;
struct workqueue_struct *system_power_efficient_wq = NULL;

/* One user less: the last one out frees the queue, and none may touch it after this. */
static void wq_put(struct workqueue_struct *wq)
{
    BOOL last;

    wq_lock(wq);
    last = (--wq->users == 0);
    wq_unlock(wq);
    if (last)
        kfree(wq);
}

static void worker_main(void)
{
    struct Task *self = FindTask(NULL);
    struct wq_worker *me = self->tc_UserData;
    struct workqueue_struct *wq = me->wq;

    me->sigbit = AllocSignal(-1);
    compat_startup_signal(&me->su);
    if (me->sigbit == (ULONG)-1) {
        wq_put(wq);
        return;
    }

    for (;;) {
        struct work_struct *work;
        struct MinNode *node;

        Wait(1UL << me->sigbit);
        if (wq->stopping)
            break;

        for (;;) {
            work_func_t func = NULL;

            wq_lock(wq);
            /*
             * The first item that no other worker is running: an item
             * queued again from its own function is never run twice at
             * once. Its worker comes back to the list when the function
             * returns, and takes it then.
             */
            work = NULL;
            ForeachNode(&wq->items, node) {
                struct work_struct *cand = container_of(node, struct work_struct, node);

                if (!wq_is_running(wq, cand)) {
                    work = cand;
                    break;
                }
            }
            if (work) {
                REMOVE((struct Node *)&work->node);
                /* no longer pending: it may be re-queued from inside func */
                work->state = WORK_IDLE;
                me->running = work;
                func = work->func;
            }
            wq_unlock(wq);
            if (!work)
                break;

            func(work);
            /* *work may be gone now - see the note above */

            wq_lock(wq);
            me->running = NULL;
            wq->done_generation = wq->generation;
            wq_unlock(wq);
        }
    }
    FreeSignal(me->sigbit);
    wq_put(wq);
}

struct workqueue_struct *alloc_workqueue(const char *fmt, unsigned int flags, int max_active, ...)
{
    struct workqueue_struct *wq;
    va_list ap;
    int i;

    wq = kzalloc(sizeof(*wq), GFP_KERNEL);
    if (!wq)
        return NULL;

    va_start(ap, max_active);
    vsnprintf(wq->name, sizeof(wq->name), fmt, ap);
    va_end(ap);

    NEWLIST(&wq->items);
    wq->lock.lock = 0;
    wq->lock.s_Owner = NULL;
    InitSemaphore(&wq->flush_lock);
    wq->creator = FindTask(NULL);
    wq->users = 1;

    for (i = 0; i < ((max_active == WQ_MAX_ACTIVE) ? WQ_WORKERS : 1); i++) {
        struct wq_worker *w = &wq->w[i];

        w->wq = wq;
        w->sigbit = (ULONG)-1;
        compat_startup_prepare(&w->su);

        wq_lock(wq);
        wq->users++;
        wq_unlock(wq);
        w->proc = CreateNewProcTags(
            NP_Name, (IPTR)wq->name,
            /*
             * Above every system task that may wait on this work: the display
             * commit polls from input.device (priority 20), and a worker below
             * that priority is starved for the whole wait on strict-priority
             * scheduling. The workers sleep unless work is queued.
             */
            NP_Priority, (flags & WQ_HIGHPRI) ? 22 : 21,
            NP_Entry, (IPTR)worker_main,
            NP_StackSize, 256 * 1024,
            NP_UserData, (IPTR)w,
            TAG_DONE);
        if (!w->proc) {
            if (w->su.sig >= 0)
                FreeSignal(w->su.sig);
            wq_put(wq);
            break;
        }
        compat_startup_wait(&w->su, wq->name);
        if (w->sigbit == (ULONG)-1)
            break;
        wq->nworkers = i + 1;
    }
    if (!wq->nworkers) {
        wq_put(wq);
        return NULL;
    }
    return wq;
}

void destroy_workqueue(struct workqueue_struct *wq)
{
    if (!wq)
        return;
    flush_workqueue(wq);
    /* the lock keeps the workers from ending before all are signalled */
    wq_lock(wq);
    wq->stopping = TRUE;
    wq_wake(wq);
    wq_unlock(wq);
    /* the processes free their own resources */
    wq_put(wq);
}

void __init_work(struct work_struct *work, work_func_t func)
{
    work->func = func;
    work->state = WORK_IDLE;
    work->wq = NULL;
}

void __init_delayed_work(struct delayed_work *dwork, work_func_t func)
{
    __init_work(&dwork->work, func);
    timer_setup(&dwork->timer, NULL, 0);
}

bool queue_work(struct workqueue_struct *wq, struct work_struct *work)
{
    bool queued = false;

    if (!wq)
        wq = system_wq;
    if (!wq || !work)
        return false;

    wq_lock(wq);
    if (work->state != WORK_QUEUED) {
        work->state = WORK_QUEUED;
        work->wq = wq;
        ADDTAIL(&wq->items, (struct Node *)&work->node);
        wq->generation++;
        queued = true;
        /* under the lock: after it, the item may be done and its queue destroyed */
        wq_wake(wq);
    }
    wq_unlock(wq);
    return queued;
}

static void delayed_work_timer_fn(struct timer_list *t)
{
    struct delayed_work *dwork = container_of(t, struct delayed_work, timer);

    queue_work(dwork->work.wq, &dwork->work);
}

bool queue_delayed_work(struct workqueue_struct *wq, struct delayed_work *dwork, unsigned long delay)
{
    if (!wq)
        wq = system_wq;
    if (!wq)
        return false;

    if (dwork->work.state == WORK_QUEUED || timer_pending(&dwork->timer))
        return false;

    dwork->work.wq = wq;
    if (delay == 0)
        return queue_work(wq, &dwork->work);

    dwork->timer.function = delayed_work_timer_fn;
    mod_timer(&dwork->timer, jiffies + delay);
    return true;
}

bool mod_delayed_work(struct workqueue_struct *wq, struct delayed_work *dwork, unsigned long delay)
{
    bool was_pending;

    if (!wq)
        wq = system_wq;
    was_pending = del_timer(&dwork->timer);
    dwork->work.wq = wq;
    if (delay == 0) {
        queue_work(wq, &dwork->work);
        return was_pending;
    }
    dwork->timer.function = delayed_work_timer_fn;
    mod_timer(&dwork->timer, jiffies + delay);
    return was_pending;
}

bool queue_rcu_work(struct workqueue_struct *wq, struct rcu_work *rwork)
{
    return queue_work(wq, &rwork->work);
}

bool work_pending(struct work_struct *work)
{
    return work->state == WORK_QUEUED;
}

bool work_busy(struct work_struct *work)
{
    return work->state != WORK_IDLE;
}

/*
 * Waiting for an item means waiting until the worker has moved past it;
 * from inside the worker itself there is nothing to wait for.
 */
bool flush_work(struct work_struct *work)
{
    struct workqueue_struct *wq = work->wq;
    bool waited = false;

    if (!wq)
        return false;
    if (wq_is_worker(wq, FindTask(NULL)))
        return false;

    /* queued, or being run right now */
    while (work->state == WORK_QUEUED || wq_is_running(wq, work)) {
        waited = true;
        usleep_range(100, 200);
    }
    return waited;
}

void flush_workqueue(struct workqueue_struct *wq)
{
    BOOL idle;

    if (!wq)
        return;
    if (wq_is_worker(wq, FindTask(NULL)))
        return;

    for (;;) {
        /* both at once: a running item may queue itself again */
        wq_lock(wq);
        idle = IsListEmpty((struct List *)&wq->items) && !wq_is_running(wq, NULL);
        wq_unlock(wq);
        if (idle)
            break;
        usleep_range(100, 200);
    }
}

void drain_workqueue(struct workqueue_struct *wq)
{
    flush_workqueue(wq);
}

bool flush_delayed_work(struct delayed_work *dwork)
{
    if (del_timer(&dwork->timer))
        queue_work(dwork->work.wq, &dwork->work);
    return flush_work(&dwork->work);
}

bool flush_rcu_work(struct rcu_work *rwork)
{
    return flush_work(&rwork->work);
}

bool cancel_work(struct work_struct *work)
{
    bool ret = false;
    struct workqueue_struct *wq = work->wq ? work->wq : system_wq;

    if (!wq)
        return false;
    wq_lock(wq);
    if (work->state == WORK_QUEUED) {
        REMOVE((struct Node *)&work->node);
        work->state = WORK_IDLE;
        ret = true;
    }
    wq_unlock(wq);
    return ret;
}

bool cancel_work_sync(struct work_struct *work)
{
    bool ret = cancel_work(work);

    flush_work(work);
    return ret;
}

bool cancel_delayed_work(struct delayed_work *dwork)
{
    bool ret = del_timer(&dwork->timer);

    ret |= cancel_work(&dwork->work);
    return ret;
}

bool cancel_delayed_work_sync(struct delayed_work *dwork)
{
    bool ret = cancel_delayed_work(dwork);

    flush_work(&dwork->work);
    return ret;
}

/* tasklets are just work items */

static void tasklet_run(struct work_struct *work)
{
    struct tasklet_struct *t = container_of(work, struct tasklet_struct, work);

    if (t->callback)
        t->callback(t);
    else if (t->func)
        t->func(t->data);
}

void tasklet_setup(struct tasklet_struct *t, void (*callback)(struct tasklet_struct *))
{
    __init_work(&t->work, tasklet_run);
    t->callback = callback;
    t->func = NULL;
}

void tasklet_init(struct tasklet_struct *t, void (*func)(unsigned long), unsigned long data)
{
    __init_work(&t->work, tasklet_run);
    t->callback = NULL;
    t->func = func;
    t->data = data;
}

void tasklet_schedule(struct tasklet_struct *t)
{
    queue_work(system_highpri_wq, &t->work);
}

void tasklet_hi_schedule(struct tasklet_struct *t)
{
    queue_work(system_highpri_wq, &t->work);
}

void tasklet_kill(struct tasklet_struct *t)
{
    cancel_work_sync(&t->work);
}

/*
 * The shared queues are created on first use from the caller's context so
 * that the processes exist before any interrupt tries to queue to them.
 */
BOOL drm_compat_log_init(void);
void drm_compat_time_check(void);
BOOL drm_compat_timers_start(void);

BOOL workqueue_init(void)
{
    if (system_wq)
        return TRUE;

    drm_compat_log_init();
    drm_compat_time_check();
    /* the timer process is started here, where sleeping is allowed */
    drm_compat_timers_start();

    system_wq = alloc_workqueue("DRM WorkQueue", 0, 0);
    if (!system_wq)
        return FALSE;
    system_highpri_wq = alloc_workqueue("DRM WorkQueue HiPri", WQ_HIGHPRI, 0);
    if (!system_highpri_wq)
        system_highpri_wq = system_wq;
    /* Work that blocks for long has its own workers, as it runs on other
     * kworkers than system_wq's on Linux: a display commit tail waits for
     * its flip (up to a frame) on system_unbound_wq, and anything queued
     * behind it on one shared worker - fence completions scheduled from
     * the non-stall interrupt - would wait as long. */
    system_unbound_wq = alloc_workqueue("DRM WorkQueue Unbound", WQ_UNBOUND, 0);
    if (!system_unbound_wq)
        system_unbound_wq = system_wq;
    system_long_wq = alloc_workqueue("DRM WorkQueue Long", 0, 0);
    if (!system_long_wq)
        system_long_wq = system_wq;
    system_freezable_wq = system_wq;
    system_power_efficient_wq = system_wq;
    return TRUE;
}
