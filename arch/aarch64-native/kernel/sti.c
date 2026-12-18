/*
    Copyright (C) 2013-2026, The AROS Development Team. All rights reserved.
*/

#include <aros/kernel.h>

#include <kernel_base.h>

#include <proto/kernel.h>

/* See rom/kernel/sti.c for documentation */

AROS_LH0I(void, KrnSti,
    struct KernelBase *, KernelBase, 10, Kernel)
{
    AROS_LIBFUNC_INIT

    /* Tasks run at EL1t, so they can open IRQ and FIQ themselves, as
     * handlers at EL1h do. A system call would cost a full exception. */
    asm volatile("msr daifclr, #3" ::: "memory");

    AROS_LIBFUNC_EXIT
}
