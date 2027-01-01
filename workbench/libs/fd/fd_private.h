#ifndef FD_PRIVATE_H
#define FD_PRIVATE_H

/*
    Copyright (C) 2025-2026, The AROS Development Team. All rights reserved.
*/

#include <exec/libraries.h>
#include <exec/semaphores.h>
#include <exec/lists.h>
#include <exec/tasks.h>

#include <libraries/fd.h>

typedef struct fd_entry {
    fd_owner_t owner;
    APTR data;
    ULONG references; /* independent descriptor tables retaining this number */
} fd_entry;

/*
    The descriptor numbers of one program. A program is a task together with
    the tasks that run as its threads; each program has numbers of its own.
*/
struct fd_program {
    struct MinNode fp_Node;
    struct Task *fp_Task;       /* the task the program's threads lead back to */
    ULONG fp_TaskID;            /* its unique id: tells a later task at the same address apart */
    fd_entry *fp_Table;
    ULONG fp_Slots;
    ULONG fp_Used;              /* entries that have an owner */
};

/* A task attached to another program as a thread (FD_ThreadAttach()) */
struct fd_alias {
    struct MinNode fa_Node;
    struct Task *fa_Task;
    struct Task *fa_Program;
    ULONG fa_ProgramID;
};

struct fd_base {
    struct Library fd_LibNode;
    struct SignalSemaphore fd_Lock;
    struct MinList fd_Programs;
    struct MinList fd_Aliases;
    const struct fd_hooks *fd_OwnerHooks[FD_OWNER_MAX];
};

#endif /* FD_PRIVATE_H */
