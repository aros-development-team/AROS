/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    Desc: Keep an assign's locks and entry while a DevProc refers to them.
*/

#include <proto/exec.h>
#include <proto/dos.h>

#include "dos_intern.h"

/*
 * GetDeviceProc() returns the lock and the DosList entry of an assign
 * themselves, not copies, and the caller uses them without the DosList being
 * locked. Every DevProc for an assign is therefore recorded here. When the
 * assign is changed in the meantime, the DevProc takes over what the assign
 * would have freed, and the last one that refers to it frees it.
 *
 * A DevProc is recorded while the DosList is locked for reading, and an
 * assign gives up a lock or its entry while it is locked for writing, so
 * neither can get between the other's steps. The semaphore is never held
 * across a packet to a handler.
 */
struct DevProcUse
{
    struct DevProcUse    *next;
    const struct DevProc *dp;
    struct DosList       *dl;
    BPTR                  lock;
    BOOL                  ownsLock;   /* the assign has given up 'lock' */
    BOOL                  ownsEntry;  /* the assign has given up 'dl' */
};

#define USESEM  (&IDosBase(DOSBase)->devprocsem)
#define USELIST (IDosBase(DOSBase)->devprocs)

static struct DevProcUse *find_use(const struct DevProc *dp, struct DosLibrary *DOSBase)
{
    struct DevProcUse *use;

    for (use = USELIST; use != NULL; use = use->next)
    {
        if (use->dp == dp)
            return use;
    }

    return NULL;
}

/* Let a DevProc that uses 'lock' take it over. FALSE if there is none. */
static BOOL pass_lock(BPTR lock, struct DosLibrary *DOSBase)
{
    struct DevProcUse *use;

    for (use = USELIST; use != NULL; use = use->next)
    {
        if (use->lock == lock)
        {
            use->ownsLock = TRUE;
            return TRUE;
        }
    }

    return FALSE;
}

/* The same for the DosList entry */
static BOOL pass_entry(const struct DosList *dl, struct DosLibrary *DOSBase)
{
    struct DevProcUse *use;

    for (use = USELIST; use != NULL; use = use->next)
    {
        if (use->dl == dl)
        {
            use->ownsEntry = TRUE;
            return TRUE;
        }
    }

    return FALSE;
}

static void free_entry(struct DosList *dl, struct DosLibrary *DOSBase)
{
    FreeVec(dl->dol_misc.dol_assign.dol_AssignName);
    FreeDosEntry(dl);
}

/* Record that 'dp' refers to the assign 'dl', without a lock of it so far.
 * The DosList must be locked. */
BOOL devproc_use(const struct DevProc *dp, struct DosList *dl, struct DosLibrary *DOSBase)
{
    struct DevProcUse *use = AllocMem(sizeof(struct DevProcUse), MEMF_PUBLIC | MEMF_CLEAR);

    if (use == NULL)
        return FALSE;

    use->dp = dp;
    use->dl = dl;

    ObtainSemaphore(USESEM);
    use->next = USELIST;
    USELIST = use;
    ReleaseSemaphore(USESEM);

    return TRUE;
}

/* Record that 'dp' refers to 'lock' from now on, instead of the one before.
 * Returns a lock that the caller has to unlock, without the DosList locked. */
BPTR devproc_setlock(const struct DevProc *dp, BPTR lock, struct DosLibrary *DOSBase)
{
    struct DevProcUse *use;
    BPTR old = BNULL;

    ObtainSemaphore(USESEM);
    use = find_use(dp, DOSBase);
    if (use != NULL)
    {
        if (use->ownsLock)
            old = use->lock;
        use->lock = lock;
        use->ownsLock = FALSE;
        if (old != BNULL && pass_lock(old, DOSBase))
            old = BNULL;
    }
    ReleaseSemaphore(USESEM);

    return old;
}

/* Free a DevProc, and what it was the last one to refer to. Keeps IoErr(). */
void devproc_free(struct DevProc *dp, struct DosLibrary *DOSBase)
{
    struct DevProcUse *use;
    struct DosList *dl = NULL;
    BPTR lock = BNULL;

    ObtainSemaphore(USESEM);
    use = find_use(dp, DOSBase);
    if (use != NULL)
    {
        struct DevProcUse **link;

        for (link = &USELIST; *link != use; link = &(*link)->next)
            ;
        *link = use->next;
        if (use->ownsLock && !pass_lock(use->lock, DOSBase))
            lock = use->lock;
        if (use->ownsEntry && !pass_entry(use->dl, DOSBase))
            dl = use->dl;
    }
    ReleaseSemaphore(USESEM);

    if (use != NULL)
        FreeMem(use, sizeof(struct DevProcUse));
    if (dl != NULL)
        free_entry(dl, DOSBase);

    if (dp->dvp_Flags & DVPF_UNLOCK)
        lock = dp->dvp_Lock;
    if (lock != BNULL)
    {
        LONG err = IoErr();

        UnLock(lock);
        SetIoErr(err);
    }

    FreeMem(dp, sizeof(struct DevProc));
}

/* An assign gives up one of its locks. The DosList must be locked for
 * writing. */
void assign_unlock(BPTR lock, struct DosLibrary *DOSBase)
{
    BOOL used;

    if (lock == BNULL)
        return;

    ObtainSemaphore(USESEM);
    used = pass_lock(lock, DOSBase);
    ReleaseSemaphore(USESEM);

    if (!used)
        UnLock(lock);
}

/* Free an assign that has been removed from the DosList, with its locks. The
 * DosList must be locked for writing. An entry that is still in use is left
 * without a list, so GetDeviceProc() finds no further directory in it. */
void assign_free(struct DosList *dl, struct DosLibrary *DOSBase)
{
    struct AssignList *al, *next;
    BOOL used;

    assign_unlock(dl->dol_Lock, DOSBase);

    for (al = dl->dol_misc.dol_assign.dol_List; al != NULL; al = next)
    {
        next = al->al_Next;
        assign_unlock(al->al_Lock, DOSBase);
        FreeVec(al);
    }
    dl->dol_misc.dol_assign.dol_List = NULL;

    ObtainSemaphore(USESEM);
    used = pass_entry(dl, DOSBase);
    ReleaseSemaphore(USESEM);

    if (!used)
        free_entry(dl, DOSBase);
}
