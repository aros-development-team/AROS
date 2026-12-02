/*
    Copyright (C) 2025-2026, The AROS Development Team. All rights reserved.

    C99 function fputwc().
*/

#include <aros/debug.h>

#include <wchar.h>
#include <errno.h>
#include <dos/dos.h>
#include <proto/dos.h>

#include <limits.h>

#include "__stdio.h"

#include "debug.h"

#include "__stdio_wide.h"

/*****************************************************************************

    NAME */
#include <stdio.h>

        wint_t fputwc (

/*  SYNOPSIS */
        wint_t wc,
        FILE * stream)

/*  FUNCTION
        Writes a wide character to a stream as a multibyte character.

    INPUTS
        wc     - the wide character
        stream - the stream

    RESULT
        wc, or WEOF on a write error or if wc cannot be represented in the
        stream's encoding (errno is then EILSEQ). The stream's error
        indicator is set in both cases.

    NOTES
        The first wide character operation makes the stream wide-oriented
        and binds it to the encoding of the LC_CTYPE category current at
        that moment; see fgetwc().

    EXAMPLE

    BUGS

    SEE ALSO
        fgetwc(), fputws(), fwide(), setlocale()

    INTERNALS

******************************************************************************/
{
    const struct __encoding *enc;
    char mb[MB_LEN_MAX];
    size_t len;

    D(bug("[%s] %s(%08x, 0x%p)\n", STDCNAME, __func__, wc, stream));

    if(!(stream->flags & __STDCIO_STDIO_WRITE)) {
        SetIoErr(ERROR_WRITE_PROTECTED);
        errno = EACCES;
        stream->flags |= __STDCIO_STDIO_ERROR;
        return WEOF;
    }

    enc = __stdio_wide(stream);

    if((stream->flags & __STDCIO_STDIO_APPEND))
        Seek(stream->fh, 0, OFFSET_END);

    len = __enc_wcrtomb(enc, mb, (wchar_t)wc, &stream->mbs);
    if(len == (size_t) -1) {
        stream->flags |= __STDCIO_STDIO_ERROR;
        return WEOF;
    }

    for(size_t i = 0; i < len; ++i) {
        if(FPutC(stream->fh, (UBYTE)mb[i]) == EOF) {
            errno = __stdc_ioerr2errno(IoErr());
            stream->flags |= __STDCIO_STDIO_ERROR;
            return WEOF;
        }
    }

    return wc;
}
