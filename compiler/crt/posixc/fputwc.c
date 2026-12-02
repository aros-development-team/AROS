/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    C99 function fputwc() for posixc streams.
*/

#include <errno.h>
#include <stdarg.h>

#include "__wstdio.h"

/*****************************************************************************

    NAME */
#include <wchar.h>

        wint_t fputwc(

/*  SYNOPSIS */
        wint_t wc,
        FILE * stream)

/*  FUNCTION
        Writes a wide character to a stream as a multibyte character.

    INPUTS

    RESULT
        wc, or WEOF on a write error or if wc cannot be represented in
        the stream's encoding (errno EILSEQ).

    NOTES
        Wide character I/O on posixc streams. The first wide operation makes
        the stream wide-oriented and binds the encoding of the current
        LC_CTYPE; see stdcio.library/fgetwc().

    EXAMPLE

    BUGS

    SEE ALSO
        stdcio.library/fputwc()

    INTERNALS

******************************************************************************/
{
    const struct __encoding *enc;
    char mb[MB_LEN_MAX];
    size_t len;

    if(!stream) {
        errno = EINVAL;
        return WEOF;
    }
    enc = __posixc_wide(stream);
    len = __enc_wcrtomb(enc, mb, (wchar_t)wc, &stream->mbs);
    if(len == (size_t) -1) {
        stream->flags |= __POSIXC_STDIO_ERROR;
        return WEOF;
    }
    for(size_t i = 0; i < len; i++) {
        if(fputc((unsigned char)mb[i], stream) == EOF) {
            stream->flags |= __POSIXC_STDIO_ERROR;
            return WEOF;
        }
    }
    return wc;
}
