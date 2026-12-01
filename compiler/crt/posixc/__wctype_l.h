/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    Private: wide character classification and case mapping in a given
    locale object, for the *_l functions.
*/
#ifndef ___WCTYPE_L_H
#define ___WCTYPE_L_H

#define STDC_NOINLINE_WCTYPE
#include <wctype.h>
#include <locale.h>

#include "__locale.h"

/* The locale a *_l function works in: the object given, or the current
   locale for LC_GLOBAL_LOCALE */
static inline const struct __locale *__posixc_locale(locale_t locale)
{
    if(locale == LC_GLOBAL_LOCALE || locale == NULL)
        return __stdc_globallocale();
    return locale;
}

static inline int __posixc_iswctype_l(wint_t wc, wctype_t desc, locale_t locale)
{
    const struct __locale *loc = __posixc_locale(locale);

    if(loc->__lc_uni)
        return (__uni_classify(loc->__lc_uni, (uint32_t)wc) & desc) != 0;
    if((uint32_t)wc < 0x80)
        return (loc->__lc_tbl_clsfy[wc] & desc) != 0;
    return 0;
}

static inline wint_t __posixc_towcase_l(wint_t wc, int upper, locale_t locale)
{
    const struct __locale *loc = __posixc_locale(locale);

    if(loc->__lc_uni) {
        if(upper)
            return __uni_casemap(loc->__lc_uni->toupper, loc->__lc_uni->toupper_count, (uint32_t)wc);
        return __uni_casemap(loc->__lc_uni->tolower, loc->__lc_uni->tolower_count, (uint32_t)wc);
    }
    if((uint32_t)wc < 0x80)
        return upper ? loc->__lc_tbl_l2u[wc] : loc->__lc_tbl_u2l[wc];
    return wc;
}

#endif /* ___WCTYPE_L_H */
