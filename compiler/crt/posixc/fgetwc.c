/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    C99 function fgetwc() for posixc streams.
*/

#include <errno.h>
#include <stdarg.h>

#include "__wstdio.h"

/*****************************************************************************

    NAME */
#include <wchar.h>

        wint_t fgetwc(

/*  SYNOPSIS */
        FILE * stream)

/*  FUNCTION
        Reads a multibyte character from a stream as a wide character.

    INPUTS

    RESULT
        The wide character, or WEOF at end of file, on a read error or for
        an invalid character (errno EILSEQ).

    NOTES
        Wide character I/O on posixc streams. The first wide operation makes
        the stream wide-oriented and binds the encoding of the current
        LC_CTYPE; see stdcio.library/fgetwc().

    EXAMPLE

    BUGS

    SEE ALSO
        stdcio.library/fgetwc()

    INTERNALS

******************************************************************************/
{
    const struct __encoding *enc;

    if(!stream) {
        errno = EINVAL;
        return WEOF;
    }
    enc = __posixc_wide(stream);
    if(stream->flags & __POSIXC_STDIO_UNGETWC) {
        stream->flags &= ~__POSIXC_STDIO_UNGETWC;
        return stream->unget_wc;
    }
    for(;;) {
        int c = fgetc(stream);
        char byte;
        wchar_t wc;
        size_t r;

        if(c == EOF) {
            if(!mbsinit(&stream->mbs)) {
                __enc_reset(&stream->mbs);
                errno = EILSEQ;
                stream->flags |= __POSIXC_STDIO_ERROR;
            }
            return WEOF;
        }
        byte = (char)c;
        r = __enc_mbrtowc(enc, &wc, &byte, 1, &stream->mbs);
        if(r == (size_t) -2)
            continue;
        if(r == (size_t) -1) {
            if((c & 0xC0) != 0x80 && enc->kind == __ENC_UTF8)
                ungetc(c, stream);
            stream->flags |= __POSIXC_STDIO_ERROR;
            return WEOF;
        }
        return (wint_t)wc;
    }
}
