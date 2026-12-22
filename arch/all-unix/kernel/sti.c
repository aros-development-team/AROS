/*
    Copyright (C) 1995-2021, The AROS Development Team. All rights reserved.
*/

#include <aros/libcall.h>

#include "kernel_base.h"
#include "kernel_intern.h"
#include "kernel_unix.h"

#include <signal.h>

AROS_LH0(void, KrnSti,
          struct KernelBase *, KernelBase, 10, Kernel)
{
    AROS_LIBFUNC_INIT

    if (!SUPERVISOR_COUNT(KernelBase))
    {
        if (KernelBase->kb_PlatformData->iface)
        {
            struct PlatformData *pd = KernelBase->kb_PlatformData;
#if defined(AROS_LINUX_HOSTED_IPI) && defined(__AROSEXEC_SMP__)
            sigset_t mask = pd->sig_int_mask;
            core_HostedDeviceSignals(pd, &mask, FALSE);
            pd->iface->KRN_SIGMASK(SIG_UNBLOCK, &mask, NULL);
#else
            pd->iface->KRN_SIGMASK(SIG_UNBLOCK, &pd->sig_int_mask, NULL);
#endif
            AROS_HOST_BARRIER
        }
    }

    AROS_LIBFUNC_EXIT
}
