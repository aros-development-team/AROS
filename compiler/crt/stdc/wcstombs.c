/*
    Copyright (C) 2007-2026, The AROS Development Team. All rights reserved.

    Desc: AROS implementation of the C99 function wcstombs().
*/

#include <stddef.h>
#include <wchar.h>
#include <errno.h>



/*****************************************************************************

    NAME */
#include <stdlib.h>

        size_t wcstombs(

/*  SYNOPSIS */
        char * restrict dest,
        const wchar_t * restrict src,
        size_t n)

/*  FUNCTION
        Converts the wide character string src to a multibyte string in the
        encoding of the current locale's LC_CTYPE.

    INPUTS
        dst - where to store at most n bytes, or NULL to only count them
        src - the wide string
        n   - the size of dst in bytes (ignored if dst is NULL)

    RESULT
        The number of bytes stored (or needed), not counting the terminating
        null byte, which is stored if there is room; or (size_t)-1 with
        errno EILSEQ if a wide character cannot be represented.

    NOTES

    EXAMPLE

    BUGS

    SEE ALSO
        wcsrtombs(), mbstowcs()

    INTERNALS

******************************************************************************/
{
    mbstate_t st = { 0 };
    const wchar_t *s = src;

    return wcsrtombs(dest, &s, n, &st);
}
