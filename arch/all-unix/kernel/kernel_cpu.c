/*
    Copyright (C) 1995-2021, The AROS Development Team. All rights reserved.
*/

#include <exec/alerts.h>
#include <exec/execbase.h>
#include <hardware/intbits.h>
#include <proto/exec.h>

#include "hostinterface.h"
#include "kernel_base.h"
#include "kernel_debug.h"
#include "kernel_globals.h"
#include "kernel_intern.h"
#include "kernel_intr.h"
#include "kernel_scheduler.h"
#include "kernel_unix.h"

#include <unistd.h>
#include <time.h>

#define D(x)
#define BILLION 1000000000L

extern struct HostInterface *HostIFace;
extern UQUAD getIETPriv1(struct Task *);
extern void setIETPriv1(struct Task *, UQUAD);
extern void setIETPrivTime(struct Task *, ULONG, ULONG, ULONG);

#define INVALID_CPU_STAMP (~0ULL)
static clockid_t task_clock = CLOCK_PROCESS_CPUTIME_ID;

static int *context_errno(struct PlatformData *pd)
{
#ifdef AROS_LINUX_HOSTED_IPI
    if (__atomic_load_n(&hosted_cpu_local, __ATOMIC_ACQUIRE))
        return HostIFace->smp->context_errno();
#endif
    return pd->errnoPtr;
}

#ifdef AROS_LINUX_HOSTED_IPI
BOOL cpu_SetupLocalAccounting(void)
{
    uint64_t seconds, ns;
    struct Task *task = GET_THIS_TASK;

    if (HostIFace->host_GetTime(CLOCK_THREAD_CPUTIME_ID, &seconds, &ns) != 0)
        return FALSE;
    if (task && (task->tc_Flags & TF_ETASK))
        setIETPriv1(task, (seconds << 32) | ns);
    task_clock = CLOCK_THREAD_CPUTIME_ID;
    return TRUE;
}
#endif

#if defined(AROS_LINUX_HOSTED_IPI) && defined(__AROSEXEC_SMP__)
void core_HostedDeviceSignals(struct PlatformData *pd, sigset_t *mask, BOOL block)
{
    if (core_HostedOnlineCPUNumber() == 0)
        return;

    /* The hosted timer and UnixIO signals are process-directed. */
    if (block)
    {
        SIGADDSET(mask, SIGALRM);
        SIGADDSET(mask, SIGVTALRM);
        SIGADDSET(mask, SIGIO);
    }
    else
    {
        SIGDELSET(mask, SIGALRM);
        SIGDELSET(mask, SIGVTALRM);
        SIGDELSET(mask, SIGIO);
    }
}
#endif

/*
 * Task exception handler.
 * Exceptions work in a way similar to MinGW32 port. We can't manipulate stack inside
 * UNIX signal handler, because context's SP is set to a point where it was at the moment
 * when signal was caught. Signal handler uses some processes' stack space by itself, and
 * if we try to use some space below SP, we will clobber signal handler's stack.
 * In order to overcome this we disable interrupts and jump to exception handler. Since
 * interrupts are disabled, et_RegFrame of our task still contains original context (saved
 * at the moment of task switch). In our exception handler we already left the signal handler,
 * so we can allocate some storage on stack and place our context there. After this we call
 * exec's Exception().
 * When we return, we place our saved context back into et_RegFrame and cause a SysCall (SIGUSR1)
 * with a special TS_EXCEPT state. SysCall handler will know then that it needs just to dispatch
 * the same task with the saved context (see cpu_DispatchContext() routine).
 */
static void cpu_Exception(void)
{
    struct KernelBase *KernelBase = getKernelBase();
    /* Save return context and IDNestCnt on stack */
    struct Task *task = GET_THIS_TASK;
    char nestCnt = task->tc_IDNestCnt;
    char save[KernelBase->kb_ContextSize];
    APTR savesp;

    /* Save original context */
    CopyMem(task->tc_UnionETask.tc_ETask->et_RegFrame, save, KernelBase->kb_ContextSize);
    savesp = task->tc_SPReg;

    Exception();

    /* Restore saved task state and resume it. Note that interrupts are
       disabled again here */
    task->tc_IDNestCnt = nestCnt;
    IDNESTCOUNT_SET(nestCnt);

    /* Restore saved context */
    CopyMem(save, task->tc_UnionETask.tc_ETask->et_RegFrame, KernelBase->kb_ContextSize);
    task->tc_SPReg = savesp;

    /* This tells task switcher that we are returning from the exception */
    GET_THIS_TASK->tc_State = TS_EXCEPT;

    /* System call */
    KernelBase->kb_PlatformData->iface->raise(SIGUSR1);
    AROS_HOST_BARRIER
}

