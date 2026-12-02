/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    POSIX.1-2008 function wctrans_l().
*/

#include "__wctype_l.h"

/*****************************************************************************

    NAME */
#include <wctype.h>

        wctrans_t wctrans_l(

/*  SYNOPSIS */
        const char *property,
        locale_t locale)

/*  FUNCTION
        Returns the descriptor of a character mapping for towctrans_l().

    INPUTS
        property - "tolower" or "toupper"
        locale   - a locale from newlocale(), or LC_GLOBAL_LOCALE

    RESULT
        The descriptor, or 0 if the mapping is not known.

    NOTES
        Every locale has the same mappings, so the result does not depend
        on locale.

    EXAMPLE

    BUGS

    SEE ALSO
        wctrans(), towctrans_l()

    INTERNALS

******************************************************************************/
{
    (void)locale;
    return wctrans(property);
}
