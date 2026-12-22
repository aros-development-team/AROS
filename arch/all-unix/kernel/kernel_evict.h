/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    Desc: Linux hosted SMP: remote task eviction (RemTask() of a task
          running on another CPU), what the scheduler (kernel_scheduler.c)
          and the kernel entry points (kernel_intr.c) share.
*/
#ifndef KERNEL_EVICT_H
#define KERNEL_EVICT_H

#if defined(__AROSEXEC_SMP__)
/* Whether another CPU's RemTask() marked the task (kernel_cpusupport.c) */
BOOL kernel_TaskEvictionPending(struct Task *task);

/*
 * This CPU has switched away from a task that another CPU's RemTask()
 * marked: it is off every list (TS_TOMBSTONED) and its context is saved.
 * Complete the eviction. The CPU's Forbid() count was the task's, and goes
 * with it; the next task would inherit it otherwise (the Disable() count is
 * set from the next task when it is dispatched). The scheduler is told
 * (FLAG_SCHEDEVICT) not to look at the task again. TS_INVALID is published
 * last, with release order after everything this CPU did with the task:
 * the RemTask() that waits for it may free the task at once, so nothing of
 * it may be touched here after the store. Done once per eviction: the flag
 * stays set until the next task is dispatched, and callers test it.
 */
static inline void core_EvictComplete(struct Task *task)
{
    TDNESTCOUNT_SET(-1);
    FLAG_SCHEDEVICT_SET;
    __atomic_store_n(&task->tc_State, TS_INVALID, __ATOMIC_RELEASE);
}
#endif

#endif /* KERNEL_EVICT_H */
