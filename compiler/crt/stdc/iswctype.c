/*
    Copyright (C) 2025-2026, The AROS Development Team. All rights reserved.

    C99 function iswctype().
*/

#include <aros/debug.h>
#include <clib/macros.h>

#include <aros/types/wchar_t.h>
#include <aros/types/wctype_t.h>
#include <aros/types/wint_t.h>

#define STDC_NOINLINE_WCTYPE


#include "__stdc_intbase.h"
#include "__locale.h"

/*****************************************************************************

    NAME */
#include <wctype.h>

        int iswctype(

/*  SYNOPSIS */
        wint_t wc, wctype_t desc)

/*  FUNCTION
        Tests whether the wide character wc has the property desc (as
        returned by wctype()) in the current locale's LC_CTYPE.

    INPUTS
        wc   - the wide character (a Unicode code point)
        desc - a property from wctype()

    RESULT
        Non-zero if wc has the property, otherwise 0.

    NOTES
        In the "C"/"POSIX" locale only the portable character set (ASCII)
        is classified, as POSIX requires. Every other locale classifies all
        of Unicode: alpha are the letters (and the decimal digits other
        than 0-9), digit and xdigit are ASCII only, punct is every graphic
        character that is not alphanumeric.

    EXAMPLE

    BUGS

    SEE ALSO
        wctype(), iswalpha(), setlocale()

    INTERNALS

******************************************************************************/
{
    struct __locale *loc = __stdc_curlocale();

    if(loc->__lc_uni)
        return (__uni_classify(loc->__lc_uni, (uint32_t)wc) & desc) != 0;
    if((uint32_t)wc < 0x80)
        return (loc->__lc_tbl_clsfy[wc] & desc) != 0;
    return 0;
}
