#ifndef ASM_TLS_H
#define ASM_TLS_H

#include <aros/config.h>

/*
 * Per-core load for KrnGetSystemAttr(KATTR_CPULoad + cpu): the inverse of
 * the idle task's share of the window. Its busy time is already in
 * iet_private2, so only the previous sample is kept here. A core writes
 * its own entry, from its tick; cpl_LastLoad is what other cores read.
 */
struct aarch64_CPULoadData
{
    UQUAD       cpl_LastIdle;       /* idle busy time at the last sample */
    UQUAD       cpl_LastStamp;      /* when that sample was taken (us)   */
    ULONG       cpl_LastLoad;       /* the load that sample produced     */
};

/*
 * A source that is never acknowledged is re-presented as a fresh exception
 * rather than looping inside one dispatch, so its run is tracked across
 * calls, on the core that takes the interrupt. No source is recorded as
 * INTID 0: that is an SGI, which is never counted.
 */
struct irq_storm
{
    ULONG       last;
    ULONG       repeats;
    UQUAD       since;
};

/* One for each CPU, in aarch64_TLS[]. Aligned so no two share a cache line. */
typedef struct tls
{
    struct ExecBase     *SysBase;
    void *              *KernelBase;    /* Base of kernel.resource */
    struct Task         *ThisTask;      /* Currently running task on this core */
    ULONG               ScheduleFlags;
    BYTE                IDNestCnt;
    BYTE                TDNestCnt;
    UWORD               Quantum;
    UWORD               Elapsed;
    ULONG               CPUNumber;      /* Logical id, set by the boot CPU;
                                         * MPIDR_EL1 is unreliable on Pi 3 */
    UQUAD               CPUHwID;        /* MPIDR_EL1 affinity fields (KATTR_CPUHardwareID) */
    struct Task         *IdleTask;      /* filled in by exec as it creates it */
    struct aarch64_CPULoadData CPULoad;
    struct irq_storm    IRQStorm;
    IPTR                SPCeiling;      /* see krnCheckExcStack() */
} __attribute__((aligned(64))) tls_t;

#define TLSSF_Quantum   (1 << 0)
#define TLSSF_Switch    (1 << 1)
#define TLSSF_Dispatch  (1 << 2)
#define TLSSF_Park      (1 << 3)        /* Wait() asks the next switch to park the task */
#define TLSSF_Evict     (1 << 4)        /* the task this CPU ran last was evicted and may be freed */

#define TLS_OFFSET(name) ((char *)&(((tls_t *)0)->name)-(char *)0)

/* AArch64: Use TPIDR_EL1 system register for TLS pointer */

#define TLS_PTR_GET() \
    ({ \
        tls_t *__tls; \
        asm volatile("mrs %0, tpidr_el1":"=r"(__tls)); \
        __tls;  \
    })

#if defined(__AROSEXEC_SMP__)
/* Masked: a task moved to another CPU between the two reads would get the
 * field of the CPU it left. */
#define TLS_GET(name) \
    ({ \
        tls_t *__tls; \
        unsigned long __daif; \
        asm volatile("mrs %0, daif\n\tmsr daifset, #3\n\tmrs %1, tpidr_el1" \
                     : "=&r"(__daif), "=r"(__tls) : : "memory"); \
        typeof(__tls -> name) __ret = (__tls -> name); \
        asm volatile("msr daif, %0" : : "r"(__daif) : "memory"); \
        __ret;  \
    })
#else
#define TLS_GET(name) \
    ({ \
        tls_t *__tls; \
        asm volatile("mrs %0, tpidr_el1":"=r"(__tls)); \
        typeof(__tls -> name) __ret = (__tls -> name); \
        __ret;  \
    })
#endif

#define TLS_SET(name, val) \
    do { \
        tls_t *__tls; \
        asm volatile("mrs %0, tpidr_el1":"=r"(__tls)); \
        (__tls -> name) = val; \
    } while(0);

#endif
