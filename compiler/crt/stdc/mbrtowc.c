/*
    Copyright (C) 2025-2026, The AROS Development Team. All rights reserved.

    Desc: AROS implementation of the C99 function mbrtowc().
*/

#include <stddef.h>
#include <wchar.h>
#include <errno.h>
#include <stdlib.h>

#include "__stdc_intbase.h"
#include "__locale.h"

/*****************************************************************************

    NAME */
        size_t mbrtowc(

/*  SYNOPSIS */
        wchar_t * restrict pwc,
        const char * restrict s,
        size_t n,
        mbstate_t * restrict ps)

/*  FUNCTION
        Converts the multibyte character at s to a wide character, examining
        at most n bytes, in the encoding of the current locale's LC_CTYPE.
        A character split across calls is completed from the state in ps.

    INPUTS
        pwc - where to store the wide character, or NULL
        s   - the bytes to convert, or NULL to return ps to the initial
              state (as mbrtowc(NULL, "", 1, ps))
        n   - the number of bytes available at s
        ps  - the conversion state, or NULL for an internal one

    RESULT
        The number of bytes that completed the character, 0 if it is the
        null character, (size_t)-2 if the n bytes are a valid but
        incomplete character (they are consumed and kept in ps), or
        (size_t)-1 with errno EILSEQ if they are not a valid character (ps
        is then in the initial state).

    NOTES
        wide characters are Unicode code points in every locale.
        In the "C" locale every byte is a character (byte b is U+00b); in
        "C.UTF-8" input is strict UTF-8 (no overlong forms, surrogates or
        values above U+10FFFF).

    EXAMPLE
        mbstate_t st = { 0 };
        wchar_t wc;
        setlocale(LC_CTYPE, "C.UTF-8");
        mbrtowc(&wc, "\xC3", 1, &st);      // (size_t)-2
        mbrtowc(&wc, "\xA9", 1, &st);      // 1, wc == 0xE9

    BUGS

    SEE ALSO
        mbrlen(), mbsrtowcs(), wcrtomb(), setlocale()

    INTERNALS

******************************************************************************/
{
    struct StdCIntBase *StdCBase = (struct StdCIntBase *)__aros_getbase_StdCBase();

    return __enc_mbrtowc(__locale_enc(__stdc_curlocale()), pwc, s, n,
                         ps ? ps : &StdCBase->mbs_mbrtowc);
}
