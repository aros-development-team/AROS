/*
    Copyright (C) 2015-2026, The AROS Development Team. All rights reserved.
*/

#define DEBUG 0

#include <aros/debug.h>
#include <exec/types.h>
#include <aros/libcall.h>
#include <proto/utility.h>
#include <resources/task.h>

#include <resources/task.h>

#include "task_intern.h"

/*****************************************************************************

    NAME */
#include <proto/task.h>

        AROS_LH2(void, UnLockTaskList,

/*  SYNOPSIS */
        AROS_LHA(struct TaskList *, tlist, A0),
        AROS_LHA(ULONG, flags, D0),

/*  LOCATION */
        struct TaskResBase *, TaskResBase, 2, Task)

/*  FUNCTION
        Frees a lock on the task lists given by LockTaskList().

    INPUTS
        tlist - iterator returned by LockTaskList() to this task.
        flags - the same value as given to LockTaskList().

    RESULT

    NOTES

    EXAMPLE

    BUGS

    SEE ALSO
        LockTaskList(), NextTaskEntry()

    INTERNALS

*****************************************************************************/
{
    AROS_LIBFUNC_INIT

#ifdef TASKRES_ENABLE
    struct TaskListPrivate *taskList, *tltmp, *found = NULL;
    const struct Task *thisTask = FindTask(NULL);

    /* Nested iterators can have the same owner and flags. */
    task_ListLock(TaskResBase);
    ForeachNodeSafe(&TaskResBase->trb_LockedLists, taskList, tltmp)
    {
        if (taskList == (struct TaskListPrivate *)tlist &&
            (struct Task *)taskList->tlp_Node.ln_Name == thisTask &&
            taskList->tlp_Flags == flags)
        {
            D(bug("[TaskRes] UnLockTaskList: Releasing TaskList @ 0x%p\n", taskList));
            Remove(&taskList->tlp_Node);
            found = taskList;
            break;
        }
    }
    task_ListUnlock(TaskResBase);

    if (found)
    {
        FreeMem(found, sizeof(struct TaskListPrivate));
        ReleaseSemaphore(&TaskResBase->trb_Sem);
        task_CleanList(NULL, TaskResBase);
    }
#else
    if (tlist)
    {
        Enable();
        FreeVec(tlist);
    }
#endif /* TASKRES_ENABLE */

    AROS_LIBFUNC_EXIT
} /* UnLockTaskList */
