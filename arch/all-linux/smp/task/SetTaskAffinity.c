/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    Desc: SetTaskAffinity(), Linux hosted SMP version.

    A copy of rom/task/SetTaskAffinity.c that publishes an in-place mask
    rewrite before it reads the task's state, and then asks the CPUs that
    may have to act. The scheduler reads a task's mask without its lock;
    a CPU that read the mask half-rewritten (cleared, not yet set) could
    pass over a ready task and wait, and the shared version asks only for
    a task that is running outside the new mask, so nothing told that
    CPU again. A ready task now makes every CPU look again, and a running
    task outside the mask is asked for on its own CPU as well.
*/

#define DEBUG 0

#include <aros/debug.h>
#include <exec/types.h>
#include <exec/tasks.h>
#include <aros/libcall.h>
#include <proto/exec.h>
#ifndef __KERNEL_NOLIBBASE__
#define __KERNEL_NOLIBBASE__
#endif
#include <proto/kernel.h>
#include <resources/task.h>

#include "etask.h"

#include "task_intern.h"

/*****************************************************************************

    NAME */
#include <proto/task.h>

        AROS_LH2(BOOL, SetTaskAffinity,

/*  SYNOPSIS */
        AROS_LHA(struct Task *, task,     A0),
        AROS_LHA(APTR,          affinity, A1),

/*  LOCATION */
        struct TaskResBase *, TaskResBase, 21, Task)

/*  FUNCTION
        Change the set of CPUs a task may run on.

    INPUTS
        task     - The task to modify, or NULL for the calling task.
        affinity - A KrnAllocCPUMask() mask, or TASKAFFINITY_ANY for
                   every CPU. The mask is copied; the caller keeps it.

    RESULT
        TRUE if the affinity was changed, FALSE otherwise.

    NOTES
        A NULL mask, or one naming no online CPU, is rejected.

        A task running on an excluded CPU moves at that CPU's next
        scheduling point.

        Always fails on non-SMP builds.

    EXAMPLE

    BUGS

    SEE ALSO
        QueryTaskTagList(), KrnAllocCPUMask(), KrnGetCPUMask()

    INTERNALS

******************************************************************************/
{
    AROS_LIBFUNC_INIT

#if defined(__AROSEXEC_SMP__)
    struct IntETask *iet;
    APTR cur, fresh = NULL;
    BOOL any = ((IPTR)affinity == TASKAFFINITY_ANY);
    BOOL kickSource = FALSE, kickReady = FALSE;
    IPTR sourceCPU = 0;
    int i, count;

    if (!task)
        task = FindTask(NULL);

    if (!task || !(task->tc_Flags & TF_ETASK) || !task->tc_UnionETask.tc_ETask ||
        !affinity)
        return FALSE;

    iet = IntETask(task->tc_UnionETask.tc_ETask);
    count = KrnGetCPUCount();

    if (!any)
    {
        for (i = 0; i < count; i++)
            if (KrnCPUInMask(i, affinity))
                break;

        if (i == count)
        {
            D(bug("[TaskRes] %s: mask names no online CPU\n", __func__);)
            return FALSE;
        }
    }

    /* The scheduler reads a task's mask without its lock, so an allocated
     * mask is rewritten in place and only freed with the task. A task
     * without one gets a fresh mask, allocated before taking the lock. */
    cur = (APTR)iet->iet_CpuAffinity;
    if (!any && (!cur || (IPTR)cur == TASKAFFINITY_ANY))
    {
        if (!(fresh = KrnAllocCPUMask()))
            return FALSE;
        for (i = 0; i < count; i++)
            if (KrnCPUInMask(i, affinity))
                KrnGetCPUMask(i, fresh);
    }

    Disable();
    EXEC_SPINLOCK_LOCK(&iet->iet_TaskLock, NULL, SPINLOCK_MODE_WRITE);

    cur = (APTR)iet->iet_CpuAffinity;
    if (cur && (IPTR)cur != TASKAFFINITY_ANY)
    {
        KrnClearCPUMask(cur);
        for (i = 0; i < count; i++)
            if (any || KrnCPUInMask(i, affinity))
                KrnGetCPUMask(i, cur);
    }
    else if (fresh)
    {
        /* After its contents, for a reader that finds it by the pointer */
        cur = fresh;
        __atomic_store_n(&iet->iet_CpuAffinity, cur, __ATOMIC_RELEASE);
        fresh = NULL;
    }
    else
        iet->iet_CpuAffinity = cur = (APTR)TASKAFFINITY_ANY;

    /*
     * The mask was rewritten in place above and lock-free readers may have
     * seen it partly written. Publish it before reading the task's state:
     * a CPU that makes the task ready after this read also sees the whole
     * new mask when it compares itself with it, which it does after writing
     * the state, and one that did so before is covered by the request below.
     */
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    {
        ULONG state = __atomic_load_n(&task->tc_State, __ATOMIC_ACQUIRE);

        if ((IPTR)cur != TASKAFFINITY_ANY && state == TS_RUN &&
            !KrnCPUInMask(iet->iet_CpuNumber, cur))
        {
            kickSource = TRUE;
            sourceCPU = iet->iet_CpuNumber;
        }
        /* A ready task may have no CPU looking for it under the new mask. */
        kickReady = (state == TS_READY);
    }

    EXEC_SPINLOCK_UNLOCK(&iet->iet_TaskLock);
    Enable();

    /* Lost a race with another SetTaskAffinity(); never published */
    if (fresh)
        KrnFreeCPUMask(fresh);

    /*
     * Ask only the CPUs that have something to decide. A task running
     * outside the mask concerns those the new mask allows, and its source
     * CPU, which has to switch it out. A task that was ready may since have
     * been started under the old mask, by any CPU that allowed, so all are
     * asked. A waiting task is asked for by nobody here: the CPU that makes
     * it ready has to compare itself with the new mask, as
     * exec_x86_resched.inc does. KrnScheduleCPU() is an interrupt-style
     * request, so a Forbid() or Disable() of the caller is honoured on its
     * own CPU.
     */
    if (kickReady || kickSource)
        KrnScheduleCPU(kickReady ? (APTR)TASKAFFINITY_ANY : cur);
    if (kickSource)
    {
        void *sourceMask = KrnAllocCPUMask();
        if (sourceMask)
        {
            KrnGetCPUMask(sourceCPU, sourceMask);
            KrnScheduleCPU(sourceMask);
            KrnFreeCPUMask(sourceMask);
        }
        else
            /* The request must not be lost: ask every CPU */
            KrnScheduleCPU((APTR)TASKAFFINITY_ANY);
    }

    return TRUE;
#else
    (void)task;
    (void)affinity;

    return FALSE;
#endif

    AROS_LIBFUNC_EXIT

} /* SetTaskAffinity */
