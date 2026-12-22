/*
    Copyright (C) 1995-2014, The AROS Development Team. All rights reserved.
*/

#include <aros/libcall.h>

#include "kernel_base.h"
#include "kernel_unix.h"
#ifdef AROS_LINUX_HOSTED_IPI
#include "kernel_globals.h"
#endif

AROS_LH0I(int, KrnIsSuper,
          struct KernelBase *, KernelBase, 13, Kernel)
{
    AROS_LIBFUNC_INIT

#ifdef AROS_LINUX_HOSTED_IPI
    /*
     * KrnSpinLock() calls this directly, without the base (spinlock.c),
     * also while the kernel starts up and allocates memory, before
     * KernelBase exists. That code is not a task: as on native ports,
     * where boot code runs in supervisor mode, it counts as supervisor,
     * so a lock taken then records no owner and changes no priority.
     */
    KernelBase = getKernelBase();
    if (!KernelBase)
        return 1;
#endif
    return SUPERVISOR_COUNT(KernelBase);

    AROS_LIBFUNC_EXIT
}
