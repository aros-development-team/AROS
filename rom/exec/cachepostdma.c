/*
    Copyright (C) 1995-2010, The AROS Development Team. All rights reserved.

    Desc: CachePostDMA() - Do what is necessary for DMA.
*/

#define DEBUG 0

#include <aros/debug.h>
#include <exec/types.h>
#include <exec/execbase.h>
#include <aros/libcall.h>

/*****************************************************************************

    NAME */
#include <proto/exec.h>

        AROS_NTLH3(void, CachePostDMA,

/*  SYNOPSIS */
        AROS_LHA(APTR,    address, A0),
        AROS_LHA(ULONG *, length,  A1),
        AROS_LHA(ULONG,   flags,  D0),

/*  LOCATION */
        struct ExecBase *, SysBase, 128, Exec)

/*  FUNCTION
        Do everything necessary to make CPU caches aware that a DMA has
        happened.

    INPUTS
        address - Virtual address of memory affected by the DMA
        *length - Number of bytes affected
        flags   - DMA_NoModify    - Indicate that the memory did not change.
                  DMA_ReadFromRAM - Indicate that the DMA goes from RAM
                                    to the device. Set this bit in
                                    both calls.

    RESULT

    NOTES
        DMA must follow a call to CachePreDMA() and must be followed
        by a call to CachePostDMA().

        On ESP32-P4, pass exactly the address and extent prepared by
        CachePreDMA() for this part of the transfer, even if the device
        wrote fewer bytes. An invalid range is reported through the
        platform console.

    EXAMPLE

    BUGS

    SEE ALSO
        CachePreDMA()

    INTERNALS

******************************************************************************/
{
    AROS_LIBFUNC_INIT

    /*
     * Due to the strong cache coherency of x86 systems this function
     * is actually not needed. CPU snoops the address lines and
     * invalidate all cache which is out-of-date. It is valid for both
     * D and I caches). Even a BM-DMA transfer are perfectly safe here.
     */

    AROS_LIBFUNC_EXIT
} /* CachePostDMA */

