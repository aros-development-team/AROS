/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.
*/

#if defined(__linux__) && defined(__x86_64__) && !defined(__ANDROID__)

#include <asm/prctl.h>
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <signal.h>
#include <sched.h>
#include <stdatomic.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/syscall.h>
#include <threads.h>
#include <time.h>
#include <unistd.h>

#include "hostinterface.h"
#include "host_cpu_affinity.h"
#include "hosted_exec_state.h"

/*
 * Per-CPU start-up and shutdown reports. The kernel prints the summary
 * (how many CPUs are online) and every failure or fallback is reported
 * whatever this is set to.
 */
#define D(x)

#define SMP_CLOSED (UINT_MAX ^ (UINT_MAX >> 1))
#define SMP_MASK_DEPTH 8
#define BOOT_SIGNAL_STACK_SIZE (256U * 1024U)

struct SMPWorker;

struct SMPCPU
{
    struct SMPCPU *self;
    unsigned int number;
    unsigned int supervisor_depth;
    int *host_errno;
    stack_t alternate;
    struct HostedExecState exec;
    int quantum_timer;
    volatile sig_atomic_t quantum_cookie;
    _Atomic(void (*)(void)) quantum_expire;
    /* The vCPU thread behind a secondary; NULL on the boot CPU */
    struct SMPWorker *worker;
};

/* The SMP kernel reaches these through GS */
_Static_assert(offsetof(struct SMPCPU, supervisor_depth) == HOSTED_CPU_SUPERVISOR,
               "supervisor_depth is not where the kernel looks for it");
_Static_assert(offsetof(struct SMPCPU, exec) == HOSTED_CPU_EXEC,
               "exec is not where the kernel looks for it");

struct SMPReady
{
    char state;
    unsigned int cpu;
    unsigned int supervisor_depth;
    pid_t tid;
};

/*
 * SECONDARY_RUN is a request the worker has not taken yet; it moves it to
 * SECONDARY_TAKEN before acting on it, so the boot thread can withdraw a
 * request that was never taken (smp_stop_online()) without racing it.
 */
enum SecondaryRequest { SECONDARY_IDLE, SECONDARY_RUN, SECONDARY_TAKEN };

/* The host thread of one secondary guest CPU and its bring-up state */
struct SMPWorker
{
    thrd_t thread;
    int readiness[2];
    int stop[2];
    unsigned int number;            /* guest CPU */
    unsigned int host_cpu;          /* Linux CPU it is pinned to */
    int started;                    /* created and not joined */
    pid_t tid;
    atomic_uint request;            /* enum SecondaryRequest */
    /* Set by the worker once it no longer waits for requests. */
    atomic_uint leaving;
    /*
     * Set once the CPU has been given up: the worker is no longer a CPU of
     * the kernel. It must not run kernel code again, not even to drain
     * IPIs on its way out.
     */
    atomic_uint released;
    atomic_uint stop_online;        /* asked to leave the scheduler */
    int online_started;
    /* Left held in the host after a withdrawn online start */
    int abandoned;
    void (*entry)(void *);
    void *arg;
};

/*
 * workers[k] is guest CPU k's thread, for 1 <= k < guest_cpus; guest CPU k
 * runs on the k-th Linux CPU of the process's affinity mask, in ascending
 * order, and the boot thread on the first. Both arrays are mapped at
 * start-up for every eligible Linux CPU and never unmapped: a worker left
 * held in the host may still look at its entry.
 */
static struct SMPWorker *workers;
static atomic_uint *senders;
static unsigned int eligible_cpus;
static atomic_uint guest_cpus = 1;
static unsigned int boot_host_cpu;
static int boot_pinned;
static struct HostCpuAffinity boot_affinity;
static int (*host_join)(thrd_t, int *);
static int (*host_mask)(int, const sigset_t *, sigset_t *);
static int *boot_errno;
static void (*ipi_drain)(void);
static void (*ipi_return)(void *);
static struct SMPCPU boot_cpu;
static unsigned long boot_gs;
static int boot_gs_active;
static void (*deactivate_boot_cpu)(void);
static int ipi_signal;
static pid_t ipi_process, boot_tid;
static struct sigaction previous_ipi_action;
static _Thread_local volatile sig_atomic_t ipi_participant;
static _Thread_local unsigned int mask_depth;
static _Thread_local sigset_t masks[SMP_MASK_DEPTH];
struct GuardedSignalStack
{
    stack_t stack;
    void *mapping;
    size_t length;
};

static struct GuardedSignalStack boot_stack;
static stack_t previous_signal_stack;

