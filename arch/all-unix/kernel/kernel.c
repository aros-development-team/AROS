/*
    Copyright (C) 1995-2027, The AROS Development Team. All rights reserved.

    Desc: Initialize the interface to the "hardware".
*/

#include <exec/interrupts.h>
#include <exec/execbase.h>
#include <aros/asmcall.h>
#include <aros/atomic.h>
#include <aros/symbolsets.h>
#include <hardware/intbits.h>
#include <proto/exec.h>
#include <proto/hostlib.h>

#define timeval sys_timeval

#define __AROS_KERNEL__

#include "hostinterface.h"
#include "kernel_base.h"
#include "kernel_debug.h"
#include "kernel_globals.h"
#include "kernel_intr.h"
#include "kernel_intern.h"
#include "kernel_interrupts.h"
#include "kernel_scheduler.h"
#include "kernel_unix.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <signal.h>
#include <unistd.h>

#undef timeval

#define D(x)
#define DSC(x)

#ifdef SIGCORE_NEED_SA_SIGINFO
#define SETHANDLER(sa, h)                       \
    sa.sa_sigaction = h ## _gate;       \
    sa.sa_flags |= SA_SIGINFO
#else
#define SETHANDLER(sa, h)                       \
    sa.sa_handler = h ## _gate;
#endif

static void core_TrapHandler(int sig, regs_t *regs)
{
    struct KernelBase *KernelBase = getKernelBase();
    const struct SignalTranslation *s;
    short amigaTrap;
    struct AROSCPUContext ctx;
    IPTR pc;

    SUPERVISOR_ENTER;

    /* Just for completeness */
    krnRunIRQHandlers(KernelBase, sig);

    bug("[KRN] Trap signal %d, SysBase %p, KernelBase %p\n", sig, SysBase, KernelBase);
    PRINT_SC(regs);

    /* Translate UNIX trap number to CPU and exec trap numbers */
    for (s = sigs; s->sig != -1; s++)
    {
        if (sig == s->sig)
            break;
    }

    /*
     * Trap handler expects struct ExceptionContext, so we have to convert regs_t to it.
     * But first initialize all context area to zero, this is important since it may include
     * pointers to FPU state buffers.
     * TODO: FPU state also can be interesting for debuggers, we need to prepare space for it
     * too. Needs to be enclosed in some macros.
     */
    memset(&ctx, 0, sizeof(ctx));
    SAVEREGS(&ctx, regs);
    pc = PC(regs);

    amigaTrap = s->AmigaTrap;
    if (s->CPUTrap != -1)
    {
        if (krnRunExceptionHandlers(KernelBase, s->CPUTrap, &ctx))
            /* Do not call exec trap handler */
            amigaTrap = -1;
    }

    /*
     * Call exec trap handler if needed.
     * Note that it may return, this means that the it has
     * fixed the problem somehow and we may safely continue.
     */
    if (amigaTrap != -1)
        core_Trap(amigaTrap, &ctx);

    /* Trap handler(s) have possibly modified the context, so
       we convert it back before returning */
    RESTOREREGS(&ctx, regs);

    /*
     * The program counter may have been redirected by the trap path into a
     * crash handling subroutine. Fix up the stack for the redirected entry:
     * - x86_64: the ABI expects (%rsp + 8) % 16 == 0 at a function entry (as
     *   if a return address was just pushed), so push a fake slot.
     * - aarch64 (and others): SP must stay 16-byte aligned at all times; any
     *   SP-relative access faults otherwise, killing the crash handler before
     *   it can run. Never subtract 8 here, just defensively re-align.
     */
    if (pc != PC(regs))
    {
#ifdef __x86_64__
        if ((SP(regs) & 0xf) == 0x0) SP(regs) -= 8;
#else
        if (SP(regs) & 0xf) SP(regs) &= ~(IPTR)0xf;
#endif
    }

    SUPERVISOR_LEAVE;
}

