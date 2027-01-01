/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.
*/

#include <aros/asmcall.h>
#include <dos/dosextens.h>
#include <dos/var.h>
#include <proto/dos.h>
#include <proto/exec.h>
#include <stdio.h>

static int opens, examines, closes;

AROS_UFH2(void, console,
          AROS_UFHA(struct MsgPort *, port, D0),
          AROS_UFHA(struct ExecBase *, SysBase, A6))
{
    AROS_USERFUNC_INIT

    struct Message *msg = GetMsg(port);
    struct DosPacket *dp = (struct DosPacket *)msg->mn_Node.ln_Name;

    switch (dp->dp_Type)
    {
        case ACTION_FINDINPUT:
            opens++;
            ReplyPkt(dp, DOSTRUE, 0);
            break;
        case ACTION_EXAMINE_FH:
            examines++;
            ReplyPkt(dp, DOSFALSE, ERROR_ACTION_NOT_KNOWN);
            break;
        case ACTION_END:
            closes++;
            ReplyPkt(dp, DOSTRUE, 0);
            break;
        default:
            ReplyPkt(dp, DOSFALSE, ERROR_ACTION_NOT_KNOWN);
    }

    AROS_USERFUNC_EXIT
}

int main(void)
{
    struct MsgPort *port = CreateMsgPort(), *old;
    char buffer[8];
    LONG result;
    SIPTR error;

    if (!port)
        return RETURN_FAIL;
    port->mp_Flags = PA_CALL;
    port->mp_SigTask = console;
    old = SetConsoleTask(port);
    /* A qualified name sends both the ENV: and ENVARC: attempts here. */
    result = GetVar("CONSOLE:", buffer, sizeof(buffer), GVF_GLOBAL_ONLY);
    error = IoErr();
    SetConsoleTask(old);
    DeleteMsgPort(port);

    printf("GetVar: %d opens, %d failed examines, %d closes\n", opens, examines, closes);
    if (result != -1 || error != ERROR_OBJECT_NOT_FOUND || opens != 2 || examines != 2)
        return RETURN_FAIL;
    return closes == opens ? RETURN_OK : RETURN_ERROR;
}