void cpu_Switch(regs_t *regs)
{
    struct KernelBase *KernelBase = getKernelBase();
    struct Task *task = GET_THIS_TASK;
    struct AROSCPUContext *ctx = task->tc_UnionETask.tc_ETask->et_RegFrame;
    uint64_t seconds, ns;
    u_int64_t diff;
    UQUAD tp1;

    D(bug("[KRN] cpu_Switch(), task %p (%s)\n", task, task->tc_Node.ln_Name));
    D(PRINT_SC(regs));

    int saved_errno = *context_errno(KernelBase->kb_PlatformData);
    int accounted = HostIFace->host_GetTime(task_clock, &seconds, &ns) == 0;

    SAVEREGS(ctx, regs);
    ctx->errno_backup = saved_errno;
    task->tc_SPReg = (APTR)SP(regs);

    tp1 = getIETPriv1(task);
    if (accounted && tp1 != INVALID_CPU_STAMP)
    {
        UQUAD now = BILLION * seconds + ns;
        UQUAD then = BILLION * (tp1 >> 32) + (tp1 & 0xFFFFFFFF);
        if (now >= then)
        {
            diff = now - then;
            setIETPrivTime(task, diff, diff / BILLION, diff % BILLION);
        }
    }

    core_Switch();
}

#if defined(AROS_LINUX_HOSTED_IPI) && defined(__AROSEXEC_SMP__)
/*
 * Per-CPU load, for KrnGetCPUAttr(KATTR_CPULoad): the share of wall time
 * a CPU was not idle. A CPU is idle while it waits in cpu_Dispatch() for a
 * task to run (the boot CPU's idle), and while it runs its idle task, the
 * bootstrap task a secondary waits for work in (hosted_online_idle()).
 * That is what pc (time not halted) and aarch64 (time not in the idle
 * task) report; it is the guest's view, so a busy guest CPU that Linux
 * preempts still counts as busy.
 *
 * Each CPU writes only its own entry, and only here, with the interrupt
 * signals blocked: the time idle so far and, while it is idle, when that
 * began. Readers take a consistent copy of the pair through cl_Seq (odd
 * while the CPU writes). The load itself is computed by readers over a
 * window of at least HOSTED_CPULOAD_WINDOW, which the first reader after
 * it ends closes; the others return the last figure.
 */
#define HOSTED_CPULOAD_WINDOW   1000000000ULL   /* ns */
/* host_GetTime() takes the host's clock ids; this path runs only on Linux */
#define HOSTED_LINUX_CLOCK_MONOTONIC 1

struct HostedCPULoad
{
    ULONG   cl_Seq;
    UQUAD   cl_Idle;            /* ns idle, closed periods */
    UQUAD   cl_IdleSince;       /* start of the current idle period, or 0 */
    ULONG   cl_Closing;         /* a reader is closing the window */
    UQUAD   cl_WindowStamp;     /* start of the current window, or 0 */
    UQUAD   cl_WindowIdle;      /* idle time at that start */
    ULONG   cl_Load;            /* the last window's load, 0 - 0xffffffff */
    struct Task *cl_IdleTask;   /* the CPU's idle task, or NULL; its own */
};

static struct HostedCPULoad *hosted_cpu_load;
static ULONG hosted_cpu_load_count;

static UQUAD hosted_cpuload_now(void)
{
    uint64_t seconds, ns;

    if (HostIFace->host_GetTime(HOSTED_LINUX_CLOCK_MONOTONIC, &seconds, &ns) != 0)
        return 0;
    return seconds * BILLION + ns;
}

BOOL core_HostedCPULoadInit(ULONG count)
{
    struct HostedCPULoad *table = AllocMem(count * sizeof(*table), MEMF_PUBLIC | MEMF_CLEAR);

    if (!table)
        return FALSE;
    hosted_cpu_load = table;
    __atomic_store_n(&hosted_cpu_load_count, count, __ATOMIC_RELEASE);
    return TRUE;
}

/* The calling thread's CPU: a secondary names its idle task before it
   counts as online */
static struct HostedCPULoad *hosted_cpuload_local(void)
{
    extern ULONG krnIPIPortThisCPU(void);
    ULONG cpu = krnIPIPortThisCPU();

