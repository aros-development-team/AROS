/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    POSIX.1-2008 function iswctype_l().
*/

#include "__wctype_l.h"

/*****************************************************************************

    NAME */
#include <wctype.h>

        int iswctype_l(

/*  SYNOPSIS */
        wint_t wc,
        wctype_t desc,
        locale_t locale)

/*  FUNCTION
        Tests whether wc has the property desc (from wctype_l() or
        wctype()) in the LC_CTYPE category of locale.

    INPUTS
        wc     - the wide character (a Unicode code point), or WEOF
        desc   - the property
        locale - a locale from newlocale(), or LC_GLOBAL_LOCALE

    RESULT
        Non-zero if wc has the property, otherwise 0.

    NOTES

    EXAMPLE

    BUGS

    SEE ALSO
        iswctype(), wctype_l(), newlocale()

    INTERNALS

******************************************************************************/
{
    return __posixc_iswctype_l(wc, desc, locale);
}
