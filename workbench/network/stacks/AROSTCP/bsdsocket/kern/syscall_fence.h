/*
 * Copyright (C) 2026 The AROS Dev Team
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License version 2 as
 * published by the Free Software Foundation.
 */

#ifndef KERN_SYSCALL_FENCE_H
#define KERN_SYSCALL_FENCE_H

/*
 * The fence between the library's callers and the stack's side, as the
 * stack's side takes it: alone, with no caller inside a call. (How the
 * callers take it, and the locks that follow it: api/amiga_api.h.)
 */

#include <exec/types.h>
#include <exec/semaphores.h>
#include <proto/exec.h>

extern struct SignalSemaphore syscall_semaphore;
extern struct SignalSemaphore syscall_gate;
extern struct SignalSemaphore api_semaphore;

/*
 * The gate first: callers that come while this waits for those inside to
 * leave wait behind it, and it is kept until the fence is let go.
 */
static inline void syscall_fence_obtain(void)
{
    ObtainSemaphore(&syscall_gate);
    ObtainSemaphore(&syscall_semaphore);
}

static inline void syscall_fence_release(void)
{
    ReleaseSemaphore(&syscall_semaphore);
    ReleaseSemaphore(&syscall_gate);
}

/*
 * Is this task known to be inside the fence: as the stack's side, or in a
 * call that has the calls' lock to itself? (A call that moves data shares
 * both and cannot be told; none of those asks.)
 */
static inline BOOL syscall_fence_inside(struct Task *me)
{
    return (syscall_semaphore.ss_Owner == me || api_semaphore.ss_Owner == me);
}

#endif /* !KERN_SYSCALL_FENCE_H */
