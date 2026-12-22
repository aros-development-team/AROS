/*
    Copyright (C) 2017-2020, The AROS Development Team. All rights reserved.

    Desc:
*/

#include <aros/kernel.h>
#include <aros/libcall.h>

#include <kernel_base.h>
#ifdef AROS_LINUX_HOSTED_IPI
#include <kernel_cpumask.h>
#endif

/*****************************************************************************

    NAME */
#include <proto/kernel.h>

        AROS_LH1(void, KrnClearCPUMask,

/*  SYNOPSIS */
        AROS_LHA(void *, mask, A0),

/*  LOCATION */
        struct KernelBase *, KernelBase, 44, Kernel)

/*  FUNCTION
        Clear all CPU selections in an affinity mask.

    INPUTS
        mask - CPU affinity mask allocated by KrnAllocCPUMask().

    RESULT
        None.

    NOTES
        NULL and the TASKAFFINITY_* sentinels are ignored.

    EXAMPLE

    BUGS

    SEE ALSO
        KrnGetCPUNumber(), KrnAllocCPUMask(), KrnFreeCPUMask(),
        KrnGetCPUMask(), KrnCPUInMask()

    INTERNALS

******************************************************************************/
{
    AROS_LIBFUNC_INIT

#ifdef AROS_LINUX_HOSTED_IPI
    ULONG words = krnCPUMaskWords(core_HostedAffinityCapacity());
    if (krnCPUMaskIsStorage(mask))
        for (ULONG i = 0; i < words; i++)
            ((ULONG *)mask)[i] = 0;
#endif
    return;

    AROS_LIBFUNC_EXIT
}
