#ifndef __EXEC_PLATFORM_H
#define __EXEC_PLATFORM_H

#if defined(_WANT_UCONTEXT) && defined(_HAVE_CONFIG_H)
#include <aros/host-conf.h>
#endif

#define SCHEDQUANTUM_VALUE      4

#ifdef HOST_OS_android
/* Android is not a true Linux ;-) */
#undef HOST_OS_linux

#else

#ifndef _XOPEN_SOURCE
/* On Darwin this definition is required by ucontext.h (which is marked as deprecated) 
 * At least on Debian 8, _XOPEN_SOURCE is already defined in /usr/include/features.h 
 */
#define _XOPEN_SOURCE
#endif

#if defined(HAVE_UCONTEXT_H)
#define _HAVE_UCONTEXT
#include <ucontext.h>
#else
#if defined(HAVE_SYS_UCONTEXT_H)
#define _HAVE_UCONTEXT
#include <sys/ucontext.h>
#endif
#endif
#endif

#if defined(_WANT_UCONTEXT) && !defined(_HAVE_UCONTEXT)
#warning "missing support for ucontext_t on this platform"
#endif

#ifdef HOST_OS_linux
#define LIBC_NAME "libc.so.6"
#endif

#ifdef HOST_OS_darwin
#define LIBC_NAME "libSystem.dylib"
#endif

#ifndef LIBC_NAME
#define LIBC_NAME "libc.so"
#endif

struct LibCInterface
{
    void (*exit)(int status);
#ifdef HAVE_SWAPCONTEXT
    int  (*getcontext)(ucontext_t *ucp);
    void (*makecontext)(ucontext_t *ucp, void *func(), int argc, ...);
    int  (*swapcontext)(ucontext_t *oucp, ucontext_t *ucp);
#endif
};

struct Exec_PlatformData
{
    APTR HostLibBase;
    struct LibCInterface *SysIFace;
};

#ifndef __AROS_KERNEL__
#define HostLibBase PD(SysBase).HostLibBase
#endif

#ifdef AROS_LINUX_HOSTED_IPI
#include <hosted_exec_state.h>
extern unsigned int hosted_exec_slots;
struct HostedExecState *core_SecondaryExecState(void);

#if defined(__AROSEXEC_SMP__)
extern struct HostedExecState hosted_boot_exec;
#define HOSTED_EXEC_BOOT_ThisTask hosted_boot_exec.ThisTask
#define HOSTED_EXEC_BOOT_IDNestCnt hosted_boot_exec.IDNestCnt
#define HOSTED_EXEC_BOOT_TDNestCnt hosted_boot_exec.TDNestCnt
#define HOSTED_EXEC_BOOT_Quantum hosted_boot_exec.Quantum
#define HOSTED_EXEC_BOOT_Elapsed hosted_boot_exec.Elapsed
#define HOSTED_EXEC_BOOT_SysFlags SysBase->SysFlags
#define HOSTED_EXEC_BOOT(field) HOSTED_EXEC_BOOT_ ## field
#else
#define HOSTED_EXEC_BOOT(field) SysBase->field
#endif

#if defined(__AROSEXEC_SMP__)
/*
 * With the CPUs' slots in use (hosted_exec_slots, which changes only while
 * one CPU runs), each access is one GS-relative instruction: the task may be
 * moved to another CPU right before or after it, not in the middle.
 * There is no lvalue for a field on purpose, as its address could be used
 * on another CPU. Before, and in a one-CPU fallback, the boot fields serve.
 */
#define HOSTED_EXEC_SLOTS __atomic_load_n(&hosted_exec_slots, __ATOMIC_ACQUIRE)
#define HOSTED_EXEC_SLOT(field) \
    HOSTED_CPU_SLOT(typeof(((struct HostedExecState *)0)->field), \
        HOSTED_CPU_EXEC + __builtin_offsetof(struct HostedExecState, field))
#define HOSTED_EXEC_GET(field) \
    (HOSTED_EXEC_SLOTS ? HOSTED_EXEC_SLOT(field) : HOSTED_EXEC_BOOT(field))
