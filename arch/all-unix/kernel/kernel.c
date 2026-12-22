/*
    Copyright (C) 1995-2026, The AROS Development Team. All rights reserved.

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
#include <proto/kernel.h>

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
#include <kernel_syscall.h>
#include "kernel_unix.h"
#include <kernel_ipicall.h>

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

    if (SUPERVISOR_COUNT(KernelBase) == 1)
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
#ifdef AROS_LINUX_HOSTED_IPI
#include <utility/tagitem.h>
#include <aros/types/spinlock_s.h>
#include <exec/rawfmt.h>
#include <kernel_cpumask.h>
#include <kernel_ipi.h>

static const struct HostedIPI *hosted_ipi;
static ULONG hosted_runtime_ipi;
static ULONG hosted_affinity_capacity;

ULONG core_HostedAffinityCapacity(void)
{
    return __atomic_load_n(&hosted_affinity_capacity, __ATOMIC_ACQUIRE);
}
unsigned int hosted_cpu_local;
unsigned int hosted_exec_slots;
struct HostedExecState hosted_boot_exec;
static ULONG hosted_online_cpus = 1;

ULONG core_HostedOnlineCPUCount(void)
{
    return __atomic_load_n(&hosted_online_cpus, __ATOMIC_ACQUIRE);
}

struct HostedExecState *core_SecondaryExecState(void)
{
    return hosted_ipi->exec_state();
}

unsigned int *core_LocalSupervisor(void)
{
    return hosted_ipi->supervisor();
}

/*
 * The boot CPU's Exec state moves to its slot when the slots come into use,
 * and back when they go. Interrupts are off, and no other CPU is online.
 * SFF_SoftInt is not a CPU's own and stays in SysBase->SysFlags.
 */
static void hosted_enter_exec_slot(void)
{
    HOSTED_EXEC_SLOT(ThisTask) = hosted_boot_exec.ThisTask;
    HOSTED_EXEC_SLOT(Quantum) = hosted_boot_exec.Quantum;
    HOSTED_EXEC_SLOT(Elapsed) = hosted_boot_exec.Elapsed;
    HOSTED_EXEC_SLOT(IDNestCnt) = hosted_boot_exec.IDNestCnt;
    HOSTED_EXEC_SLOT(TDNestCnt) = hosted_boot_exec.TDNestCnt;
    HOSTED_EXEC_SLOT(SysFlags) = SysBase->SysFlags & ~SFF_SoftInt;
}

static void hosted_leave_exec_slot(void)
{
    hosted_boot_exec.ThisTask = HOSTED_EXEC_SLOT(ThisTask);
    hosted_boot_exec.Quantum = HOSTED_EXEC_SLOT(Quantum);
    hosted_boot_exec.Elapsed = HOSTED_EXEC_SLOT(Elapsed);
    hosted_boot_exec.IDNestCnt = HOSTED_EXEC_SLOT(IDNestCnt);
    hosted_boot_exec.TDNestCnt = HOSTED_EXEC_SLOT(TDNestCnt);
    SysBase->SysFlags = (SysBase->SysFlags & SFF_SoftInt) | HOSTED_EXEC_SLOT(SysFlags);
}

static void hosted_stop_local_cpu(void)
{
    struct KernelBase *KernelBase = getKernelBase();
    UKB(KernelBase)->SupervisorCount = *core_LocalSupervisor();
    /* The bootstrap has every signal blocked here */
    if (__atomic_load_n(&hosted_exec_slots, __ATOMIC_ACQUIRE))
        hosted_leave_exec_slot();
    __atomic_store_n(&hosted_exec_slots, 0, __ATOMIC_RELEASE);
    __atomic_store_n(&hosted_cpu_local, 0, __ATOMIC_RELEASE);
}

static void hosted_ipi_drain(void);

ULONG krnIPIPortThisCPU(void)
{
    return hosted_ipi ? hosted_ipi->cpu() : 0;
}

ULONG core_HostedOnlineCPUNumber(void)
{
    if (!__atomic_load_n(&hosted_exec_slots, __ATOMIC_ACQUIRE))
        return 0;
    ULONG cpu = krnIPIPortThisCPU();
    return cpu < core_HostedOnlineCPUCount() ? cpu : 0;
}

BOOL krnIPIPortAcquireTarget(ULONG cpu)
{
    return hosted_ipi &&
        (cpu != 0 || __atomic_load_n(&hosted_runtime_ipi, __ATOMIC_ACQUIRE)) &&
        hosted_ipi->acquire(cpu);
}

