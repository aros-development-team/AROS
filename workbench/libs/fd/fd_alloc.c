/*
    Copyright (C) 2025-2026, The AROS Development Team. All rights reserved.
*/

#include <aros/libcall.h>
#include <proto/exec.h>
#include <exec/tasks.h>
#include <exec/lists.h>
#include <dos/dos.h>
#include <dos/dosextens.h>
#include <errno.h>

#include "fd_private.h"
#include LC_LIBDEFS_FILE

/*
    The program a task belongs to.

    A task that runs as a thread of a program shares the program's
    descriptors. Such a task is a plain Task, or a Process without a CLI,
    that another task made: it belongs to the program of that task. A
    Process with a CLI - a command of a Shell, the child made for a program
    that is about to be run - is a program by itself, and so is a task that
    has no parent.
*/
static BOOL fd_is_thread(struct Task *task)
{
    if (task->tc_Node.ln_Type == NT_TASK)
        return TRUE;
    if (task->tc_Node.ln_Type != NT_PROCESS)
        return FALSE;

    return ((struct Process *)task)->pr_CLI == BNULL;
}

static struct Task *fd_task_program(struct Task *task, ULONG *id)
{
    int depth;

    Forbid();
    for (depth = 0; depth < 32 && fd_is_thread(task); depth++)
    {
        struct ETask *et = GetETask(task);
        struct Task *parent = et ? (struct Task *)et->et_Parent : NULL;

        if (parent == NULL)
            break;
        task = parent;
    }
    *id = GetETaskID(task);
    Permit();

    return task;
}

/*
    The calling program's table, made when create is set. Called with
    fd_Lock held. The entries a program left behind are dropped when another
    task is found at its address.
*/
static struct fd_program *fd_get_program(struct fd_base *base, BOOL create)
{
    struct fd_program *prog;
    struct fd_alias *alias;
    struct Task *me = FindTask(NULL);
    struct Task *task = NULL;
    ULONG id = 0;

    ForeachNode(&base->fd_Aliases, alias)
    {
        if (alias->fa_Task == me)
        {
            task = alias->fa_Program;
            id = alias->fa_ProgramID;
            break;
        }
    }
    if (task == NULL)
        task = fd_task_program(me, &id);

    ForeachNode(&base->fd_Programs, prog)
    {
        if (prog->fp_Task != task)
            continue;
        if (prog->fp_TaskID != id)
        {
            if (prog->fp_Table)
                FreeVec(prog->fp_Table);
            prog->fp_Table = NULL;
            prog->fp_Slots = 0;
            prog->fp_Used = 0;
            prog->fp_TaskID = id;
        }
        return prog;
    }

    if (!create)
        return NULL;

    prog = AllocVec(sizeof(*prog), MEMF_ANY | MEMF_CLEAR);
    if (prog)
    {
        prog->fp_Task = task;
        prog->fp_TaskID = id;
        AddTail((struct List *)&base->fd_Programs, (struct Node *)&prog->fp_Node);
    }
    return prog;
}

/* A program that holds no number any more needs no table */
static void fd_drop_program(struct fd_program *prog)
{
    if (prog->fp_Used != 0)
        return;
    Remove((struct Node *)&prog->fp_Node);
    if (prog->fp_Table)
        FreeVec(prog->fp_Table);
    FreeVec(prog);
}

static LONG fd_ensure_capacity(struct fd_program *prog, ULONG min_slots)
{
    fd_entry *new_table;

    if (min_slots <= prog->fp_Slots)
        return 0;
    if (min_slots == 0)
        return EINVAL;

    new_table = AllocVec(min_slots * sizeof(*new_table), MEMF_ANY | MEMF_CLEAR);
    if (!new_table)
        return ENOMEM;

    if (prog->fp_Table) {
        CopyMem(prog->fp_Table, new_table, prog->fp_Slots * sizeof(*new_table));
        FreeVec(prog->fp_Table);
    }

    prog->fp_Table = new_table;
    prog->fp_Slots = min_slots;
    return 0;
}

static fd_entry *fd_get_entry(struct fd_program *prog, LONG fd)
{
    if (!prog || fd < 0 || (ULONG)fd >= prog->fp_Slots)
        return NULL;
    return &prog->fp_Table[fd];
}

/*****************************************************************************

    NAME */
        AROS_LH4(LONG, FD_Alloc,

/*  SYNOPSIS */
        AROS_LHA(LONG, startfd, D0),
        AROS_LHA(fd_owner_t, owner, D1),
        AROS_LHA(APTR, data, A0),
        AROS_LHA(LONG *, outfd, A1),

/*  LOCATION */
        struct fd_base *, FDBase, 5, FD)

