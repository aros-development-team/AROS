/*
    Copyright (C) 2015-2026, The AROS Development Team. All rights reserved.
*/

#ifdef DEBUG
#undef DEBUG
#endif
#define DEBUG 0

#include <aros/debug.h>
#include <aros/symbolsets.h>

#include <proto/exec.h>
#include <proto/task.h>

#include "task_intern.h"

#define DTS(x)

AROS_UFH3(void, TaskRes_PreLaunch,
          AROS_UFHA(struct Hook *, h, A0),
          AROS_UFHA(struct Task *, task, A2),
          AROS_UFHA(IPTR, unused, A1))
{
    AROS_USERFUNC_INIT

    struct TaskListEntry *newEntry;
    struct TaskResBase *TaskResBase = (struct TaskResBase *)h->h_Data;

    D(
      bug("[TaskRes] %s(0x%p)\n", __func__, task);
      bug("[TaskRes] %s: TaskResBase @ 0x%p\n", __func__, TaskResBase);
    )
    if ((newEntry = AllocMem(sizeof(struct TaskListEntry), MEMF_CLEAR)) != NULL)
    {
        D(bug("[TaskRes] %s: taskentry @ 0x%p for '%s'\n", __func__, newEntry, task->tc_Node.ln_Name));
        newEntry->tle_Task = task;
        NEWLIST(&newEntry->tle_HookTypes);
        task_ListLock(TaskResBase);
        if (IsListEmpty(&TaskResBase->trb_LockedLists))
            AddTail(&TaskResBase->trb_TaskList, &newEntry->tle_Node);
        else
            AddTail(&TaskResBase->trb_NewTasks, &newEntry->tle_Node);
        task_ListUnlock(TaskResBase);
    }

    AROS_USERFUNC_EXIT
}

AROS_LH4(APTR, NewAddTask,
        AROS_LHA(struct Task *,     task,      A1),
        AROS_LHA(APTR,              initialPC, A2),
        AROS_LHA(APTR,              finalPC,   A3),
        AROS_LHA(struct TagItem *,  tagList,   A4),
        struct ExecBase *, SysBase, 176, Task)
{
    AROS_LIBFUNC_INIT

    struct TaskResBase *TaskResBase;
    struct Hook plHook = { NULL };
    struct TagItem nat_Tags[] = {
        { TASKTAG_PRELAUNCHHOOK,        (IPTR)&plHook   },
        { TAG_DONE,                     0               },
        { TAG_DONE,                     0               }
    };
    TaskResBase = (struct TaskResBase *)SysBase->lb_TaskResBase;

    D(bug("[TaskRes] %s(0x%p)\n", __func__, task));

    plHook.h_Entry = (APTR)TaskRes_PreLaunch;
    plHook.h_Data = TaskResBase;
    if (tagList)
    {
        nat_Tags[1].ti_Tag = TAG_MORE;
        nat_Tags[1].ti_Data = (IPTR)tagList;
    }

    if (!IsMinListEmpty(&TaskResBase->trb_NotifyHooks))
        taskres_NotifyTasks(TaskResBase, TNA_ADDED, task, FindTask(NULL), tagList);

    D(bug("[TaskRes] %s: Calling original Exec->NewAddTask()\n", __func__));

    APTR result = AROS_CALL4(APTR, TaskResBase->trb_NewAddTask,
                AROS_LCA(struct Task *,     task,      A1),
                AROS_LCA(APTR,              initialPC, A2),
                AROS_LCA(APTR,              finalPC,   A3),
                AROS_LCA(struct TagItem *,  nat_Tags,   A4),
                struct ExecBase *, SysBase);

    if (!result && !IsMinListEmpty(&TaskResBase->trb_NotifyHooks))
        taskres_NotifyTasks(TaskResBase, TNA_FAILED, task, FindTask(NULL), tagList);

    return result;

    AROS_LIBFUNC_EXIT
}

AROS_LH1(void, RemTask,
        AROS_LHA(struct Task *, task, A1),
        struct ExecBase *, SysBase, 48, Task)
{
    AROS_LIBFUNC_INIT

    struct Task *findTask = task;
    struct TaskListEntry *taskEntry, *tmpEntry;
    struct TaskResBase *TaskResBase;
    BOOL removed = FALSE;

    TaskResBase = (struct TaskResBase *)SysBase->lb_TaskResBase;

    if (!findTask)
        findTask = FindTask(NULL);

    D(
        bug("[TaskRes] %s(0x%p)\n", __func__, task);
        if (findTask != task)
            bug("[TaskRes] %s: Real task @ 0x%p\n", __func__, findTask);
    )

    if (!IsMinListEmpty(&TaskResBase->trb_NotifyHooks))
        taskres_NotifyTasks(TaskResBase, TNA_REMOVED, findTask, NULL, NULL);

