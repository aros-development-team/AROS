/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    Desc: Native Amiga semaphore execution context compatibility
*/

#include "exec_intern.h"
#include "semaphores.h"

BOOL CheckSemaphoreContext(struct ExecBase *SysBase)
{
    /*
     * Native Amiga software can keep task execution in supervisor mode.
     * Classic graphics callers also use uncontended semaphores in interrupt
     * handlers. Privilege alone must not reject these calls: they still need
     * the normal ownership and nesting updates, rather than a stream of
     * privilege alerts. Waiting for a contended semaphore in an interrupt
     * remains the caller's responsibility.
     */
    return TRUE;
}
