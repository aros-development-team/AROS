/*
    Copyright (c) 2026, The AROS Development Team. All rights reserved.

    Desc: KrnMayGetChar() for the virt-riscv target, from the UART.
*/

#include <aros/kernel.h>
#include <aros/libcall.h>

#include <kernel_base.h>

#include "kernel_intern.h"

#include <proto/kernel.h>

/* See rom/kernel/maygetchar.c for documentation */

AROS_LH0(int, KrnMayGetChar,
         struct KernelBase *, KernelBase, 26, Kernel)
{
    AROS_LIBFUNC_INIT

    return krnUartGetC();

    AROS_LIBFUNC_EXIT
}
