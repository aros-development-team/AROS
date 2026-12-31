/*
    Copyright (C) 1995-2026, The AROS Development Team. All rights reserved.

    Desc: RemAssignList() - Remove an entry from a multi-dir assign.
*/

#include <aros/debug.h>
#include "dos_intern.h"
#include <proto/exec.h>

/*****************************************************************************

    NAME */
#include <proto/dos.h>

        AROS_LH2(LONG, RemAssignList,

/*  SYNOPSIS */
        AROS_LHA(CONST_STRPTR, name, D1),
        AROS_LHA(BPTR  , lock, D2),

/*  LOCATION */
        struct DosLibrary *, DOSBase, 106, Dos)

/*  FUNCTION
        Remove the first target of an assign that SameLock() identifies as
        the same object as lock. The stored lock is released as soon as no
        result of GetDeviceProc() uses it any more. If the primary
        target is removed, the next target, if present, becomes primary and
        its filesystem handler is used. If no target remains, the assign is
        removed.

    INPUTS
        name - NUL-terminated assign name without a trailing colon.
        lock - Lock identifying the target to remove. The caller retains
               ownership of this lock.

    RESULT
        Nonzero if a matching target was removed, zero otherwise.

    NOTES
        An unresolved deferred or non-binding assign has no primary lock
        to remove.

    SEE ALSO
        AssignAdd(), AssignAddToList(), AssignLock(), SameLock()

*****************************************************************************/
{
    AROS_LIBFUNC_INIT

    struct DosList *dl = NULL;
    BOOL res = DOSFALSE;

    D(bug("RemAssignList: name = \"%s\", lock = $%lx\n", name, lock));
    if (lock == BNULL)
        return DOSFALSE;

    dl = LockDosList(LDF_ASSIGNS | LDF_WRITE);

    while (!res && (dl = FindDosEntry(dl, name, LDF_ASSIGNS)))
    {
        struct AssignList *al, *lastal = NULL;

        if (dl->dol_Type != DLT_DIRECTORY && dl->dol_Type != DLT_LATE)
            continue;

        al = dl->dol_misc.dol_assign.dol_List;

        /*
            We have a matching element, lets find the correct
            member to remove. Initially check the inline lock.
        */

        if (dl->dol_Lock != BNULL && SameLock(dl->dol_Lock, lock) == LOCK_SAME)
        {
            /*
                Promote the first secondary lock to the primary target.
            */

            if (al != NULL && al->al_Lock == BNULL)
            {
                SetIoErr(ERROR_OBJECT_WRONG_TYPE);
                break;
            }

            if (al)
            {
                assign_unlock(dl->dol_Lock, DOSBase);
                dl->dol_misc.dol_assign.dol_List = al->al_Next;
                dl->dol_Lock = al->al_Lock;
                dl->dol_Task = ((struct FileLock *)BADDR(dl->dol_Lock))->fl_Task;
                FreeVec(al);
            }
            else
            {
                RemDosEntry(dl);
                assign_free(dl, DOSBase);
            }
            
            res = DOSTRUE;
        }
        else
        {
            while (al)
            {
                if (al->al_Lock != BNULL && SameLock(al->al_Lock, lock) == LOCK_SAME)
                {
                    /* Remove this element. Singly linked list */
                    if (lastal == NULL)
                    {
                        /* First element of list... */
                        dl->dol_misc.dol_assign.dol_List = al->al_Next;
                    }
                    else
                    {
                        lastal->al_Next = al->al_Next;
                    }

                    assign_unlock(al->al_Lock, DOSBase);
                    FreeVec(al);
                    al = NULL;
                    res = DOSTRUE;
                }
                else
                {
                    lastal = al;
                    al = al->al_Next;
                }
            }
        } /* in the assignlist */

    } /* the assign exists */

    UnLockDosList(LDF_ASSIGNS | LDF_WRITE);

    return res;

    AROS_LIBFUNC_EXIT
} /* RemAssignList */
