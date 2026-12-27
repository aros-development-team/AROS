/*
    Copyright (c) 2026, The AROS Development Team. All rights reserved.

    Desc: ESP32-P4 cold reboot handler.
*/

#include <aros/symbolsets.h>
#include <exec/interrupts.h>
#include <exec/pm.h>
#include <proto/exec.h>

#include "exec_intern.h"
#include "kernel_intern.h"

AROS_INTH1(Exec_P4Reboot, struct Interrupt *, handler)
{
    AROS_INTFUNC_INIT

    /* Both Exec reboot actions require a hardware restart on this port. */
    if (handler->is_Node.ln_Type & SD_ACTION_REBOOT)
        krnP4Reset();

    return FALSE;

    AROS_INTFUNC_EXIT
}

static int PlatformInit(struct ExecBase *SysBase)
{
    struct Interrupt *handler = &((struct IntExecBase *)SysBase)->ColdResetHandler;

    handler->is_Node.ln_Pri = SD_PRI_REBOOT;
    handler->is_Node.ln_Name = "ESP32-P4 Reboot";
    handler->is_Code = (VOID_FUNC)Exec_P4Reboot;
    handler->is_Data = handler;
    return AddResetCallback(handler);
}

ADD2INITLIB(PlatformInit, 0);