void krnIPIPortReleaseTarget(ULONG cpu)
{
    hosted_ipi->release(cpu);
}

void krnIPIPortRaise(ULONG cpu, ULONG bits)
{
    (void)bits;
    hosted_ipi->wake(cpu);
}

ULONG krnIPIPortIntrDisable(void)
{
    return hosted_ipi->disable();
}

void krnIPIPortIntrRestore(ULONG flags)
{
    hosted_ipi->restore(flags);
}

/*
 * As a native CPU with interrupts off cannot take its IPI, a thread with
 * the IPI signal blocked (Disable(), supervisor mode) cannot take the calls
 * queued for it: a sender that waits for a free call entry or for a
 * synchronous call runs them itself, or two such CPUs calling each other
 * would wait for each other for ever (kernel_ipicall.h).
 */
BOOL krnIPIPortCanServe(void)
{
    int masked = hosted_ipi->ipi_masked();
    AROS_HOST_BARRIER
    return masked;
}

void krnIPIPortServe(void)
{
    struct KernelBase *KernelBase = getKernelBase();
    ULONG flags = krnIPIPortIntrDisable();
    SUPERVISOR_ENTER;
    hosted_ipi_drain();
    SUPERVISOR_LEAVE;
    krnIPIPortIntrRestore(flags);
}

BOOL core_HostedScheduleCPUs(void *mask, struct KernelBase *KernelBase)
{
    ULONG capacity = core_HostedAffinityCapacity();
    ULONG self = krnIPIPortThisCPU();
    BOOL local = !mask || KrnCPUInMask(self, mask);

    if (capacity > 1 && hosted_ipi && __atomic_load_n(&hosted_exec_slots, __ATOMIC_ACQUIRE))
    {
        for (ULONG cpu = 0; cpu < capacity; cpu++)
            if (cpu != self && (!mask || KrnCPUInMask(cpu, mask)))
                krnIPIPost(cpu, KRN_IPIF_RESCHED);
    }
    return local;
}

int core_DoCallIPI(struct Hook *hook, void *cpu_mask, int async, int nargs, IPTR *args, APTR _KB)
{
    ULONG mask[KRN_IPICALL_MAXCPUS / 32] = { 0 };
    ULONG capacity = core_HostedAffinityCapacity();
    ULONG self = krnIPIPortThisCPU();

    (void)_KB;
    if (!hook || (nargs > IPI_CALL_HOOK_MAX_ARGS))
        return FALSE;

    for (ULONG cpu = 0; cpu < capacity; cpu++)
    {
        if (cpu_mask == (void *)TASKAFFINITY_ALL_BUT_SELF)
        {
            if (cpu == self)
                continue;
        }
        else if (cpu_mask && (cpu_mask != (void *)TASKAFFINITY_ANY))
        {
            if (!krnCPUMaskTestBit(cpu_mask, cpu))
                continue;
        }
        krnCPUMaskSetBit(mask, cpu);
    }
    krnIPICall(hook, mask, KRN_IPICALL_MAXCPUS / 32, async ? TRUE : FALSE, nargs, args);

    return TRUE;
}

void core_CancelCallIPIs(APTR hookEntry, IPTR matchArg)
{
    krnIPICallCancel(hookEntry, matchArg);
}

/*
 * A reschedule request for the calling CPU, with the semantics of the
 * native self-IPI: mark the switch pending and switch now only where the
 * running task allows it. Inside Forbid() or Disable() the pending flag is
 * acted on by Permit() or Enable(); in supervisor mode by the interrupt
 * exit. SC_SCHEDULE itself does not check the nest counts, so it must
 * only be issued where Exec would call KrnSchedule() (see Reschedule()).
 */
void core_HostedRescheduleSelf(struct KernelBase *KernelBase)
{
    FLAG_SCHEDSWITCH_SET;
    if (!SUPERVISOR_COUNT(KernelBase) && GET_THIS_TASK &&
        TDNESTCOUNT_GET < 0 && IDNESTCOUNT_GET < 0)
        krnSysCall(SC_SCHEDULE);
}

static void hosted_ipi_drain(void)
{
    ULONG pending = krnIPIAck(KRN_IPIF_CALL | KRN_IPIF_RESCHED);

    if (pending & KRN_IPIF_RESCHED)
        FLAG_SCHEDSWITCH_SET;
    if (pending & KRN_IPIF_CALL)
        krnIPICallDrain();
}

