/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    Desc: krnBug() and the kernel debug lock for native RISC-V kernels.
*/

#include <aros/config.h>
#include <asm/cpu.h>

#include <stdarg.h>
#include <stdio.h>

#include <kernel_base.h>
#include <kernel_debug.h>
#include <aros/riscv/cpucontext.h>

#include "kernel_riscv.h"

#if defined(DEBUG_USEATOMIC)
#include "kernel_spinlock.h"

/*
 * As on pc (arch/all-pc/kernel/kernel_debug.h and _bug.c), output is
 * written with interrupts off and a lock held, so harts don't mix their
 * lines: one krnBug() call, or a whole trap dump (kernel_traps.c). The
 * owner (CPU number + 1) lets the holder's own calls pass, so a dump can
 * hold it across its lines. A fault while printing never returns to the
 * release; the trap dispatch then takes the lock back with
 * krnRVBugBreak().
 */
static spinlock_t krnBugLock;
static volatile ULONG krnBugOwner;
static ULONG krnBugOwnerIE;     /* interrupts were on when the owner took it */
#endif

#define BUGLOCK_TOOK    1       /* this call took the lock */
#define BUGLOCK_IE      2       /* interrupts were on before it */

ULONG krnRVBugLock(void)
{
#if defined(DEBUG_USEATOMIC)
    ULONG token = (csr_read(RV_CSR_STATUS) & RV_STATUS_IE) ? BUGLOCK_IE : 0;
    ULONG self;

    csr_clear(RV_CSR_STATUS, RV_STATUS_IE);
    /* Only now: with interrupts on, the caller could move to another hart */
    self = krnRVCPUNumber() + 1;
    if (krnBugOwner != self)
    {
        while (!krnRVSpinTryWrite(&krnBugLock))
            krnRVPause();
        krnBugOwner = self;
        krnBugOwnerIE = token & BUGLOCK_IE;
        token |= BUGLOCK_TOOK;
    }
    return token;
#else
    return 0;
#endif
}

void krnRVBugUnlock(ULONG token)
{
#if defined(DEBUG_USEATOMIC)
    /* Not if a trap took it back meanwhile (krnRVBugBreak()) */
    if ((token & BUGLOCK_TOOK) && (krnBugOwner == krnRVCPUNumber() + 1))
    {
        krnBugOwner = 0;
        krnRVSpinReleaseWrite(&krnBugLock);
    }
    if (token & BUGLOCK_IE)
        csr_set(RV_CSR_STATUS, RV_STATUS_IE);
#endif
}

void krnRVBugBreak(struct ExceptionContext *ctx)
{
#if defined(DEBUG_USEATOMIC)
    /*
     * An exception on the hart that holds the lock came from inside the
     * printing (interrupts are off while it is held), which won't get
     * back to its release: free it, and give the faulting code back the
     * interrupt state it had before it took the lock.
     */
    if (krnBugOwner == krnRVCPUNumber() + 1)
    {
        if (krnBugOwnerIE)
            ctx->sr |= RV_STATUS_PIE;
        krnBugOwner = 0;
        krnRVSpinReleaseWrite(&krnBugLock);
    }
#endif
}

int krnBug(const char *format, va_list args, APTR kernelBase)
{
    ULONG token = krnRVBugLock();
    int retval;

    retval = __vcformat(kernelBase, (int (*)(int, void *))krnPutC,
                        format, args);

    krnRVBugUnlock(token);

    return retval;
}