/*  FUNCTION
        Allocate a file descriptor slot for the specified owner.

    INPUTS
        startfd - Starting descriptor number to search from.
        owner   - Descriptor owner identifier.
        data    - Optional owner data.
        outfd   - Pointer that receives the allocated descriptor.

    RESULT
        0 on success, or an errno-style error code.

    NOTES

    EXAMPLE

    BUGS

    SEE ALSO
        FD_Reserve()

    INTERNALS

*****************************************************************************/
{
    AROS_LIBFUNC_INIT

    LONG error = 0;
    LONG fd = startfd;
    fd_entry *entry = NULL;
    struct fd_program *prog;

    if (!outfd)
        return EINVAL;

    if (owner == FD_OWNER_NONE)
        return EINVAL;

    ObtainSemaphore(&FDBase->fd_Lock);

    if (fd < 0) {
        error = EBADF;
        goto done;
    }

    prog = fd_get_program(FDBase, TRUE);
    if (!prog) {
        error = ENOMEM;
        goto done;
    }

    for (;; fd++) {
        if ((ULONG)fd >= prog->fp_Slots) {
            error = fd_ensure_capacity(prog, fd + 1);
            if (error)
                break;
        }

        entry = &prog->fp_Table[fd];
        if (entry->owner == FD_OWNER_NONE) {
            entry->references = 1;
            entry->owner = owner;
            entry->data = data;
            prog->fp_Used++;
            *outfd = fd;
            break;
        }
    }
    fd_drop_program(prog);

 done:
    ReleaseSemaphore(&FDBase->fd_Lock);
    return error;

    AROS_LIBFUNC_EXIT
}

/*****************************************************************************

    NAME */
        AROS_LH3(LONG, FD_Reserve,

/*  SYNOPSIS */
        AROS_LHA(LONG, fd, D0),
        AROS_LHA(fd_owner_t, owner, D1),
        AROS_LHA(APTR, data, A0),

/*  LOCATION */
        struct fd_base *, FDBase, 6, FD)

/*  FUNCTION
        Reserve a specific file descriptor slot for the specified owner.

    INPUTS
        fd     - Descriptor number to reserve.
        owner  - Descriptor owner identifier.
        data   - Optional owner data.

    RESULT
        0 on success, or an errno-style error code.

    NOTES

    EXAMPLE

    BUGS

    SEE ALSO
        FD_Alloc()

    INTERNALS

*****************************************************************************/
{
    AROS_LIBFUNC_INIT

    LONG error = 0;
    fd_entry *entry = NULL;
    struct fd_program *prog;

    if (owner == FD_OWNER_NONE)
        return EINVAL;

    ObtainSemaphore(&FDBase->fd_Lock);

    if (fd < 0) {
        error = EBADF;
        goto done;
    }

    prog = fd_get_program(FDBase, TRUE);
    if (!prog) {
        error = ENOMEM;
        goto done;
    }

    error = fd_ensure_capacity(prog, fd + 1);
    if (!error) {
        entry = &prog->fp_Table[fd];
        if (entry->owner != FD_OWNER_NONE)
            error = EBUSY;
        else {
            entry->references = 1;
            entry->owner = owner;
            entry->data = data;
            prog->fp_Used++;
        }
    }
    fd_drop_program(prog);

 done:
    ReleaseSemaphore(&FDBase->fd_Lock);
    return error;

    AROS_LIBFUNC_EXIT
}

/*****************************************************************************

    NAME */
        AROS_LH2(LONG, FD_Free,

/*  SYNOPSIS */
        AROS_LHA(LONG, fd, D0),
        AROS_LHA(fd_owner_t, owner, D1),

/*  LOCATION */
        struct fd_base *, FDBase, 7, FD)

/*  FUNCTION
        Release one reference to a descriptor slot owned by a specific consumer.
        The slot becomes available only when its last reference is released.

    INPUTS
        fd     - Descriptor number to release.
        owner  - Descriptor owner identifier.

    RESULT
        0 on success, or an errno-style error code.

    NOTES

    EXAMPLE

    BUGS

    SEE ALSO
        FD_Reserve()

    INTERNALS

*****************************************************************************/
{
    AROS_LIBFUNC_INIT

    LONG error = 0;
    fd_entry *entry = NULL;
    struct fd_program *prog;

    if (owner == FD_OWNER_NONE)
        return EINVAL;

    ObtainSemaphore(&FDBase->fd_Lock);

    prog = fd_get_program(FDBase, FALSE);
    entry = fd_get_entry(prog, fd);
    if (!entry || entry->owner == FD_OWNER_NONE || entry->owner != owner) {
        error = EBADF;
        goto done;
    }

    if (--entry->references == 0) {
        entry->owner = FD_OWNER_NONE;
        entry->data = NULL;
        prog->fp_Used--;
        fd_drop_program(prog);
    }

 done:
    ReleaseSemaphore(&FDBase->fd_Lock);
    return error;

    AROS_LIBFUNC_EXIT
}

