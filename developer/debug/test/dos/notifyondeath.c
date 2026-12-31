/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    A process made with NP_NotifyOnDeath signals its parent when it ends:

    - the parent gets SIGF_CHILD, and not before ChildStatus() says that the
      child has exited;
    - a child given up with ChildOrphan() has nobody to signal and has to end
      all the same;
    - a child whose parent has ended belongs to the parent's parent, which is
      the one to be signalled.
*/

#include <devices/timer.h>
#include <dos/dos.h>
#include <dos/dostags.h>
#include <exec/io.h>
#include <exec/tasks.h>
#include <proto/dos.h>
#include <proto/exec.h>

#include <stdio.h>

#define CHILD_TICKS 10
#define POLLS       50      /* of CHILD_TICKS */
#define WAIT_SECS   10

static struct MsgPort *port;
static struct timerequest *timer;
static volatile ULONG known, go, grandchild;
static int failed;

static void check(BOOL ok, const char *what)
{
    printf("%s: %s\n", ok ? "PASS" : "FAIL", what);
    if (!ok)
        failed++;
}

/* The parent decides about the child before the child ends */
static void child(void)
{
    while (!go)
        Delay(CHILD_TICKS);
}

/* One priority below its creator, which so runs as soon as it is signalled */
static struct Process *start(APTR entry, BOOL notify, ULONG *id)
{
    struct Process *process;

    process = CreateNewProcTags(
        NP_Entry, (IPTR)entry,
        NP_Name, (IPTR)"notifyondeath child",
        NP_Priority, FindTask(NULL)->tc_Node.ln_Pri - 1,
        NP_NotifyOnDeath, notify,
        TAG_DONE);
    if (process)
        *id = GetETask(process)->et_UniqueID;
    return process;
}

/* Ends as soon as its ID has been read, and leaves a child behind */
static void middle(void)
{
    ULONG id;

    while (!known)
        Delay(1);
    if (start(child, TRUE, &id))
        grandchild = id;
}

static BOOL running(ULONG id)
{
    struct Task *task;

    Forbid();
    task = FindTaskByPID(id);
    Permit();
    return task != NULL;
}

static BOOL ended(ULONG id)
{
    int i;

    for (i = 0; i < POLLS && running(id); i++)
        Delay(CHILD_TICKS);
    return i < POLLS;
}

/* What ChildStatus() says at the moment SIGF_CHILD arrives, or -1 without it */
static LONG signalled(ULONG id)
{
    ULONG signals;
    LONG status = -1;

    /* WaitIO() may have left the signal of the last request */
    SetSignal(0, 1UL << port->mp_SigBit);
    timer->tr_node.io_Command = TR_ADDREQUEST;
    timer->tr_time.tv_secs = WAIT_SECS;
    timer->tr_time.tv_micro = 0;
    SendIO(&timer->tr_node);
    signals = Wait(SIGF_CHILD | (1UL << port->mp_SigBit));
    if (signals & SIGF_CHILD)
        status = ChildStatus(id);
    AbortIO(&timer->tr_node);
    WaitIO(&timer->tr_node);
    return status;
}

static void test_parent(void)
{
    ULONG id;
    LONG status;

    go = FALSE;
    if (!start(child, TRUE, &id))
    {
        check(FALSE, "a child is started");
        return;
    }
    go = TRUE;
    status = signalled(id);
    check(status != -1, "the parent is signalled");
    check(status == CHILD_EXITED, "the child has exited when the signal arrives");
    ended(id);
    ChildFree(id);
}

static void test_orphan(void)
{
    ULONG id;

    go = FALSE;
    SetSignal(0, SIGF_CHILD);
    if (!start(child, TRUE, &id))
    {
        check(FALSE, "a child to give up is started");
        return;
    }
    check(ChildOrphan(id) == 0, "ChildOrphan()");
    go = TRUE;
    check(ended(id), "the orphan ended");
    Delay(CHILD_TICKS);
    check(!(SetSignal(0, SIGF_CHILD) & SIGF_CHILD), "no signal for the orphan");
}

static void test_grandchild(void)
{
    ULONG id;

    go = FALSE;
    known = FALSE;
    grandchild = 0;
    if (!start(middle, FALSE, &id))
    {
        check(FALSE, "a child with a child is started");
        return;
    }
    known = TRUE;
    if (!ended(id) || !grandchild)
    {
        check(FALSE, "the child started its own child and ended");
        go = TRUE;
        Delay(POLLS * CHILD_TICKS);
        return;
    }
    SetSignal(0, SIGF_CHILD);
    check(ChildStatus(grandchild) == CHILD_ACTIVE, "the child of an ended child is ours");
    go = TRUE;
    check(signalled(grandchild) == CHILD_EXITED, "we are signalled when it exits");
    ended(grandchild);
    ChildFree(grandchild);
}

int main(void)
{
    port = CreateMsgPort();
    timer = (struct timerequest *)CreateIORequest(port, sizeof(*timer));
    if (timer && OpenDevice("timer.device", UNIT_VBLANK, &timer->tr_node, 0) == 0)
    {
        SetSignal(0, SIGF_CHILD);
        test_parent();
        test_orphan();
        test_grandchild();
        CloseDevice(&timer->tr_node);
    }
    else
        check(FALSE, "timer.device opens");
    DeleteIORequest(&timer->tr_node);
    DeleteMsgPort(port);

    printf("%s: %d check(s) failed\n", failed ? "FAIL" : "PASS", failed);
    return failed ? RETURN_FAIL : RETURN_OK;
}
