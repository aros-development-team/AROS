/*
    Copyright (C) 2017-2026, The AROS Development Team. All rights reserved.
*/

#include <aros/kernel.h>
#include <aros/libcall.h>

#include "kernel_base.h"
#include "kernel_intern.h"
#include <kernel_syscall.h>

#ifdef AROS_LINUX_HOSTED_IPI
BOOL core_HostedScheduleCPUs(void *mask, struct KernelBase *KernelBase);
void core_HostedRescheduleSelf(struct KernelBase *KernelBase);
#endif

/*
 * Exec SMP asks CPUs to reschedule through this call, including the
 * calling CPU (SetTaskPri(), RemTask(), NewAddTask(), Cause(),
 * SetTaskAffinity()). Native SMP sends each CPU in the mask, itself too,
 * a reschedule IPI: an interrupt, which waits for Disable() to end and
 * does not switch tasks inside Forbid(). Hosted SMP keeps that contract:
 * the other CPUs get a directed IPI and the calling CPU gets a pending
 * switch that Permit(), Enable() or the interrupt exit act on.
 */
AROS_LH1(void, KrnScheduleCPU,
         AROS_LHA(void *, cpu_mask, A0),
         struct KernelBase *, KernelBase, 47, Kernel)
{
    AROS_LIBFUNC_INIT

#ifdef AROS_LINUX_HOSTED_IPI
    if (core_HostedScheduleCPUs(cpu_mask, KernelBase))
        core_HostedRescheduleSelf(KernelBase);
#else
    (void)cpu_mask;
    krnSysCall(SC_SCHEDULE);
#endif

    AROS_LIBFUNC_EXIT
}