    if (cpu >= __atomic_load_n(&hosted_cpu_load_count, __ATOMIC_ACQUIRE))
        return NULL;
    return &hosted_cpu_load[cpu];
}

static void hosted_cpuload_write(struct HostedCPULoad *cl, UQUAD idle, UQUAD since)
{
    ULONG seq = __atomic_load_n(&cl->cl_Seq, __ATOMIC_RELAXED);

    __atomic_store_n(&cl->cl_Seq, seq + 1, __ATOMIC_RELAXED);
    __atomic_thread_fence(__ATOMIC_RELEASE);
    __atomic_store_n(&cl->cl_Idle, idle, __ATOMIC_RELAXED);
    __atomic_store_n(&cl->cl_IdleSince, since, __ATOMIC_RELAXED);
    __atomic_store_n(&cl->cl_Seq, seq + 2, __ATOMIC_RELEASE);
}

/*
 * The idle loop's sigsuspend() may never return: an interrupt taken there
 * can dispatch a task from the signal frame. So a period opens on the
 * first wait and closes when this CPU dispatches a task, in either frame.
 */
static void hosted_cpuload_idle(void)
{
    struct HostedCPULoad *cl = hosted_cpuload_local();
    UQUAD now;

    if (cl && !cl->cl_IdleSince && (now = hosted_cpuload_now()))
        hosted_cpuload_write(cl, cl->cl_Idle, now);
}

static void hosted_cpuload_busy(void)
{
    struct HostedCPULoad *cl = hosted_cpuload_local();
    UQUAD now;

    if (cl && cl->cl_IdleSince && (now = hosted_cpuload_now()))
        hosted_cpuload_write(cl, cl->cl_Idle +
            (now > cl->cl_IdleSince ? now - cl->cl_IdleSince : 0), 0);
}

/* This CPU dispatches task: its idle task, or work */
static void hosted_cpuload_dispatch(struct Task *task)
{
    struct HostedCPULoad *cl = hosted_cpuload_local();

    if (cl && task == cl->cl_IdleTask)
        hosted_cpuload_idle();
    else
        hosted_cpuload_busy();
}

/*
 * A secondary names its idle task as it enters it, outside the
 * dispatcher, and withdraws it as it leaves; interrupts are off.
 */
void core_HostedCPULoadIdleTask(struct Task *task)
{
    struct HostedCPULoad *cl = hosted_cpuload_local();

    if (!cl)
        return;
    cl->cl_IdleTask = task;
    if (task)
        hosted_cpuload_idle();
    else
        hosted_cpuload_busy();
}

intptr_t core_HostedCPULoad(ULONG cpu)
{
    struct HostedCPULoad *cl;
    UQUAD now, idle, since, stamp;
    ULONG seq, expected = 0;

    if (cpu >= core_HostedOnlineCPUCount() ||
        cpu >= __atomic_load_n(&hosted_cpu_load_count, __ATOMIC_ACQUIRE))
        return -1;
    cl = &hosted_cpu_load[cpu];

    do
    {
        seq = __atomic_load_n(&cl->cl_Seq, __ATOMIC_ACQUIRE);
        idle = __atomic_load_n(&cl->cl_Idle, __ATOMIC_RELAXED);
        since = __atomic_load_n(&cl->cl_IdleSince, __ATOMIC_RELAXED);
        __atomic_thread_fence(__ATOMIC_ACQUIRE);
    } while ((seq & 1) || seq != __atomic_load_n(&cl->cl_Seq, __ATOMIC_RELAXED));

    if (!(now = hosted_cpuload_now()))
        return __atomic_load_n(&cl->cl_Load, __ATOMIC_RELAXED);
    if (since && now > since)
        idle += now - since;

    stamp = __atomic_load_n(&cl->cl_WindowStamp, __ATOMIC_ACQUIRE);
    if ((!stamp || (now > stamp && now - stamp >= HOSTED_CPULOAD_WINDOW)) &&
        __atomic_compare_exchange_n(&cl->cl_Closing, &expected, 1, FALSE,
            __ATOMIC_ACQUIRE, __ATOMIC_RELAXED))
    {
        /* Another reader may have closed the window meanwhile */
        stamp = __atomic_load_n(&cl->cl_WindowStamp, __ATOMIC_RELAXED);
        if (stamp && now > stamp && now - stamp >= HOSTED_CPULOAD_WINDOW)
        {
            UQUAD span = now - stamp;
            UQUAD rested = __atomic_load_n(&cl->cl_WindowIdle, __ATOMIC_RELAXED);
            UQUAD busy;

            rested = idle > rested ? idle - rested : 0;
            busy = rested < span ? span - rested : 0;
            while (span > 0xffffffffULL)
            {
                span >>= 1;
                busy >>= 1;
            }
            __atomic_store_n(&cl->cl_Load,
                busy >= span ? 0xffffffffU : (ULONG)((busy << 32) / span), __ATOMIC_RELAXED);
        }
        if (!stamp || (now > stamp && now - stamp >= HOSTED_CPULOAD_WINDOW))
        {
            __atomic_store_n(&cl->cl_WindowIdle, idle, __ATOMIC_RELAXED);
            __atomic_store_n(&cl->cl_WindowStamp, now, __ATOMIC_RELEASE);
        }
        __atomic_store_n(&cl->cl_Closing, 0, __ATOMIC_RELEASE);
    }

    return __atomic_load_n(&cl->cl_Load, __ATOMIC_RELAXED);
}
#endif

