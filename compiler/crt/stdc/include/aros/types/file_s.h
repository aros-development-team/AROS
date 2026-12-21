#ifndef _AROS_TYPES_FILE_S_H
#define _AROS_TYPES_FILE_S_H

/*
    Copyright (C) 2025-2026, The AROS Development Team. All rights reserved.
    $Id$

    Desc: __sFILE struct definition
*/

#include <aros/types/wint_t.h>
#include <aros/types/mbstate_t.h>
#include <dos/bptr.h>
#include <exec/lists.h>

struct __encoding;

struct __sFILE {
    struct MinNode  node;
    union {
        BPTR fh;
        int fd;
    };
    ULONG           fhFlags;
    int             flags;

    mbstate_t       mbs;        /* multibyte conversion state */
    wint_t          unget_wc;   /* pushed-back wide char (if __STDCIO_STDIO_UNGETWC set) */
    /* The multibyte encoding bound when the stream became wide-oriented
       (private to the C runtime; only valid while it is wide-oriented).
       FILE objects are only allocated by the runtime: new fields go at the
       end. */
    const struct __encoding *enc;
};

#endif /* _AROS_TYPES_FILE_S_H */
