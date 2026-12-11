/*
    Copyright (c) 2026, The AROS Development Team. All rights reserved.

    Desc: CacheClearE() for the machine-mode RISC-V platforms.

    Replaces arch/riscv-all/exec/cachecleare.c, the placeholder that only
    orders memory. Adapted from riscv64-sbi's CacheClearE_SBI
    (arch/riscv64-sbi/exec/cpu_init.c): the same flags reach
    instruction fetch, but through a local fence.i instead of the SBI
    remote fence. There is no SEE to ask in M-mode, and one hart, so the
    local fence is all of it.

    Settled at build time rather than probed: misa has no bit for
    Zifencei, and each M-mode image is built for one machine, and the
    machines that take this file have it.
*/

#include <exec/types.h>
#include <exec/execbase.h>
#include <aros/libcall.h>
#include <proto/exec.h>
#include <asm/cpu.h>

/* See rom/exec/cachecleare.c for the documentation */

AROS_LH3(void, CacheClearE,
    AROS_LHA(APTR,  address, A0),
    AROS_LHA(IPTR,  length,  D0),
    AROS_LHA(ULONG, caches,  D1),
    struct ExecBase *, SysBase, 107, Exec)
{
    AROS_LIBFUNC_INIT

    __asm__ __volatile__ ("fence rw, rw" ::: "memory");

    if (caches & (CACRF_ClearI | CACRF_ClearD | CACRF_InvalidateD))
        fence_i();

    AROS_LIBFUNC_EXIT
} /* CacheClearE */
