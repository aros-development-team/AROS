/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    C99 function ungetwc() for posixc streams.
*/

#include <errno.h>
#include <stdarg.h>

#include "__wstdio.h"

/*****************************************************************************

    NAME */
#include <wchar.h>

        wint_t ungetwc(

/*  SYNOPSIS */
        wint_t wc,
        FILE * stream)

/*  FUNCTION
        Pushes a wide character back onto an input stream.

    INPUTS

    RESULT
        wc, or WEOF if wc is WEOF or a character is already pushed back.

    NOTES
        Wide character I/O on posixc streams. The first wide operation makes
        the stream wide-oriented and binds the encoding of the current
        LC_CTYPE; see stdcio.library/fgetwc().

    EXAMPLE

    BUGS

    SEE ALSO
        stdcio.library/ungetwc()

    INTERNALS

******************************************************************************/
{
    if(!stream) {
        errno = EINVAL;
        return WEOF;
    }
    if(wc == WEOF)
        return WEOF;
    __posixc_wide(stream);
    if(stream->flags & __POSIXC_STDIO_UNGETWC)
        return WEOF;
    stream->unget_wc = wc;
    stream->flags |= __POSIXC_STDIO_UNGETWC;
    stream->flags &= ~__POSIXC_STDIO_EOF;
    return wc;
}
