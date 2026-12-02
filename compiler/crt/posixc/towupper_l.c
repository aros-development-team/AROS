/*
    Copyright (C) 2025-2026, The AROS Development Team. All rights reserved.

    POSIX.1-2008 function towupper_l().
*/

#include "__wctype_l.h"

/*****************************************************************************

    NAME */
#include <wctype.h>

        wint_t towupper_l(

/*  SYNOPSIS */
        wint_t wc,
        locale_t locale)

/*  FUNCTION
        Converts wc to upper case according to the LC_CTYPE category of
        locale.

    INPUTS
        wc     - the wide character (a Unicode code point)
        locale - a locale from newlocale(), or LC_GLOBAL_LOCALE

    RESULT
        The upper case equivalent of wc if it has one, otherwise wc.

    NOTES
        In the "C"/"POSIX" locale only ASCII letters are converted; other
        locales use the Unicode simple case mappings.

    EXAMPLE

    BUGS

    SEE ALSO
        towupper(), towctrans_l(), newlocale()

    INTERNALS

******************************************************************************/
{
    return __posixc_towcase_l(wc, 1, locale);
}
