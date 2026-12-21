/*
    Copyright (C) 2025-2026, The AROS Development Team. All rights reserved.

    POSIX.1-2008 function iswblank_l().
*/

#include "__wctype_l.h"

/*****************************************************************************

    NAME */
#include <wctype.h>

        int iswblank_l(

/*  SYNOPSIS */
        wint_t wc,
        locale_t locale)

/*  FUNCTION
        Tests whether wc is a blank (space or tab and the other horizontal spaces) in the LC_CTYPE category of locale.

    INPUTS
        wc     - the wide character (a Unicode code point), or WEOF
        locale - a locale from newlocale(), or LC_GLOBAL_LOCALE

    RESULT
        Non-zero if wc is a blank (space or tab and the other horizontal spaces), otherwise 0.

    NOTES
        In the "C"/"POSIX" locale only the portable character set is
        classified; see iswctype().

    EXAMPLE

    BUGS

    SEE ALSO
        iswblank(), iswctype_l(), newlocale()

    INTERNALS

******************************************************************************/
{
    return __posixc_iswctype_l(wc, _WCTYPE_BLANK, locale);
}
