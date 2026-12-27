/*
    Copyright (C) 1995-2011, The AROS Development Team. All rights reserved.

    Desc: CacheClearE() - Clear the caches with extended control.
*/

#include <aros/debug.h>
#include <exec/types.h>
#include <exec/execbase.h>
#include <aros/libcall.h>

/*****************************************************************************

    NAME */
#include <proto/exec.h>

        AROS_LH3(void, CacheClearE,

/*  SYNOPSIS */
        AROS_LHA(APTR, address, A0),
        AROS_LHA(IPTR, length, D0),
        AROS_LHA(ULONG, caches, D1),

/*  LOCATION */
        struct ExecBase *, SysBase, 107, Exec)

/*  FUNCTION
        Flush the contents of the CPU instruction or data caches. If some
        of the cache contains dirty data, push it to memory first.

        For most systems DMA will not effect processor caches. If *any*
        external (non-processor) event changes system memory, you MUST
        clear the cache. For example:

            DMA
            Code relocation to run at a different address
            Building jump tables
            Loading code from disk

    INPUTS
        address -   Address to start the operation. This address may be
                    rounded DOWN due to hardware granularity.
        length  -   Length of the memory to flush. This will be rounded
                    up, of $FFFFFFFF to indicate that all addresses
                    should be cleared.
        caches  -   Bit flags to indicate which caches should be cleared

                        CACRF_ClearI    -   Clear the instruction cache
                        CACRF_ClearD    -   Clear the data cache

                    On ESP32-P4, CACRF_InvalidateD discards cached data
                    for a finite range of exclusively owned cache lines.
                    With CACRF_ClearD, it writes back before invalidating.
                    Use 64-byte alignment and granularity in SRAM and
                    128-byte alignment and granularity in PSRAM. When
                    invalidation is refused, any requested instruction
                    clear or data writeback still runs. Out-of-range
                    finite clears are refused. Each class of failure is
                    reported once per boot through the platform console.

                    Other bits are reserved.

    RESULT
        The caches will be flushed.

    NOTES
        It is possible that on some systems the entire cache will be
        even if this was not the specific request.

    EXAMPLE

    BUGS

    SEE ALSO
        CacheClearU(), CacheControl()

    INTERNALS
        This is a rather CPU dependant function. You should replace it
        in your $(KERNEL).

******************************************************************************/
{
    AROS_LIBFUNC_INIT

    /* This function is entirely architecture-specific. Replace when needed. */

    AROS_LIBFUNC_EXIT
} /* CacheClearE */

