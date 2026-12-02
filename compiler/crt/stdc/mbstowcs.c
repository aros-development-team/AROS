/*
    Copyright (C) 2007-2026, The AROS Development Team. All rights reserved.

    Desc: AROS implementation of the C99 function mbstowcs().
*/
#include <stddef.h>
#include <wchar.h>
#include <errno.h>



/*****************************************************************************

    NAME */
#include <stdlib.h>

        size_t mbstowcs(

/*  SYNOPSIS */
        wchar_t * restrict dest,
        const char * restrict src,
        size_t n)

/*  FUNCTION
        Converts the multibyte string src, in the encoding of the current
        locale's LC_CTYPE, to a wide character string.

    INPUTS
        dst - where to store at most n wide characters, or NULL to only
              count them
        src - the multibyte string
        n   - the size of dst, in wide characters (ignored if dst is NULL)

    RESULT
        The number of wide characters stored (or needed), not counting the
        terminating null wide character, which is stored if there is room;
        or (size_t)-1 with errno EILSEQ if an invalid character is met.

    NOTES

    EXAMPLE

    BUGS

    SEE ALSO
        mbsrtowcs(), wcstombs()

    INTERNALS

******************************************************************************/
{
    mbstate_t st = { 0 };
    const char *s = src;

    return mbsrtowcs(dest, &s, n, &st);
}
