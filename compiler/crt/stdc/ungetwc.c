/*
    Copyright (C) 2025-2026, The AROS Development Team. All rights reserved.

    C99 function ungetwc().
*/

#include <wchar.h>
#include <errno.h>

#include "__stdio.h"

#include "__stdio_wide.h"

/*****************************************************************************

    NAME */
#include <stdio.h>

        wint_t ungetwc (

/*  SYNOPSIS */
        wint_t wc,
        FILE * stream)

/*  FUNCTION
        Pushes a wide character back onto an input stream; the next wide
        character read returns it.

    INPUTS
        wc     - the wide character
        stream - the stream

    RESULT
        wc, or WEOF if wc is WEOF or a character is already pushed back.

    NOTES
        One character of push-back is supported. A successful call clears
        the end-of-file indicator. The stream becomes wide-oriented, see
        fgetwc().

    EXAMPLE

    BUGS

    SEE ALSO
        fgetwc(), ungetc()

    INTERNALS

******************************************************************************/
{
    if(!stream) {
        errno = EINVAL;
        return WEOF;
    }
    if(wc == WEOF)
        return WEOF;

    __stdio_wide(stream);

    if(stream->flags & __STDCIO_STDIO_UNGETWC)
        return WEOF;

    stream->unget_wc = wc;
    stream->flags |= __STDCIO_STDIO_UNGETWC;
    stream->flags &= ~__STDCIO_STDIO_EOF;
    return wc;
}
