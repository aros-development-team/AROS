/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    POSIX.1-2008 function towctrans_l().
*/

#include <string.h>

#include "__wctype_l.h"

/*****************************************************************************

    NAME */
#include <wctype.h>

        wint_t towctrans_l(

/*  SYNOPSIS */
        wint_t wc,
        wctrans_t desc,
        locale_t locale)

/*  FUNCTION
        Maps wc with the mapping desc (from wctrans_l() or wctrans()) in
        the LC_CTYPE category of locale.

    INPUTS
        wc     - the wide character
        desc   - the mapping
        locale - a locale from newlocale(), or LC_GLOBAL_LOCALE

    RESULT
        The mapped character, or wc if desc is 0 or wc has no mapping.

    NOTES

    EXAMPLE

    BUGS

    SEE ALSO
        towctrans(), wctrans_l()

    INTERNALS

******************************************************************************/
{
    if(!desc || !desc->name)
        return wc;
    return __posixc_towcase_l(wc, strcmp(desc->name, "toupper") == 0, locale);
}
