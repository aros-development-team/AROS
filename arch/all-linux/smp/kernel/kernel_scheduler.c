/*
    Copyright (C) 2017-2026, The AROS Development Team. All rights reserved.

    Desc: Linux hosted SMP: the Exec scheduler.

    A copy of the pc port's SMP scheduler (arch/all-pc/kernel/
    kernel_scheduler.c), built only into the SMP variant; the ordinary
    hosted build keeps the generic rom/kernel/kernel_scheduler.c. Fixes to
    one copy may apply to the other.

    Where it differs from pc's:
    - a hosted CPU has no local timer, so a CPU with nothing to run returns
      to its host wait: core_Dispatch() does not take the outgoing task
      back, and core_Switch() gives it up (ThisTask NULL) before it is
      published on a run list;
    - a running task leaves a CPU its affinity mask no longer allows, and
      a task made ready by core_Switch() that may not run here wakes the
      other CPUs (core_HostedScheduleCPUs());
    - core_Switch() completes the eviction of a task that another CPU's
      RemTask() marked while this CPU was already switching away from it
      (core_EvictComplete(), kernel_evict.h);
    - core_Dispatch() reads newtask, not the outgoing task, when it tests
      the state of the task it took, as the arm, aarch64 and riscv ports
      do;
    - core_Dispatch() calls a task's launch hook (TF_LAUNCH), as the
      generic scheduler does;
    - a CPU's first task is made running by core_HostedBootstrapRunning(),
      outside the dispatcher.
*/

#include <exec/alerts.h>
#include <exec/execbase.h>
#include <exec/lists.h>
#include <proto/exec.h>

#include <kernel_base.h>
#include <kernel_debug.h>
#include <kernel_scheduler.h>

/* Exec's private structures, before the host's headers come in */
#define __AROS_KERNEL__
#include <aros/atomic.h>
#include "exec_intern.h"
#include "etask.h"
#undef D
#include "exec_platform.h"

#include <proto/kernel.h>
#include <aros/cpu.h>
#include <aros/types/spinlock_s.h>
#include <kernel_globals.h>

#include "kernel_evict.h"

#define LOWSTACKWARN

#ifdef DEBUG
#undef DEBUG
#endif
#define DEBUG 0

#define DSCHED(x)
#define DEBUGCOLOR_SET
#define DEBUGFUNCCOLOR_SET
#define DEBUGCOLOR_RESET

/* Ask the other CPUs to look at TaskReady (kernel.c) */
BOOL core_HostedScheduleCPUs(void *mask, struct KernelBase *KernelBase);

/* Task state of a task another CPU's RemTask() marked (kernel_cpusupport.c) */
BOOL kernel_TaskEvictionPending(struct Task *task);

/* The overrun was logged while the task was owned; use the system alert */
static void core_HostedStackAlert(void)
{
    Alert(AN_StackProbe);
}

/* The hosted bring-up runs a CPU's first task outside the dispatcher */
void core_HostedBootstrapRunning(struct Task *task, ULONG cpu, BOOL enter)
{
    struct IntExecBase *exec = PrivExecBase(SysBase);

    KrnSpinLock(&exec->TaskRunningSpinLock, NULL, SPINLOCK_MODE_WRITE);
    if (enter)
    {
        GetIntETask(task)->iet_CpuNumber = cpu;
        SET_THIS_TASK_LOCKED(task);
        __atomic_store_n(&task->tc_State, TS_RUN, __ATOMIC_RELEASE);
    }
    else
    {
        REMOVE(&task->tc_Node);
        SET_THIS_TASK_LOCKED(NULL);
        /* Restore the private descriptor, which goes back to the boot CPU. */
        task->tc_State = TS_READY;
    }
    KrnSpinUnLock(&exec->TaskRunningSpinLock);
}

/*
 * A running task leaves a CPU its affinity mask no longer allows, even
 * with nothing else ready here: a hosted CPU has no timer that would bring
 * it back to the scheduler soon. The mask is read without its lock, as everywhere in the scheduler.
 * SetTaskAffinity() may be rewriting it in place, and it may look empty;
 * the task then leaves for nothing, and is found again like any ready task.
 */
