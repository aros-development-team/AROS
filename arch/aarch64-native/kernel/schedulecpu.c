/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    Desc: aarch64-native KrnScheduleCPU - send IPI_SCHEDULE to a CPU mask.
*/

#include <exec/tasks.h>

#include <aros/kernel.h>
#include <aros/libcall.h>

#include "kernel_base.h"
#include "kernel_cpu.h"
#include "kernel_ipi.h"

AROS_LH1(void, KrnScheduleCPU,
        AROS_LHA(void *, cpu_mask, A0),
        struct KernelBase *, KernelBase, 47, Kernel)
{
    AROS_LIBFUNC_INIT

#if defined(__AROSEXEC_SMP__)
    if (cpu_mask && __arm_arosintern.ARMI_SendIPI)
    {
        /* A core that has the request pending already is not interrupted again */
        core_SendIPI(IPI_SCHEDULE, cpu_mask);
    }
#else
    (void)cpu_mask;
#endif

    AROS_LIBFUNC_EXIT
}
