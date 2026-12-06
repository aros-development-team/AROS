/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    Desc: ScanStackToken() - the minimum stack a loaded program asks for.
*/

#include <proto/exec.h>
#include <dos/bptr.h>
#include "dos_intern.h"

/*****************************************************************************

    NAME */
#include <proto/dos.h>

        AROS_LH2(LONG, ScanStackToken,

/*  SYNOPSIS */
        AROS_LHA(BPTR, segment,      D1),
        AROS_LHA(LONG, defaultstack, D2),

/*  LOCATION */
        struct DosLibrary *, DOSBase, 193, Dos)

/*  FUNCTION
        Scans the segments of a loaded program for the stack cookie: the
        characters "$STACK:", any number of blanks, and a decimal number,
        the minimum stack size in bytes the program needs. Returns the
        larger of that number and defaultstack, or defaultstack when there
        is no cookie. The cookie never lowers the stack.

    INPUTS
        segment      - a segment list, as returned by LoadSeg()
        defaultstack - the stack size that would be used otherwise

    RESULT
        The stack size to use, in bytes.

    NOTES
        AmigaOS 3.2 (dos.library V47) function, at the same library vector
        offset (-1158). The Shell and CreateNewProc() (Workbench starts,
        Run, handlers) use it, as AmigaOS 3.2's Shell, Workbench and
        GetDeviceProc() do.

        Segments that do not own their memory (stored size 0: ROM
        commands, hunks carved out of an arena) are not scanned. A
        segment whose stored size cannot be one ends the scan.

    EXAMPLE
        const char stack[] = "$STACK: 65536";

    SEE ALSO
        LoadSeg(), RunCommand(), CreateNewProc()

*****************************************************************************/
{
    AROS_LIBFUNC_INIT

    LONG best = defaultstack;
    BPTR seg;
    int segs = 0;

    for (seg = segment; seg && segs < 4096; seg = AROS_SEG_NEXT(seg), segs++)
    {
        const UBYTE *p = (const UBYTE *)AROS_SEG_DATA(seg);
        ULONG n = AROS_SEG_DATALEN(seg), i;

        if (AROS_SEG_SIZE(seg) > 0x4000000)
            break;

        for (i = 0; i + 7 <= n; i++)
        {
            if (p[i] == '$' && p[i + 1] == 'S' && p[i + 2] == 'T' && p[i + 3] == 'A' &&
                p[i + 4] == 'C' && p[i + 5] == 'K' && p[i + 6] == ':')
            {
                ULONG j = i + 7, val = 0;
                int digits = 0;

                while (j < n && p[j] == ' ')
                    j++;
                while (j < n && p[j] >= '0' && p[j] <= '9' && digits < 10)
                {
                    val = val * 10 + (p[j] - '0');
                    j++;
                    digits++;
                }
                if (digits && (LONG)val > best)
                    best = (LONG)val;
            }
        }
    }
    return best;

    AROS_LIBFUNC_EXIT
} /* ScanStackToken */