    task_ListLock(TaskResBase);
    ForeachNodeSafe(&TaskResBase->trb_NewTasks, taskEntry, tmpEntry)
    {
        if (taskEntry->tle_Task == findTask)
        {
            D(bug("[TaskRes] %s: destroying new entry @ 0x%p\n", __func__, taskEntry));
            Remove(&taskEntry->tle_Node);
            task_FreeEntry(taskEntry);
            removed = TRUE;
            break;
        }
    }

    if (!removed)
    {
        ForeachNodeSafe(&TaskResBase->trb_TaskList, taskEntry, tmpEntry)
        {
            if (taskEntry->tle_Task == findTask)
            {
                D(bug("[TaskRes] %s: taskentry @ 0x%p for '%s'\n", __func__, taskEntry, task->tc_Node.ln_Name));
                if (IsListEmpty(&TaskResBase->trb_LockedLists))
                {
                    D(bug("[TaskRes] %s: destroying entry\n", __func__));
                    Remove(&taskEntry->tle_Node);
                    task_FreeEntry(taskEntry);
                }
                else
                {
                    D(bug("[TaskRes] %s: flag entry for removal\n", __func__));
                    taskEntry->tle_Task = NULL;
                }
                break;
            }
        }
    }
    task_ListUnlock(TaskResBase);

    struct ETask *et = (struct ETask *)findTask->tc_UnionETask.tc_ETask;
    IPTR *tsstorage = NULL;

    if (et)
        tsstorage = et->et_Reserved[ETASK_RSVD_SLOTID];

    /*
     * A task that removes itself does not come back from exec's RemTask(),
     * so its slot storage must be freed before the call. Detach it first,
     * as SetTaskStorageSlot() does when it replaces the array.
     */
    if (tsstorage && findTask == FindTask(NULL))
    {
        Forbid();
        et->et_Reserved[ETASK_RSVD_SLOTID] = NULL;
        Permit();
        D(bug("[TaskRes] %s: Freeing own Task SlotStorage @ 0x%p, size=%d\n",
              __func__, tsstorage, (ULONG)tsstorage[__TS_FIRSTSLOT]
        );)
        FreeMem(tsstorage, tsstorage[__TS_FIRSTSLOT] * sizeof(tsstorage[0]));
        tsstorage = NULL;
    }

    D(bug("[TaskRes] %s: Calling original Exec->RemTask()\n", __func__));

    if (TaskResBase->trb_RemTask)
    {
        AROS_CALL1(void, TaskResBase->trb_RemTask,
                    AROS_LCA(struct Task *,     findTask,      A1),
                    struct ExecBase *, SysBase);
    }

    if (tsstorage)
    {
        D(bug("[TaskRes] %s: Freeing Task SlotStorage @ 0x%p, size=%d\n",
              __func__, tsstorage, tsstorage ? (ULONG)tsstorage[__TS_FIRSTSLOT] : 0
        );)
        FreeMem(tsstorage, tsstorage[__TS_FIRSTSLOT] * sizeof(tsstorage[0]));
    }

    return;

    AROS_LIBFUNC_EXIT
}

/* Called from DOS:RunCommand */
AROS_LH3(IPTR, NewStackSwap,
        AROS_LHA(struct StackSwapStruct *, sss, A0),
        AROS_LHA(LONG_FUNC, entry, A1),
        AROS_LHA(struct StackSwapArgs *, args, A2),
        struct ExecBase *, SysBase, 134, Task)
{
    AROS_LIBFUNC_INIT

    struct TaskResBase *TaskResBase;
    TaskResBase = (struct TaskResBase *)SysBase->lb_TaskResBase;

    APTR tsid = SaveTaskStorage();
    DTS(bug("[TaskRes] %s: Pre-StackSwap() <TSID=$%p, TaskStorage @ 0x%p>\n",
          __func__, tsid, FindTask(NULL)->tc_UnionETask.tc_ETask->et_Reserved[ETASK_RSVD_SLOTID]
    ));

    IPTR retval = AROS_CALL3(IPTR, TaskResBase->trb_NewStackSwap,
                AROS_LCA(struct StackSwapStruct *, sss, A0),
                AROS_LCA(LONG_FUNC, entry, A1),
                AROS_LCA(struct StackSwapArgs *, args, A2),
                struct ExecBase *, SysBase);

    DTS(bug("[TaskRes] %s: post-StackSwap() <TSID=$%p, TaskStorage @ 0x%p>\n",
          __func__, tsid, FindTask(NULL)->tc_UnionETask.tc_ETask->et_Reserved[ETASK_RSVD_SLOTID]
    ));

    RestoreTaskStorage(tsid);

    DTS(bug("[TaskRes] %s: Restored TaskStorage <TSID=$%p, TaskStorage @ 0x%p>\n",
          __func__, tsid, FindTask(NULL)->tc_UnionETask.tc_ETask->et_Reserved[ETASK_RSVD_SLOTID]
    ));
    
    return retval;

    AROS_LIBFUNC_EXIT
} /* NewStackSwap() */
