/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    Desc: KrnGetCPUAttr() - AArch64.

    The documented per-CPU form of the attributes. The older form of the
    load, KrnGetSystemAttr(KATTR_CPULoad + n), stays for compatibility and
    reaches only the first 32; each core works its own out from its tick.
*/

#include <aros/kernel.h>
#include <aros/libcall.h>

#include <kernel_base.h>

#include "kernel_intern.h"
#include "kernel_cpu.h"
#include "kernel_cpumask.h"

#include <proto/kernel.h>

/* See rom/kernel/getcpuattr.c for documentation */

AROS_LH2(intptr_t, KrnGetCPUAttr,
         AROS_LHA(uint32_t, id, D0),
         AROS_LHA(uint32_t, cpu, D1),
         struct KernelBase *, KernelBase, 71, Kernel)
{
    AROS_LIBFUNC_INIT

    /* Any running CPU, also one above a hole in the numbering */
    if ((cpu >= aarch64_CPUCount) || !krnCPUInMask(cpu, __arm_arosintern.ARMI_AffinityMask))
        return -1;

    switch (id)
    {
    case KATTR_CPULoad:
#if defined(__AROSEXEC_SMP__)
        return krnCPULoad(cpu);
#else
        return KrnGetSystemAttr(KATTR_CPULoad);
#endif

    case KATTR_CPUHardwareID:
        return (intptr_t)aarch64_TLS[cpu].CPUHwID;
    }

    return -1;

    AROS_LIBFUNC_EXIT
}
