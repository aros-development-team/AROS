/*
    Copyright (C) 2025-2026, The AROS Development Team. All rights reserved.

    Desc: AROS implementation of the C99 function mbsrtowcs().
*/

#include <stddef.h>
#include <wchar.h>
#include <errno.h>
#include <limits.h>


#include "__stdc_intbase.h"
#include "__locale.h"

/*****************************************************************************

    NAME */
        size_t mbsrtowcs(

/*  SYNOPSIS */
        wchar_t * restrict dst,
        const char ** restrict src,
        size_t len,
        mbstate_t * restrict ps)

/*  FUNCTION
        Converts the multibyte string at *src, in the encoding of the
        current locale's LC_CTYPE, to a wide character string.

    INPUTS
        dst - where to store at most len wide characters, or NULL to only
              count them
        src - the address of the pointer to the string
        len - the size of dst, in wide characters (ignored if dst is NULL)
        ps  - the conversion state, or NULL for an internal one

    RESULT
        The number of wide characters stored (or, if dst is NULL, needed),
        not counting the terminating null wide character, or (size_t)-1
        with errno EILSEQ if an invalid character is met.

        If dst is not NULL, *src is set to NULL if the terminating null
        character was converted (it is stored in dst), otherwise to the
        first byte not converted (the invalid character, or the next one
        when dst is full). If dst is NULL, *src is not changed.

    NOTES

    EXAMPLE

    BUGS

    SEE ALSO
        mbrtowc(), mbstowcs(), wcsrtombs()

    INTERNALS

******************************************************************************/
{
    struct StdCIntBase *StdCBase = (struct StdCIntBase *)__aros_getbase_StdCBase();
    const struct __encoding *enc = __locale_enc(__stdc_curlocale());
    const char *s = *src;
    size_t count = 0;

    if(!ps)
        ps = &StdCBase->mbs_mbsrtowcs;

    while(!dst || count < len) {
        wchar_t wc;
        /* The string is NUL-terminated and every byte is checked before
           the next one is read, so MB_LEN_MAX never reads past the end */
        size_t r = __enc_mbrtowc(enc, &wc, s, MB_LEN_MAX, ps);

        if(r == (size_t) -1 || r == (size_t) -2) {
            if(dst)
                *src = s;
            errno = EILSEQ;
            return (size_t) -1;
        }
        if(r == 0) {
            if(dst) {
                dst[count] = L'\0';
                *src = NULL;
            }
            return count;
        }
        if(dst)
            dst[count] = wc;
        s += r;
        count++;
    }

    *src = s;
    return count;
}