static BOOL core_ScheduleExcluded(struct Task *task, cpuid_t cpuNo)
{
    struct IntETask *iet = GetIntETask(task);

    if ((task->tc_State != TS_RUN) || !iet ||
        !(PrivExecBase(SysBase)->IntFlags & EXECF_CPUAffinity))
        return FALSE;

    return !KrnCPUInMask(cpuNo, iet->iet_CpuAffinity);
}

/* Check if the currently running task on this cpu should be rescheduled.. */
BOOL core_Schedule(void)
{
    cpuid_t cpuNo;
    struct Task *task;
    BOOL corereschedule = TRUE;

    DSCHED(bug("[Kernel]" DEBUGFUNCCOLOR_SET " %s()" DEBUGCOLOR_RESET "\n", __func__);)

    task = GET_THIS_TASK;
    cpuNo = KrnGetCPUNumber();

    DSCHED(
        bug("[Kernel:%03u]" DEBUGCOLOR_SET " %s: running Task @ 0x%p" DEBUGCOLOR_RESET "\n", cpuNo, __func__, task);
        bug("[Kernel:%03u]" DEBUGCOLOR_SET " %s: '%s', state %08X" DEBUGCOLOR_RESET "\n", cpuNo, __func__, task->tc_Node.ln_Name, task->tc_State);
    )

    FLAG_SCHEDSWITCH_CLEAR;

    /* The last task was evicted: there is none to schedule away from */
    if (FLAG_SCHEDEVICT_ISSET)
        return FALSE;

    if (task)
    {
        if (
            (task->tc_State == TS_TOMBSTONED) ||
            (task->tc_State == TS_REMOVED))
        {
            /* always let finalising tasks finish... */
            corereschedule = FALSE;
            bug("[Kernel:%03u]" DEBUGCOLOR_SET " %s: letting finalising task run.." DEBUGCOLOR_RESET "\n", cpuNo, __func__);
        }
        else if (!(task->tc_Flags & TF_EXCEPT))
        {
            if (core_ScheduleExcluded(task, cpuNo))
                corereschedule = TRUE;
            else
            {
            KrnSpinLock(&PrivExecBase(SysBase)->TaskReadySpinLock, NULL,
                        SPINLOCK_MODE_READ);
            /* Is the TaskReady empty? If yes, then the running task is the only one. Let it work */
            if (IsListEmpty(&SysBase->TaskReady))
                corereschedule = FALSE;
            else
            {
                struct Task *nexttask;
                /*
                        If there are tasks ready for this cpu that have equal or lower priority,
                        and the current task has used its alloted time - reschedule so they can run
                    */
                for (nexttask = (struct Task *)GetHead(&SysBase->TaskReady); nexttask != NULL; nexttask = (struct Task *)GetSucc(nexttask))
                {
                    if (!(PrivExecBase(SysBase)->IntFlags & EXECF_CPUAffinity) || (GetIntETask(nexttask) && KrnCPUInMask(cpuNo, GetIntETask(nexttask)->iet_CpuAffinity)))
                    {
                     if (
                            (task->tc_State != TS_SPIN) &&

                            (nexttask->tc_Node.ln_Pri <= task->tc_Node.ln_Pri))
                        {
                            /* If the running task did not used it's whole quantum yet, let it work */
                            if (!FLAG_SCHEDQUANTUM_ISSET)
                                corereschedule = FALSE;
                        }
                        break;
                    }
                }
            }
            KrnSpinUnLock(&PrivExecBase(SysBase)->TaskReadySpinLock);
            }
        }

        if ((!corereschedule) && (task->tc_State == TS_SPIN))
            task->tc_State = TS_RUN;
    }

    DSCHED
        (
            if (corereschedule)
                bug("[Kernel:%03u]" DEBUGCOLOR_SET " '%s' @ 0x%p needs rescheduled .." DEBUGCOLOR_RESET "\n", cpuNo, task->tc_Node.ln_Name, task);
        )

    return corereschedule;
}

