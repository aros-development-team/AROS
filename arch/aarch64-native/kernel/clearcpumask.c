/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    Desc: aarch64-native KrnClearCPUMask - zero the CPU affinity bitmap.
*/

#include <exec/tasks.h>

#include <aros/kernel.h>
#include <aros/libcall.h>

#include <kernel_base.h>

#include "kernel_cpumask.h"

AROS_LH1(void, KrnClearCPUMask,
        AROS_LHA(void *, mask, A0),
        struct KernelBase *, KernelBase, 44, Kernel)
{
    AROS_LIBFUNC_INIT

    uint32_t i;

    if (mask && (IPTR)mask != TASKAFFINITY_ANY)
    {
        for (i = 0; i < krnCPUMaskWords(); i++)
            ((uint32_t *)mask)[i] = 0;
    }

    AROS_LIBFUNC_EXIT
}