static int map_signal_stack(struct GuardedSignalStack *stack)
{
    long page = sysconf(_SC_PAGESIZE);
    if (page <= 0 || BOOT_SIGNAL_STACK_SIZE % (size_t)page != 0)
        return 0;

    stack->length = BOOT_SIGNAL_STACK_SIZE + 2 * (size_t)page;
    stack->mapping = mmap(NULL, stack->length, PROT_NONE,
                          MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (stack->mapping == MAP_FAILED)
        return 0;

    stack->stack.ss_sp = (char *)stack->mapping + page;
    stack->stack.ss_size = BOOT_SIGNAL_STACK_SIZE;
    if (mprotect(stack->stack.ss_sp, stack->stack.ss_size, PROT_READ | PROT_WRITE) != 0)
    {
        munmap(stack->mapping, stack->length);
        return 0;
    }
    return 1;
}

static void restore_boot_stack(void)
{
    sigset_t all;
    sigfillset(&all);
    if (sigprocmask(SIG_BLOCK, &all, NULL) != 0 ||
        sigaltstack(&previous_signal_stack, NULL) != 0 ||
        munmap(boot_stack.mapping, boot_stack.length) != 0)
        _Exit(EXIT_FAILURE);
}

static int install_boot_stack(void)
{
    if (!map_signal_stack(&boot_stack))
        return -1;
    if (sigaltstack(&boot_stack.stack, &previous_signal_stack) != 0)
    {
        munmap(boot_stack.mapping, boot_stack.length);
        return -1;
    }
    if (atexit(restore_boot_stack) != 0)
    {
        restore_boot_stack();
        return -1;
    }

    return 1;
}

static int install_cpu(struct SMPCPU *cpu, unsigned long *previous)
{
    cpu->self = cpu;
    return syscall(SYS_arch_prctl, ARCH_GET_GS, previous) == 0 &&
        syscall(SYS_arch_prctl, ARCH_SET_GS, (uintptr_t)cpu) == 0;
}

static struct SMPCPU *local_cpu(void)
{
    struct SMPCPU *cpu;
    asm volatile("movq %%gs:0, %0" : "=r"(cpu) :: "memory");
    return cpu;
}

static void drain_on_cpu(void)
{
    struct SMPCPU *local = local_cpu();
    int saved_errno = *local->host_errno;

    local->supervisor_depth++;
    ipi_drain();
    local->supervisor_depth--;
    *local->host_errno = saved_errno;
}

static void smp_signal(int signo, siginfo_t *info, void *context)
{
    char marker;
    if (!ipi_participant || signo != ipi_signal)
        return;

    int timer = info->si_code == SI_TIMER;
    if (!timer && (info->si_code != SI_TKILL || info->si_pid != ipi_process))
        return;

    struct SMPCPU *cpu = local_cpu();
    if (cpu->worker && atomic_load_explicit(&cpu->worker->released, memory_order_acquire))
        return;
    uintptr_t start = (uintptr_t)cpu->alternate.ss_sp;
    uintptr_t address = (uintptr_t)&marker;
    if (address < start || address - start >= cpu->alternate.ss_size)
        _exit(EXIT_FAILURE);

    if (timer)
    {
        void (*expire)(void) = atomic_load_explicit(&cpu->quantum_expire, memory_order_acquire);
        if (!expire || info->si_value.sival_int != cpu->quantum_cookie)
            return;
        int saved_errno = *cpu->host_errno;
        expire();
        *cpu->host_errno = saved_errno;
    }
    else
        drain_on_cpu();
    if (ipi_return && cpu->supervisor_depth == 0)
        ipi_return(context);
}

static int smp_arm_quantum(unsigned int ns, void (*expire)(void))
{
    if (!ipi_participant || ns == 0 || !expire)
        return 0;

    struct SMPCPU *cpu = local_cpu();
    if (!cpu->number || !atomic_is_lock_free(&cpu->quantum_expire) ||
        atomic_load_explicit(&cpu->quantum_expire, memory_order_relaxed) ||
        cpu->quantum_cookie == INT_MAX)
        return 0;

    struct sigevent event = {
        .sigev_notify = SIGEV_THREAD_ID,
        .sigev_signo = ipi_signal,
        .sigev_value.sival_int = ++cpu->quantum_cookie,
        ._sigev_un._tid = (pid_t)syscall(SYS_gettid),
    };
    const struct itimerspec quantum = {
        .it_value = { .tv_sec = ns / 1000000000U, .tv_nsec = ns % 1000000000U },
        .it_interval = { .tv_sec = ns / 1000000000U, .tv_nsec = ns % 1000000000U },
    };

    /*
     * The slice is wall-clock time, as the primary's periodic SIGALRM and a
     * native CPU's local timer measure it. A thread CPU clock does not
     * advance while the vCPU's thread sleeps in a blocking host call, so
     * the task making the call kept the CPU from every other task of its
     * priority for as long as the call lasted, and an idle vCPU could
     * never time out at all.
     *
     * It fires once a slice until disarmed, as those periodic interrupts
     * do. A one-shot slice that ran out while nothing else was ready left
     * the vCPU with no interrupt at all: a task made ready later that this
     * vCPU could run (TASKAFFINITY_ANY, made ready on another CPU, which
     * does not signal it) then waited for an unrelated IPI, and an idle
     * vCPU never took such work.
     *
     * Raw Linux timer IDs avoid a bootstrap dependency on librt.
     */
    if (syscall(SYS_timer_create, CLOCK_MONOTONIC, &event, &cpu->quantum_timer) != 0)
        return 0;
    atomic_store_explicit(&cpu->quantum_expire, expire, memory_order_release);
    if (syscall(SYS_timer_settime, cpu->quantum_timer, 0, &quantum, NULL) == 0)
        return 1;

    atomic_store_explicit(&cpu->quantum_expire, NULL, memory_order_release);
    if (syscall(SYS_timer_delete, cpu->quantum_timer) != 0)
        _Exit(EXIT_FAILURE);
    return 0;
}

static int smp_disarm_quantum(void)
{
    struct SMPCPU *cpu = local_cpu();
    if (!atomic_exchange_explicit(&cpu->quantum_expire, NULL, memory_order_acq_rel))
        return 0;
    if (syscall(SYS_timer_delete, cpu->quantum_timer) != 0)
        _Exit(EXIT_FAILURE);
    return 1;
}

static int install_ipi_signal(void)
{
    struct sigaction action = { .sa_sigaction = smp_signal,
        .sa_flags = SA_SIGINFO | SA_ONSTACK | SA_RESTART };
    int signal = SIGRTMIN + 2;
    ipi_process = getpid();
    boot_tid = (pid_t)syscall(SYS_gettid);

    if (signal > SIGRTMAX ||
        sigaction(signal, NULL, &previous_ipi_action) != 0 ||
        previous_ipi_action.sa_handler != SIG_DFL)
        return 0;
    sigfillset(&action.sa_mask);
    ipi_signal = signal;
    if (sigaction(signal, &action, NULL) != 0)
    {
        ipi_signal = 0;
        return 0;
    }
    return 1;
}

static int restore_ipi_signal(void)
{
    return !ipi_signal || sigaction(ipi_signal, &previous_ipi_action, NULL) == 0;
}

static unsigned int smp_cpu(void)
{
    return local_cpu()->number;
}

static unsigned int *smp_supervisor(void)
{
    return &local_cpu()->supervisor_depth;
}

/*
 * Senders are admitted per target CPU, so that one CPU can be closed (a
 * withdrawn secondary, the end of the run) while the others keep their
 * IPIs. Closing waits until the senders already admitted have released.
 */
static int smp_acquire(unsigned int cpu)
{
    if (cpu >= atomic_load_explicit(&guest_cpus, memory_order_acquire))
        return 0;

    unsigned int state = atomic_load_explicit(&senders[cpu], memory_order_relaxed);
    while (!(state & SMP_CLOSED) && state < SMP_CLOSED - 1)
    {
        if (atomic_compare_exchange_weak_explicit(&senders[cpu], &state, state + 1,
                                                  memory_order_acquire, memory_order_relaxed))
            return 1;
    }
    return 0;
}

static void smp_release(unsigned int cpu)
{
    atomic_fetch_sub_explicit(&senders[cpu], 1, memory_order_release);
}

static void close_senders(unsigned int cpu)
{
    atomic_fetch_or_explicit(&senders[cpu], SMP_CLOSED, memory_order_acq_rel);
    while (atomic_load_explicit(&senders[cpu], memory_order_acquire) != SMP_CLOSED)
        sched_yield();
}

static void notify_worker(struct SMPWorker *worker)
{
    int saved_errno = errno;
    char byte = 0;
    ssize_t written;

    do
        written = write(worker->stop[1], &byte, sizeof(byte));
    while (written < 0 && errno == EINTR);

    /* A full pipe already has a notification waiting for the target. */
    if (written < 0 && errno != EAGAIN)
        _Exit(EXIT_FAILURE);
    errno = saved_errno;
}

static void smp_wake(unsigned int cpu)
{
    int saved_errno = errno;
    if (!ipi_signal)
        return;
    pid_t tid = cpu == 0 ? boot_tid : workers[cpu].tid;
    if (syscall(SYS_tgkill, ipi_process, tid, ipi_signal) != 0)
        _Exit(EXIT_FAILURE);
    errno = saved_errno;
}

/*
 * The caller may be an AROS task, which a signal can move to another
 * thread. The thread's mask stack is only looked at while every signal is
 * blocked; apart, so that its address is not taken any earlier.
 */
static __attribute__((noinline)) unsigned int push_mask(const sigset_t *mask)
{
    if (mask_depth == SMP_MASK_DEPTH)
        _Exit(EXIT_FAILURE);
    masks[mask_depth] = *mask;
    return mask_depth++;
}

static __attribute__((noinline)) void pop_mask(unsigned int flags, sigset_t *mask)
{
    if (flags + 1 != mask_depth)
        _Exit(EXIT_FAILURE);
    *mask = masks[flags];
    mask_depth = flags;
}

static unsigned int smp_disable(void)
{
    sigset_t all, previous;
    sigfillset(&all);
    if (host_mask(SIG_BLOCK, &all, &previous) != 0)
        _Exit(EXIT_FAILURE);
    return push_mask(&previous);
}

static void smp_restore(unsigned int flags)
{
    sigset_t previous;
    pop_mask(flags, &previous);
    if (host_mask(SIG_SETMASK, &previous, NULL) != 0)
        _Exit(EXIT_FAILURE);
}

static ssize_t read_event(int fd, void *event, size_t size)
{
    ssize_t result;

    do
        result = read(fd, event, size);
    while (result < 0 && errno == EINTR);

    return result;
}

static int host_smp(void *arg)
{
    struct SMPWorker *state = arg;
    struct SMPCPU cpu = { .number = state->number, .host_errno = &errno,
        .exec = { .IDNestCnt = -1, .TDNestCnt = -1 }, .worker = state };
    unsigned long previous_gs;
    int gs_active = install_cpu(&cpu, &previous_gs);
    struct GuardedSignalStack stack = { 0 };
    sigset_t mask;
    struct SMPReady report = { .state = 'E', .cpu = cpu.number,
        .supervisor_depth = cpu.supervisor_depth, .tid = (pid_t)syscall(SYS_gettid) };
    ssize_t notified;

    /* The bootstrap allocator has shared AROS reentrancy bookkeeping. */
    int mapped = map_signal_stack(&stack);
    int stack_active = mapped && sigaltstack(&stack.stack, NULL) == 0;

    int placed = host_cpu_pin(state->host_cpu) && host_cpu_running_on(state->host_cpu);
    if (!placed)
        report.state = 'A';

    if (placed && stack_active && gs_active && local_cpu() == &cpu &&
        cpu.host_errno != boot_errno &&
        host_mask(SIG_SETMASK, NULL, &mask) == 0 &&
        sigismember(&mask, SIGALRM) == 1 && sigismember(&mask, SIGVTALRM) == 1 &&
        sigismember(&mask, SIGIO) == 1 && sigismember(&mask, SIGUSR1) == 1 &&
        sigismember(&mask, SIGUSR2) == 1)
        report.state = 'R';

    sigset_t wake_mask;
    if (report.state == 'R')
    {
        cpu.alternate = stack.stack;
        sigemptyset(&wake_mask);
        sigaddset(&wake_mask, ipi_signal);
        ipi_participant = 1;
        if (host_mask(SIG_UNBLOCK, &wake_mask, NULL) != 0)
            report.state = 'E';
    }

    do
        notified = write(state->readiness[1], &report, sizeof(report));
    while (notified < 0 && errno == EINTR);
    close(state->readiness[1]);

    int clean = notified == sizeof(report);
    if (clean && report.state == 'R')
    {
        char events[64];
        ssize_t count;

        do
        {
            count = read_event(state->stop[0], events, sizeof(events));
            if (count > 0)
            {
                unsigned int request = SECONDARY_RUN;
                if (atomic_compare_exchange_strong_explicit(&state->request, &request, SECONDARY_TAKEN,
                                                            memory_order_acq_rel, memory_order_acquire))
                {
                    sigset_t saved;
                    if (host_mask(SIG_SETMASK, NULL, &saved) != 0)
                        _Exit(EXIT_FAILURE);
                    state->entry(state->arg);
                    if (!host_cpu_running_on(state->host_cpu))
                        _Exit(EXIT_FAILURE);
                    if (host_mask(SIG_SETMASK, &saved, NULL) != 0)
                        _Exit(EXIT_FAILURE);
                    atomic_store_explicit(&state->request, SECONDARY_IDLE, memory_order_release);
                }
            }
        } while (count > 0);
        clean = count == 0;
        if (host_mask(SIG_BLOCK, &wake_mask, NULL) != 0)
            _exit(EXIT_FAILURE);
        if (!atomic_load_explicit(&state->released, memory_order_acquire))
            drain_on_cpu();
    }
    atomic_store_explicit(&state->leaving, 1, memory_order_release);
    if (gs_active && syscall(SYS_arch_prctl, ARCH_SET_GS, previous_gs) != 0)
        clean = 0;
    stack_t disabled = { .ss_flags = SS_DISABLE };
    if (stack_active && sigaltstack(&disabled, NULL) != 0)
        return 1;

    if (mapped && munmap(stack.mapping, stack.length) != 0)
        return 1;
    return clean ? 0 : 1;
}

static void close_pipe_end(int *fd)
{
    if (*fd >= 0)
    {
        close(*fd);
        *fd = -1;
    }
}

/*
 * Wait for a worker that was asked to go (its request pipe closed) and
 * join it. Returns 1 when joined with a clean exit; 0 on a failed join;
 * -1 when it did not leave within the bound (still held in the host).
 */
static int join_worker(struct SMPWorker *worker, unsigned int bound_ms)
{
    for (unsigned int wait = 0; !atomic_load_explicit(&worker->leaving, memory_order_acquire); wait++)
    {
        if (wait == bound_ms)
            return -1;
        struct timespec pause = { 0, 1000000 };
        nanosleep(&pause, NULL);
    }
    int result = 1;
    if (host_join(worker->thread, &result) != thrd_success)
        return 0;
    close_pipe_end(&worker->stop[0]);
    worker->started = 0;
    return result == 0;
}

/* At the end of the run: ask a secondary to leave the scheduler and join it */
static int stop_worker(struct SMPWorker *worker)
{
    if (worker->abandoned && !atomic_load_explicit(&worker->leaving, memory_order_acquire))
    {
        fprintf(stderr, "[SMP] guest CPU %u vCPU thread still held in the host; not joined\n",
                worker->number);
        return 1;
    }
    if (worker->online_started)
    {
        atomic_store_explicit(&worker->stop_online, 1, memory_order_release);
        smp_wake(worker->number);
    }
    close_pipe_end(&worker->stop[1]);
    /*
     * A worker held up in the host cannot be joined: do not wait for it
     * forever. The process cannot continue without its vCPU thread's
     * cleanup, so it ends here, with a failure status.
     */
    int joined = join_worker(worker, 10000);
    if (joined < 0)
    {
        fprintf(stderr, "[SMP] guest CPU %u vCPU worker did not stop; exiting without joining it\n",
                worker->number);
        _exit(EXIT_FAILURE);
    }
    return joined;
}

/*
 * Give up a secondary that is not, or no longer, online, and every one
 * above it: CPUs stay numbered without gaps. Their threads, stacks and
 * request pipes go now rather than at exit, and from here they run no
 * kernel code: no IPI drain on the way out, and their IPI signal handler
 * returns at once. A thread still held in the host (it never took its
 * request) cannot be joined; it is marked abandoned. It can no longer
 * enter the scheduler, since the request it would act on is gone, and it
 * leaves on its own when it sees its pipe closed.
 */
static void release_workers_from(unsigned int first, int withdrawn)
{
    unsigned int count = atomic_load_explicit(&guest_cpus, memory_order_acquire);
    if (first >= count)
        return;
    atomic_store_explicit(&guest_cpus, first, memory_order_release);
    for (unsigned int cpu = first; cpu < count; cpu++)
    {
        struct SMPWorker *worker = &workers[cpu];
        atomic_store_explicit(&worker->released, 1, memory_order_release);
        close_senders(cpu);
        close_pipe_end(&worker->stop[1]);
    }
    for (unsigned int cpu = first; cpu < count; cpu++)
    {
        struct SMPWorker *worker = &workers[cpu];
        const char *why = cpu != first ? "released" :
            withdrawn ? "request withdrawn before it was taken" : "returned";
        if (join_worker(worker, 2000) > 0)
            fprintf(stderr, "[SMP] guest CPU %u %s; vCPU thread joined, its stack released\n",
                    cpu, why);
        else
        {
            worker->abandoned = 1;
            fprintf(stderr, "[SMP] guest CPU %u %s; vCPU thread held in the host, abandoned\n",
                    cpu, why);
        }
    }
}

static int restore_boot_affinity(void)
{
    if (!boot_pinned)
        return 1;
    int restored = syscall(SYS_sched_setaffinity, 0, boot_affinity.map_size,
                           boot_affinity.words) == 0;
    host_cpu_affinity_release(&boot_affinity);
    boot_pinned = 0;
    return restored;
}

static int smp_start_online(unsigned int cpu, void (*entry)(void *), void *arg)
{
    if (!ipi_signal || cpu == 0 || !smp_acquire(cpu))
        return 0;
    struct SMPWorker *worker = &workers[cpu];
    if (worker->online_started)
    {
        smp_release(cpu);
        return 0;
    }
    /* The first secondary to start moves the boot thread to its own CPU */
    if (!boot_pinned)
    {
        if (!host_cpu_affinity(&boot_affinity))
        {
            smp_release(cpu);
            return 0;
        }
        if (!host_cpu_pin(boot_host_cpu))
        {
            host_cpu_affinity_release(&boot_affinity);
            smp_release(cpu);
            return 0;
        }
        if (!host_cpu_running_on(boot_host_cpu))
            _Exit(EXIT_FAILURE);
        boot_pinned = 1;
        D(fprintf(stderr, "[SMP] boot CPU 0 pinned to Linux CPU %u\n", boot_host_cpu));
    }
    worker->online_started = 1;
    worker->entry = entry;
    worker->arg = arg;
    atomic_store_explicit(&worker->request, SECONDARY_RUN, memory_order_release);
    notify_worker(worker);
    smp_release(cpu);
    return 1;
}

/* Block the wake while testing shutdown so a wake cannot slip before sleep. */
static int smp_wait_online(void)
{
    struct SMPWorker *worker = local_cpu()->worker;
    sigset_t wake, saved;
    if (!worker)
        return 0;
    sigemptyset(&wake);
    sigaddset(&wake, ipi_signal);
    if (host_mask(SIG_BLOCK, &wake, &saved) != 0)
        _Exit(EXIT_FAILURE);
    if (!atomic_load_explicit(&worker->stop_online, memory_order_acquire))
        sigsuspend(&saved);
    if (host_mask(SIG_SETMASK, &saved, NULL) != 0)
        _Exit(EXIT_FAILURE);
    return !atomic_load_explicit(&worker->stop_online, memory_order_acquire);
}

/*
 * Withdraw a secondary that did not report itself online in time, and
 * give up every CPU above it. Its idle loop returns as soon as it sees the
 * stop request, and the worker marks the request idle once the entry has
 * returned; only then is the bootstrap task the kernel's again. When no
 * secondary is left the boot thread's affinity is restored. Returns 0 if
 * the secondary did not return within the bound.
 */
static int smp_stop_online(unsigned int cpu)
{
    if (cpu == 0 || cpu >= atomic_load_explicit(&guest_cpus, memory_order_acquire))
        return 1;
    struct SMPWorker *worker = &workers[cpu];
    if (!worker->online_started)
    {
        release_workers_from(cpu, 1);
        return 1;
    }
    atomic_store_explicit(&worker->stop_online, 1, memory_order_release);
    /* A request the worker never took is simply withdrawn. */
    unsigned int request = SECONDARY_RUN;
    int withdrawn = atomic_compare_exchange_strong_explicit(&worker->request, &request, SECONDARY_IDLE,
                                                            memory_order_acq_rel, memory_order_acquire);
    if (!withdrawn)
        smp_wake(cpu);
    for (unsigned int wait = 0; wait < 2000; wait++)
    {
        if (atomic_load_explicit(&worker->request, memory_order_acquire) == SECONDARY_IDLE)
        {
            worker->online_started = 0;
            int restored = cpu != 1 || restore_boot_affinity();
            release_workers_from(cpu, withdrawn);
            return restored;
        }
        struct timespec pause = { 0, 1000000 };
        nanosleep(&pause, NULL);
    }
    return 0;
}

/*
 * At exit: close every CPU to senders, then let the secondaries leave the
 * scheduler from the highest number down, so that the CPUs still running
 * stay numbered below the online count.
 */
static void smp_shutdown(void)
{
    unsigned int count = atomic_load_explicit(&guest_cpus, memory_order_acquire);
    if (count < 2 && !boot_gs_active)
        return;

    int stopped = 1;
    unsigned int joined = 0, held = 0;
    for (unsigned int cpu = 0; cpu < count; cpu++)
        close_senders(cpu);
    /* CPUs given up earlier are already closed; held ones are reported */
    for (unsigned int cpu = eligible_cpus; cpu-- > 1;)
    {
        struct SMPWorker *worker = &workers[cpu];
        if (!worker->started)
            continue;
        if (!stop_worker(worker))
            stopped = 0;
        if (worker->started)
            held++;
        else
            joined++;
    }
    if (!restore_boot_affinity())
        stopped = 0;
    if (boot_gs_active)
    {
        sigset_t all;
        sigfillset(&all);
        if (host_mask(SIG_BLOCK, &all, NULL) != 0)
            _Exit(EXIT_FAILURE);
        ipi_participant = 0;
        if (deactivate_boot_cpu)
            deactivate_boot_cpu();
        if (syscall(SYS_arch_prctl, ARCH_SET_GS, boot_gs) != 0)
            stopped = 0;
    }
    if (ipi_signal)
    {
        if (!restore_ipi_signal())
            stopped = 0;
    }
    if (!stopped)
    {
        fputs("[SMP] secondary vCPU shutdown failed\n", stderr);
        _Exit(EXIT_FAILURE);
    }
    D(if (joined) fprintf(stderr, "[SMP] secondary vCPU threads joined: %u\n", joined));
    if (held)
        fprintf(stderr, "[SMP] secondary vCPU threads not joined: %u; the process exits with them held in the host\n", held);
}

/* Start guest CPU worker->number's thread and wait for it to report */
static int start_worker(struct SMPWorker *worker)
{
    int (*create)(thrd_t *, thrd_start_t, void *) = dlsym(RTLD_DEFAULT, "thrd_create");
    worker->readiness[0] = worker->readiness[1] = -1;
    worker->stop[0] = worker->stop[1] = -1;
    if (!create || pipe(worker->readiness) != 0)
        return 0;
    if (pipe(worker->stop) != 0 || fcntl(worker->stop[1], F_SETFL, O_NONBLOCK) != 0)
    {
        close_pipe_end(&worker->readiness[0]);
        close_pipe_end(&worker->readiness[1]);
        close_pipe_end(&worker->stop[0]);
        close_pipe_end(&worker->stop[1]);
        return 0;
    }

    sigset_t all, saved;
    sigfillset(&all);
    int blocked = host_mask(SIG_BLOCK, &all, &saved) == 0;
    int started = blocked && create(&worker->thread, host_smp, worker) == thrd_success;
    int restored = blocked && host_mask(SIG_SETMASK, &saved, NULL) == 0;
    if (!started)
    {
        close_pipe_end(&worker->readiness[0]);
        close_pipe_end(&worker->readiness[1]);
        close_pipe_end(&worker->stop[0]);
        close_pipe_end(&worker->stop[1]);
        return 0;
    }

    worker->started = 1;
    struct SMPReady report;
    ssize_t count = read_event(worker->readiness[0], &report, sizeof(report));
    close_pipe_end(&worker->readiness[0]);

    if (restored && count == sizeof(report) && report.state == 'R')
    {
        worker->tid = report.tid;
        D(fprintf(stderr, "[SMP] guest CPU %u pinned to Linux CPU %u\n", worker->number, worker->host_cpu));
        return 1;
    }

    atomic_store_explicit(&worker->released, 1, memory_order_release);
    close_pipe_end(&worker->stop[1]);
    if (join_worker(worker, 10000) < 0)
        _exit(EXIT_FAILURE);
    fprintf(stderr, "[SMP] guest CPU %u could not start on Linux CPU %u%s; worker joined\n",
            worker->number, worker->host_cpu, count == sizeof(report) && report.state == 'A' ?
            " (placement failed)" : "");
    return 0;
}

static unsigned int smp_cpu_count(void)
{
    return atomic_load_explicit(&guest_cpus, memory_order_acquire);
}

static void *map_zeroed(size_t size)
{
    void *map = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    return map == MAP_FAILED ? NULL : map;
}

/*
 * Bring up the IPI port and one vCPU thread per further Linux CPU of the
 * process's affinity mask. A thread that cannot start ends the list: the
 * CPUs already started stay, numbered without gaps.
 */
static int smp_start_with_return(void (*drain)(void), void (*on_return)(void *))
{
    /*
     * AROS_HOSTED_SMP=0 in the host environment is a diagnostic switch: the
     * SMP kernel runs on its boot CPU alone, and neither the IPI port nor any
     * secondary CPU thread is started. Everything else is the SMP build (CPU
     * slots, spinlocks, the SMP scheduler and affinity calls), so a problem
     * that goes away with it lies in what several CPUs do at once.
     *
     * - It is not the same as restricting the process to one Linux CPU
     *   (taskset -c 0): then the IPI port starts, no secondary has a CPU of
     *   its own, and the kernel goes through the fallback to one online CPU.
     * - It is not the ordinary (UP) hosted build either: that one has no
     *   __AROSEXEC_SMP__ code at all, and its bootstrap is used the same way.
     */
    const char *smp = getenv("AROS_HOSTED_SMP");
    if (smp && strcmp(smp, "0") == 0)
        return 0;
    if (!atomic_is_lock_free(&guest_cpus))
        return -1;
    struct HostCpuAffinity affinity;
    if (!host_cpu_affinity(&affinity))
    {
        fputs("[SMP] cannot determine Linux CPU affinity\n", stderr);
        return -1;
    }
    eligible_cpus = affinity.count;
    D(fprintf(stderr, "[SMP] available host logical CPUs=%u\n", eligible_cpus));
    senders = map_zeroed(eligible_cpus * sizeof(*senders));
    workers = map_zeroed(eligible_cpus * sizeof(*workers));
    int mapped = senders && workers && host_cpu_at(&affinity, 0, &boot_host_cpu);
    for (unsigned int cpu = 0; mapped && cpu < eligible_cpus; cpu++)
    {
        atomic_init(&senders[cpu], SMP_CLOSED);
        workers[cpu].number = cpu;
        mapped = host_cpu_at(&affinity, cpu, &workers[cpu].host_cpu);
    }
    host_cpu_affinity_release(&affinity);

    /* Keep the ordinary bootstrap independent of optional host thread symbols. */
    host_join = dlsym(RTLD_DEFAULT, "thrd_join");
    host_mask = dlsym(RTLD_DEFAULT, "pthread_sigmask");
    boot_errno = &errno;
    if (!mapped || !host_join || !host_mask || atexit(smp_shutdown) != 0)
        return -1;
    if (!install_ipi_signal())
        return -1;

    boot_cpu.host_errno = &errno;
    boot_gs_active = install_cpu(&boot_cpu, &boot_gs);
    if (!boot_gs_active)
    {
        restore_ipi_signal();
        return -1;
    }

    ipi_drain = drain;
    ipi_return = on_return;
    unsigned int count = 1;
    while (count < eligible_cpus && start_worker(&workers[count]))
        count++;
    if (count < eligible_cpus)
        fprintf(stderr, "[SMP] guest CPU %u not started; %u of %u available host logical CPUs in use\n",
                count, count, eligible_cpus);
    atomic_store_explicit(&guest_cpus, count, memory_order_release);
    {
        sigset_t wake_mask;
        boot_cpu.alternate = boot_stack.stack;
        if (!boot_cpu.alternate.ss_sp)
            return -1;
        sigemptyset(&wake_mask);
        sigaddset(&wake_mask, ipi_signal);
        ipi_participant = 1;
        if (host_mask(SIG_UNBLOCK, &wake_mask, NULL) != 0)
            return -1;
    }

    for (unsigned int cpu = 0; cpu < count; cpu++)
        atomic_store_explicit(&senders[cpu], 0, memory_order_release);
    return 1;
}

/* A thread with its IPI blocked cannot take the calls queued for it */
static int smp_ipi_masked(void)
{
    sigset_t current;
    return ipi_signal && host_mask(SIG_BLOCK, NULL, &current) == 0 &&
        sigismember(&current, ipi_signal) == 1;
}

static void smp_on_exit(void (*deactivate)(void))
{
    deactivate_boot_cpu = deactivate;
}

static int *smp_context_errno(void)
{
    return local_cpu()->host_errno;
}

static struct HostedExecState *smp_exec_state(void)
{
    struct SMPCPU *cpu = local_cpu();
    return cpu->number == 0 ? NULL : &cpu->exec;
}

const struct HostedIPI Host_SMPInterface =
{
    .cpu = smp_cpu,
    .acquire = smp_acquire,
    .release = smp_release,
    .wake = smp_wake,
    .disable = smp_disable,
    .restore = smp_restore,
    .supervisor = smp_supervisor,
    .on_exit = smp_on_exit,
    .context_errno = smp_context_errno,
    .exec_state = smp_exec_state,
    .cpu_count = smp_cpu_count,
    .install_boot_stack = install_boot_stack,
    .start_with_return = smp_start_with_return,
    .arm_quantum = smp_arm_quantum,
    .disarm_quantum = smp_disarm_quantum,
    .start_online = smp_start_online,
    .wait_online = smp_wait_online,
    .ipi_masked = smp_ipi_masked,
    .stop_online = smp_stop_online,
};
#endif
