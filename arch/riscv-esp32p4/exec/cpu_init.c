/*
    Copyright (c) 2026, The AROS Development Team. All rights reserved.

    Desc: What this machine needs to make written bytes executable.

    RISC-V keeps instruction fetch and the data side apart on purpose, so
    a program just written stays data until something says otherwise.  What
    can say it differs per machine, which is why the shared riscv layer's
    CacheClearE() is a bare `fence rw, rw` that orders accesses and clears
    nothing, and why each platform is expected to replace it with whatever
    it actually has.  This port had not, and the omission was invisible
    until the first thing outside the ELF loader wrote code.

    That first thing was dos.library.  CreateSegList() builds a three
    instruction trampoline - auipc, lw, jr - through the data path and then
    jumps to it, calling CacheClearE() in between exactly as it should.
    With the generic version behind that call, the jump reached an address
    the instruction side had never re-fetched and the hart took an illegal
    instruction trap at the first word of a perfectly valid trampoline.

    On this SoC reconciling the two sides is three steps, not one, and
    kernel.resource already does all three in krnP4SyncCode(): write back
    the data caches so the bytes reach memory, invalidate both L1
    instruction caches so the fetch goes out again, and fence.i
    so the hart's own fetch pipeline is flushed.  exec and kernel.resource
    are linked into the same kickstart image, so this calls it directly.
*/

#include <aros/debug.h>

#include <exec/types.h>
#include <exec/execbase.h>
#include <aros/libcall.h>
#include <aros/symbolsets.h>
#include <proto/exec.h>

#include <defines/exec_LVO.h>

#include "hardware.h"
#include "kernel_intern.h"

AROS_LH3(void, CacheClearE_P4,
    AROS_LHA(APTR,  address, A0),
    AROS_LHA(IPTR,  length,  D0),
    AROS_LHA(ULONG, caches,  D1),
    struct ExecBase *, SysBase, 107, Exec)
{
    AROS_LIBFUNC_INIT

    p4_fence_rw();

    if (length && (caches & CACRF_InvalidateD))
    {
        unsigned long done = 0;

        /* Data invalidation requires a finite range of exclusively owned lines. */
        if (length != (IPTR)~0UL)
        {
            if (caches & CACRF_ClearD)
                done = krnP4CacheCleanInvalidateData(address, length);
            else
                done = krnP4CacheInvalidateData(address, length);
        }
        if (done != length)
        {
            krnP4PutStr("[Exec] esp32p4: data cache invalidation refused or failed\n");
            return;
        }
        caches &= ~CACRF_ClearD;
    }

    if (length && (caches & (CACRF_ClearI | CACRF_ClearD)) &&
        (length == (IPTR)~0UL || !krnP4SyncCode(address, length)) &&
        !krnP4CacheClearAll())
        krnP4PutStr("[Exec] esp32p4: cache clear failed\n");

    AROS_LIBFUNC_EXIT
}

AROS_LH0(void, CacheClearU_P4,
    struct ExecBase *, SysBase, 106, Exec)
{
    AROS_LIBFUNC_INIT

    if (!krnP4CacheClearAll())
        krnP4PutStr("[Exec] esp32p4: whole-cache clear failed\n");

    AROS_LIBFUNC_EXIT
}

/*
 * The P4 DMA masters are outside the CPU cache-coherence domain. The ROM
 * cache routines push or discard the relevant L1D/L2 range through the
 * kernel helpers, which serialize the shared maintenance unit across harts.
 */
AROS_LH3(APTR, CachePreDMA_P4,
    AROS_LHA(APTR,    address, A0),
    AROS_LHA(ULONG *, length,  A1),
    AROS_LHA(ULONG,   flags,   D0),
    struct ExecBase *, SysBase, 127, Exec)
{
    AROS_LIBFUNC_INIT

    if (!length)
        return NULL;

    if (flags & DMA_ReadFromRAM)
        *length = krnP4CacheWritebackData(address, *length);
    else
        *length = krnP4CacheSyncData(address, *length);

    /* RAM is identity mapped. Zero bytes means the driver must not start DMA. */
    return *length ? address : NULL;

    AROS_LIBFUNC_EXIT
}

AROS_LH3(void, CachePostDMA_P4,
    AROS_LHA(APTR,    address, A0),
    AROS_LHA(ULONG *, length,  A1),
    AROS_LHA(ULONG,   flags,   D0),
    struct ExecBase *, SysBase, 128, Exec)
{
    AROS_LIBFUNC_INIT

    /*
     * For device writes, invalidate only: a writeback after the transfer
     * could replace received data with a dirty CPU line. Pass the aligned
     * range accepted by CachePreDMA even if the device wrote fewer bytes.
     */
    if (length && *length && !(flags & (DMA_ReadFromRAM | DMA_NoModify)) &&
        krnP4CacheInvalidateData(address, *length) != *length)
        krnP4PutStr("[Exec] esp32p4: post-DMA cache invalidation refused or failed\n");

    AROS_LIBFUNC_EXIT
}

static int cpu_Init(struct ExecBase *SysBase)
{
    /*
     * The Guition image targets the ESP32-P4 v1.x memory layout. The ROM
     * cache entry points are fixed for this target and -march requires
     * zifencei.
     */
    SetFunction(&SysBase->LibNode, -LVOCacheClearE * LIB_VECTSIZE,
                AROS_SLIB_ENTRY(CacheClearE_P4, Exec, LVOCacheClearE));
    SetFunction(&SysBase->LibNode, -LVOCacheClearU * LIB_VECTSIZE,
                AROS_SLIB_ENTRY(CacheClearU_P4, Exec, LVOCacheClearU));
    SetFunction(&SysBase->LibNode, -LVOCachePreDMA * LIB_VECTSIZE,
                AROS_SLIB_ENTRY(CachePreDMA_P4, Exec, LVOCachePreDMA));
    SetFunction(&SysBase->LibNode, -LVOCachePostDMA * LIB_VECTSIZE,
                AROS_SLIB_ENTRY(CachePostDMA_P4, Exec, LVOCachePostDMA));

    D(bug("[Exec] esp32p4: instruction fetch reconciled through the ROM"
          " cache routines\n"));

    return TRUE;
}

ADD2INITLIB(cpu_Init, 0);