/*****************************************************************************

    NAME */
        AROS_LH1(LONG, FD_Check,

/*  SYNOPSIS */
        AROS_LHA(LONG, fd, D0),

/*  LOCATION */
        struct fd_base *, FDBase, 8, FD)

/*  FUNCTION
        Check whether a descriptor slot is available.

    INPUTS
        fd - Descriptor number to check.

    RESULT
        0 if the slot is free, or an errno-style error code.

    NOTES

    EXAMPLE

    BUGS

    SEE ALSO
        FD_GetOwner()

    INTERNALS

*****************************************************************************/
{
    AROS_LIBFUNC_INIT

    LONG error = 0;
    fd_entry *entry = NULL;

    ObtainSemaphore(&FDBase->fd_Lock);

    if (fd < 0) {
        error = EBADF;
        goto done;
    }

    entry = fd_get_entry(fd_get_program(FDBase, FALSE), fd);
    if (entry && entry->owner != FD_OWNER_NONE)
        error = EBUSY;

 done:
    ReleaseSemaphore(&FDBase->fd_Lock);
    return error;

    AROS_LIBFUNC_EXIT
}

/*****************************************************************************

    NAME */
        AROS_LH1(fd_owner_t, FD_GetOwner,

/*  SYNOPSIS */
        AROS_LHA(LONG, fd, D0),

/*  LOCATION */
        struct fd_base *, FDBase, 9, FD)

/*  FUNCTION
        Query the owner of a descriptor slot.

    INPUTS
        fd - Descriptor number to query.

    RESULT
        Owner identifier or FD_OWNER_NONE.

    NOTES

    EXAMPLE

    BUGS

    SEE ALSO
        FD_Check()

    INTERNALS

*****************************************************************************/
{
    AROS_LIBFUNC_INIT

    fd_owner_t owner = FD_OWNER_NONE;
    fd_entry *entry = NULL;

    ObtainSemaphore(&FDBase->fd_Lock);

    entry = fd_get_entry(fd_get_program(FDBase, FALSE), fd);
    if (entry)
        owner = entry->owner;

    ReleaseSemaphore(&FDBase->fd_Lock);
    return owner;

    AROS_LIBFUNC_EXIT
}

/*****************************************************************************

    NAME */
        AROS_LH1(APTR, FD_GetData,

/*  SYNOPSIS */
        AROS_LHA(LONG, fd, D0),

/*  LOCATION */
        struct fd_base *, FDBase, 10, FD)

/*  FUNCTION
        Query the owner data for a descriptor slot.

    INPUTS
        fd - Descriptor number to query.

    RESULT
        Owner data pointer or NULL.

    NOTES

    EXAMPLE

    BUGS

    SEE ALSO
        FD_SetData()

    INTERNALS

*****************************************************************************/
{
    AROS_LIBFUNC_INIT

    APTR data = NULL;
    fd_entry *entry = NULL;

    ObtainSemaphore(&FDBase->fd_Lock);

    entry = fd_get_entry(fd_get_program(FDBase, FALSE), fd);
    if (entry)
        data = entry->data;

    ReleaseSemaphore(&FDBase->fd_Lock);
    return data;

    AROS_LIBFUNC_EXIT
}

/*****************************************************************************

    NAME */
        AROS_LH3(LONG, FD_SetData,

/*  SYNOPSIS */
        AROS_LHA(LONG, fd, D0),
        AROS_LHA(fd_owner_t, owner, D1),
        AROS_LHA(APTR, data, A0),

/*  LOCATION */
        struct fd_base *, FDBase, 11, FD)

/*  FUNCTION
        Update the owner data for a descriptor slot.

    INPUTS
        fd    - Descriptor number to update.
        owner - Descriptor owner identifier.
        data  - Owner data pointer.

    RESULT
        0 on success, or an errno-style error code.

    NOTES

    EXAMPLE

    BUGS

    SEE ALSO
        FD_GetData()

    INTERNALS

*****************************************************************************/
{
    AROS_LIBFUNC_INIT

    LONG error = 0;
    fd_entry *entry = NULL;

    if (owner == FD_OWNER_NONE)
        return EINVAL;

    ObtainSemaphore(&FDBase->fd_Lock);

    entry = fd_get_entry(fd_get_program(FDBase, FALSE), fd);
    if (!entry || entry->owner != owner) {
        error = EBADF;
        goto done;
    }

    entry->data = data;

 done:
    ReleaseSemaphore(&FDBase->fd_Lock);
    return error;

    AROS_LIBFUNC_EXIT
}

