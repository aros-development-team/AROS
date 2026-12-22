#include <sys/time.h>
#include <sys/types.h>
#include <signal.h>

#include "../include/host_vacall.h"

/* Android is not a true Linux ;-) */
#ifdef HOST_OS_android
#undef HOST_OS_linux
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

/* 
 * On Darwin sigset manipulation functions are redefined as macros, so they are slightly renamed here.
 * However they still present in libc as normal functions.
 */
struct KernelInterface
{
    int     (*raise)(int sig);
    int     (*sigprocmask)(int how, const sigset_t *set, sigset_t *oldset);
    int     (*sigsuspend)(const sigset_t *mask);
    int     (*sigaction)(int signum, const struct sigaction *act, struct sigaction *oldact);
    int     (*mprotect)(const void *addr, size_t len, int prot);
    ssize_t (*read)(int fd, void *buf, size_t count);
    int	    (*fcntl)(int fd, int cmd, ...);
    void *  (*mmap)(void *addr, size_t length, int prot, int flags, int fd, off_t offset);
    int     (*munmap)(void *addr, size_t length);
    int    *(*__error)(void);
#ifdef HOST_OS_darwin
    void    (*sys_icache_invalidate)(void *start, size_t len);
#endif
#ifdef HOST_OS_android
    int     (*sigwait)(const sigset_t *restrict set, int *restrict sig);
#else
    int     (*SigEmptySet)(sigset_t *set);
    int     (*SigFillSet)(sigset_t *set);
    int     (*SigAddSet)(sigset_t *set, int signum);
    int     (*SigDelSet)(sigset_t *set, int signum);
#endif
#ifdef HOST_OS_darwin
    /* Used by core_IRQ to tell whether a process-directed SIGALRM was
     * delivered to AROS's own host thread, and to forward it there
     * (thread-directed) if not. Both are async-signal-safe. */
    void *  (*pthread_self)(void);
    int     (*pthread_kill)(void *thread, int sig);
    /* Masks interrupts in AROS's thread only (see KRN_SIGMASK) */
    int     (*pthread_sigmask)(int how, const sigset_t *set, sigset_t *oldset);
#endif
};

/*
 * darwin's sigprocmask() changes the mask of every thread in the process.
 * darwin-aarch64 runs AROS on its own host thread, so mask only that
 * thread and leave the others free to take a tick (core_IRQ forwards it).
 * With a single host thread both calls do the same.
 */
#ifdef HOST_OS_darwin
#define KRN_SIGMASK pthread_sigmask
#else
#define KRN_SIGMASK sigprocmask
#endif

/*
 * Android's Bionic doesn't have these functions.
 * They are simply inlined in headers.
 */
#ifdef HOST_OS_android
#define SIGEMPTYSET sigemptyset
#define SIGFILLSET  sigfillset
#define SIGADDSET   sigaddset
#define SIGDELSET   sigdelset
#else
#define SIGEMPTYSET(x)   pd->iface->SigEmptySet(x); AROS_HOST_BARRIER
#define SIGFILLSET(x)    pd->iface->SigFillSet(x); AROS_HOST_BARRIER
#define SIGADDSET(x,s)   pd->iface->SigAddSet(x,s); AROS_HOST_BARRIER
#define SIGDELSET(x,s)   pd->iface->SigDelSet(x,s); AROS_HOST_BARRIER
#endif

struct PlatformData
{
    sigset_t		    sig_int_mask;   /* Mask of signals that Disable() block */
    int			   *errnoPtr;
    struct KernelInterface *iface;
#ifdef HOST_OS_darwin
    void                   *aros_host_thread;   /* pthread_self() of AROS's thread */
#endif
};

#if defined(AROS_LINUX_HOSTED_IPI) && defined(__AROSEXEC_SMP__)
ULONG core_HostedOnlineCPUNumber(void);
void core_HostedCancelDispatchQuantum(void);
void core_HostedArmDispatchQuantum(void);
void core_HostedArmIdleTick(void);
void core_HostedDeviceSignals(struct PlatformData *pd, sigset_t *mask, BOOL block);
ULONG core_HostedOnlineCPUCount(void);
/* Per-CPU load (KATTR_CPULoad), kernel_cpu.c */
BOOL core_HostedCPULoadInit(ULONG count);
intptr_t core_HostedCPULoad(ULONG cpu);
void core_HostedCPULoadIdleTask(struct Task *task);
#endif

struct SignalTranslation
{
    short sig;
    short AmigaTrap;
    short CPUTrap;
};

extern struct SignalTranslation const sigs[];

void cpu_DispatchContext(struct Task *task, regs_t *regs, struct PlatformData *pdata);

#ifdef AROS_LINUX_HOSTED_IPI
/* The reschedule half of core_ExitInterrupt(), for a reschedule IPI */
void core_RescheduleInterrupt(regs_t *regs);
#endif
