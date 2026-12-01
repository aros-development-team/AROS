/*
    Copyright (C) 2007-2026, The AROS Development Team. All rights reserved.

    Desc: AROS implementation of the C99 function mbtowc().
*/
#include <stddef.h>
#include <wchar.h>
#include <errno.h>

#include "__stdc_intbase.h"
#include "__locale.h"

/*****************************************************************************

    NAME */
#include <stdlib.h>

        int mbtowc(

/*  SYNOPSIS */
        wchar_t * restrict pwc,
        const char * restrict s,
        size_t n)

/*  FUNCTION
        Converts the multibyte character at s to a wide character, examining
        at most n bytes, in the encoding of the current locale's LC_CTYPE.

    INPUTS
        pwc - where to store the wide character, or NULL
        s   - the bytes to convert, or NULL
        n   - the number of bytes available at s

    RESULT
        If s is NULL: 0, as none of the supported encodings has shift
        states. Otherwise the number of bytes of the character, 0 for the
        null character, or -1 with errno EILSEQ if the n bytes do not
        start with a complete, valid character.

    NOTES
        Unlike mbrtowc() no state is kept between calls: an incomplete
        character is an error.

    EXAMPLE

    BUGS

    SEE ALSO
        mbrtowc(), mblen(), wctomb(), mbstowcs()

    INTERNALS

******************************************************************************/
{
    mbstate_t st = { 0 };
    size_t r;

    if(s == NULL)
        return 0;

    r = __enc_mbrtowc(__locale_enc(__stdc_curlocale()), pwc, s, n, &st);
    if(r == (size_t) -2) {
        errno = EILSEQ;
        return -1;
    }
    return (r == (size_t) -1) ? -1 : (int)r;
}
