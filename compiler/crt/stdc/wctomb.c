/*
    Copyright (C) 2007-2026, The AROS Development Team. All rights reserved.

    Desc: AROS implementation of the C99 function wctomb().
*/
#include <stddef.h>
#include <wchar.h>
#include <errno.h>

#include "__stdc_intbase.h"
#include "__locale.h"

/*****************************************************************************

    NAME */
#include <stdlib.h>

        int wctomb(

/*  SYNOPSIS */
        char *s,
        wchar_t wc)

/*  FUNCTION
        Converts the wide character wc to its multibyte representation in
        the encoding of the current locale's LC_CTYPE.

    INPUTS
        s  - where to store the bytes (at least MB_CUR_MAX of them), or NULL
        wc - the wide character

    RESULT
        If s is NULL: 0, as none of the supported encodings has shift
        states. Otherwise the number of bytes stored, or -1 with errno
        EILSEQ if wc cannot be represented.

    NOTES

    EXAMPLE

    BUGS

    SEE ALSO
        wcrtomb(), mbtowc(), wcstombs()

    INTERNALS

******************************************************************************/
{
    mbstate_t st = { 0 };
    size_t r;

    if(s == NULL)
        return 0;

    r = __enc_wcrtomb(__locale_enc(__stdc_curlocale()), s, wc, &st);
    return (r == (size_t) -1) ? -1 : (int)r;
}