#define HOSTED_EXEC_SET(field, val) do { \
    typeof(((struct HostedExecState *)0)->field) hostedVal = (val); \
    if (HOSTED_EXEC_SLOTS) \
        HOSTED_EXEC_SLOT(field) = hostedVal; \
    else \
        HOSTED_EXEC_BOOT(field) = hostedVal; \
} while (0)
#define HOSTED_EXEC_COUNT(field, insn) do { \
    if (HOSTED_EXEC_SLOTS) \
        asm volatile(insn " %0" : "+m"(HOSTED_EXEC_SLOT(field)) : : "cc", "memory"); \
    else \
        asm volatile(insn " %0" : "+m"(HOSTED_EXEC_BOOT(field)) : : "cc", "memory"); \
} while (0)
#define HOSTED_EXEC_FLAGS(insn, bits) do { \
    unsigned short hostedBits = (unsigned short)(bits); \
    if (HOSTED_EXEC_SLOTS) \
        asm volatile(insn " %1, %0" : "+m"(HOSTED_EXEC_SLOT(SysFlags)) : "ri"(hostedBits) : "cc", "memory"); \
    else \
        asm volatile(insn " %1, %0" : "+m"(HOSTED_EXEC_BOOT(SysFlags)) : "ri"(hostedBits) : "cc", "memory"); \
} while (0)
#else
/* In the UP build CPU 0 uses the legacy fields. Secondaries have private slots,
 * and no task is moved between CPUs. */
#define HOSTED_EXEC_FIELD(field) (*({ \
    struct HostedExecState *state = __atomic_load_n(&hosted_exec_slots, __ATOMIC_ACQUIRE) ? \
        core_SecondaryExecState() : NULL; \
    state ? &state->field : &HOSTED_EXEC_BOOT(field); \
}))
#endif
#else
#define HOSTED_EXEC_FIELD(field) (SysBase->field)
#endif

