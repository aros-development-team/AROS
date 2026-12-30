/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    SystemTagList() passes NP_Priority on to the process of the new shell.
    Without the tag the shell gets the priority of the caller.

    The program starts itself as the command. The command returns its own
    priority plus RC_BASE as its return code, which stays positive and below
    the failure level of the shell.
*/

#include <dos/dos.h>
#include <dos/dosextens.h>
#include <dos/dostags.h>
#include <exec/tasks.h>
#include <proto/dos.h>
#include <proto/exec.h>

#include <stdio.h>
#include <string.h>

#define RC_BASE 5

static int failed;

static void check(const char *what, LONG rc, LONG expected)
{
    int ok = (rc == RC_BASE + expected);

    if (!ok)
        failed = 1;
    printf("%s: %s: priority %ld, expected %ld\n", ok ? "PASS" : "FAIL", what,
           (long)(rc - RC_BASE), (long)expected);
}

int main(int argc, char **argv)
{
    struct Task *me = FindTask(NULL);
    char path[256], command[280];
    BYTE old;

    if (argc == 2 && strcmp(argv[1], "report") == 0)
        return RC_BASE + me->tc_Node.ln_Pri;

    if (!GetProgramName((STRPTR)command, sizeof(command)))
    {
        printf("FAIL: no program name\n");
        return RETURN_FAIL;
    }
    strcpy(path, "PROGDIR:");
    if (!AddPart((STRPTR)path, FilePart((STRPTR)command), sizeof(path)))
        return RETURN_FAIL;
    {
        /* PROGDIR: means another directory to the new shell. */
        BPTR lock = Lock((STRPTR)path, SHARED_LOCK);
        BOOL ok = lock && NameFromLock(lock, (STRPTR)path, sizeof(path));

        if (lock)
            UnLock(lock);
        if (!ok)
        {
            printf("FAIL: cannot find the program\n");
            return RETURN_FAIL;
        }
    }
    snprintf(command, sizeof(command), "\"%s\" report", path);

    /* A command that uses the processor must not be able to stop the test,
       so the priorities stay close to the normal one. */
    old = SetTaskPri(me, 1);
    check("no tag", SystemTags((STRPTR)command, TAG_DONE), 1);
    check("NP_Priority 3", SystemTags((STRPTR)command, NP_Priority, 3, TAG_DONE), 3);
    check("NP_Priority 0", SystemTags((STRPTR)command, NP_Priority, 0, TAG_DONE), 0);
    check("NP_Priority -2", SystemTags((STRPTR)command, NP_Priority, -2, TAG_DONE), -2);
    SetTaskPri(me, old);

    printf("%s\n", failed ? "FAIL" : "PASS");
    return failed ? RETURN_ERROR : RETURN_OK;
}