struct Task *core_HostedSpinThisTask(void)
{
    return GET_THIS_TASK;
}

/*
 * A native port changes a task's state in a system call, in supervisor
 * mode (SC_X86RESCHEDTASK), where KrnSpinLock() records no owner of the
 * task list locks and changes no priority. The hosted Exec runs the same
 * code as a task inside Disable(); it marks the CPU as in supervisor mode
 * for that time so that the locks are taken as they are natively.
 */
void core_HostedSupervisorEnter(void)
{
    struct KernelBase *KernelBase = getKernelBase();

    SUPERVISOR_ENTER;
}

void core_HostedSupervisorLeave(void)
{
    struct KernelBase *KernelBase = getKernelBase();

    SUPERVISOR_LEAVE;
}

/* A reschedule IPI that finds a task running here switches it at once */
static void hosted_ipi_signal_return(void *frame)
{
    struct KernelBase *KernelBase = getKernelBase();
    ULONG cpu = krnIPIPortThisCPU();
    regs_t *regs = frame;

    if (__atomic_load_n(&hosted_exec_slots, __ATOMIC_ACQUIRE) &&
        cpu < KrnGetCPUCount() && GET_THIS_TASK && FLAG_SCHEDSWITCH_ISSET)
    {
        SUPERVISOR_ENTER;
        core_RescheduleInterrupt(regs);
        SUPERVISOR_LEAVE;
    }
}

extern void *Exec_AllocTaskCPUMask(struct Task *task, struct ExecBase *SysBase);
extern BOOL PrepareContext(struct Task *, APTR, APTR,
    const struct TagItem *, struct ExecBase *);
extern void krn_HostedEnterBootstrap(IPTR sp, IPTR pc, IPTR arg);
extern void krn_HostedReturnBootstrap(void);

/*
 * Enter the initial task frame and return through TaskExitStub. R12 holds
 * the caller stack pointer across the C entry and its exit stub.
 * The IPI remains masked throughout, including on the task's stack.
 */
asm(
    ".text\n"
    ".hidden krn_HostedEnterBootstrap\n"
    ".type krn_HostedEnterBootstrap,@function\n"
    "krn_HostedEnterBootstrap:\n"
    "pushq %rbp\n"
    "pushq %r12\n"
    "movq %rsp,%r12\n"
    "xorq %rbp,%rbp\n"
    "movq %rdi,%rsp\n"
    "movq %rdx,%rdi\n"
    "jmp *%rsi\n"
    ".size krn_HostedEnterBootstrap,.-krn_HostedEnterBootstrap\n"
    ".hidden krn_HostedReturnBootstrap\n"
    ".type krn_HostedReturnBootstrap,@function\n"
    "krn_HostedReturnBootstrap:\n"
    "movq %r12,%rsp\n"
    "popq %r12\n"
    "popq %rbp\n"
    "ret\n"
    ".size krn_HostedReturnBootstrap,.-krn_HostedReturnBootstrap\n"
);

void core_HostedBootstrapRunning(struct Task *task, ULONG cpu, BOOL enter);

static void hosted_quantum_expired(void)
{
    SCHEDELAPSED_SET(0);
    FLAG_SCHEDQUANTUM_SET;
    FLAG_SCHEDSWITCH_SET;
}

/*
 * The idle tick only has to make the idle loop look at the ready list
 * again: returning from the signal ends its sigsuspend().
 */
static void hosted_idle_tick(void)
{
}

static BOOL hosted_can_time_dispatch(void)
{
    return core_HostedOnlineCPUNumber() != 0;
}

void core_HostedCancelDispatchQuantum(void)
{
    if (hosted_can_time_dispatch())
    {
        hosted_ipi->disarm_quantum();
        AROS_HOST_BARRIER
    }
}

void core_HostedArmDispatchQuantum(void)
{
    if (hosted_can_time_dispatch())
    {
        struct KernelBase *KernelBase = getKernelBase();
        ULONG hz = SysBase->VBlankFrequency ? SysBase->VBlankFrequency : 50;
        UQUAD slice = 1000000000ULL * SCHEDQUANTUM_GET / hz;
        ULONG duration = slice > 0xffffffffU ? 0xffffffffU : (ULONG)slice;
        int armed = hosted_ipi->arm_quantum(duration, hosted_quantum_expired);
        AROS_HOST_BARRIER
        if (!armed)
            krnPanic(KernelBase, "Could not arm the hosted scheduler quantum");
    }
}

