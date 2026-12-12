/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    Private: wide orientation of streams.

    A stream becomes wide-oriented on its first wide character operation (or
    fwide(stream, 1)), and then keeps the LC_CTYPE encoding that was current
    at that moment for as long as it stays open, so a later setlocale() or
    uselocale() cannot break a character that is half read or written.
*/
#ifndef ___STDIO_WIDE_H
#define ___STDIO_WIDE_H

#include <stdio.h>

#include "__stdio.h"
#include "__locale.h"

static inline const struct __encoding *__stdio_wide(FILE *stream)
{
    if(!(stream->flags & __STDCIO_STDIO_WIDE)) {
        stream->flags |= __STDCIO_STDIO_WIDE;
        stream->flags &= ~(__STDCIO_STDIO_BYTE | __STDCIO_STDIO_UNGETWC);
        stream->enc = __locale_enc(__stdc_curlocale());
        __enc_reset(&stream->mbs);
    }
    return stream->enc;
}

#endif /* ___STDIO_WIDE_H */
