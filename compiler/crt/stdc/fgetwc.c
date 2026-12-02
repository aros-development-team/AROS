/*
    Copyright (C) 2025-2026, The AROS Development Team. All rights reserved.

    C99 function fgetwc().
*/

#include <wchar.h>
#include <errno.h>

#include "__stdio.h"

#include "__stdio_wide.h"

/*****************************************************************************

    NAME */
#include <stdio.h>

        wint_t fgetwc (

/*  SYNOPSIS */
        FILE * stream)

/*  FUNCTION
        Reads the next multibyte character from a stream and returns it as a
        wide character.

    INPUTS
        stream - the stream

    RESULT
        The wide character, or WEOF at end of file, on a read error or if
        the bytes read are not a valid character (errno is then EILSEQ and
        the stream's error indicator is set).

    NOTES
        The first wide character operation makes the stream wide-oriented
        and binds it to the encoding of the LC_CTYPE category current at
        that moment ("C": one byte per character; "C.UTF-8": UTF-8). It
        keeps that encoding until it is closed or reopened.

        A byte that cannot continue the character being read is left in the
        stream for the next call.

    EXAMPLE

    BUGS

    SEE ALSO
        fputwc(), ungetwc(), fwide(), setlocale()

    INTERNALS

******************************************************************************/
{
    const struct __encoding *enc;

    if(!stream) {
        errno = EINVAL;
        return WEOF;
    }

    enc = __stdio_wide(stream);

    if(stream->flags & __STDCIO_STDIO_UNGETWC) {
        stream->flags &= ~__STDCIO_STDIO_UNGETWC;
        return stream->unget_wc;
    }

    for(;;) {
        int c = fgetc(stream);
        char byte;
        wchar_t wc;
        size_t r;

        if(c == EOF) {
            if(!mbsinit(&stream->mbs)) {
                /* The file ends inside a character */
                __enc_reset(&stream->mbs);
                errno = EILSEQ;
                stream->flags |= __STDCIO_STDIO_ERROR;
            }
            return WEOF;
        }

        byte = (char)c;
        r = __enc_mbrtowc(enc, &wc, &byte, 1, &stream->mbs);
        if(r == (size_t) -2)
            continue;
        if(r == (size_t) -1) {
            /* A byte that ends a sequence early may start the next one */
            if((c & 0xC0) != 0x80 && enc->kind == __ENC_UTF8)
                ungetc(c, stream);
            stream->flags |= __STDCIO_STDIO_ERROR;
            return WEOF;
        }
        return (wint_t)wc;
    }
}