/*
 * A secondary has no periodic interrupt of its own. While it is idle it
 * wakes once a slice, as a native CPU's local timer would wake it, and
 * looks for work: a task made ready for it whose wake-up went to another
 * CPU, as one can while its affinity mask is being rewritten, is then
 * picked up within a slice instead of when the next IPI happens to come.
 */
void core_HostedArmIdleTick(void)
{
    if (hosted_can_time_dispatch())
    {
        struct KernelBase *KernelBase = getKernelBase();
        ULONG hz = SysBase->VBlankFrequency ? SysBase->VBlankFrequency : 50;
        UQUAD slice = 1000000000ULL * SCHEDQUANTUM_GET / hz;

        hosted_ipi->arm_quantum(slice > 0xffffffffU ? 0xffffffffU : (ULONG)slice, hosted_idle_tick);
        AROS_HOST_BARRIER
    }
}

extern BOOL Exec_InitETask(struct Task *, struct Task *, struct ExecBase *);
extern void Exec_CleanupETask(struct Task *, struct ExecBase *);

/*
 * Build the bootstrap task for CPU cpuNo, as the pc port does
 * (arch/all-pc/kernel/smp_exec.c). Runs on the boot CPU before the CPU
 * enters Exec, so the CPU never allocates before it has a task: if the
 * allocator's semaphore were contended then, it would wait on behalf of no
 * task at all. Unlike pc's, it gets no CPU context here: PrepareContext()
 * gives it one, as it does every task.
 */

static struct Task *krn_CreateBootstrapTask(ULONG cpuNo,
    struct KernelBase *KernelBase, struct ExecBase *SysBase)
{
    struct MemList *ml;
    const IPTR listSize = sizeof(*ml) + sizeof(struct MemEntry);
    const IPTR nameSize = sizeof("CPU #4294967295 Bootstrap");
    struct Task *bstask;
    ULONG bstNameArg;

    /* Build bootstraps memory list */
    if ((ml = AllocMem(listSize, MEMF_PUBLIC|MEMF_CLEAR)) == NULL)
    {
        bug("[Kernel:%03u] FATAL : Failed to allocate memory for bootstrap task\n", cpuNo);
        return NULL;
    }

    D(bug("[Kernel:%03u] %s: Allocated memory list for bootstrap task\n", cpuNo, __func__);)

    ml->ml_ME[0].me_Length = sizeof(struct Task);
    if ((ml->ml_ME[0].me_Addr = AllocMem(sizeof(struct Task), MEMF_PUBLIC|MEMF_CLEAR)) == NULL)
    {
        bug("[Kernel:%03u] FATAL : Failed to allocate task for bootstrap\n", cpuNo);
        FreeMem(ml, listSize);
        return NULL;
    }

    bstask = (struct Task *)ml->ml_ME[0].me_Addr;
    D(bug("[Kernel:%03u] %s: Bootstrap task @ 0x%p\n", cpuNo, __func__, bstask);)

    NEWLIST(&bstask->tc_MemEntry);

    ml->ml_ME[1].me_Length = nameSize;
    if ((ml->ml_ME[1].me_Addr = AllocMem(nameSize, MEMF_PUBLIC)) == NULL)
    {
        bug("[Kernel:%03u] FATAL : Failed to allocate the bootstrap Task name\n", cpuNo);
        FreeMem(ml->ml_ME[0].me_Addr, ml->ml_ME[0].me_Length);
        FreeMem(ml, listSize);
        return NULL;
    }

    bstask->tc_Node.ln_Name = ml->ml_ME[1].me_Addr;
    bstNameArg = cpuNo;
    RawDoFmt("CPU #%03lu Bootstrap", (RAWARG)&bstNameArg, RAWFMTFUNC_STRING, bstask->tc_Node.ln_Name);

    ml->ml_NumEntries      = 2;
    AddTail(&bstask->tc_MemEntry, &ml->ml_Node);

    D(bug("[Kernel:%03u] %s: Task Memory Allocated\n", cpuNo, __func__);)

    bstask->tc_Node.ln_Type = NT_TASK;
    bstask->tc_Node.ln_Pri  = 0;
    bstask->tc_State        = TS_READY;
    bstask->tc_SigAlloc     = 0xFFFF;

