/*
    Copyright (C) 2025-2026, The AROS Development Team. All rights reserved.

    POSIX.1-2008 function localeconv_l().
*/

#include <limits.h>
#include <locale.h>

#include "__posixc_intbase.h"
#include "__locale.h"

/*****************************************************************************

    NAME */
#include <locale.h>

        struct lconv *localeconv_l(

/*  SYNOPSIS */
        locale_t locale)

/*  FUNCTION
        As localeconv(), for a locale object.

    INPUTS
        locale - a locale from newlocale(), or LC_GLOBAL_LOCALE

    RESULT
        The numeric (LC_NUMERIC) and monetary (LC_MONETARY) conventions of
        locale. The structure is overwritten by the next call.

    NOTES

    EXAMPLE

    BUGS

    SEE ALSO
        localeconv(), newlocale()

    INTERNALS

******************************************************************************/
{
    struct PosixCIntBase *PosixCBase = (struct PosixCIntBase *)__aros_getbase_PosixCBase();
    const struct __lc_numeric *num, *mon;
    struct lconv *lc = &PosixCBase->lconv_l;

    /* The global locale's, which need not be the calling thread's
       (uselocale()) */
    if(locale == LC_GLOBAL_LOCALE || locale == (locale_t)0)
        locale = __stdc_globallocale();

    num = locale->__lc_cat[LC_NUMERIC]->numeric;
    mon = locale->__lc_cat[LC_MONETARY]->numeric;

    lc->decimal_point       = num ? (char *)num->decimal_point : ".";
    lc->thousands_sep       = num ? (char *)num->thousands_sep : "";
    lc->grouping            = num ? (char *)num->grouping : "";
    lc->mon_decimal_point   = mon ? (char *)mon->mon_decimal_point : "";
    lc->mon_thousands_sep   = mon ? (char *)mon->mon_thousands_sep : "";
    lc->mon_grouping        = mon ? (char *)mon->mon_grouping : "";
    lc->positive_sign       = mon ? (char *)mon->positive_sign : "";
    lc->negative_sign       = mon ? (char *)mon->negative_sign : "";
    lc->currency_symbol     = mon ? (char *)mon->currency_symbol : "";
    lc->int_curr_symbol     = mon ? (char *)mon->int_curr_symbol : "";
    lc->frac_digits         = mon ? mon->frac_digits : CHAR_MAX;
    lc->p_cs_precedes       = mon ? mon->p_cs_precedes : CHAR_MAX;
    lc->n_cs_precedes       = mon ? mon->n_cs_precedes : CHAR_MAX;
    lc->p_sep_by_space      = mon ? mon->p_sep_by_space : CHAR_MAX;
    lc->n_sep_by_space      = mon ? mon->n_sep_by_space : CHAR_MAX;
    lc->p_sign_posn         = mon ? mon->p_sign_posn : CHAR_MAX;
    lc->n_sign_posn         = mon ? mon->n_sign_posn : CHAR_MAX;
    lc->int_frac_digits     = mon ? mon->int_frac_digits : CHAR_MAX;
    lc->int_p_cs_precedes   = lc->p_cs_precedes;
    lc->int_n_cs_precedes   = lc->n_cs_precedes;
    lc->int_p_sep_by_space  = lc->p_sep_by_space;
    lc->int_n_sep_by_space  = lc->n_sep_by_space;
    lc->int_p_sign_posn     = lc->p_sign_posn;
    lc->int_n_sign_posn     = lc->n_sign_posn;

    return lc;
}
