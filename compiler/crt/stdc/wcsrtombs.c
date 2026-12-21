/*
    Copyright (C) 2025-2026, The AROS Development Team. All rights reserved.

    Desc: AROS implementation of the C99 function wcsrtombs().
*/


#include <stddef.h>
#include <wchar.h>
#include <errno.h>
#include <limits.h>
#include <string.h>


#include "__stdc_intbase.h"
#include "__locale.h"

/*****************************************************************************

    NAME */
        size_t wcsrtombs(

/*  SYNOPSIS */
        char * restrict dst,
        const wchar_t ** restrict src,
        size_t len,
        mbstate_t * restrict ps)

/*  FUNCTION
        Converts the wide character string at *src to a multibyte string in
        the encoding of the current locale's LC_CTYPE.

    INPUTS
        dst - where to store at most len bytes, or NULL to only count them
        src - the address of the pointer to the wide string
        len - the size of dst in bytes (ignored if dst is NULL)
        ps  - the conversion state, or NULL for an internal one

    RESULT
        The number of bytes stored (or, if dst is NULL, needed), not
        counting the terminating null byte, or (size_t)-1 with errno
        EILSEQ if a wide character cannot be represented.

        If dst is not NULL, *src is set to NULL if the terminating null
        character was converted (it is stored in dst), otherwise to the
        first wide character not converted (the one that cannot be
        represented, or the next one when dst is full; a character is never
        stored partially). If dst is NULL, *src is not changed.

    NOTES

    EXAMPLE

    BUGS

    SEE ALSO
        wcrtomb(), wcstombs(), mbsrtowcs()

    INTERNALS

******************************************************************************/
{
    struct StdCIntBase *StdCBase = (struct StdCIntBase *)__aros_getbase_StdCBase();
    const struct __encoding *enc = __locale_enc(__stdc_curlocale());
    const wchar_t *s = *src;
    size_t count = 0;

    if(!ps)
        ps = &StdCBase->mbs_wcsrtombs;

    for(;;) {
        char buf[MB_LEN_MAX];
        size_t r = __enc_wcrtomb(enc, buf, *s, ps);

        if(r == (size_t) -1) {
            if(dst)
                *src = s;
            return (size_t) -1;
        }
        if(dst) {
            if(count + r > len) {
                *src = s;
                return count;
            }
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
}
