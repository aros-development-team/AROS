/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    C99 function fwprintf() for posixc streams.
*/

#include <errno.h>
#include <stdarg.h>

#include "__wstdio.h"

/*****************************************************************************

    NAME */
#include <wchar.h>

        int fwprintf(

/*  SYNOPSIS */
        FILE * restrict stream,
        const wchar_t * restrict format,
        ...)

/*  FUNCTION
        Formats wide output to a stream.

    INPUTS

    RESULT
        The number of wide characters written, or a negative value on
        error.

    NOTES
        Wide character I/O on posixc streams. The first wide operation makes
        the stream wide-oriented and binds the encoding of the current
        LC_CTYPE; see stdcio.library/fgetwc().

    EXAMPLE

    BUGS

    SEE ALSO
        stdcio.library/fwprintf()

    INTERNALS

******************************************************************************/
{
    va_list ap;
    int r;

    va_start(ap, format);
    r = vfwprintf(stream, format, ap);
    va_end(ap);
    return r;
}
