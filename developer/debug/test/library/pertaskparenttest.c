/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    Test for the parent of a per-task library base.

    A task without a base of its own opens a pertaskbase library under the base
    of its parent task. That parent must be a base that is still open, and it
    must not be the base of an unrelated task.
*/

#include <proto/exec.h>
#include <proto/dos.h>
#include <aros/libcall.h>
#include <dos/dostags.h>

#define LIBNAME "pertask.library"

struct Worker
{
    struct Task *task;
    struct Library *base;
    struct Library *parent;
    BOOL wanted;
    BOOL quit;
};

static struct Task *maintask;
static struct Worker *starting;
static LONG failures;

static struct Library *parentof(struct Library *base)
{
    return AROS_LC0(struct Library *, GetParentBase, struct Library *, base, 5, Pertask);
}

/* Has the library open or closed, as the main task wants it. */
static void worker(void)
{
    struct Worker *w = starting;

    w->task = FindTask(NULL);
    Signal(maintask, SIGBREAKF_CTRL_F);

    for (;;)
    {
        Wait(SIGBREAKF_CTRL_F);
        if (w->quit)
            break;
        if (w->wanted)
        {
            w->base = OpenLibrary((CONST_STRPTR)LIBNAME, 0);
            w->parent = w->base ? parentof(w->base) : NULL;
        }
        else
        {
            CloseLibrary(w->base);
            w->base = NULL;
        }
        Signal(maintask, SIGBREAKF_CTRL_F);
    }

    Forbid();
    Signal(maintask, SIGBREAKF_CTRL_F);
}

static BOOL start(struct Worker *w)
{
    starting = w;
    if (!CreateNewProcTags(NP_Entry, (IPTR)worker, NP_Name, (IPTR)"pertaskparenttest worker",
                           TAG_DONE))
        return FALSE;
    Wait(SIGBREAKF_CTRL_F);

    return TRUE;
}

static void ask(struct Worker *w, BOOL wanted)
{
    w->wanted = wanted;
    Signal(w->task, SIGBREAKF_CTRL_F);
    Wait(SIGBREAKF_CTRL_F);
}

static void stop(struct Worker *w)
{
    w->quit = TRUE;
    Signal(w->task, SIGBREAKF_CTRL_F);
    Wait(SIGBREAKF_CTRL_F);
}

static void check(CONST_STRPTR what, struct Library *got, struct Library *expected)
{
    BOOL pass = (got == expected);

    if (!pass)
        failures++;
    Printf((CONST_STRPTR)"PERTASKPARENT %s: %s, parent %p, expected %p\n",
           pass ? "PASS" : "FAIL", what, got, expected);
}

/* The parent task closes its base between two opens of its child. */
static BOOL closed_parent(void)
{
    struct Worker child = {0};
    struct Library *mine = OpenLibrary((CONST_STRPTR)LIBNAME, 0);

    if (!mine)
        return FALSE;
    if (!start(&child))
    {
        CloseLibrary(mine);
        return FALSE;
    }

    ask(&child, TRUE);
    check((CONST_STRPTR)"parent base open", child.parent, mine);
    ask(&child, FALSE);
    ask(&child, TRUE);
    check((CONST_STRPTR)"parent base still open", child.parent, mine);
    ask(&child, FALSE);

    CloseLibrary(mine);
    ask(&child, TRUE);
    check((CONST_STRPTR)"parent base closed", child.parent, NULL);
    ask(&child, FALSE);
    stop(&child);

    return TRUE;
}

/* This task closes the base of one worker, and the memory becomes the base of
   another one. The first worker's slot then names that other base. */
static BOOL reused_base(void)
{
    struct Worker first = {0}, other = {0};
    struct Library *old;
    BOOL reused;

    if (!start(&first))
        return FALSE;
    if (!start(&other))
    {
        stop(&first);
        return FALSE;
    }

    ask(&first, TRUE);
    old = first.base;
    CloseLibrary(old);
    ask(&other, TRUE);
    reused = (other.base == old);
    ask(&first, TRUE);
    if (reused)
        check((CONST_STRPTR)"memory reused by another task", first.parent, NULL);
    else
        Printf((CONST_STRPTR)"PERTASKPARENT SKIP: the memory was not reused\n");

    ask(&first, FALSE);
    ask(&other, FALSE);
    stop(&other);
    stop(&first);

    return TRUE;
}

/* A worker closes the base of this task, and the memory becomes the base of
   that worker. The slot of this task then names that base, and a child of this
   task must not get it as its parent. */
static BOOL reused_parent(void)
{
    struct Worker child = {0}, other = {0};
    struct Library *mine;
    BOOL reused;

    if (!start(&child))
        return FALSE;
    if (!start(&other))
    {
        stop(&child);
        return FALSE;
    }

    /* The first open of a task also allocates its slots. Do that before, so
       that the slots do not take the memory of the closed base. */
    ask(&child, TRUE);
    ask(&child, FALSE);
    ask(&other, TRUE);
    ask(&other, FALSE);

    mine = OpenLibrary((CONST_STRPTR)LIBNAME, 0);
    other.base = mine;
    ask(&other, FALSE);
    ask(&other, TRUE);
    reused = (other.base == mine);
    ask(&child, TRUE);
    if (reused)
        check((CONST_STRPTR)"parent memory reused by another task", child.parent, NULL);
    else
        Printf((CONST_STRPTR)"PERTASKPARENT SKIP: the parent memory was not reused\n");

    ask(&child, FALSE);
    ask(&other, FALSE);
    stop(&other);
    stop(&child);

    return TRUE;
}

int main(void)
{
    maintask = FindTask(NULL);
    SetSignal(0, SIGBREAKF_CTRL_F);

    /* The last one leaves the slot of this task stale */
    if (!closed_parent() || !reused_base() || !reused_parent())
    {
        Printf((CONST_STRPTR)"PERTASKPARENT INCONCLUSIVE: could not open " LIBNAME
               " or start a process\n");
        return RETURN_WARN;
    }

    return failures ? RETURN_FAIL : RETURN_OK;
}
