/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    C99 function vwprintf() for posixc streams.
*/

#include <errno.h>
#include <stdarg.h>

#include "__wstdio.h"

/*****************************************************************************

    NAME */
#include <wchar.h>

        int vwprintf(

/*  SYNOPSIS */
        const wchar_t * restrict format,
        va_list arg)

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
        stdcio.library/vwprintf()

    INTERNALS

******************************************************************************/
{
    return vfwprintf(stdout, format, arg);
}
