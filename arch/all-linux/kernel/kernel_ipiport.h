#ifndef KERNEL_IPIPORT_H_
#define KERNEL_IPIPORT_H_
/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    Desc: What the Linux hosted SMP port supplies for its IPI calls
          (arch/all-unix/kernel/kernel_ipicall.c, the shared queue of
          rom/kernel/kernel_ipicall.c with target admission). See
          rom/kernel/kernel_ipicall.h for what each one must do.
*/

#ifdef AROS_LINUX_HOSTED_IPI
#define KRN_IPICALL
#define KRN_IPICALL_MAXCPUS     256

/* Request bits, both carried by the one IPI signal */
#define KRN_IPIF_CALL           (1 << 0)
#define KRN_IPIF_RESCHED        (1 << 1)

ULONG krnIPIPortThisCPU(void);
void krnIPIPortRaise(ULONG cpu, ULONG bits);
ULONG krnIPIPortIntrDisable(void);
void krnIPIPortIntrRestore(ULONG flags);
BOOL krnIPIPortCanServe(void);
void krnIPIPortServe(void);

/*
 * A hosted CPU can be closed (a secondary given up during bring-up, the
 * end of the run). A sender is admitted to a target CPU from before it
 * takes a queue entry until its request is queued and the CPU signalled;
 * closing a CPU waits for the senders already admitted.
 */
BOOL krnIPIPortAcquireTarget(ULONG cpu);
void krnIPIPortReleaseTarget(ULONG cpu);

/* krnIPICallInit() that says whether every queue could be set up */
BOOL core_HostedIPICallInit(ULONG cpus);

#define krnIPIPortPause()       asm volatile("pause")
#endif

#endif /* KERNEL_IPIPORT_H_ */