/*
    Switch the currently running task on this cpu
    if it is running , switch it to the ready state
    on SMP builds, if exec has set TS_SPIN,
    switch it to the spinning list.
*/
void core_Switch(void)
{
    cpuid_t cpuNo;
    struct Task *task;
    ULONG showAlert = 0;
    ULONG newState;
    BOOL doSwitch = TRUE;
    BOOL park;
    BOOL evicted = FALSE;
    BOOL migrating = FALSE;

    DSCHED(bug("[Kernel]" DEBUGFUNCCOLOR_SET " %s()" DEBUGCOLOR_RESET "\n", __func__);)

    cpuNo = KrnGetCPUNumber();
    task = GET_THIS_TASK;

    /* Wait() asked for the task to be parked. The request is for this switch only. */
    park = FLAG_SCHEDPARK_ISSET;
    if (park)
        FLAG_SCHEDPARK_CLEAR;

    DSCHED(
        bug("[Kernel:%03u]" DEBUGCOLOR_SET " %s: Current running Task @ 0x%p" DEBUGCOLOR_RESET "\n", cpuNo, __func__, task);
    )
    /* The last task was evicted, and may be freed: nothing to switch from */
    if (FLAG_SCHEDEVICT_ISSET)
        return;
    if ((!task) || (task->tc_State == TS_INVALID))
    {
        bug("[Kernel:%03u]" DEBUGCOLOR_SET " %s: called on invalid task!" DEBUGCOLOR_RESET "\n", cpuNo, __func__);
        doSwitch = FALSE;
    }
    DSCHED(
        bug("[Kernel:%03u]" DEBUGCOLOR_SET " %s: Task name '%s'" DEBUGCOLOR_RESET "\n", cpuNo, __func__, task->tc_Node.ln_Name);
        bug("[Kernel:%03u]" DEBUGCOLOR_SET " %s: Task state = %08X" DEBUGCOLOR_RESET "\n", cpuNo, __func__, task->tc_State);
    )
    if (doSwitch && task->tc_State == TS_TOMBSTONED)
        doSwitch = FALSE;
    if (!doSwitch)
    {
        bug("[Kernel:%03u]" DEBUGCOLOR_SET " %s: Letting Task continue to run.." DEBUGCOLOR_RESET "\n", cpuNo, __func__);
        return;
    }

    DSCHED(
        bug("[Kernel:%03u]" DEBUGCOLOR_SET " %s: Switching away from Task" DEBUGCOLOR_RESET "\n", cpuNo, __func__);
    )

    /*
     * On SMP builds a task's state and the list it is on change together,
     * under the locks of both lists. The locks are always taken in the
     * order TaskRunning, TaskReady, TaskWait, TaskSpinning, so no CPU ever
     * finds a state that names a list the task is not on. The task's own
     * hook is called first, with no lock held.
     */
    if ((task->tc_State == TS_RUN) && !park && (task->tc_Flags & TF_SWITCH) &&
        !(task->tc_SPReg <= task->tc_SPLower || task->tc_SPReg > task->tc_SPUpper))
        AROS_UFC1NR(void, task->tc_Switch, AROS_UFCA(struct ExecBase *, SysBase, A6));

    KrnSpinLock(&PrivExecBase(SysBase)->TaskRunningSpinLock, NULL,
                SPINLOCK_MODE_WRITE);

    /* Under the lock of the list it is on, the state cannot change any more */
    if ((task->tc_State == TS_TOMBSTONED) || (task->tc_State == TS_INVALID))
    {
        /* Removed by another CPU in the meantime, and off TaskRunning */
        KrnSpinUnLock(&PrivExecBase(SysBase)->TaskRunningSpinLock);
        return;
    }
    REMOVE(&task->tc_Node);

    newState = task->tc_State;
    if (newState == TS_REMOVED)
    {
        newState = TS_TOMBSTONED;
        /*
         * Another CPU's RemTask() marked the task (under the TaskRunning
         * lock, held here) and waits for this CPU to let go of it. The
         * mark may have come after this CPU checked for it on entry
         * (core_EvictTask()), when the task was already switching away
         * by itself, in Wait() for one; this CPU will not return to it,
         * so the eviction is completed here, below. A task that removes
         * itself is never marked.
         */
        evicted = kernel_TaskEvictionPending(task);
    }
    else if (park && (newState == TS_RUN))
        newState = TS_WAIT;

    DSCHED(bug("[Kernel:%03u]" DEBUGCOLOR_SET " %s: Task removed from list, state = %08X" DEBUGCOLOR_RESET "\n", cpuNo, __func__, newState);)

    if ((newState != TS_WAIT) &&
        (newState != TS_SPIN) &&
        (newState != TS_TOMBSTONED) &&
        (newState != TS_REMOVED))
        newState = TS_READY;

    /* if the current task has gone out of stack bounds, suspend it to prevent further damage to the system */
    if (
        /* not one that is being removed: it goes on no list again */
        (newState != TS_TOMBSTONED) &&
        (task->tc_SPReg <= task->tc_SPLower || task->tc_SPReg > task->tc_SPUpper))
    {
        bug("[Kernel:%03u]" DEBUGCOLOR_SET " ERROR! Task (%s) went out of stack limits" DEBUGCOLOR_RESET "\n", cpuNo, task->tc_Node.ln_Name);
        bug("[Kernel:%03u]" DEBUGCOLOR_SET "  - Lower Bound = 0x%p, Upper Bound = 0x%p" DEBUGCOLOR_RESET "\n", cpuNo, task->tc_SPLower, task->tc_SPUpper);
        bug("[Kernel:%03u]" DEBUGCOLOR_SET "  - SP = 0x%p" DEBUGCOLOR_RESET "\n", cpuNo, task->tc_SPReg);

        task->tc_SigWait    = 0;
        newState            = TS_WAIT;

        showAlert = AN_StackProbe;
#if defined(LOWSTACKWARN)
    }
    else if (task->tc_SPReg <= task->tc_SPLower + 1024)
    {
        bug("[Kernel:%03u]" DEBUGCOLOR_SET " WARNING - Task (%s) close to stack limits" DEBUGCOLOR_RESET "\n", cpuNo, task->tc_Node.ln_Name);
#endif
    }

    task->tc_IDNestCnt = IDNESTCOUNT_GET;

    /* End CPU ownership before making the saved task available to other CPUs. */
    SET_THIS_TASK_LOCKED(NULL);

    if (newState == TS_READY)
    {

        DSCHED(bug("[Kernel:%03u]" DEBUGCOLOR_SET " %s: Setting '%s' @ 0x%p as ready" DEBUGCOLOR_RESET "\n", cpuNo, __func__, task->tc_Node.ln_Name, task);)
        KrnSpinLock(&PrivExecBase(SysBase)->TaskReadySpinLock, NULL,
                SPINLOCK_MODE_WRITE);
        task->tc_State = TS_READY;
        Enqueue(&SysBase->TaskReady, &task->tc_Node);
        /*
         * SetTaskAffinity() writes the mask and then reads the state; the
         * state is written here before the mask is read, so one of the two
         * sees the other's. TaskReady's lock keeps the task here meanwhile.
         */
        __atomic_thread_fence(__ATOMIC_SEQ_CST);
        migrating = (PrivExecBase(SysBase)->IntFlags & EXECF_CPUAffinity) &&
            GetIntETask(task) &&
            !KrnCPUInMask(cpuNo, GetIntETask(task)->iet_CpuAffinity);
        KrnSpinUnLock(&PrivExecBase(SysBase)->TaskReadySpinLock);
    }
    else if (newState == TS_SPIN)
    {
        DSCHED(bug("[Kernel:%03u]" DEBUGCOLOR_SET " %s: Setting '%s' @ 0x%p to spin" DEBUGCOLOR_RESET "\n", cpuNo, __func__, task->tc_Node.ln_Name, task);)
        KrnSpinLock(&PrivExecBase(SysBase)->TaskSpinningLock, NULL,
                    SPINLOCK_MODE_WRITE);
        task->tc_State = TS_SPIN;
        Enqueue(&PrivExecBase(SysBase)->TaskSpinning, &task->tc_Node);
        KrnSpinUnLock(&PrivExecBase(SysBase)->TaskSpinningLock);
    }
    else if(
        (newState != TS_TOMBSTONED) &&
        (newState != TS_REMOVED))
    {
        DSCHED(bug("[Kernel:%03u]" DEBUGCOLOR_SET " %s: Setting '%s' @ 0x%p to wait" DEBUGCOLOR_RESET "\n", cpuNo, __func__, task->tc_Node.ln_Name, task);)
        KrnSpinLock(&PrivExecBase(SysBase)->TaskWaitSpinLock, NULL,
                    SPINLOCK_MODE_WRITE);
        task->tc_State = TS_WAIT;
        Enqueue(&SysBase->TaskWait, &task->tc_Node);
        KrnSpinUnLock(&PrivExecBase(SysBase)->TaskWaitSpinLock);
    }
    else
    {
        /* The task is on no list any more */
        task->tc_State = newState;
    }

    KrnSpinUnLock(&PrivExecBase(SysBase)->TaskRunningSpinLock);
    /*
     * A destination CPU may have handled SetTaskAffinity()'s request before
     * this task was on TaskReady, and an idle port CPU may have no timer to
     * look again. Tell the other CPUs once it is. The task is no longer
     * this CPU's and may already be running or freed elsewhere, so nothing
     * of it is read here; the request goes to the other CPUs only and does
     * not enter the scheduler on this CPU.
     */
    if (migrating)
        core_HostedScheduleCPUs((void *)TASKAFFINITY_ALL_BUT_SELF, KernelBase);

    if (showAlert)
        /* Its bounds were logged while it was owned. Use the system alert. */
        core_HostedStackAlert();

    /* Last: nothing of an evicted task is touched once it is TS_INVALID */
    if (evicted)
        core_EvictComplete(task);
}

