/*
    Copyright (C) 1995-2026, The AROS Development Team. All rights reserved.

    Desc: Make any children of this task orphans.
*/
#include "exec_intern.h"
#include "exec_util.h"
#include "etask.h"
#include <proto/exec.h>

/*****************************************************************************

    NAME */

        AROS_LH1(ULONG, ChildOrphan,

/*  SYNOPSIS */
        AROS_LHA(ULONG, tid, D0),

/*  LOCATION */
        struct ExecBase *, SysBase, 124, Exec)

/*  FUNCTION
        ChildOrphan() will detach the specified task from its parent
        task's child task tree. This is useful if the parent task will be
        exiting, and no longer needs to be told about child task events.

        Note that the default Task finaliser will orphan any remaining
        children when the task exits. This function can be used if you just
        do not wish to be told about a particular task.

    INPUTS
        tid     --  The ID of the task to orphan, or 0 for all tasks. Note
                    that it is NOT the pointer to the task.

    RESULT
        Will return 0 on success or CHILD_* on an error.

        The child/children will no longer participate in child task
        actions.

    NOTES

    EXAMPLE

    BUGS

    SEE ALSO

    INTERNALS

*****************************************************************************/
{
    AROS_LIBFUNC_INIT

    struct Task *ThisTask = GET_THIS_TASK;
    struct ETask *et, *child;
    BOOL found;

        if (ThisTask)
        {
                et = GetETask(ThisTask);
                if (et == NULL)
                return CHILD_NOTNEW;

                if (tid == 0L)
                {
                        Forbid();
#if defined(__AROSEXEC_SMP__)
                /*
                 * et_Parent of a task is written under that task's own lock.
                 * A child that exits meanwhile holds it and waits for this
                 * task's lock, to leave the list: only try for the child's
                 * lock, and let go of this one when the child has it.
                 */
                EXEC_SPINLOCK_LOCK(&IntETask(et)->iet_TaskLock, NULL, SPINLOCK_MODE_WRITE);
                while ((child = (struct ETask *)GetHead(&et->et_Children)) != NULL)
                {
                        if (!KrnSpinTryLock(&IntETask(child)->iet_TaskLock, SPINLOCK_MODE_WRITE))
                        {
                                EXEC_SPINLOCK_UNLOCK(&IntETask(et)->iet_TaskLock);
                                EXEC_SPINLOCK_LOCK(&IntETask(et)->iet_TaskLock, NULL, SPINLOCK_MODE_WRITE);
                                continue;
                        }
                        Remove((struct Node *)child);
                        child->et_Parent = NULL;
                        EXEC_SPINLOCK_UNLOCK(&IntETask(child)->iet_TaskLock);
                }
                EXEC_SPINLOCK_UNLOCK(&IntETask(et)->iet_TaskLock);
#else
                ForeachNode(&et->et_Children, child)
                {
                        /*
                        Don't need to Remove(), because I'll blow away the entire
                        list at the end of the loop.
                        */
                        child->et_Parent = NULL;
                }
                NEWLIST(&et->et_Children);
#endif
                        Permit();
                }
                else
                {
                        Forbid();
                found = FALSE;
#if defined(__AROSEXEC_SMP__)
                /* As above: the child's own lock is needed, and only tried for. */
                for (;;)
                {
                        BOOL busy = FALSE;

                        EXEC_SPINLOCK_LOCK(&IntETask(et)->iet_TaskLock, NULL, SPINLOCK_MODE_WRITE);
                        ForeachNode(&et->et_Children, child)
                        {
                                if (child->et_UniqueID == tid)
                                {
                                        if (KrnSpinTryLock(&IntETask(child)->iet_TaskLock, SPINLOCK_MODE_WRITE))
                                        {
                                                child->et_Parent = NULL;
                                                Remove((struct Node *)child);
                                                EXEC_SPINLOCK_UNLOCK(&IntETask(child)->iet_TaskLock);
                                                found = TRUE;
                                        }
                                        else
                                                busy = TRUE;
                                        break;
                                }
                        }
                        EXEC_SPINLOCK_UNLOCK(&IntETask(et)->iet_TaskLock);
                        if (!busy)
                                break;
                }
#else
                ForeachNode(&et->et_Children, child)
                {
                        if (child->et_UniqueID == tid)
                        {
                                child->et_Parent = NULL;
                                Remove((struct Node *)child);
                                found = TRUE;
                                break;
                        }
                }
#endif
                if (!found)
                {
                        Permit();
                        return CHILD_NOTFOUND;
                }
                else
                {
                        Permit();
                }
                }
        }
    return 0;

    AROS_LIBFUNC_EXIT
} /* ChildOrphan */