    /* Create an ETask structure */
    if (!Exec_InitETask(bstask, NULL, SysBase))
    {
        bug("[Kernel:%03u] FATAL : Failed to initialize bootstrap ETask\n", cpuNo);
        FreeMem(ml->ml_ME[1].me_Addr, ml->ml_ME[1].me_Length);
        FreeMem(ml->ml_ME[0].me_Addr, ml->ml_ME[0].me_Length);
        FreeMem(ml, listSize);
        return NULL;
    }

    D(bug("[Kernel:%03u] %s: ETask initialized\n", cpuNo, __func__);)

    return bstask;
}

/* Free an unpublished bootstrap task after all users have released it. */
static void krn_DisposeBootstrapTask(struct Task *bstask,
    struct KernelBase *KernelBase, struct ExecBase *SysBase)
{
    struct MemList *mb, *mbnext;

    if (bstask->tc_UnionETask.tc_ETask->et_RegFrame)
        KrnDeleteContext(bstask->tc_UnionETask.tc_ETask->et_RegFrame);
    Exec_CleanupETask(bstask, SysBase);

    /* The task itself is in one of these MemLists */
    bstask->tc_MemEntry.lh_TailPred->ln_Succ = NULL;
    for (mb = (struct MemList *)bstask->tc_MemEntry.lh_Head; mb; mb = mbnext)
    {
        mbnext = (struct MemList *)mb->ml_Node.ln_Succ;
        FreeEntry(mb);
    }
}

static struct Task *hosted_create_task_with_stack(struct KernelBase *KernelBase, ULONG cpu)
{
    struct Task *task = krn_CreateBootstrapTask(cpu, KernelBase, SysBase);
    if (!task)
        return NULL;

    struct MemList stackRequest = {
        .ml_NumEntries = 1,
        .ml_ME = {{ .me_Reqs = MEMF_PUBLIC | MEMF_CLEAR,
                    .me_Length = AROS_STACKSIZE }}
    };
    ULONG memFlags;
    struct MemList *stack = NewAllocEntry(&stackRequest, &memFlags);
    if (!stack)
    {
        krn_DisposeBootstrapTask(task, KernelBase, SysBase);
        return NULL;
    }

    AddTail(&task->tc_MemEntry, &stack->ml_Node);
    task->tc_SPLower = stack->ml_ME[0].me_Addr;
    task->tc_SPUpper = (UBYTE *)task->tc_SPLower + stack->ml_ME[0].me_Length;
    task->tc_SPReg = (APTR)((IPTR)task->tc_SPUpper & ~(IPTR)(AROS_STACKALIGN - 1));

    return task;
}

/*
 * A secondary's idle task waits in the host for an IPI. A task made ready
 * on another CPU that this one may also run (TASKAFFINITY_ANY) sends none:
 * the CPU finds it only when it looks at the ready list again. The boot
 * CPU does on each timer tick, and a native CPU on each local timer
 * interrupt; the slice timer (one slice, four ticks) is too coarse for
 * that, so the idle task looks once a tick (1/VBlankFrequency) instead.
 * Each look is a scheduling point: the timer's callback asks for one.
 */
static void hosted_arm_idle_task_tick(void)
{
    struct KernelBase *KernelBase = getKernelBase();
    ULONG hz = SysBase->VBlankFrequency ? SysBase->VBlankFrequency : 50;
    ULONG flags = krnIPIPortIntrDisable();

    core_HostedCancelDispatchQuantum();
    if (!hosted_ipi->arm_quantum(1000000000U / hz, hosted_quantum_expired))
        krnPanic(KernelBase, "Could not arm the hosted idle tick");
    AROS_HOST_BARRIER
    krnIPIPortIntrRestore(flags);
}

/*
 * A secondary's idle entry. CPUs come online in order, so CPU n going
 * online makes the online CPUs 0..n; they leave in the opposite order.
 */
static void hosted_online_idle(void *unused)
{
    (void)unused;
    __atomic_store_n(&hosted_online_cpus, krnIPIPortThisCPU() + 1, __ATOMIC_RELEASE);
    for (;;)
    {
        hosted_arm_idle_task_tick();
        int waiting = hosted_ipi->wait_online();
        AROS_HOST_BARRIER
        if (!waiting)
            break;
    }
}