/* Dispatch a "new" ready task on this cpu */
static struct Task *hosted_Dispatch(void)
{
    struct Task *newtask;
    BOOL fromReady = FALSE;
    cpuid_t cpuNo = KrnGetCPUNumber();

    DSCHED(bug("[Kernel:%03u]" DEBUGFUNCCOLOR_SET " %s()" DEBUGCOLOR_RESET "\n", cpuNo, __func__);)

    /*
     * The task leaves TaskReady, becomes TS_RUN and is put on TaskRunning
     * in one step, under both locks. From then on it belongs to this CPU,
     * and other CPUs send their requests for it here, so they are told
     * where "here" is before they can see TS_RUN.
     */

    KrnSpinLock(&PrivExecBase(SysBase)->TaskRunningSpinLock, NULL,
                SPINLOCK_MODE_WRITE);
    KrnSpinLock(&PrivExecBase(SysBase)->TaskReadySpinLock, NULL,
                SPINLOCK_MODE_WRITE);
    for (newtask = (struct Task *)GetHead(&SysBase->TaskReady); newtask != NULL; newtask = (struct Task *)GetSucc(newtask))
    {
        if (!(PrivExecBase(SysBase)->IntFlags & EXECF_CPUAffinity) || (GetIntETask(newtask) && KrnCPUInMask(cpuNo, GetIntETask(newtask)->iet_CpuAffinity)))
        {
            REMOVE(&newtask->tc_Node);
            if (GetIntETask(newtask))
                GetIntETask(newtask)->iet_CpuNumber = cpuNo;
            __atomic_store_n(&newtask->tc_State, TS_RUN, __ATOMIC_RELEASE);
            SET_THIS_TASK_LOCKED(newtask);
            FLAG_SCHEDEVICT_CLEAR;
            fromReady = TRUE;
            break;
        }
    }
    KrnSpinUnLock(&PrivExecBase(SysBase)->TaskReadySpinLock);
    KrnSpinUnLock(&PrivExecBase(SysBase)->TaskRunningSpinLock);