#if defined(AROS_LINUX_HOSTED_IPI) && defined(__AROSEXEC_SMP__)
#define IDNESTCOUNT_INC                 HOSTED_EXEC_COUNT(IDNestCnt, "incb")
#define IDNESTCOUNT_DEC                 HOSTED_EXEC_COUNT(IDNestCnt, "decb")
#define TDNESTCOUNT_INC                 HOSTED_EXEC_COUNT(TDNestCnt, "incb")
#define TDNESTCOUNT_DEC                 HOSTED_EXEC_COUNT(TDNestCnt, "decb")
#define FLAG_SCHEDQUANTUM_CLEAR         HOSTED_EXEC_FLAGS("andw", ~SFF_QuantumOver)
#define FLAG_SCHEDQUANTUM_SET           HOSTED_EXEC_FLAGS("orw", SFF_QuantumOver)
#define FLAG_SCHEDSWITCH_CLEAR          HOSTED_EXEC_FLAGS("andw", ~SFF_AttnSwitch)
#define FLAG_SCHEDSWITCH_SET            HOSTED_EXEC_FLAGS("orw", SFF_AttnSwitch)
#define FLAG_SCHEDDISPATCH_CLEAR        AROS_ATOMIC_AND(SysBase->AttnResched, ~ARF_AttnDispatch)
#define FLAG_SCHEDDISPATCH_SET          AROS_ATOMIC_OR(SysBase->AttnResched, ARF_AttnDispatch)
#elif defined(AROS_NO_ATOMIC_OPERATIONS)
#define IDNESTCOUNT_INC                 HOSTED_EXEC_FIELD(IDNestCnt)++
#define IDNESTCOUNT_DEC                 HOSTED_EXEC_FIELD(IDNestCnt)--
#define TDNESTCOUNT_INC                 HOSTED_EXEC_FIELD(TDNestCnt)++
#define TDNESTCOUNT_DEC                 HOSTED_EXEC_FIELD(TDNestCnt)--
#define FLAG_SCHEDQUANTUM_CLEAR         HOSTED_EXEC_FIELD(SysFlags) &= ~SFF_QuantumOver
#define FLAG_SCHEDQUANTUM_SET           HOSTED_EXEC_FIELD(SysFlags) |= SFF_QuantumOver
#define FLAG_SCHEDSWITCH_CLEAR          HOSTED_EXEC_FIELD(SysFlags) &= ~SFF_AttnSwitch
#define FLAG_SCHEDSWITCH_SET            HOSTED_EXEC_FIELD(SysFlags) |= SFF_AttnSwitch
#define FLAG_SCHEDDISPATCH_CLEAR        SysBase->AttnResched &= ~ARF_AttnDispatch
#define FLAG_SCHEDDISPATCH_SET          SysBase->AttnResched |= ARF_AttnDispatch
#else
#define IDNESTCOUNT_INC                 AROS_ATOMIC_INC(HOSTED_EXEC_FIELD(IDNestCnt))
#define IDNESTCOUNT_DEC                 AROS_ATOMIC_DEC(HOSTED_EXEC_FIELD(IDNestCnt))
#define TDNESTCOUNT_INC                 AROS_ATOMIC_INC(HOSTED_EXEC_FIELD(TDNestCnt))
#define TDNESTCOUNT_DEC                 AROS_ATOMIC_DEC(HOSTED_EXEC_FIELD(TDNestCnt))
#define FLAG_SCHEDQUANTUM_CLEAR         AROS_ATOMIC_AND(HOSTED_EXEC_FIELD(SysFlags), ~SFF_QuantumOver)
#define FLAG_SCHEDQUANTUM_SET           AROS_ATOMIC_OR(HOSTED_EXEC_FIELD(SysFlags), SFF_QuantumOver)
#define FLAG_SCHEDSWITCH_CLEAR          AROS_ATOMIC_AND(HOSTED_EXEC_FIELD(SysFlags), ~SFF_AttnSwitch)
#define FLAG_SCHEDSWITCH_SET            AROS_ATOMIC_OR(HOSTED_EXEC_FIELD(SysFlags), SFF_AttnSwitch)
#define FLAG_SCHEDDISPATCH_CLEAR        AROS_ATOMIC_AND(SysBase->AttnResched, ~ARF_AttnDispatch)
#define FLAG_SCHEDDISPATCH_SET          AROS_ATOMIC_OR(SysBase->AttnResched, ARF_AttnDispatch)
#endif
#if defined(AROS_LINUX_HOSTED_IPI) && defined(__AROSEXEC_SMP__)
#define SCHEDQUANTUM_SET(val)           HOSTED_EXEC_SET(Quantum, (val))
#define SCHEDQUANTUM_GET                (HOSTED_EXEC_GET(Quantum))
#define SCHEDELAPSED_SET(val)           HOSTED_EXEC_SET(Elapsed, (val))
#define SCHEDELAPSED_GET                (HOSTED_EXEC_GET(Elapsed))
#define IDNESTCOUNT_GET                 (HOSTED_EXEC_GET(IDNestCnt))
#define IDNESTCOUNT_SET(val)            HOSTED_EXEC_SET(IDNestCnt, (val))
#define TDNESTCOUNT_GET                 (HOSTED_EXEC_GET(TDNestCnt))
#define TDNESTCOUNT_SET(val)            HOSTED_EXEC_SET(TDNestCnt, (val))
#define FLAG_SCHEDQUANTUM_ISSET         (HOSTED_EXEC_GET(SysFlags) & SFF_QuantumOver)
#define FLAG_SCHEDSWITCH_ISSET          (HOSTED_EXEC_GET(SysFlags) & SFF_AttnSwitch)
#define FLAG_SCHEDDISPATCH_ISSET        (SysBase->AttnResched & ARF_AttnDispatch)

#define GET_THIS_TASK                   (HOSTED_EXEC_GET(ThisTask))
#else
#define SCHEDQUANTUM_SET(val)           (HOSTED_EXEC_FIELD(Quantum)=(val))
#define SCHEDQUANTUM_GET                (HOSTED_EXEC_FIELD(Quantum))
#define SCHEDELAPSED_SET(val)           (HOSTED_EXEC_FIELD(Elapsed)=(val))
#define SCHEDELAPSED_GET                (HOSTED_EXEC_FIELD(Elapsed))
#define IDNESTCOUNT_GET                 (HOSTED_EXEC_FIELD(IDNestCnt))
#define IDNESTCOUNT_SET(val)            (HOSTED_EXEC_FIELD(IDNestCnt)=(val))
#define TDNESTCOUNT_GET                 (HOSTED_EXEC_FIELD(TDNestCnt))
#define TDNESTCOUNT_SET(val)            (HOSTED_EXEC_FIELD(TDNestCnt)=(val))
#define FLAG_SCHEDQUANTUM_ISSET         (HOSTED_EXEC_FIELD(SysFlags) & SFF_QuantumOver)
#define FLAG_SCHEDSWITCH_ISSET          (HOSTED_EXEC_FIELD(SysFlags) & SFF_AttnSwitch)
#define FLAG_SCHEDDISPATCH_ISSET        (SysBase->AttnResched & ARF_AttnDispatch)

