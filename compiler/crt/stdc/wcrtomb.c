/*
    Copyright (C) 2025-2026, The AROS Development Team. All rights reserved.

    Desc: AROS implementation of the C99 function wcrtomb().
*/
#include <stddef.h>
#include <wchar.h>
#include <errno.h>

#include "__stdc_intbase.h"
#include "__locale.h"

/*****************************************************************************

    NAME */
size_t wcrtomb(

/*  SYNOPSIS */
    char * restrict s, 
    wchar_t wc, 
    mbstate_t * restrict ps)

/*  FUNCTION
        Converts the wide character wc to its multibyte representation in
        the encoding of the current locale's LC_CTYPE.

    INPUTS
        s  - where to store the bytes (at least MB_CUR_MAX of them), or NULL
        wc - the wide character (a Unicode code point)
        ps - the conversion state, or NULL for an internal one

    RESULT
        The number of bytes stored. If s is NULL, 1: the call is then
        equivalent to wcrtomb(buf, L'\0', ps) and returns ps to the initial
        state. (size_t)-1 with errno EILSEQ if wc cannot be represented
        (above U+00FF in the "C" locale, a surrogate or above U+10FFFF in
        UTF-8, or not in the table of an 8-bit codeset).

    NOTES

    EXAMPLE
        char buf[MB_LEN_MAX];
        size_t len = wcrtomb(buf, L'A', NULL);

    BUGS

    SEE ALSO
        mbrtowc(), wcsrtombs(), wctomb()

    INTERNALS

******************************************************************************/
{
    struct StdCIntBase *StdCBase = (struct StdCIntBase *)__aros_getbase_StdCBase();

    return __enc_wcrtomb(__locale_enc(__stdc_curlocale()), s, wc,
                         ps ? ps : &StdCBase->mbs_wcrtomb);
}
