/*
    Copyright (C) 2025-2026, The AROS Development Team. All rights reserved.

    Desc: AROS implementation of the C99 function mbrlen().
*/

#include <stddef.h>
#include <wchar.h>
#include <errno.h>

#include "__stdc_intbase.h"
#include "__locale.h"

/*****************************************************************************

    NAME */
        size_t mbrlen(

/*  SYNOPSIS */
        const char * restrict s,
        size_t n,
        mbstate_t * restrict ps)

/*  FUNCTION
        Determines the number of bytes of the multibyte character at s,
        examining at most n bytes, like mbrtowc(NULL, s, n, ps).

    INPUTS
        s  - the bytes to examine, or NULL to reset the state
        n  - the number of bytes available at s
        ps - the conversion state, or NULL for mbrlen()'s own internal one

    RESULT
        As mbrtowc().

    NOTES

    EXAMPLE

    BUGS

    SEE ALSO
        mbrtowc(), mblen()

    INTERNALS

******************************************************************************/
{
    struct StdCIntBase *StdCBase = (struct StdCIntBase *)__aros_getbase_StdCBase();

    return __enc_mbrtowc(__locale_enc(__stdc_curlocale()), NULL, s, n,
                         ps ? ps : &StdCBase->mbs_mbrlen);
}
