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

static spinlock_t krnBugLock;
#endif

/*
 * As on pc (arch/all-pc/kernel/kernel_debug.h and _bug.c), output is
 * written with interrupts off, so no other task's print starts in the
 * middle of one, and on SMP with a lock held, so harts don't mix their
 * lines: one krnBug() call, or a whole trap dump (kernel_traps.c). The
 * owner (CPU number + 1) lets the holder's own calls pass, so a dump can
 * hold it across its lines. A print that faults may never get back to
 * the release, so the trap dispatch takes it back with krnRVBugBreak();
 * one that an exception handler resumes then finishes without it.
 */
static volatile ULONG krnBugOwner;
static ULONG krnBugOwnerIE;     /* interrupts were on when the owner took it */

#define BUGLOCK_TOOK    1       /* this call took the lock */
#define BUGLOCK_IE      2       /* interrupts were on before it */

ULONG krnRVBugLock(void)
{
    ULONG token = (csr_read(RV_CSR_STATUS) & RV_STATUS_IE) ? BUGLOCK_IE : 0;
    ULONG self;

    csr_clear(RV_CSR_STATUS, RV_STATUS_IE);
    /* Only now: with interrupts on, the caller could move to another hart */
    self = krnRVCPUNumber() + 1;
    if (krnBugOwner != self)
    {
#if defined(DEBUG_USEATOMIC)
        while (!krnRVSpinTryWrite(&krnBugLock))
            krnRVPause();
#endif
        krnBugOwner = self;
        krnBugOwnerIE = token & BUGLOCK_IE;
        token |= BUGLOCK_TOOK;
    }
    return token;
}

void krnRVBugUnlock(ULONG token)
{
    /* Not if a trap took it back meanwhile (krnRVBugBreak()) */
    if ((token & BUGLOCK_TOOK) && (krnBugOwner == krnRVCPUNumber() + 1))
    {
        krnBugOwner = 0;
#if defined(DEBUG_USEATOMIC)
        krnRVSpinReleaseWrite(&krnBugLock);
#endif
    }
    if (token & BUGLOCK_IE)
        csr_set(RV_CSR_STATUS, RV_STATUS_IE);
}

/*
 * Output is formatted on the stack and handed to the platform in one
 * write per call, so a line arrives whole even where the console's own
 * lock covers a single call (sbi: krnSBIPutBuf()). Without RVI_PutBuf -
 * before the platform has set it, or where its console takes a byte at
 * a time anyway - it goes out through krnPutC(). Longer output goes in
 * pieces. 0x03 is a request to the platform's console, not text: it
 * still goes to krnPutC(), in its place in the output.
 */
#define BUGBUF_SIZE     128

struct BugBuf
{
    APTR kernelBase;
    unsigned long len;
    char buf[BUGBUF_SIZE];
};

/*
 * The print in progress, so a trap from inside it can still send what it
 * had formatted (krnRVBugBreak()). Only the lock's owner starts a print,
 * and prints don't nest: a trap's dump from inside one finds this cleared.
 */
static struct BugBuf *krnBugCur;

static void krnBugFlush(struct BugBuf *b)
{
    unsigned long i, len = b->len;

    if (!len)
        return;
    /* Emptied first: a trap from inside the write doesn't send it again */
    b->len = 0;
    if (__riscv_arosintern.RVI_PutBuf)
        __riscv_arosintern.RVI_PutBuf(b->buf, len);
    else
    {
        for (i = 0; i < len; i++)
            krnPutC(b->buf[i], b->kernelBase);
    }
}

static int krnBugOut(int chr, void *data)
{
    struct BugBuf *b = data;

    if (chr == 0x03)
    {
        krnBugFlush(b);
        krnPutC(chr, b->kernelBase);
        return 1;
    }
    b->buf[b->len++] = chr;
    if (b->len == BUGBUF_SIZE)
        krnBugFlush(b);
    return 1;
}

BOOL krnRVBugBreak(struct ExceptionContext *ctx)
{
    struct BugBuf *b;

    /*
     * An exception on the hart that holds the lock came from inside a
     * print or a dump (interrupts are off while it is held), which may
     * not get back to its release: free it, and give the faulting
     * code back the interrupt state it had before it took the lock.
     */
    if (krnBugOwner != krnRVCPUNumber() + 1)
        return FALSE;
    /* What the print had formatted names it: send it first */
    b = krnBugCur;
    krnBugCur = NULL;
    if (b)
        krnBugFlush(b);
    if (krnBugOwnerIE)
        ctx->sr |= RV_STATUS_PIE;
    krnBugOwner = 0;
#if defined(DEBUG_USEATOMIC)
    krnRVSpinReleaseWrite(&krnBugLock);
#endif
    /* Not between two lines of a dump */
    return (b != NULL);
}

int krnRVBugVPrint(APTR kernelBase, const char *format, va_list args)
{
    struct BugBuf b;
    int retval;

    b.kernelBase = kernelBase;
    b.len = 0;
    /* Set up before a trap can see it */
    asm volatile("" ::: "memory");
    krnBugCur = &b;
    retval = __vcformat(&b, krnBugOut, format, args);
    krnBugFlush(&b);
    krnBugCur = NULL;

    return retval;
}

int krnBug(const char *format, va_list args, APTR kernelBase)
{
    ULONG token = krnRVBugLock();
    int retval;

    retval = krnRVBugVPrint(kernelBase, format, args);

    krnRVBugUnlock(token);

    return retval;
}
