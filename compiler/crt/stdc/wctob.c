/*
    Copyright (C) 2025-2026, The AROS Development Team. All rights reserved.

    Desc: AROS implementation of the C99 function wctob().
*/

#include <stdlib.h>
#include <errno.h>
#include <stdio.h>
#include <limits.h>


#include "__stdc_intbase.h"
#include "__locale.h"

/*****************************************************************************

    NAME */
#include <wchar.h>

int wctob(

/*  SYNOPSIS */
        wint_t wc)

/*  FUNCTION
        Converts a wide character to a single byte, if it is represented by
        one byte in the current locale's LC_CTYPE.

    INPUTS
        wc - the wide character

    RESULT
        The byte as an unsigned char converted to int, or EOF if wc is WEOF
        or has no single-byte representation.

    NOTES

    EXAMPLE

    BUGS

    SEE ALSO
        btowc(), wcrtomb()

    INTERNALS

******************************************************************************/
{
    mbstate_t st = { 0 };
    char buf[MB_LEN_MAX];

    if(wc == WEOF)
        return EOF;
    if(__enc_wcrtomb(__locale_enc(__stdc_curlocale()), buf, (wchar_t)wc, &st) != 1)
        return EOF;
    return (unsigned char)buf[0];
}