static void core_IRQ(int sig, regs_t *sc)
{
    struct KernelBase *KernelBase = getKernelBase();

#ifdef HOST_OS_darwin
    /*
     * A process-directed signal (e.g. ITIMER_REAL's SIGALRM) can be delivered
     * to any host thread with it unblocked, including workers that host
     * libraries spawn behind our back. Running the scheduler there races the
     * real AROS thread on the global supervisor state. Worse, under a
     * CPU-bound task the host can deliver essentially every tick to such a
     * worker, so simply dropping them disables preemption entirely. Forward
     * the signal to AROS's thread instead: pthread_kill() is
     * async-signal-safe, a pending classic signal coalesces (no storm), and
     * if AROS has it masked (Disable()) it is delivered on Enable().
     */
    {
        struct PlatformData *pd = KernelBase->kb_PlatformData;
        if (pd->aros_host_thread && pd->iface->pthread_self
            && pd->iface->pthread_self() != pd->aros_host_thread)
        {
            if (pd->iface->pthread_kill)
                pd->iface->pthread_kill(pd->aros_host_thread, sig);
            return;
        }
    }
#endif

    SUPERVISOR_ENTER;

    /* Just additional protection - what if there's more than 32 signals? */
    if (sig < IRQ_COUNT)
        krnRunIRQHandlers(KernelBase, sig);

#if DEBUG
    if (sig == SIGVTALRM)
#else
    if (sig == SIGALRM)
#endif
        cpu_LoadTick(KernelBase->kb_PlatformData);

    if (UKB(KernelBase)->SupervisorCount == 1)
        core_ExitInterrupt(sc);

    SUPERVISOR_LEAVE;
}

/*
 * This is from sigcore.h - it brings in the definition of the
 * systems initial signal handler, which simply calls
 * sighandler(int signum, regs_t sigcontext)
*/
GLOBAL_SIGNAL_INIT(core_TrapHandler)
GLOBAL_SIGNAL_INIT(core_SysCall)
GLOBAL_SIGNAL_INIT(core_IRQ)

/* libc functions that we use */
static const char *kernel_functions[] =
{
    "raise",
    "sigprocmask",
    "sigsuspend",
    "sigaction",
    "mprotect",
    "read",
    "fcntl",
    "mmap",
    "munmap",
#ifdef HOST_OS_linux
    "__errno_location",
#else
#ifdef HOST_OS_android
    "__errno",
#else
    "__error",
#endif
#endif
#ifdef HOST_OS_darwin
    "sys_icache_invalidate",
#endif
#ifdef HOST_OS_android
    "sigwait",
#else
    "sigemptyset",
    "sigfillset",
    "sigaddset",
    "sigdelset",
#endif
#ifdef HOST_OS_darwin
    "pthread_self",
    "pthread_kill",
    "pthread_sigmask",
#endif
    NULL
};

/*
 * Our post-SINGLETASK initialization code.
 * At this point we are starting up interrupt subsystem.
 * We have hostlib.resource and can use it in order to pick up all needed host OS functions.
 */
