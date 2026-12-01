/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    C99 function fgetws() for posixc streams.
*/

#include <errno.h>
#include <stdarg.h>

#include "__wstdio.h"

/*****************************************************************************

    NAME */
#include <wchar.h>

        wchar_t *fgetws(

/*  SYNOPSIS */
        wchar_t * ws,
        int n,
        FILE * stream)

/*  FUNCTION
        Reads a line of at most n - 1 wide characters from a stream.

    INPUTS

    RESULT
        ws, or NULL if nothing was read or an error occurred.

    NOTES
        Wide character I/O on posixc streams. The first wide operation makes
        the stream wide-oriented and binds the encoding of the current
        LC_CTYPE; see stdcio.library/fgetwc().

    EXAMPLE

    BUGS

    SEE ALSO
        stdcio.library/fgetws()

    INTERNALS

******************************************************************************/
{
    int i = 0;

    if(n <= 0)
        return NULL;
    while(i < n - 1) {
        wint_t wc = fgetwc(stream);

        if(wc == WEOF) {
            if(ferror(stream) || i == 0)
                return NULL;
            break;
        }
        ws[i++] = (wchar_t)wc;
        if(wc == L'\n')
            break;
    }
    ws[i] = L'\0';
    return ws;
}
