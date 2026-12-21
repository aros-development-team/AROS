#ifndef ASM_TLS_H
#define ASM_TLS_H

#include <aros/config.h>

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
    ULONG               CPUNumber;      /* Logical CPU id, set by boot CPU. The
                                         * BCM2836 MPIDR/VMPIDR view is unreliable
                                         * across cores on some Pi 3 armstubs, so
                                         * GetCPUNumber() reads this instead. */
} tls_t;

#define TLSSF_Quantum   (1 << 0)
#define TLSSF_Switch    (1 << 1)
#define TLSSF_Dispatch  (1 << 2)
#define TLSSF_Park      (1 << 3)        /* Wait() asks the next switch to park the task */
#define TLSSF_Evict     (1 << 4)        /* the task this CPU ran last was evicted and may be freed */

#define TLS_OFFSET(name) ((char *)&(((tls_t *)0)->name)-(char *)0)

////

#define TLS_PTR_GET() \
    ({ \
        tls_t *__tls; \
        asm volatile("mrc p15, 0, %0, c13, c0, 3":"=r"(__tls)); \
        __tls;  \
    })

#if defined(__AROSEXEC_SMP__)
/* Tasks run in USER mode and cannot mask interrupts. The word holding the
 * field is read exclusively, with the TLS pointer read again in between:
 * strex fails if an exception (a migration) came in, as the vectors clear
 * the monitor, and a changed pointer means the read was another CPU's. */
#define TLS_GET(name) \
    ({ \
        tls_t *__tls, *__now; \
        ULONG __w, __a, __fail; \
        _Static_assert((__builtin_offsetof(tls_t, name) & 3) + sizeof(__tls -> name) <= 4, \
                       "TLS_GET: " #name " must fit in one aligned word"); \
        asm volatile( \
            "1: mrc     p15, 0, %0, c13, c0, 3\n\t" \
            "   add     %3, %0, %5\n\t" \
            "   ldrex   %2, [%3]\n\t" \
            "   mrc     p15, 0, %1, c13, c0, 3\n\t" \
            "   strex   %4, %2, [%3]\n\t" \
            "   cmp     %4, #0\n\t" \
            "   cmpeq   %1, %0\n\t" \
            "   bne     1b" \
            : "=&r"(__tls), "=&r"(__now), "=&r"(__w), "=&r"(__a), "=&r"(__fail) \
            : "I"(TLS_OFFSET(name) & ~3) : "memory", "cc"); \
        typeof(__tls -> name) __ret; \
        __builtin_memcpy(&__ret, (char *)&__w + (TLS_OFFSET(name) & 3), sizeof(__ret)); \
        __ret;  \
    })
#else
#define TLS_GET(name) \
    ({ \
        tls_t *__tls; \
        asm volatile("mrc p15, 0, %0, c13, c0, 3":"=r"(__tls)); \
        typeof(__tls -> name) __ret = (__tls -> name); \
        __ret;  \
    })
#endif

#define TLS_SET(name, val) \
    do { \
        tls_t *__tls; \
        asm volatile("mrc p15, 0, %0, c13, c0, 3":"=r"(__tls)); \
        (__tls -> name) = val; \
    } while(0);

#endif
