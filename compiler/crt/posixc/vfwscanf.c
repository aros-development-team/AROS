/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    C99 function vfwscanf() for posixc streams.
*/

#include <errno.h>
#include <stdarg.h>

#include "__wstdio.h"

/*****************************************************************************

    NAME */
#include <wchar.h>

        int vfwscanf(

/*  SYNOPSIS */
        FILE * restrict stream,
        const wchar_t * restrict format,
        va_list arg)

/*  FUNCTION
        Reads formatted wide input from a stream.

    INPUTS

    RESULT
        The number of items assigned, or WEOF.

    NOTES
        Wide character I/O on posixc streams. The first wide operation makes
        the stream wide-oriented and binds the encoding of the current
        LC_CTYPE; see stdcio.library/fgetwc().

    EXAMPLE

    BUGS

    SEE ALSO
        stdcio.library/vfwscanf()

    INTERNALS

******************************************************************************/
{
    return __vwscanf(stream, (wint_t (*)(void *))fgetwc, (int (*)(wint_t, void *))ungetwc, format, arg);
}