    /*
     * Nothing on TaskReady for this CPU: carry on with the outgoing task if
     * it is still ours. On SMP builds a task that core_Switch() put on
     * TaskReady or TaskWait is on a list other CPUs take from; if one of
     * them runs it by now it is TS_RUN again, but with that CPU's number.
     */

    if (newtask != NULL)
    {
        BOOL launchtask = FALSE, sleeptask = FALSE;

        if (fromReady || (newtask->tc_State == TS_READY))
        {
            DSCHED(bug("[Kernel:%03u]" DEBUGCOLOR_SET " %s: Preparing to run '%s' @ 0x%p" DEBUGCOLOR_RESET "\n",
                cpuNo, __func__, newtask->tc_Node.ln_Name, newtask);)

            IDNESTCOUNT_SET(newtask->tc_IDNestCnt);
            SCHEDELAPSED_SET(SCHEDQUANTUM_GET);
            FLAG_SCHEDQUANTUM_CLEAR;
        }
        if  ((newtask->tc_State == TS_READY) || (newtask->tc_State == TS_RUN))
        {
            /* Check the stack of the task we are about to launch. */
            if ((newtask->tc_SPReg <= newtask->tc_SPLower) ||
                (newtask->tc_SPReg > newtask->tc_SPUpper))
            {
                /*
                 * On SMP builds the task is this CPU's running task by now.
                 * core_Switch(), called below, makes the same test and puts
                 * it to wait.
                 */
            }
            else
            {
                newtask->tc_State     = TS_RUN;
                launchtask = TRUE;
            }
        }
        else if (
            (newtask->tc_State == TS_TOMBSTONED) ||
            (newtask->tc_State == TS_REMOVED))
        {
            // The task is on its way out ...
            bug("[Kernel:%03u]" DEBUGCOLOR_SET " %s: --> Dispatching finalizing/tombstoned task?" DEBUGCOLOR_RESET "\n", cpuNo, __func__);
            bug("[Kernel:%03u]" DEBUGCOLOR_SET " %s: --> Task @ 0x%p '%s', state %08X" DEBUGCOLOR_RESET "\n", cpuNo, __func__, newtask, newtask->tc_Node.ln_Name, newtask->tc_State);
        }

        if (sleeptask)
        {
            DSCHED(bug("[Kernel:%03u]" DEBUGCOLOR_SET " %s: Moving '%s' @ 0x%p to wait queue" DEBUGCOLOR_RESET "\n", cpuNo, __func__, newtask->tc_Node.ln_Name, newtask);)
            KrnSpinLock(&PrivExecBase(SysBase)->TaskWaitSpinLock, NULL,
                        SPINLOCK_MODE_WRITE);
            Enqueue(&SysBase->TaskWait, &newtask->tc_Node);
            KrnSpinUnLock(&PrivExecBase(SysBase)->TaskWaitSpinLock);
        }

        if (!launchtask)
        {
            /* if the new task shouldn't run - force a reschedule */
            DSCHED(bug("[Kernel:%03u]" DEBUGCOLOR_SET " %s: Skipping '%s' @ 0x%p (state %08X)" DEBUGCOLOR_RESET "\n", cpuNo, __func__, newtask->tc_Node.ln_Name, newtask, newtask->tc_State);)

            core_Switch();
            newtask = hosted_Dispatch();
        }
        else
        {
            AROS_ATOMIC_INC(SysBase->DispCount);
            DSCHED(bug("[Kernel:%03u]" DEBUGCOLOR_SET " %s: Launching '%s' @ 0x%p (state %08X)" DEBUGCOLOR_RESET "\n", cpuNo, __func__, newtask->tc_Node.ln_Name, newtask, newtask->tc_State);)
        }
    }
    else
    {
        /* Go idle if there is nothing to do ... */
        DSCHED(bug("[Kernel:%03u]" DEBUGCOLOR_SET " %s: No ready Task(s) - entering sleep mode" DEBUGCOLOR_RESET "\n", cpuNo, __func__);)

        /*
         * Idle counter is incremented every time when we enter here,
         * not only once. This is correct.
         */
        AROS_ATOMIC_INC(SysBase->IdleCount);
        FLAG_SCHEDSWITCH_SET;
    }

    return newtask;
}

struct Task *core_Dispatch(void)
{
    struct Task *task = hosted_Dispatch();

    if (task && (task->tc_Flags & TF_LAUNCH))
        AROS_UFC1NR(void, task->tc_Launch, AROS_UFCA(struct ExecBase *, SysBase, A6));

    return task;
}
