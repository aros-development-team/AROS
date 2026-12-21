/*
    Copyright (C) 2025-2026, The AROS Development Team. All rights reserved.

    Desc: AROS implementation of the Posix function wcsnrtombs().
*/


#include <stddef.h>
#include <wchar.h>
#include <errno.h>
#include <limits.h>
#include <string.h>


#include "__posixc_intbase.h"
#include "__locale.h"

/*****************************************************************************

    NAME */
        size_t wcsnrtombs(

/*  SYNOPSIS */
        char * restrict dst,
        const wchar_t ** restrict src,
        size_t nwc,
        size_t len,
        mbstate_t * restrict ps
        )

/*  FUNCTION
        Converts at most nwc wide characters of the string at *src to a
        multibyte string in the encoding of the current locale's LC_CTYPE.

    INPUTS
        dst - where to store at most len bytes, or NULL to only count them
        src - the address of the pointer to the wide string
        nwc - the number of wide characters to convert
        len - the size of dst in bytes (ignored if dst is NULL)
        ps  - the conversion state, or NULL for an internal one

    RESULT
        The number of bytes stored (or needed), not counting a terminating
        null byte, or (size_t)-1 with errno EILSEQ if a wide character
        cannot be represented.

        If dst is not NULL, *src is set to NULL if the terminating null
        character was converted (it is stored in dst), otherwise to the
        first wide character not converted. A character is never stored
        partially.

    NOTES

    EXAMPLE

    BUGS

    SEE ALSO
        wcsrtombs(), wcrtomb(), mbsnrtowcs()

    INTERNALS

******************************************************************************/
{
    struct PosixCIntBase *PosixCBase = (struct PosixCIntBase *)__aros_getbase_PosixCBase();
    const struct __encoding *enc = __locale_enc(__stdc_curlocale());
    const wchar_t *s = *src;
    size_t count = 0;

    if(!ps)
        ps = &PosixCBase->mbs_wcsnrtombs;

    for(; nwc > 0; nwc--) {
        char buf[MB_LEN_MAX];
        size_t r = __enc_wcrtomb(enc, buf, *s, ps);

        if(r == (size_t) -1) {
            if(dst)
                *src = s;
            return (size_t) -1;
        }
        if(dst) {
            if(count + r > len)
                break;
            memcpy(dst + count, buf, r);
        }
        if(*s == L'\0') {
            if(dst)
                *src = NULL;
            return count;
        }
        count += r;
        s++;
    }

    if(dst)
        *src = s;
    return count;
}
