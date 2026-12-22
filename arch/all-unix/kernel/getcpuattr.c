/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    Desc: KrnGetCPUAttr() for hosted ports
*/

#include <aros/kernel.h>
#include <aros/libcall.h>

#include <kernel_base.h>
#include <proto/kernel.h>

#include "kernel_intern.h"

/* See rom/kernel/getcpuattr.c for documentation */

AROS_LH2(intptr_t, KrnGetCPUAttr,
        AROS_LHA(uint32_t, id, D0),
        AROS_LHA(uint32_t, cpu, D1),
        struct KernelBase *, KernelBase, 71, Kernel)
{
    AROS_LIBFUNC_INIT

#if defined(AROS_LINUX_HOSTED_IPI) && defined(__AROSEXEC_SMP__)
    if (id == KATTR_CPULoad)
        return core_HostedCPULoad(cpu);
#endif

    return -1;

    AROS_LIBFUNC_EXIT
}
