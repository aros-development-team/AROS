/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    C99 function fputws() for posixc streams.
*/

#include <errno.h>
#include <stdarg.h>

#include "__wstdio.h"

/*****************************************************************************

    NAME */
#include <wchar.h>

        wint_t fputws(

/*  SYNOPSIS */
        const wchar_t * ws,
        FILE * stream)

/*  FUNCTION
        Writes a wide string to a stream.

    INPUTS

    RESULT
        A non-negative value, or WEOF on an error.

    NOTES
        Wide character I/O on posixc streams. The first wide operation makes
        the stream wide-oriented and binds the encoding of the current
        LC_CTYPE; see stdcio.library/fgetwc().

    EXAMPLE

    BUGS

    SEE ALSO
        stdcio.library/fputws()

    INTERNALS

******************************************************************************/
{
    for(; *ws; ws++)
        if(fputwc(*ws, stream) == WEOF)
            return WEOF;
    return 0;
}
