/*
    Copyright (C) 2006-2026, The AROS Development Team. All rights reserved.

    C99 function localeconv().
*/

#include <locale.h>
#include <limits.h>

#include "__stdc_intbase.h"
#include "__locale.h"

/*****************************************************************************

    NAME */
#include <string.h>

        struct lconv *localeconv (

/*  SYNOPSIS */
        void)

/*  FUNCTION
        The localeconv function sets the components of an object with type
        struct lconv with values appropriate for the formatting of numeric
        quantities (monetary and otherwise) according to the rules of the
        current locale.

    INPUTS
        -

    RESULT
        The lconv struct

    NOTES
        The numeric fields come from the LC_NUMERIC category, the monetary
        ones from LC_MONETARY: the C locale's values, or those of the
        Locale preferences for the native locale. The structure is
        overwritten by the next call.

    EXAMPLE

    BUGS

    SEE ALSO
        locale.h

    INTERNALS

******************************************************************************/
{
    struct StdCIntBase *StdCBase = (struct StdCIntBase *)__aros_getbase_StdCBase();
    struct __locale *loc = __stdc_curlocale();
    const struct __lc_numeric *num = loc->__lc_cat[LC_NUMERIC]->numeric;
    const struct __lc_numeric *mon = loc->__lc_cat[LC_MONETARY]->numeric;
    struct lconv *lc = &StdCBase->lconv;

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
