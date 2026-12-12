/*
    Copyright (c) 2026, The AROS Development Team. All rights reserved.

    Desc: CacheClearU() for the machine-mode RISC-V platforms.

    Replaces arch/riscv-all/exec/cacheclearu.c; see cachecleare.c here
    for why a local fence.i is enough.
*/

#include <exec/types.h>
#include <exec/execbase.h>
#include <aros/libcall.h>
#include <proto/exec.h>
#include <asm/cpu.h>

/* See rom/exec/cacheclearu.c for the documentation */

AROS_LH0(void, CacheClearU,
    struct ExecBase *, SysBase, 106, Exec)
{
    AROS_LIBFUNC_INIT

    __asm__ __volatile__ ("fence rw, rw" ::: "memory");
    fence_i();

    AROS_LIBFUNC_EXIT
} /* CacheClearU */
