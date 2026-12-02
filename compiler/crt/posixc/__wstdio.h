/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    Private: wide character I/O on posixc streams.

    posixc streams carry a file descriptor, not a DOS file handle, so
    stdcio's wide functions cannot work on them; posixc has its own, built on
    its byte functions. They share stdcio's design: the first wide
    operation makes a stream wide-oriented and binds the LC_CTYPE encoding
    current at that moment.
*/
#ifndef ___WSTDIO_H
#define ___WSTDIO_H

#include <stdio.h>
#include <wchar.h>
#include <limits.h>

#include "__stdio.h"
#include "__locale.h"

/* The same bits stdcio uses (posixc's own flags use 0x01-0x10) */
#define __POSIXC_STDIO_WIDE     0x0200L
#define __POSIXC_STDIO_UNGETWC  0x0400L
#define __POSIXC_STDIO_BYTE     0x0800L

static inline const struct __encoding *__posixc_wide(FILE *stream)
{
    if(!(stream->flags & __POSIXC_STDIO_WIDE)) {
        stream->flags |= __POSIXC_STDIO_WIDE;
        stream->flags &= ~(__POSIXC_STDIO_BYTE | __POSIXC_STDIO_UNGETWC);
        stream->enc = __locale_enc(__stdc_curlocale());
        __enc_reset(&stream->mbs);
    }
    return stream->enc;
}

#endif /* ___WSTDIO_H */
