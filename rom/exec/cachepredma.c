/*
    Copyright (C) 1995-2010, The AROS Development Team. All rights reserved.

    Desc: CachePreDMA() - Do what is necessary for DMA.
*/

#define DEBUG 0

#include <aros/debug.h>
#include <exec/types.h>
#include <aros/libcall.h>

/*****************************************************************************

    NAME */
#include <proto/exec.h>

        AROS_NTLH3(APTR, CachePreDMA,

/*  SYNOPSIS */
        AROS_LHA(APTR,    address, A0),
        AROS_LHA(ULONG *, length,  A1),
        AROS_LHA(ULONG,   flags,  D0),

/*  LOCATION */
        struct ExecBase *, SysBase, 127, Exec)

/*  FUNCTION
        Do everything necessary to make CPU caches aware that a DMA
        will happen. Virtual memory systems will make it possible
        that your memory is not at one block and not at the address
        you thought. This function gives you all the information
        you need to split the DMA request up and to convert virtual
        to physical addresses.

    INPUTS
        address - Virtual address of memory affected by the DMA
        *length - Number of bytes affected
        flags   - DMA_Continue    - This is a call to continue a
                                    request that was broken up.
                  DMA_ReadFromRAM - Indicate that the DMA goes from
                                    RAM to the device. Set this bit
                                    in both calls.

    RESULT
        The physical address in memory.
        *length contains the number of contiguous bytes in physical
        memory. On ESP32-P4, *length is the contiguous prefix actually
        prepared for DMA. A return of NULL and a length of zero means that
        no transfer can start at this address.

    NOTES
        DMA must follow a call to CachePreDMA() and must be followed
        by a call to CachePostDMA().

        On ESP32-P4, transfers that write to RAM require exclusive
        ownership of whole cache lines: 64-byte alignment and granularity
        in SRAM, and 128-byte alignment and granularity in PSRAM. Keep the
        CPU off those lines until CachePostDMA() has finished. Use only
        the returned length, including on DMA_Continue. If no bytes can
        be prepared, stop the transfer or use a suitably aligned buffer.
        Pass the full prepared extent to CachePostDMA(), even if the device
        wrote fewer bytes.

    EXAMPLE

    BUGS

    SEE ALSO
        CachePostDMA()

    INTERNALS
        This function should be replaced by a function in $(KERNEL).

******************************************************************************/
{
    AROS_LIBFUNC_INIT

    /*
     * Due to the strong cache coherency of x86 systems this function
     * is actually not needed. CPU snoops the address lines and
     * invalidate all cache which is out-of-date. It is valid for both
     * D and I caches). Even a BM-DMA transfer are perfectly safe here.
     */
    return address;

    AROS_LIBFUNC_EXIT
} /* CachePreDMA() */
