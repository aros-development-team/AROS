#ifndef KERNEL_CPUMASK_H
#define KERNEL_CPUMASK_H

/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    CPU masks of the Linux hosted SMP port.
*/

#include <exec/types.h>
#include <exec/tasks.h>

/* CPU masks are arrays of 32-bit words. Callers own bounds and sentinels. */
static inline ULONG krnCPUMaskWords(ULONG cpus)
{
    return cpus / 32 + (cpus % 32 != 0);
}

static inline void krnCPUMaskSetBit(ULONG *mask, ULONG cpu)
{
    mask[cpu / 32] |= (ULONG)1 << (cpu % 32);
}

static inline BOOL krnCPUMaskTestBit(const ULONG *mask, ULONG cpu)
{
    return (mask[cpu / 32] & ((ULONG)1 << (cpu % 32))) != 0;
}

/* CPUs an affinity mask can name: the online CPUs, fixed at boot */
ULONG core_HostedAffinityCapacity(void);

static inline BOOL krnCPUMaskIsStorage(const void *mask)
{
    return mask && (IPTR)mask != TASKAFFINITY_ANY &&
           (IPTR)mask != TASKAFFINITY_ALL_BUT_SELF;
}

#endif
