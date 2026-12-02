/*
    Copyright (C) 2025-2026, The AROS Development Team. All rights reserved.

    Desc: AROS implementation of the Posix function mbsnrtowcs().
*/


#include <stddef.h>
#include <wchar.h>
#include <errno.h>
#include <limits.h>


#include "__posixc_intbase.h"
#include "__locale.h"

/*****************************************************************************

    NAME */
        size_t mbsnrtowcs(

/*  SYNOPSIS */
        wchar_t * restrict dst,
        const char ** restrict src,
        size_t nms,
        size_t len,
        mbstate_t * restrict ps
        )

/*  FUNCTION
        Converts at most nms bytes of the multibyte string at *src, in the
        encoding of the current locale's LC_CTYPE, to a wide character
        string.

    INPUTS
        dst - where to store at most len wide characters, or NULL to only
              count them
        src - the address of the pointer to the string
        nms - the number of bytes of the string to convert
        len - the size of dst, in wide characters (ignored if dst is NULL)
        ps  - the conversion state, or NULL for an internal one

    RESULT
        The number of wide characters stored (or needed), not counting a
        terminating null wide character, or (size_t)-1 with errno EILSEQ
        if an invalid character is met.

        If dst is not NULL, *src is set to NULL if the terminating null
        character was converted, otherwise to the first byte not converted.
        An incomplete character at the end of the nms bytes is consumed and
        kept in ps.

    NOTES

    EXAMPLE

    BUGS

    SEE ALSO
        mbsrtowcs(), mbrtowc(), wcsnrtombs()

    INTERNALS

******************************************************************************/
{
    struct PosixCIntBase *PosixCBase = (struct PosixCIntBase *)__aros_getbase_PosixCBase();
    const struct __encoding *enc = __locale_enc(__stdc_curlocale());
    const char *s = *src;
    size_t count = 0;

    if(!ps)
        ps = &PosixCBase->mbs_mbsnrtowcs;

    while(!dst || count < len) {
        wchar_t wc;
        size_t r;

        if(nms == 0)
            break;
        r = __enc_mbrtowc(enc, &wc, s, nms, ps);
        if(r == (size_t) -1) {
            if(dst)
                *src = s;
            return (size_t) -1;
        }
        if(r == (size_t) -2) {
            /* The bytes left are the start of a character: they are in ps */
            s += nms;
            break;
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
        nms -= r;
        count++;
    }

    if(dst)
        *src = s;
    return count;
}
