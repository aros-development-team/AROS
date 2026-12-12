/*
    Copyright (C) 2025-2026, The AROS Development Team. All rights reserved.

    Desc: AROS implementation of the C99 function btowc().
*/

#include <stdlib.h>
#include <errno.h>
#include <stdio.h>

#include "__stdc_intbase.h"
#include "__locale.h"

/*****************************************************************************

    NAME */
#include <wchar.h>

wint_t btowc(

/*  SYNOPSIS */
        int c)

/*  FUNCTION
        Converts a single byte to a wide character, if the byte is a
        complete character by itself in the current locale's LC_CTYPE.

    INPUTS
        c - the byte, as an unsigned char converted to int, or EOF

    RESULT
        The wide character, or WEOF for EOF and for a byte that is not a
        character by itself (in UTF-8: every byte from 0x80 up).

    NOTES
        In the "C" locale every byte is a character: btowc(c) == c.

    EXAMPLE

    BUGS

    SEE ALSO
        wctob(), mbrtowc()

    INTERNALS

******************************************************************************/
{
    mbstate_t st = { 0 };
    unsigned char byte = (unsigned char)c;
    wchar_t wc;
    size_t r;

    if(c == EOF)
        return WEOF;

    r = __enc_mbrtowc(__locale_enc(__stdc_curlocale()), &wc, (const char *)&byte, 1, &st);
    if(r > 1)
        return WEOF;
    return (wint_t)wc;
}
