/*
    Copyright (C) 1995-2026, The AROS Development Team. All rights reserved.

    Desc: Default semaphore execution context validation
*/

#include "exec_intern.h"
#include "semaphores.h"

BOOL CheckSemaphoreContext(struct ExecBase *SysBase)
{
    return !KernelBase || !KrnIsSuper();
}
