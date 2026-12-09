/*
    Copyright (C) 2012-2026, The AROS Development Team. All rights reserved.
*/

#include <aros/debug.h>
#include <proto/exec.h>

#include <exec/nodes.h>
#include <exec/lists.h>
#include <clib/macros.h>

#include "task_intern.h"

/*****************************************************************************

    NAME */
        AROS_LH1(void, RestoreTaskStorage,

/*  LOCATION */
        AROS_LHA(APTR, handle, A0),
        struct TaskResBase *, TaskResBase, 15, Task)

/*  FUNCTION
        This function restores the current state of the task storage slots.

    INPUTS
        handle - ID returned from SaveTaskStorage() referring to the state.

    RESULT
        None.

    NOTES
        Each ID can be restored once, and only by the task that saved it.
        An ID the calling task does not hold leaves its slots unchanged.

    EXAMPLE

    BUGS

    SEE ALSO
        SaveTaskStorage()

    INTERNALS

******************************************************************************/
{
    AROS_LIBFUNC_INIT

#ifdef TASKRES_ENABLE
    struct Task *thisTask = GET_THIS_TASK;
    struct ETask *et = thisTask ? GetETask(thisTask) : NULL;
    struct TaskStorageSave *save = handle, **link;
    IPTR *tsstorage;

    if (!et)
        return;

    /* Be sure no other tasks access the information when it is in an
       inconsistent state
    */
    task_SlotsLock(thisTask, TRUE, TaskResBase);

    /* Take the copy back from the task; a handle the task does not hold
       (restored already, or another task's) changes nothing */
    if (save)
    {
        for (link = (struct TaskStorageSave **)&et->et_Reserved[ETASK_RSVD_SAVEDSLOTS];
             *link && *link != save; link = &(*link)->tss_Next)
            ;
        if (!*link)
        {
            task_SlotsUnlock(thisTask, TaskResBase);
            D(bug("[TaskRes] %s: unknown handle 0x%p\n", __func__, save);)
            return;
        }
        *link = save->tss_Next;
    }

    tsstorage = (IPTR *)et->et_Reserved[ETASK_RSVD_SLOTID];

    /* Restore content of TaskStorage */
    et->et_Reserved[ETASK_RSVD_SLOTID] = save ? save->tss_Slots : NULL;

    task_SlotsUnlock(thisTask, TaskResBase);

    if (save)
        FreeMem(save, sizeof(*save));

    /* The old array goes once no child can be reading it */
    if (tsstorage != NULL) {
        IPTR slotalloccnt = tsstorage[__TS_FIRSTSLOT];
        FreeMem(tsstorage, slotalloccnt * sizeof(IPTR));
    }
#endif

    AROS_LIBFUNC_EXIT
} /* RestoreTaskStorage() */
