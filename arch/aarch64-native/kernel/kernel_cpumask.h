#ifndef KERNEL_CPUMASK_H_
#define KERNEL_CPUMASK_H_
/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    Desc: The layout of a CPU mask, private to the kernel. Everything else
          goes through the Krn*CPUMask() calls.
*/

#include <inttypes.h>
#include <exec/tasks.h>

#include "kernel_cpu.h"

/* CPUs in the device tree, running or not. Set before the first mask is
 * made and fixed from then on: a mask is freed by the size it was made. */
extern uint32_t aarch64_CPUCount;

static inline uint32_t krnCPUMaskWords(void)
{
    return (aarch64_CPUCount + 31) / 32;
}

static inline uint32_t krnCPUMaskSize(void)
{
    return krnCPUMaskWords() * sizeof(uint32_t);
}

static inline void krnCPUMaskSet(void *mask, uint32_t id)
{
    ((uint32_t *)mask)[id >> 5] |= 1U << (id & 31);
}

static inline void krnCPUMaskUnset(void *mask, uint32_t id)
{
    ((uint32_t *)mask)[id >> 5] &= ~(1U << (id & 31));
}

static inline BOOL krnCPUInMask(uint32_t id, const void *mask)
{
    /* A NULL mask is invalid and selects no CPU (exec never stores one). */
    if (!mask)
        return FALSE;

    /* These two are sentinels, not buffer pointers. */
    if ((IPTR)mask == TASKAFFINITY_ANY)
        return TRUE;
    if ((IPTR)mask == TASKAFFINITY_ALL_BUT_SELF)
        return (id != GetCPUNumber());

    return (((const uint32_t *)mask)[id >> 5] & (1U << (id & 31))) ? TRUE : FALSE;
}

#endif /* KERNEL_CPUMASK_H_ */
