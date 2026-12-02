/*
    Copyright (C) 2025-2026, The AROS Development Team. All rights reserved.

    POSIX.1-2008 function strtof_l().
*/

#include <stdlib.h>

#include "__strtofp_l.h"

/*****************************************************************************

    NAME */
#include <stdlib.h>

        float strtof_l(

/*  SYNOPSIS */
        const char * restrict nptr,
        char ** restrict endptr,
        locale_t loc)

/*  FUNCTION
        As strtof(), with the decimal point of the LC_NUMERIC category of
        loc instead of the current locale's.

    INPUTS
        nptr   - the string
        endptr - where to store a pointer to the first character not
                 converted, or NULL
        loc    - a locale from newlocale(), or LC_GLOBAL_LOCALE

    RESULT
        As strtof().

    NOTES

    EXAMPLE

    BUGS
        When the decimal point of loc differs from the current locale's,
        only the first 511 characters of nptr are examined.

    SEE ALSO
        strtof(), newlocale()

    INTERNALS

******************************************************************************/
{
    char buf[__POSIXC_FPBUFSIZE];
    const char *s = __posixc_fpbuf(nptr, loc, buf, sizeof(buf));
    char *end;
    float v = strtof(s, &end);

    if(endptr)
        *endptr = (char *)nptr + (end - s);
    return v;
}