static void hosted_secondary_online(void *arg)
{
    struct Task *task = arg;
    struct KernelBase *KernelBase = getKernelBase();
    ULONG cpu = krnIPIPortThisCPU();
    ULONG flags = krnIPIPortIntrDisable();
    SUPERVISOR_ENTER;
    core_HostedBootstrapRunning(task, cpu, TRUE);
    core_HostedCPULoadIdleTask(task);
    SCHEDQUANTUM_SET(SCHEDQUANTUM_VALUE);
    SCHEDELAPSED_SET(SCHEDQUANTUM_GET);
    SUPERVISOR_LEAVE;
    krnIPIPortIntrRestore(flags);

    struct AROSCPUContext *ctx = GetETask(task)->et_RegFrame;
    krn_HostedEnterBootstrap(ctx->regs.rsp, ctx->regs.rip, ctx->regs.rdi);

    flags = krnIPIPortIntrDisable();
    SUPERVISOR_ENTER;
    core_HostedCancelDispatchQuantum();
    core_HostedCPULoadIdleTask(NULL);
    __atomic_store_n(&hosted_online_cpus, cpu, __ATOMIC_RELEASE);
    core_HostedBootstrapRunning(task, cpu, FALSE);
    SUPERVISOR_LEAVE;
    krnIPIPortIntrRestore(flags);
    D(bug("[SMP] CPU %u left the scheduler before shutdown\n", (unsigned int)cpu);)
}

enum HostedOnlineStart { ONLINE_STARTED, ONLINE_UNAVAILABLE, ONLINE_LOST };

/*
 * Bring secondary CPU cpu into the scheduler; CPUs 0..cpu-1 are online.
 * ONLINE_UNAVAILABLE means nothing of the attempt is left: the boot
 * continues with the CPUs already online, the bootstrap having given up
 * this one and those above it. ONLINE_LOST means the secondary took the
 * task and could not be confirmed to have given it back, so the boot
 * cannot continue safely.
 */
static enum HostedOnlineStart hosted_start_online_secondary(struct KernelBase *KernelBase, ULONG cpu)
{
    struct Task *task = hosted_create_task_with_stack(KernelBase, cpu);
    const struct TagItem tags[] = {{ TAG_DONE, 0 }};
    void *mask = task ? Exec_AllocTaskCPUMask(task, SysBase) : NULL;
    if (mask && PrepareContext(task, hosted_online_idle, krn_HostedReturnBootstrap, tags, SysBase))
    {
        KrnClearCPUMask(mask);
        KrnGetCPUMask(cpu, mask);
        task->tc_Node.ln_Pri = -128;
        task->tc_IDNestCnt = -1;
        if (hosted_ipi->start_online(cpu, hosted_secondary_online, task))
        {
            AROS_HOST_BARRIER
            for (ULONG spin = 0; spin < 50000000; spin++)
            {
                if (KrnGetCPUCount() == cpu + 1)
                    return ONLINE_STARTED;
                asm volatile("pause" ::: "memory");
            }
            /* Ask the secondary to leave; it gives the task back on return. */
            if (!hosted_ipi->stop_online(cpu))
                return ONLINE_LOST;
            AROS_HOST_BARRIER
            if (KrnGetCPUCount() != cpu)
                return ONLINE_LOST;
            krn_DisposeBootstrapTask(task, KernelBase, SysBase);
            return ONLINE_UNAVAILABLE;
        }
    }
    hosted_ipi->stop_online(cpu);
    AROS_HOST_BARRIER
    if (task)
        krn_DisposeBootstrapTask(task, KernelBase, SysBase);
    return ONLINE_UNAVAILABLE;
}

extern BOOL Exec_HostedPrepareAffinity(struct ExecBase *SysBase);
#endif

