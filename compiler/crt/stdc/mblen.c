/*
    Copyright (C) 2004-2026, The AROS Development Team. All rights reserved.

    Desc: AROS implementation of the C99 function mblen().
*/

#include <aros/debug.h>
#include <stddef.h>
#include <wchar.h>
#include <errno.h>

#include "__stdc_intbase.h"
#include "__locale.h"

/*****************************************************************************

    NAME */
#include <stdlib.h>

        int mblen(

/*  SYNOPSIS */
        const char *s,
        size_t n)

/*  FUNCTION
        Determines the number of bytes of the multibyte character at s,
        examining at most n bytes, like mbtowc(NULL, s, n).

    INPUTS
        s - the bytes to examine, or NULL
        n - the number of bytes available at s

    RESULT
        As mbtowc().

    NOTES

    EXAMPLE

    BUGS

    SEE ALSO
        mbtowc(), mbrlen()

    INTERNALS

******************************************************************************/
{
    mbstate_t st = { 0 };
    size_t r;

    if(s == NULL)
        return 0;

    r = __enc_mbrtowc(__locale_enc(__stdc_curlocale()), NULL, s, n, &st);
    if(r == (size_t) -2) {
        errno = EILSEQ;
        return -1;
    }
    return (r == (size_t) -1) ? -1 : (int)r;
}
