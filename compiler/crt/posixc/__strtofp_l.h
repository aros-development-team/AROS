/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    Private: strtof_l(), strtod_l() and strtold_l() read the decimal point of
    the locale they are given. The conversion itself is stdc's, which uses the
    decimal point of the current locale, so when the two differ the number is
    copied with the given locale's decimal point replaced by the current one.
*/
#ifndef ___STRTOFP_L_H
#define ___STRTOFP_L_H

#include <locale.h>
#include <string.h>

#include "__locale.h"

static inline char __posixc_dp(const struct __locale *loc)
{
    const struct __lc_numeric *num = loc->__lc_cat[LC_NUMERIC]->numeric;

    return (num && num->decimal_point[0]) ? num->decimal_point[0] : '.';
}

/* Returns the string to convert: nptr itself when no translation is
   needed, otherwise buf */
static inline const char *__posixc_fpbuf(const char *nptr, locale_t loc, char *buf, size_t size)
{
    char ldp, cdp;
    size_t i;

    /* LC_GLOBAL_LOCALE: the global locale's, which need not be the
       calling thread's (uselocale()) */
    if(loc == LC_GLOBAL_LOCALE || loc == (locale_t)0)
        loc = __stdc_globallocale();
    ldp = __posixc_dp(loc);
    cdp = __posixc_dp(__stdc_curlocale());
    if(ldp == cdp)
        return nptr;

    for(i = 0; i < size - 1 && nptr[i]; i++) {
        if(nptr[i] == ldp)
            buf[i] = cdp;
        else if(nptr[i] == cdp)
            break;              /* not a decimal point in loc: ends the number */
        else
            buf[i] = nptr[i];
    }
    buf[i] = '\0';
    return buf;
}

#define __POSIXC_FPBUFSIZE 512

#endif