int core_Start(void *libc)
{
    struct KernelBase *KernelBase = getKernelBase();
    struct PlatformData *pd = KernelBase->kb_PlatformData;
    APTR HostLibBase;
    struct sigaction sa = {};
    const struct SignalTranslation *s;
    sigset_t tmp_mask;
    ULONG r;

    /* We have hostlib.resource. Obtain the complete set of needed functions. */
    HostLibBase = OpenResource("hostlib.resource");
    if (!HostLibBase)
    {
        krnPanic(KernelBase, "Failed to open hostlib.resource");
        return FALSE;
    }

    pd->iface = (struct KernelInterface *)HostLib_GetInterface(libc, kernel_functions, &r);
    if (!pd->iface)
    {
        krnPanic(KernelBase, "Failed to allocate host-side libc interface");
        return FALSE;
    }

    if (r)
    {
        krnPanic(KernelBase, "Failed to resove %u functions from host libc", r);
        return FALSE;
    }

    /* Cache errno pointer, for context switching */
    pd->errnoPtr = pd->iface->__error();
    AROS_HOST_BARRIER

#ifdef HOST_OS_darwin
    /* core_Start runs on AROS's host thread; remember it so core_IRQ can
     * detect and forward ticks delivered to any other host thread. */
    pd->aros_host_thread = pd->iface->pthread_self();
    AROS_HOST_BARRIER
#endif

#if DEBUG
    /* Pass unhandled exceptions to the debugger, if present */
    SIGEMPTYSET(&pd->sig_int_mask);
#else
    /* We only want signal that we can handle at the moment */
    SIGFILLSET(&pd->sig_int_mask);
#endif
    SIGEMPTYSET(&sa.sa_mask);
    sa.sa_flags = SA_RESTART;

    /*
     * These ones we consider as processor traps.
     * They are not be blocked by KrnCli()
     */
    SETHANDLER(sa, core_TrapHandler);
    for (s = sigs; s->sig != -1; s++)
    {
        pd->iface->sigaction(s->sig, &sa, NULL);
        AROS_HOST_BARRIER
        SIGDELSET(&pd->sig_int_mask, s->sig);
    }

    /* SIGUSRs are software interrupts, we also never block them */
    SIGDELSET(&pd->sig_int_mask, SIGUSR1);
    SIGDELSET(&pd->sig_int_mask, SIGUSR2);
    /* We want to be able to interrupt AROS using Ctrl-C in its console,
       so exclude SIGINT too. */
    SIGDELSET(&pd->sig_int_mask, SIGINT);

    /*
     * Any interrupt including software one must disable
     * all interrupts. Otherwise one interrupt may happen
     * between interrupt handler entry and supervisor count
     * increment. This can cause bad things in cpu_Dispatch()
     */
    sa.sa_mask = pd->sig_int_mask;

    /* Install interrupt handlers */
    SETHANDLER(sa, core_IRQ);
#if DEBUG
    /* Use VTALRM instead of ALRM during debugging, so
     * that stepping though code won't have to deal
     * with constant SIGALRM processing.
     *
     * NOTE: This will cause the AROS clock to march slower
     *       than the host clock in debug builds!
     */
    pd->iface->sigaction(SIGVTALRM, &sa, NULL);
    AROS_HOST_BARRIER
#else
    pd->iface->sigaction(SIGALRM, &sa, NULL);
    AROS_HOST_BARRIER
#endif
    pd->iface->sigaction(SIGIO  , &sa, NULL);
    AROS_HOST_BARRIER

    /* Software IRQs do not need to block themselves. Anyway we know when we send them. */
    sa.sa_flags |= SA_NODEFER;

    pd->iface->sigaction(SIGUSR2, &sa, NULL);
    AROS_HOST_BARRIER

    SETHANDLER(sa, core_SysCall);
    pd->iface->sigaction(SIGUSR1, &sa, NULL);
    AROS_HOST_BARRIER

    /* We need to start up with disabled interrupts */
    pd->iface->KRN_SIGMASK(SIG_BLOCK, &pd->sig_int_mask, NULL);
    AROS_HOST_BARRIER

    /*
     * Explicitly make sure that SIGUSR1 and SIGUSR2 are enabled.
     * This effectively kicks DalvikVM's ass on Android and takes SIGUSR1 away
     * from its "signal catcher". On other platforms this at least should not harm.
     * I also added SIGUSR2, just in case.
     */
    SIGEMPTYSET(&tmp_mask);
    SIGADDSET(&tmp_mask, SIGUSR1);
    SIGADDSET(&tmp_mask, SIGUSR2);
    pd->iface->KRN_SIGMASK(SIG_UNBLOCK, &tmp_mask, NULL);
    AROS_HOST_BARRIER

#if defined(HOST_OS_linux) && defined(__x86_64__)
    if (!LinuxProbeFPState(pd->iface))
    {
        krnPanic(KernelBase, "Unsupported Linux x86_64 signal FP state");
        return FALSE;
    }
#endif
    return TRUE;
}

/*
 * All syscalls are mapped to single SIGUSR1. We look at task's tc_State
 * to determine the needed action.
 * This is not inlined because actual SIGUSR1 number is host-specific, it can
 * differ between different UNIX variants, and even between different ports of the same
 * OS (e. g. Linux). We need host OS includes in order to get the proper definition, and
 * we include them only in arch-specific code.
 */
void unix_SysCall(unsigned char n, struct KernelBase *KernelBase)
{
    DSC(bug("[KRN] SysCall %d\n", n));

    KernelBase->kb_PlatformData->iface->raise(SIGUSR1);
    AROS_HOST_BARRIER
}
