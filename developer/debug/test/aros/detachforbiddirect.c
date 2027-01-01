/*
    Copyright (C) 2027, The AROS Development Team. All rights reserved.

    Helper for the "detachforbid" test: starts two detaching commands by
    calling their code itself, without RunCommand(). Their segments go to the
    array in tc_UserData.

    Return codes: 0 passed, 5 a detached process did not end while this
    command was running, 10 no segment, 20 the arguments of this command have
    changed.
*/

#include <aros/asmcall.h>
#include <proto/dos.h>
#include <proto/exec.h>
#include <dos/dosextens.h>

/* A detached process has a CLI of its own. */
static int count_clis(void)
{
    LONG i, max = MaxCli();
    int count = 0;

    for (i = 1; i <= max; i++)
        if (FindCliProc(i))
            count++;

    return count;
}

int main(void)
{
    struct CommandLineInterface *cli = Cli();
    BPTR *segs = FindTask(NULL)->tc_UserData;
    BPTR module = cli->cli_Module;
    STRPTR args = GetArgStr();
    int clis = count_clis();
    LONG rc = RETURN_OK;
    int i;

    for (i = 0; i < 2 && rc == RETURN_OK; i++)
    {
        segs[i] = LoadSeg((CONST_STRPTR)"PROGDIR:detachforbidchild");
        if (!segs[i])
        {
            rc = RETURN_ERROR;
            break;
        }

        /* The detached process takes the segment over from cli_Module. */
        cli->cli_Module = segs[i];
        rc = AROS_UFC3(LONG, AROS_SEG_DATA(segs[i]),
                       AROS_UFCA(STRPTR, (STRPTR)"\n", A0),
                       AROS_UFCA(ULONG, 1, D0),
                       AROS_UFCA(struct ExecBase *, SysBase, A6));
    }
    cli->cli_Module = module;

    if (GetArgStr() != args)
        return RETURN_FAIL;

    for (i = 0; i < 250 && rc == RETURN_OK && count_clis() > clis; i++)
        Delay(1);
    if (rc == RETURN_OK && count_clis() > clis)
        rc = RETURN_WARN;

    return rc;
}
