/*
    Copyright (C) 2015-2026, The AROS Development Team. All rights reserved.
*/

#include <aros/kernel.h>
#include <aros/libcall.h>

#include "kernel_base.h"
#include "kernel_intern.h"
#include "kernel_cpumask.h"

AROS_LH0(cpuid_t, KrnGetCPUCount,
         struct KernelBase *, KernelBase, 40, Kernel)
{
    AROS_LIBFUNC_INIT

    const uint32_t *online = __arm_arosintern.ARMI_AffinityMask;
    cpuid_t count = 0;
    uint32_t bits, i;

    /* Population count of the cores that registered themselves. */
    for (i = 0; i < krnCPUMaskWords(); i++)
    {
        bits = online[i];
        bits = bits - ((bits >> 1) & 0x55555555);
        bits = (bits & 0x33333333) + ((bits >> 2) & 0x33333333);
        count += (((bits + (bits >> 4)) & 0x0F0F0F0F) * 0x01010101) >> 24;
    }

    return count;

    AROS_LIBFUNC_EXIT
}
