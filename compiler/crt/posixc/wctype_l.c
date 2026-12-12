/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    POSIX.1-2008 function wctype_l().
*/

#include "__wctype_l.h"

/*****************************************************************************

    NAME */
#include <wctype.h>

        wctype_t wctype_l(

/*  SYNOPSIS */
        const char *property,
        locale_t locale)

/*  FUNCTION
        Returns the descriptor of a character class for iswctype_l().

    INPUTS
        property - the class name: "alnum", "alpha", "blank", "cntrl",
                   "digit", "graph", "lower", "print", "punct", "space",
                   "upper" or "xdigit"
        locale   - a locale from newlocale(), or LC_GLOBAL_LOCALE

    RESULT
        The descriptor, or 0 if the class is not known.

    NOTES
        Every locale has the same classes, so the result does not depend on
        locale.

    EXAMPLE

    BUGS

    SEE ALSO
        wctype(), iswctype_l()

    INTERNALS

******************************************************************************/
{
    (void)locale;
    return wctype(property);
}
