/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    C99 function fwide() for posixc streams.
*/

#include <errno.h>
#include <stdarg.h>

#include "__wstdio.h"

/*****************************************************************************

    NAME */
#include <wchar.h>

        int fwide(

/*  SYNOPSIS */
        FILE * stream,
        int mode)

/*  FUNCTION
        Queries, or sets if not yet set, the orientation of a stream.

    INPUTS

    RESULT
        > 0 if the stream is wide-oriented, < 0 if byte-oriented, 0 if
        it has no orientation.

    NOTES
        Wide character I/O on posixc streams. The first wide operation makes
        the stream wide-oriented and binds the encoding of the current
        LC_CTYPE; see stdcio.library/fgetwc().

    EXAMPLE

    BUGS

    SEE ALSO
        stdcio.library/fwide()

    INTERNALS

******************************************************************************/
{
    if(!stream)
        return 0;
    if(!(stream->flags & (__POSIXC_STDIO_WIDE | __POSIXC_STDIO_BYTE)) && mode != 0) {
        if(mode > 0)
            __posixc_wide(stream);
        else
            stream->flags |= __POSIXC_STDIO_BYTE;
    }
    if(stream->flags & __POSIXC_STDIO_WIDE)
        return 1;
    if(stream->flags & __POSIXC_STDIO_BYTE)
        return -1;
    return 0;
}
