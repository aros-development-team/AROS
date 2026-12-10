/*
    Copyright (C) 2019-2026, The AROS Development Team. All rights reserved.
*/

#ifdef DEBUG
#undef DEBUG
#endif
#define DEBUG 0

#include <aros/debug.h>
#include <exec/types.h>
#include <aros/libcall.h>
#include <proto/utility.h>
#include <resources/task.h>

#include "etask.h"

#include "task_intern.h"

/*****************************************************************************

    NAME */
#include <proto/task.h>

        AROS_LH2(BOOL, AddTaskHook,

/*  SYNOPSIS */
        AROS_LHA(struct Hook *, tHook, A0),
        AROS_LHA(ULONG, thType, D0),

/*  LOCATION */
        struct TaskResBase *, TaskResBase, 10, Task)

/*  FUNCTION

   
    INPUTS

    TAGS

    RESULT

    NOTES
    
    EXAMPLE

    BUGS

    SEE ALSO

    INTERNALS

******************************************************************************/
{
    AROS_LIBFUNC_INIT

#ifdef TASKRES_ENABLE
    struct Task *thisTask = FindTask(NULL);

    struct TaskListEntry *thisTEntry;
    struct TaskListHookEntry *typeEntry;

    if (!tHook)
        return FALSE;

    thisTEntry = GetTaskEntry(thisTask, TaskResBase);
    if (thisTEntry)
    {
        typeEntry = GetHookTypeEntry(&thisTEntry->tle_HookTypes, thType, TRUE);
        if (typeEntry)
        {
            if (typeEntry->tlhe_Node.ln_Pri >= 0)
            {
                /* The hook is linked through its own h_MinNode (it stays
                   the caller's); no node of our own is needed */
                AddTail((struct List *)&typeEntry->tlhe_Hooks, (struct Node *)&tHook->h_MinNode);
            }
            else
            {
                TaskResHookDispatcher trCallHook = (TaskResHookDispatcher)typeEntry->tlhe_Node.ln_Name;
                if (! trCallHook(tHook))
                    return FALSE;
            }
            return TRUE;
        }
    }
#endif

    return FALSE;

    AROS_LIBFUNC_EXIT
} /* AddTaskHook() */
