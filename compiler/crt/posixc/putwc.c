/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    C99 function putwc() for posixc streams.
*/

#include <errno.h>
#include <stdarg.h>

#include "__wstdio.h"

/*****************************************************************************

    NAME */
#include <wchar.h>

        wint_t putwc(

/*  SYNOPSIS */
        wchar_t wc,
        FILE * stream)

/*  FUNCTION
        As fputwc().

    INPUTS

    RESULT
        As fputwc().

    NOTES
        Wide character I/O on posixc streams. The first wide operation makes
        the stream wide-oriented and binds the encoding of the current
        LC_CTYPE; see stdcio.library/fgetwc().

    EXAMPLE

    BUGS

    SEE ALSO
        stdcio.library/putwc()

    INTERNALS

******************************************************************************/
{
    return fputwc(wc, stream);
}