/*****************************************************************************

    NAME */
        AROS_LH2(LONG, FD_Retain,

/*  SYNOPSIS */
        AROS_LHA(LONG, fd, D0),
        AROS_LHA(fd_owner_t, owner, D1),

/*  LOCATION */
        struct fd_base *, FDBase, 14, FD)

/*  FUNCTION
        Retain an existing descriptor reservation for an independent table
        inheriting the same descriptor number. FD_Free releases one reference;
        the number remains reserved until the last reference is released.

        The owner data pointer is shared by all references to the reservation;
        retaining a number does not retain or copy the object it points to.
        The owner must keep that object valid until the final FD_Free(), or
        use NULL as the owner data. A non-final FD_Free() leaves the data
        pointer unchanged. FD_SetData() replaces it for every reference, not
        just the calling table. Owners must synchronize data replacement and
        object destruction with their hook users under their own lock.

        Numbers belong to a program. A number that the calling program does
        not hold yet - one it was started with by its parent - is reserved
        for it with no owner data.

    INPUTS
        fd - Existing descriptor number.
        owner - Expected descriptor owner.

    RESULT
        Zero on success, EBADF if the reservation does not match, EINVAL for
        FD_OWNER_NONE, or EOVERFLOW if no further reference can be retained.

    SEE ALSO
        FD_Reserve(), FD_Free()

*****************************************************************************/
{
    AROS_LIBFUNC_INIT

    LONG error = 0;
    fd_entry *entry;
    struct fd_program *prog;

    if (owner == FD_OWNER_NONE)
        return EINVAL;

    ObtainSemaphore(&FDBase->fd_Lock);
    prog = fd_get_program(FDBase, TRUE);
    if (!prog)
        error = ENOMEM;
    else if (fd < 0)
        error = EBADF;
    else if ((error = fd_ensure_capacity(prog, fd + 1)) == 0)
    {
        entry = &prog->fp_Table[fd];
        if (entry->owner == FD_OWNER_NONE)
        {
            /* The number comes from another program's table: a program
               that was started with the descriptors of its parent. */
            entry->references = 1;
            entry->owner = owner;
            entry->data = NULL;
            prog->fp_Used++;
        }
        else if (entry->owner != owner)
            error = EBADF;
        else if (entry->references == (ULONG)-1)
            error = EOVERFLOW;
        else
            entry->references++;
    }
    if (prog)
        fd_drop_program(prog);
    ReleaseSemaphore(&FDBase->fd_Lock);
    return error;

    AROS_LIBFUNC_EXIT
}

/*****************************************************************************

    NAME */
        AROS_LH1(LONG, FD_ThreadAttach,

/*  SYNOPSIS */
        AROS_LHA(struct Task *, parent, A0),

/*  LOCATION */
        struct fd_base *, FDBase, 15, FD)

/*  FUNCTION
        Make the calling task a thread of another program, as far as
        descriptors are concerned.

        Descriptor numbers belong to a program: a task and the tasks that run
        as its threads. A task that is attached uses the numbers of the
        program it is attached to. A task that sets up the descriptors of a
        program it is about to start attaches itself to that program, and
        detaches when it is done.

    INPUTS
        parent - a task of the program to attach to, or NULL to detach and
                 use the caller's own numbers again.

    RESULT
        0 on success, ENOMEM when the attachment could not be recorded.

    NOTES
        Only the calling task is attached, not its threads.

    SEE ALSO
        FD_Alloc(), FD_Reserve(), FD_Retain()

*****************************************************************************/
{
    AROS_LIBFUNC_INIT

    struct fd_alias *alias, *found = NULL;
    struct Task *me = FindTask(NULL);
    LONG error = 0;

    ObtainSemaphore(&FDBase->fd_Lock);

    ForeachNode(&FDBase->fd_Aliases, alias)
    {
        if (alias->fa_Task == me)
        {
            found = alias;
            break;
        }
    }

    if (parent == NULL)
    {
        if (found)
        {
            Remove((struct Node *)&found->fa_Node);
            FreeVec(found);
        }
    }
    else
    {
        if (!found)
        {
            found = AllocVec(sizeof(*found), MEMF_ANY | MEMF_CLEAR);
            if (found)
            {
                found->fa_Task = me;
                AddTail((struct List *)&FDBase->fd_Aliases, (struct Node *)&found->fa_Node);
            }
        }
        if (found)
            found->fa_Program = fd_task_program(parent, &found->fa_ProgramID);
        else
            error = ENOMEM;
    }

    ReleaseSemaphore(&FDBase->fd_Lock);
    return error;

    AROS_LIBFUNC_EXIT
}
