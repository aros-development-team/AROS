/*
    Copyright (C) 1995-2026, The AROS Development Team. All rights reserved.
*/

#include <aros/atomic.h>
#include <exec/execbase.h>
#include <hardware/intbits.h>
#include <proto/exec.h>
 
#include <kernel_base.h>
#include <kernel_debug.h>
#include <kernel_interrupts.h>
#include <kernel_intr.h>
#include <kernel_globals.h>
#include <kernel_scheduler.h>
#include <kernel_syscall.h>
#include "kernel_intern.h"
#include "kernel_unix.h"

#if defined(__AROSEXEC_SMP__)
#include <aros/types/spinlock_s.h>
#include "exec_intern.h"
#include "kernel_evict.h"
#undef KernelBase
#undef D

/*
 * RemTask() on another CPU wants the task this CPU runs. The reschedule
 * entry has marked it (TS_REMOVED and iet_Evict, under the TaskRunning
 * lock) and left it on TaskRunning, because only this CPU can take it off
 * itself. This is called where the CPU is about to return to the task, and
 * does not return to it: the task's Forbid() and Disable() counts do not
 * count, it is not coming back.
 *
 * cpu_Switch() takes it off TaskRunning (TS_TOMBSTONED). The CPU is on its
 * own stack, as on every SMP port in kernel context, so from the moment
 * TS_INVALID is published nothing of the task is in use here and the
 * RemTask() that waits for it may free everything (core_EvictComplete()).
 * A scheduler that completes the eviction itself, for a task marked after
 * the CPU's entry check, does it within cpu_Switch(); then it is not done
 * again here.
 *
 * A task that removes itself is TS_REMOVED too, for a moment, but has no
 * iet_Evict: it has its RemTask() to finish.
 */
static BOOL core_EvictTask(regs_t *regs)
{
    struct Task *task;

    if (FLAG_SCHEDEVICT_ISSET)
        return FALSE;

    task = GET_THIS_TASK;
    if (!task || (__atomic_load_n(&task->tc_State, __ATOMIC_ACQUIRE) != TS_REMOVED) ||
        !kernel_TaskEvictionPending(task))
        return FALSE;

    cpu_Switch(regs);
    /* The flag was clear on entry: set, the eviction is complete already */
    if (!FLAG_SCHEDEVICT_ISSET)
        core_EvictComplete(task);
    cpu_Dispatch(regs);

    return TRUE;
}
#else
#define core_EvictTask(regs) (FALSE)
#endif

#define D(x)

/*
 * Leave the interrupt. This function receives the interrupt register frame
 * and runs task scheduler if needed.
 *
 * You should call it only if you're returning to user mode (i.e. not from
 * within nested interrupt).
 *
 * It relies on CPU-specific cpu_Switch() and cpu_Dispatch() implementations
 * which save and restore CPU context. cpu_Dispatch() is allowed just to
 * jump to the saved context and not return here.
 */
void core_ExitInterrupt(regs_t *regs)
{
    /* Soft interrupt requested? It's high time to do it */
    if (SysBase->SysFlags & SFF_SoftInt)
        core_Cause(INTB_SOFTINT, 1L << INTB_SOFTINT);

#ifdef AROS_LINUX_HOSTED_IPI
    core_RescheduleInterrupt(regs);
}

/* A reschedule IPI must leave the global soft-interrupt queue alone. */
void core_RescheduleInterrupt(regs_t *regs)
{
#endif
    if (core_EvictTask(regs))
        return;

    /* If task switching is disabled, do nothing */
    if (TDNESTCOUNT_GET < 0)
    {
        /*
         * Do not disturb task if it's not necessary.
         * Reschedule only if switch pending flag is set. Exit otherwise.
         */
        if (FLAG_SCHEDSWITCH_ISSET)
        {
            /* Run task scheduling sequence */
            if (core_Schedule())
            {
#if defined(__AROSEXEC_SMP__)
                if (GET_THIS_TASK)
#endif
                    cpu_Switch(regs);
                cpu_Dispatch(regs);
            }
        }
    }
}

/*
 * We do not have enough user-defined signals to map
 * them to four required syscalls (CAUSE, SCHEDULE,
 * SWITCH, DISPATCH). We get around this by assigning
 * CAUSE to SIGUSR2 and others to SIGUSR1.
 *
 * What action is to be taken upon SIGUSR1 can be
 * figured out by looking at caller task's state.
 * exec.library calls KrnDispatch() only after task
 * has been actually disposed, with state set to TS_REMOVED.
 * Similarly, KrnSwitch() is called only in Wait(), after
 * setting state to TS_WAIT. In other cases it's KrnSchedule().
 */
void core_SysCall(int sig, regs_t *regs)
{
    struct KernelBase *KernelBase = getKernelBase();
    struct Task *task = GET_THIS_TASK;

    D(bug("[KRN] %s()\n", __func__));

    SUPERVISOR_ENTER;
    if (core_EvictTask(regs))
    {
        SUPERVISOR_LEAVE;
        return;
    }

    krnRunIRQHandlers(KernelBase, sig);

#if defined(__AROSEXEC_SMP__)
    /* An idle dispatch may already be waiting in the outer signal frame. */
    if (!task)
    {
        SUPERVISOR_LEAVE;
        return;
    }
#endif

    switch(task->tc_State)
    {
    /* A running task needs to be put into TaskReady list first. It's SC_SCHEDULE. */
    case TS_RUN:
#if defined(__AROSEXEC_SMP__)
        if (!FLAG_SCHEDPARK_ISSET && !core_Schedule())
#else
        if (!core_Schedule())
#endif
            break;

    /* If the task is already in some list with appropriate state, it's SC_SWITCH */
    case TS_REMOVED:
    case TS_READY:
    case TS_WAIT:
        cpu_Switch(regs);
#if defined(__AROSEXEC_SMP__)
        cpu_Dispatch(regs);
        break;

    case TS_TOMBSTONED:
        /* A self-removing task has already unlinked itself. */
        HOSTED_EXEC_SET(ThisTask, NULL);
        __atomic_store_n(&task->tc_State, TS_INVALID, __ATOMIC_RELEASE);
        /* Fall through */
#endif
    case TS_INVALID:
        cpu_Dispatch(regs);
        break;

    /* Special state is used for returning from exception */
    case TS_EXCEPT:
        /* The task carries on running, so it must not stay TS_EXCEPT */
        task->tc_State = TS_RUN;
        cpu_DispatchContext(task, regs, KernelBase->kb_PlatformData);
        break;
    }

    SUPERVISOR_LEAVE;
}
