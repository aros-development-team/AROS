/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    A process made with NP_NotifyOnDeath signals its parent when it ends.
    When the parent gave it up with ChildOrphan() there is nobody to signal,
    and the process has to end all the same.
*/

#include <dos/dos.h>
#include <dos/dostags.h>
#include <exec/tasks.h>
#include <proto/dos.h>
#include <proto/exec.h>

#include <stdio.h>

#define CHILD_TICKS 10
#define POLLS       50      /* of CHILD_TICKS */

static volatile ULONG go;

/* The parent decides about the child before the child ends */
static void child(void)
{
    while (!go)
        Delay(CHILD_TICKS);
}

static struct Process *start(ULONG *id)
{
    struct Process *process;

    go = FALSE;
    process = CreateNewProcTags(
        NP_Entry, (IPTR)child,
        NP_Name, (IPTR)"notifyondeath child",
        NP_NotifyOnDeath, TRUE,
        TAG_DONE);
    if (process)
        *id = GetETask(process)->et_UniqueID;
    return process;
}

static BOOL running(ULONG id)
{
    struct Task *task;

    Forbid();
    task = FindTaskByPID(id);
    Permit();
    return task != NULL;
}

int main(void)
{
    ULONG id, signals;
    int i, failed = 0;

    SetSignal(0, SIGF_CHILD);
    if (!start(&id))
        return RETURN_FAIL;
    go = TRUE;
    for (i = 0; i < POLLS && !(SetSignal(0, 0) & SIGF_CHILD); i++)
        Delay(CHILD_TICKS);
    signals = SetSignal(0, SIGF_CHILD);
    ChildFree(id);
    printf("%s: the parent is signalled\n", signals & SIGF_CHILD ? "PASS" : "FAIL");
    if (!(signals & SIGF_CHILD))
        failed = 1;

    if (!start(&id))
        return RETURN_FAIL;
    if (ChildOrphan(id) != 0)
    {
        printf("FAIL: ChildOrphan()\n");
        failed = 1;
    }
    go = TRUE;
    for (i = 0; i < POLLS && running(id); i++)
        Delay(CHILD_TICKS);
    Delay(CHILD_TICKS);
    signals = SetSignal(0, SIGF_CHILD);
    printf("%s: the orphan ended\n", i < POLLS ? "PASS" : "FAIL");
    printf("%s: no signal for the orphan\n", signals & SIGF_CHILD ? "FAIL" : "PASS");
    if (i == POLLS || (signals & SIGF_CHILD))
        failed = 1;

    return failed ? RETURN_FAIL : RETURN_OK;
}
