/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    Desc: aarch64-native KrnAllocCPUMask - allocate a CPU affinity bitmap.
*/

#include <proto/exec.h>

#include <aros/kernel.h>
#include <aros/libcall.h>

#include <kernel_base.h>

#include "kernel_cpumask.h"

AROS_LH0(void *, KrnAllocCPUMask,
        struct KernelBase *, KernelBase, 42, Kernel)
{
    AROS_LIBFUNC_INIT

    return AllocMem(krnCPUMaskSize(), MEMF_CLEAR | MEMF_PUBLIC);

    AROS_LIBFUNC_EXIT
}
