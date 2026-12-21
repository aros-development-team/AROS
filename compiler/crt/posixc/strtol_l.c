/*
    Copyright (C) 2025-2026, The AROS Development Team. All rights reserved.

    POSIX.1-2008 function strtol_l().
*/

#include <stdlib.h>
#include <locale.h>

/*****************************************************************************

    NAME */
#include <stdlib.h>

        long strtol_l(

/*  SYNOPSIS */
        const char * restrict nptr,
        char ** restrict endptr,
        int base,
        locale_t loc)

/*  FUNCTION
        As strtol(). Integer conversion does not depend on the locale (it
        uses neither the decimal point nor digit grouping), so loc has no
        effect.

    INPUTS
        nptr   - the string
        endptr - where to store a pointer to the first character not
                 converted, or NULL
        base   - the base, 0 or 2-36
        loc    - a locale from newlocale(), or LC_GLOBAL_LOCALE

    RESULT
        As strtol().

    NOTES

    EXAMPLE

    BUGS

    SEE ALSO
        strtol(), newlocale()

    INTERNALS

******************************************************************************/
{
    (void)loc;
    return strtol(nptr, endptr, base);
}
