/*
    Copyright (C) 2020-2026, The AROS Development Team. All rights reserved.

    Desc: Insert a directory into a multi-directory assign.
*/

#include <aros/debug.h>

#include <proto/exec.h>

#include <exec/memory.h>
#include <dos/dos.h>
#include <dos/dosextens.h>

#include <string.h>

#include "dos_intern.h"

/*****************************************************************************

    NAME */
#include <proto/dos.h>

        AROS_LH3(BOOL, AssignAddToList,

/*  SYNOPSIS */
        AROS_LHA(CONST_STRPTR, name, D1),
        AROS_LHA(BPTR, lock, D2),
        AROS_LHA(ULONG, position, D3),

/*  LOCATION */
        struct DosLibrary *, DOSBase, 226, Dos)

/*  FUNCTION
        Insert a directory lock into an existing assign. Position zero makes
        the new lock the primary target and moves the previous primary to the
        front of the secondary list. An unresolved deferred target must be
        resolved before it can become a secondary lock.

    INPUTS
        name     - NUL-terminated assign name without a trailing colon.
        lock     - Nonzero lock to add. Ownership transfers on success only.
        position - Zero to prepend. Other values use the existing positional
                   insertion behavior.

    RESULT
        Nonzero on success, zero on failure. The caller retains lock on
        failure. IoErr() reports an invalid assign type, allocation failure,
        or failure to resolve the deferred target. If the assign changes
        during resolution, IoErr() may be ERROR_OBJECT_IN_USE.

    NOTES
        Non-binding assigns are not supported. They resolve a path on each
        access rather than searching a list of directory locks.

    SEE ALSO
        AssignAdd(), AssignLate(), AssignLock(), AssignPath(), RemAssignList()

*****************************************************************************/
{
    AROS_LIBFUNC_INIT

    struct DosList *dl;
    struct AssignList **al, *newal = NULL;
    BPTR lateLock = BNULL;
    STRPTR lateName = NULL;
    LONG error = 0;
    ULONG cnt;
    BOOL success = DOSFALSE;

    D(bug("[DOS] %s('%s', 0x%p, %d)\n", __func__, name, lock, position);)

    if (lock == BNULL)
        return DOSFALSE;

    dl = LockDosList(LDF_ASSIGNS | LDF_WRITE);
    dl = FindDosEntry(dl, name, LDF_ASSIGNS);
    if (dl == NULL ||
        (dl->dol_Type != DLT_DIRECTORY && dl->dol_Type != DLT_LATE))
    {
        error = ERROR_OBJECT_WRONG_TYPE;
        goto unlock;
    }

    newal = AllocVec(sizeof(struct AssignList), MEMF_PUBLIC | MEMF_CLEAR);
    if (newal == NULL)
    {
        error = ERROR_NO_FREE_STORE;
        goto unlock;
    }

    /* Position zero always selects the primary, even with a secondary list. */
    cnt = 0;
    for (al = &dl->dol_misc.dol_assign.dol_List;
         position != 0 && *al && cnt < position + 1;
         al = &(*al)->al_Next, cnt++)
        ;

    if (cnt == 0 && dl->dol_Type == DLT_LATE && dl->dol_Lock == BNULL)
    {
        ULONG len;

        if (dl->dol_misc.dol_assign.dol_AssignName == NULL)
        {
            error = ERROR_OBJECT_WRONG_TYPE;
            goto unlock;
        }

        /* AssignLate() stores a terminated path; the write lock keeps it valid. */
        len = strlen((const char *)dl->dol_misc.dol_assign.dol_AssignName) + 1; /* Flawfinder: ignore */
        lateName = AllocVec(len, MEMF_PUBLIC);
        if (lateName == NULL)
        {
            error = ERROR_NO_FREE_STORE;
            goto unlock;
        }
        CopyMem(dl->dol_misc.dol_assign.dol_AssignName, lateName, len);

        /* Resolving a path can wait on a handler that needs the DosList. */
        UnLockDosList(LDF_ASSIGNS | LDF_WRITE);
        lateLock = Lock(lateName, SHARED_LOCK);
        if (lateLock == BNULL)
        {
            error = IoErr();
            goto cleanup;
        }

        dl = LockDosList(LDF_ASSIGNS | LDF_WRITE);
        dl = FindDosEntry(dl, name, LDF_ASSIGNS);
        if (dl == NULL ||
            (dl->dol_Type != DLT_DIRECTORY && dl->dol_Type != DLT_LATE) ||
            dl->dol_misc.dol_assign.dol_AssignName == NULL ||
            strcmp((const char *)lateName,
                   (const char *)dl->dol_misc.dol_assign.dol_AssignName) != 0)
        {
            error = ERROR_OBJECT_IN_USE;
            goto unlock;
        }

        /* Another task may have resolved the same assign in the meantime. */
        cnt = 0;
        for (al = &dl->dol_misc.dol_assign.dol_List;
             position != 0 && *al && cnt < position + 1;
             al = &(*al)->al_Next, cnt++)
            ;
    }

    if (cnt == 0)
    {
        BPTR previous = dl->dol_Lock;

        if (previous == BNULL)
        {
            if (dl->dol_Type != DLT_LATE || lateLock == BNULL)
            {
                error = ERROR_OBJECT_WRONG_TYPE;
                goto unlock;
            }
            previous = lateLock;
            lateLock = BNULL;
        }

        newal->al_Lock = previous;
        dl->dol_Lock = lock;
        dl->dol_Task = ((struct FileLock *)BADDR(lock))->fl_Task;
        /* Both targets are now locks, just as after late-assign promotion. */
        dl->dol_Type = DLT_DIRECTORY;
    }
    else
    {
        newal->al_Lock = lock;
    }

    newal->al_Next = *al;
    *al = newal;
    newal = NULL;
    success = DOSTRUE;

unlock:
    UnLockDosList(LDF_ASSIGNS | LDF_WRITE);
cleanup:
    if (lateLock != BNULL)
        UnLock(lateLock);
    FreeVec(lateName);
    FreeVec(newal);
    if (!success && error != 0)
        SetIoErr(error);
    return success;

    AROS_LIBFUNC_EXIT
} /* AssignAddToList */