#if defined(__AROSEXEC_SMP__)
/* Outside the kernel and exec (tests), which cannot reach the CPU's slot */
#define GET_THIS_TASK                   FindTask(NULL)
#else
#define GET_THIS_TASK                   (HOSTED_EXEC_FIELD(ThisTask))
#endif
#endif
#if defined(__AROSEXEC_SMP__)
#include <aros/types/spinlock_s.h>

struct Hook;
#define TS_UNSPIN 0x10
#define EXEC_REMTASK_NEEDSSWITCH
/* Run list moves (arch/all-linux/smp/exec/exec_smp.c) */
void Exec_HostedRescheduleTask(struct Task *, ULONG, struct ExecBase *);
void Exec_HostedRemSwitch(struct ExecBase *);
void core_HostedSupervisorEnter(void);
void core_HostedSupervisorLeave(void);
#define krnSysCallReschedTask(task, state) Exec_HostedRescheduleTask((task), (state), SysBase)
#define krnSysCallSwitch() Exec_HostedRemSwitch(SysBase)

extern void Kernel_49_KrnSpinInit(spinlock_t *, void *);
extern spinlock_t *Kernel_52_KrnSpinLock(spinlock_t *, struct Hook *, ULONG, void *);
extern void Kernel_53_KrnSpinUnLock(spinlock_t *, void *);

#define EXEC_SPINLOCK_INIT(lock) Kernel_49_KrnSpinInit((lock), NULL)
#define EXEC_SPINLOCK_LOCK(lock, hook, mode) Kernel_52_KrnSpinLock((lock), (hook), (mode), NULL)
#define EXEC_SPINLOCK_UNLOCK(lock) Kernel_53_KrnSpinUnLock((lock), NULL)
#define EXEC_MEMORY_BARRIER() asm volatile("" ::: "memory")

/* Private SysFlags bits for the shared scheduler. */
#define HOSTED_SCHED_PARK (1U << 12)
#define HOSTED_SCHED_EVICT (1U << 11)
#define FLAG_SCHEDPARK_SET HOSTED_EXEC_FLAGS("orw", HOSTED_SCHED_PARK)
#define FLAG_SCHEDPARK_CLEAR HOSTED_EXEC_FLAGS("andw", ~HOSTED_SCHED_PARK)
#define FLAG_SCHEDPARK_ISSET (HOSTED_EXEC_GET(SysFlags) & HOSTED_SCHED_PARK)
#define FLAG_SCHEDEVICT_SET HOSTED_EXEC_FLAGS("orw", HOSTED_SCHED_EVICT)
#define FLAG_SCHEDEVICT_CLEAR HOSTED_EXEC_FLAGS("andw", ~HOSTED_SCHED_EVICT)
#define FLAG_SCHEDEVICT_ISSET (HOSTED_EXEC_GET(SysFlags) & HOSTED_SCHED_EVICT)

#define SET_THIS_TASK_LOCKED(task) do { \
    struct Task *nextTask = (task); \
    HOSTED_EXEC_SET(ThisTask, nextTask); \
    if (nextTask) \
        AddHead(&PrivExecBase(SysBase)->TaskRunning, &nextTask->tc_Node); \
} while (0)

#define SET_THIS_TASK(task) do { \
    EXEC_SPINLOCK_LOCK(&PrivExecBase(SysBase)->TaskRunningSpinLock, NULL, SPINLOCK_MODE_WRITE); \
    SET_THIS_TASK_LOCKED(task); \
    EXEC_SPINLOCK_UNLOCK(&PrivExecBase(SysBase)->TaskRunningSpinLock); \
} while (0)
#else
#define SET_THIS_TASK(x)                (HOSTED_EXEC_FIELD(ThisTask)=(x))

#endif

#endif /* __EXEC_PLATFORM_H */
