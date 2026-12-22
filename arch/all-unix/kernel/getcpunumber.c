/*
    Copyright (C) 1995-2020, The AROS Development Team. All rights reserved.

    Desc:
*/

#include <aros/kernel.h>
#include <aros/libcall.h>

#include <kernel_base.h>

/*****************************************************************************

    NAME */
#include <proto/kernel.h>

        AROS_LH0(uint32_t, KrnGetCPUNumber,

/*  SYNOPSIS */

/*  LOCATION */
        struct KernelBase *, KernelBase, 41, Kernel)

/*  FUNCTION
        Return number of the caller CPU

    INPUTS
        None

    RESULT
        Number of the CPU on which the function is called: a logical
        number from 0 to KrnGetCPUCount() - 1, the boot CPU being 0. CPU
        masks and KrnGetCPUAttr() are indexed by it; the hardware id
        behind it is KrnGetCPUAttr(KATTR_CPUHardwareID, n).

    NOTES

    EXAMPLE

    BUGS

    SEE ALSO

    INTERNALS

******************************************************************************/
{
    AROS_LIBFUNC_INIT

    /* The actual implementation is entirely architecture-specific */
#if defined(AROS_LINUX_HOSTED_IPI) && defined(__AROSEXEC_SMP__)
    extern ULONG core_HostedOnlineCPUNumber(void);
    return core_HostedOnlineCPUNumber();
#else
    return 0;
#endif

    AROS_LIBFUNC_EXIT
}
