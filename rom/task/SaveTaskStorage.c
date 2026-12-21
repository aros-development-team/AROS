/*
    Copyright (C) 2012-2026, The AROS Development Team. All rights reserved.
*/

#include <aros/debug.h>
#include <proto/exec.h>

#include <exec/nodes.h>
#include <exec/lists.h>

#include "task_intern.h"

/*****************************************************************************

    NAME */
        AROS_LH0(APTR, SaveTaskStorage,

/*  LOCATION */
        struct TaskResBase *, TaskResBase, 14, Task)

/*  FUNCTION
        This function remembers the current state of the task storage slots.
        An ID will be returned with which the current state can be restored
        using RestoreTaskStorage(). NULL is returned when not enough memory
        is available.

    INPUTS
        None.

    RESULT
        id - ID for use with RestoreTaskStorage(), or NULL.

    NOTES
        The saved state belongs to the calling task until it is restored.
        If the task ends first, it is freed with the task.

    EXAMPLE

    BUGS

    SEE ALSO
        RestoreTaskStorage()

    INTERNALS

******************************************************************************/
{
    AROS_LIBFUNC_INIT

    struct TaskStorageSave *save = NULL;
#ifdef TASKRES_ENABLE
    struct Task *thisTask = GET_THIS_TASK;
    struct ETask *et = thisTask ? GetETask(thisTask) : NULL;
    IPTR *tsstorage, *tsout;
    IPTR slots;
    
    if (et && et->et_Reserved[ETASK_RSVD_SLOTID] != NULL)
    {
        tsstorage = et->et_Reserved[ETASK_RSVD_SLOTID];
        slots = tsstorage[__TS_FIRSTSLOT];

        /* NOTE: Saved task storage *must not* be passed around
         *       to another task! This is why it is MEMF_PRIVATE.
         */
        save = AllocMem(sizeof(*save), MEMF_PRIVATE);
        tsout = save ? AllocMem(slots * sizeof(tsout[0]), MEMF_PRIVATE) : NULL;
        if (tsout) {
            CopyMemQuick(tsstorage, tsout, slots * sizeof(tsout[0]));
            save->tss_Slots = tsout;

            /* The task owns the copy until it is restored, so that exec
               frees it if the task is removed before that */
            task_SlotsLock(thisTask, TRUE, TaskResBase);
            save->tss_Next = et->et_Reserved[ETASK_RSVD_SAVEDSLOTS];
            et->et_Reserved[ETASK_RSVD_SAVEDSLOTS] = save;
            task_SlotsUnlock(thisTask, TaskResBase);
        } else if (save) {
            FreeMem(save, sizeof(*save));
            save = NULL;
        }

        D(bug("[TaskRes] %s: Task Slot Storage @ 0x%p, size=%d <Saved @ 0x%p>\n",
              __func__, tsstorage, (ULONG)slots, save
        );)
    }
#endif

    return save;

    AROS_LIBFUNC_EXIT
} /* SaveTaskStorage() */
