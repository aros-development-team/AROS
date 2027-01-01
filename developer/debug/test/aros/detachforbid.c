/*
    Copyright (C) 2027, The AROS Development Team. All rights reserved.

    Test: a command that detaches itself leaves task switching as it was.

    Runs detachforbidchild (built beside this test) through RunCommand() on
    this process, as a Shell does. Task switching is checked with a process of
    higher priority, which has to run at once unless this one is in Forbid().
    The nesting count itself is private on SMP builds.

    Then runs detachforbidrace, which checks that the detached process does
    not free the code before the original program has returned, and that its
    return code does not become the one of the original program.

    Then runs detachforbiddirect, which starts two detaching commands by
    calling their code itself. Both detached processes have to end while it
    still runs, its arguments have to stay as they are, and both segments
    have to be unloaded after it.
*/

#include <proto/exec.h>
#include <proto/dos.h>
#include <dos/dosextens.h>
#include <dos/dostags.h>
#include <utility/tagitem.h>

#define ROUNDS 10
#define CHILD "PROGDIR:detachforbidchild"
#define RACE "PROGDIR:detachforbidrace"
#define DIRECT "PROGDIR:detachforbiddirect"

static struct Task *me;
static volatile int helper_ran;
static int failures;

static void helper(void)
{
    helper_ran = 1;
    /* The test must not go on, and end, before this process has ended. */
    Forbid();
    Signal(me, SIGF_SINGLE);
}

/* 1 if other tasks can run, 0 if not, -1 if that could not be tested */
static int can_switch(void)
{
    volatile long i;
    int ran;

    helper_ran = 0;
    SetSignal(0, SIGF_SINGLE);
    if (!CreateNewProcTags(NP_Entry, (IPTR)helper,
                           NP_Name, (IPTR)"detachforbid helper",
                           NP_Priority, me->tc_Node.ln_Pri + 1,
                           TAG_DONE))
        return -1;

    for (i = 0; i < 100000000 && !helper_ran; i++)
        ;
    ran = helper_ran;

    /* Wait() lets the helper run in any case. */
    Wait(SIGF_SINGLE);

    return ran;
}

static void check(LONG expected, const char *what)
{
    LONG result = can_switch();

    if (result != expected)
    {
        Printf((CONST_STRPTR)"FAIL: %s: %ld, expected %ld\n", what, result, expected);
        failures++;
    }
}

/* dos.library knows a segment until it is unloaded. */
static int loaded(BPTR seg)
{
    IPTR handle = 0;
    struct TagItem tags[] =
    {
        { GSLI_ElfHandle, (IPTR)&handle },
        { GSLI_68KHUNK,   (IPTR)&handle },
        { TAG_DONE,       0          }
    };

    return GetSegListInfo(seg, tags) != 0;
}

static BPTR load(const char *name)
{
    BPTR seg = LoadSeg((CONST_STRPTR)name);

    if (!seg)
    {
        Printf((CONST_STRPTR)"FAIL: %s could not be loaded (error %ld)\n", name, (LONG)IoErr());
        failures++;
    }

    return seg;
}

static void command(const char *name, BPTR seg)
{
    BPTR nilin, nilout, in, out;
    LONG rc;

    /*
     * With NIL: the detached process has no file to close, so it does not
     * wait for a handler that a Forbid() of this process may keep from
     * running.
     */
    nilin = Open((CONST_STRPTR)"NIL:", MODE_OLDFILE);
    nilout = Open((CONST_STRPTR)"NIL:", MODE_NEWFILE);
    in = SelectInput(nilin);
    out = SelectOutput(nilout);

    rc = RunCommand(seg, 65536, (STRPTR)"\n", 1);

    SelectInput(in);
    SelectOutput(out);
    Close(nilin);
    Close(nilout);

    if (rc != RETURN_OK)
    {
        Printf((CONST_STRPTR)"FAIL: %s: return code %ld\n", name, rc);
        failures++;
    }
}

static int run(const char *name)
{
    struct CommandLineInterface *cli = Cli();
    BPTR module = cli->cli_Module;
    BPTR seg = load(name);

    if (!seg)
        return 0;

    /* The detached process takes the segment over from cli_Module. */
    cli->cli_Module = seg;
    command(name, seg);

    /* The command clears it when it hands the segment over. */
    if (Cli()->cli_Module)
    {
        Printf((CONST_STRPTR)"FAIL: the command did not detach\n");
        failures++;
        UnLoadSeg(cli->cli_Module);
    }
    cli->cli_Module = module;

    return failures == 0;
}

static void run_direct(void)
{
    BPTR segs[2] = { BNULL, BNULL };
    BPTR seg = load(DIRECT);
    APTR userdata = me->tc_UserData;
    LONG i, ticks;

    if (!seg)
        return;

    /* The command runs on this process and leaves the segments here. */
    me->tc_UserData = segs;
    command(DIRECT, seg);
    me->tc_UserData = userdata;
    UnLoadSeg(seg);

    for (i = 0; i < 2 && failures == 0; i++)
    {
        /* Unloaded with the detached process or with the command. */
        for (ticks = 0; ticks < 250 && loaded(segs[i]); ticks++)
            Delay(1);
        if (loaded(segs[i]))
        {
            Printf((CONST_STRPTR)"FAIL: segment %ld was not unloaded\n", i + 1);
            failures++;
        }
    }

    if (failures == 0)
        check(1, "after the direct starts");
}

int main(void)
{
    int i;

    me = FindTask(NULL);
    if (!Cli())
        return RETURN_FAIL;

    check(1, "before the command");

    for (i = 0; i < ROUNDS && failures == 0; i++)
    {
        if (run(CHILD))
            check(1, "after the command");
    }

    /* A Forbid() of the caller stays. */
    if (failures == 0)
    {
        int ok;

        Forbid();
        ok = run(CHILD);
        if (ok)
            check(0, "after the command, with a Forbid() of the caller");
        Permit();
        if (ok)
            check(1, "after the caller's Permit()");
    }

    for (i = 0; i < ROUNDS && failures == 0; i++)
        run(RACE);

    if (failures == 0)
        run_direct();

    if (failures == 0)
        Printf((CONST_STRPTR)"PASS\n");

    return failures ? RETURN_FAIL : RETURN_OK;
}
