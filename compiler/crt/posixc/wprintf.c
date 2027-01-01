/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    C99 function wprintf() for posixc streams.
*/

#include <errno.h>
#include <stdarg.h>

#include "__wstdio.h"

/*****************************************************************************

    NAME */
#include <wchar.h>

        int wprintf(

/*  SYNOPSIS */
        const wchar_t * restrict format,
        ...)

/*  FUNCTION
        Formats wide output to stdout.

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
        stdcio.library/wprintf()

    INTERNALS

******************************************************************************/
{
    va_list ap;
    int r;

    va_start(ap, format);
    r = vfwprintf(stdout, format, ap);
    va_end(ap);
    return r;
}
