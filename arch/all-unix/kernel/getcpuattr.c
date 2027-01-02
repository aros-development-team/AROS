/*
    Copyright (C) 2027, The AROS Development Team. All rights reserved.

    Desc: KrnGetCPUAttr() for UNIX-hosted AROS
*/

#include <aros/kernel.h>
#include <aros/libcall.h>

#include "kernel_base.h"
#include "kernel_intern.h"

#include <proto/kernel.h>

/* See rom/kernel/getcpuattr.c for documentation */

AROS_LH2(intptr_t, KrnGetCPUAttr,
        AROS_LHA(uint32_t, id, D0),
        AROS_LHA(uint32_t, cpu, D1),
        struct KernelBase *, KernelBase, 71, Kernel)
{
    AROS_LIBFUNC_INIT

    /* AROS runs on one host thread */
    if (cpu == 0 && id == KATTR_CPULoad)
        return KernelBase->kb_PlatformData->load;

    return -1;

    AROS_LIBFUNC_EXIT
}
