/*
    Copyright (C) 2025-2026, The AROS Development Team. All rights reserved.

    C99 function towlower().
*/

#include <aros/debug.h>
#include <clib/macros.h>

#include <aros/types/wchar_t.h>
#include <aros/types/wint_t.h>

#define STDC_NOINLINE_WCTYPE


#include "__stdc_intbase.h"
#include "__locale.h"

/*****************************************************************************

    NAME */
#include <wctype.h>

        wint_t towlower(

/*  SYNOPSIS */
        wint_t wc)

/*  FUNCTION
        Converts a wide character to lower case, according to the current
        locale's LC_CTYPE.

    INPUTS
        wc - a wide character (a Unicode code point)

    RESULT
        The lower case equivalent of wc if it has one, otherwise wc.

    NOTES
        In the "C"/"POSIX" locale only A-Z are converted. Other locales use
        the Unicode simple case mappings.

    EXAMPLE

    BUGS

    SEE ALSO
        towupper(), towctrans()

    INTERNALS

******************************************************************************/
{
    struct __locale *loc = __stdc_curlocale();

    if(loc->__lc_uni)
        return __uni_casemap(loc->__lc_uni->tolower, loc->__lc_uni->tolower_count, (uint32_t)wc);
    if((uint32_t)wc < 0x80)
        return loc->__lc_tbl_u2l[wc];
    return wc;
}