int core_Start(void *libc)
{
    struct KernelBase *KernelBase = getKernelBase();
    struct PlatformData *pd = KernelBase->kb_PlatformData;
    APTR HostLibBase;
    struct sigaction sa = {};
#ifdef AROS_LINUX_HOSTED_IPI
    BOOL online = FALSE;
#endif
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
#ifdef AROS_LINUX_HOSTED_IPI
    /* The interrupted task's stack must be reusable as soon as it is queued. */
    if (HostIFace->Version != HOSTINTERFACE_SMP_VERSION ||
        !HostIFace->smp || !HostIFace->smp->install_boot_stack)
    {
        nbug("[SMP] bootstrap does not provide hosted SMP\n");
        return FALSE;
    }
    int prepared = HostIFace->smp->install_boot_stack();
    AROS_HOST_BARRIER
    if (prepared < 0)
        return FALSE;
    if (prepared > 0)
        sa.sa_flags |= SA_ONSTACK;
#endif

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
#ifdef AROS_LINUX_HOSTED_IPI
    /*
     * Start the IPI port. The bootstrap answers 0 when SMP is turned off
     * (AROS_HOSTED_SMP=0, a diagnostic switch, see the bootstrap's
     * host_smp.c): the boot continues on one CPU without it.
     */
    hosted_ipi = HostIFace->smp;
    int started = hosted_ipi->start_with_return(hosted_ipi_drain, hosted_ipi_signal_return);
    AROS_HOST_BARRIER
    if (started < 0)
    {
        nbug("[SMP] the hosted IPI port could not start\n");
        return FALSE;
    }
    if (started == 0)
        hosted_ipi = NULL;
    else
    {
        hosted_ipi->on_exit(hosted_stop_local_cpu);
        AROS_HOST_BARRIER
        *core_LocalSupervisor() = UKB(KernelBase)->SupervisorCount;
        __atomic_store_n(&hosted_cpu_local, 1, __ATOMIC_RELEASE);
        ULONG flags = krnIPIPortIntrDisable();
        hosted_enter_exec_slot();
        __atomic_store_n(&hosted_exec_slots, 1, __ATOMIC_RELEASE);
        krnIPIPortIntrRestore(flags);

        /* One guest CPU per Linux CPU the bootstrap could start a thread on */
        ULONG capacity = hosted_ipi->cpu_count();
        AROS_HOST_BARRIER
        /* The IPI queues and the CPU masks name at most this many */
        if (capacity > KRN_IPICALL_MAXCPUS)
            capacity = KRN_IPICALL_MAXCPUS;
        if (!core_HostedIPICallInit(capacity) || !cpu_SetupLocalAccounting() ||
            !core_HostedCPULoadInit(capacity))
        {
            nbug("[SMP] hosted IPI calls could not start\n");
            return FALSE;
        }
        __atomic_store_n(&hosted_affinity_capacity, capacity, __ATOMIC_RELEASE);
        online = capacity > 1;
        if (!online)
            nbug("[SMP] secondary CPU unavailable; continuing with one online CPU\n");
    }
#endif
#endif
#if defined(AROS_LINUX_HOSTED_IPI) && defined(__AROSEXEC_SMP__)
    if (!online)
        __atomic_store_n(&hosted_affinity_capacity, 1, __ATOMIC_RELEASE);
    if (!Exec_HostedPrepareAffinity(SysBase))
    {
        nbug("[SMP] could not initialize boot CPU affinity\n");
        return FALSE;
    }
    if (online)
    {
        ULONG capacity = core_HostedAffinityCapacity();
        __atomic_store_n(&hosted_runtime_ipi, 1, __ATOMIC_RELEASE);
        for (ULONG cpu = 1; cpu < capacity; cpu++)
        {
            enum HostedOnlineStart start = hosted_start_online_secondary(KernelBase, cpu);
            if (start == ONLINE_LOST)
            {
                nbug("[SMP] CPU %u kept its bootstrap task; cannot continue\n", (unsigned int)cpu);
                return FALSE;
            }
            if (start == ONLINE_UNAVAILABLE)
            {
                nbug("[SMP] CPU %u unavailable; CPUs from %u on are not used\n",
                     (unsigned int)cpu, (unsigned int)cpu);
                break;
            }
        }
        ULONG count = KrnGetCPUCount();
        /* No mask or IPI is aimed at a CPU that did not come online */
        __atomic_store_n(&hosted_affinity_capacity, count, __ATOMIC_RELEASE);
        if (count == 1)
        {
            /* Continue as the one-CPU SMP build: no other CPU to schedule or signal. */
            __atomic_store_n(&hosted_runtime_ipi, 0, __ATOMIC_RELEASE);
            online = FALSE;
            nbug("[SMP] secondary CPU unavailable; continuing with one online CPU\n");
        }
    }
    if (online)
        nbug("[SMP] Exec scheduler active on %u online CPUs\n", (unsigned int)KrnGetCPUCount());
    else
        nbug("[SMP] Exec scheduler affinity active on one online CPU\n");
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