void cpu_Dispatch(regs_t *regs)
{
    struct KernelBase *KernelBase = getKernelBase();
    struct PlatformData *pd = KernelBase->kb_PlatformData;
    uint64_t seconds, ns;
    struct Task *task;
    sigset_t sigs;

#if defined(AROS_LINUX_HOSTED_IPI) && defined(__AROSEXEC_SMP__)
    core_HostedCancelDispatchQuantum();
#endif

    /* This macro relies on 'pd' being present */
    SIGEMPTYSET(&sigs);
#if defined(AROS_LINUX_HOSTED_IPI) && defined(__AROSEXEC_SMP__)
    core_HostedDeviceSignals(pd, &sigs, TRUE);
#endif

    while (!(task = core_Dispatch()))
    {
#if defined(AROS_LINUX_HOSTED_IPI) && defined(__AROSEXEC_SMP__)
        core_HostedArmIdleTick();
        hosted_cpuload_idle();
#endif
        /* Sleep almost forever ;) */
        KernelBase->kb_PlatformData->iface->sigsuspend(&sigs);
        AROS_HOST_BARRIER
#if defined(AROS_LINUX_HOSTED_IPI) && defined(__AROSEXEC_SMP__)
        core_HostedCancelDispatchQuantum();
#endif

        if (
#if defined(AROS_LINUX_HOSTED_IPI) && defined(__AROSEXEC_SMP__)
            core_HostedOnlineCPUNumber() == 0 &&
#endif
            (SysBase->SysFlags & SFF_SoftInt))
            core_Cause(INTB_SOFTINT, 1L << INTB_SOFTINT);
    }

    D(bug("[KRN] cpu_Dispatch(), task %p (%s)\n", task, task->tc_Node.ln_Name));

#if defined(AROS_LINUX_HOSTED_IPI) && defined(__AROSEXEC_SMP__)
    hosted_cpuload_dispatch(task);
#endif
    if (HostIFace->host_GetTime(task_clock, &seconds, &ns) == 0)
    {
        setIETPriv1(task, (seconds << 32) | ns);
    }
    else
        setIETPriv1(task, INVALID_CPU_STAMP);

#if defined(AROS_LINUX_HOSTED_IPI) && defined(__AROSEXEC_SMP__)
    core_HostedArmDispatchQuantum();
#endif
    cpu_DispatchContext(task, regs, pd);
}

void cpu_DispatchContext(struct Task *task, regs_t *regs, struct PlatformData *pd)
{
    struct AROSCPUContext *ctx = task->tc_UnionETask.tc_ETask->et_RegFrame;

    RESTOREREGS(ctx, regs);
    *context_errno(pd) = ctx->errno_backup;

    D(PRINT_SC(regs));

    if (task->tc_Flags & TF_EXCEPT)
    {
        /* Disable interrupts, otherwise we may lose saved context */
        IDNESTCOUNT_SET(0);

        /* Manipulate the current cpu context so Exec_Exception gets
           excecuted after we leave the kernel resp. the signal handler. */
        PC(regs) = (IPTR)cpu_Exception;
    }

    /*
     * Adjust user mode interrupts state.
     * Brackets MUST present, these are complex macros.
     */
    if (IDNESTCOUNT_GET < 0)
    {
        SC_ENABLE(regs);
    }
    else
    {
        SC_DISABLE(regs);
    }
#if defined(AROS_LINUX_HOSTED_IPI) && defined(__AROSEXEC_SMP__)
    core_HostedDeviceSignals(pd, &regs->uc_sigmask, TRUE);
#endif
}
