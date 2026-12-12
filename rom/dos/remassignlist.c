/*
    Copyright (C) 1995-2013, The AROS Development Team. All rights reserved.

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
        Remove an entry from a multi-dir assign. The entry removed will be
        the first one that the SameLock() function called on the 'lock'
        parameter returns that they belong to the same object.

        The entry for this lock will be removed from the lock, and the
        lock for the entry in the list will be unlocked.

    INPUTS
        name    - Name of the device to remove lock from. This should
                  not contain the trailing ':'.
        lock    - Lock on the object to remove from the list.

    RESULT
        success - Have we actually succeeded

    NOTES

    EXAMPLE

    BUGS
        If this is the first lock in a list, this will not set
        dol_Device/dol_Unit correctly.

    SEE ALSO

    INTERNALS

*****************************************************************************/
{
    AROS_LIBFUNC_INIT

    struct DosList *dl = NULL;
    BOOL res = DOSFALSE;

    D(bug("RemAssignList: name = \"%s\", lock = $%lx\n", name, lock));
    dl = LockDosList(LDF_ASSIGNS | LDF_WRITE);

    while (!res && (dl = FindDosEntry(dl, name, LDF_ASSIGNS)))
    {
        struct AssignList *al, *lastal = NULL;

        al = dl->dol_misc.dol_assign.dol_List;

        /*
            We have a matching element, lets find the correct
            member to remove. Initially check the inline lock.
        */

        if (SameLock(dl->dol_Lock, lock) == LOCK_SAME)
        {
            /*
                This is a bit tricky, me move the first element
                in the list to the header
            */
            
            UnLock(dl->dol_Lock);

            if (al)
            {
                dl->dol_misc.dol_assign.dol_List = al->al_Next;
                dl->dol_Lock = al->al_Lock;
                dl->dol_Task = ((struct FileLock *)BADDR(dl->dol_Lock))->fl_Task;
                FreeVec(al);
            }
            else
            {
                RemDosEntry(dl);
                FreeDosEntry(dl);
            }
            
            res = DOSTRUE;
        }
        else
        {
            while (al)
            {
                if (SameLock(al->al_Lock, lock) == LOCK_SAME)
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

                    UnLock(al->al_Lock);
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
