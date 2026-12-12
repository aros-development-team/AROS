/*
    Copyright (C) 2025-2026, The AROS Development Team. All rights reserved.

    POSIX function nl_langinfo().
*/

#include <langinfo.h>
#include <locale.h>

#include "__locale.h"
#include "__langinfo.h"

static const char *const __C_day[7] = {
    "Sunday", "Monday", "Tuesday", "Wednesday", "Thursday", "Friday", "Saturday"
};
static const char *const __C_abday[7] = {
    "Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat"
};
static const char *const __C_mon[12] = {
    "January", "February", "March", "April", "May", "June",
    "July", "August", "September", "October", "November", "December"
};
static const char *const __C_abmon[12] = {
    "Jan", "Feb", "Mar", "Apr", "May", "Jun",
    "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"
};

/* The item in a given locale object. Every string is a constant of the C
   locale or belongs to the locale's named data, so nothing is overwritten
   by later calls. */
const char *__posixc_langinfo(nl_item item, const struct __locale *loc)
{
    switch(item) {
    case CODESET:
        return loc->__lc_cat[LC_CTYPE]->enc->name;

    case RADIXCHAR:
        return loc->__lc_cat[LC_NUMERIC]->numeric
               ? loc->__lc_cat[LC_NUMERIC]->numeric->decimal_point : ".";
    case THOUSEP:
        return loc->__lc_cat[LC_NUMERIC]->numeric
               ? loc->__lc_cat[LC_NUMERIC]->numeric->thousands_sep : "";

    case D_T_FMT:
        return "%a %b %e %H:%M:%S %Y";
    case D_FMT:
        return "%m/%d/%y";
    case T_FMT:
        return "%H:%M:%S";
    case T_FMT_AMPM:
        return "%I:%M:%S %p";
    case AM_STR:
        return "AM";
    case PM_STR:
        return "PM";
    case ERA:
    case ERA_D_FMT:
    case ALT_DIGITS:
    case ERA_D_T_FMT:
    case ERA_T_FMT:
        return "";
    case YESEXPR:
        return "^[yY]";
    case NOEXPR:
        return "^[nN]";
    case YESSTR:
        return "yes";
    case NOSTR:
        return "no";
    case CRNCYSTR:
        return "-";
    }

    if(item >= DAY_1 && item <= DAY_7)
        return __C_day[item - DAY_1];
    if(item >= ABDAY_1 && item <= ABDAY_7)
        return __C_abday[item - ABDAY_1];
    if(item >= MON_1 && item <= MON_12)
        return __C_mon[item - MON_1];
    if(item >= ABMON_1 && item <= ABMON_12)
        return __C_abmon[item - ABMON_1];
    return "";
}

/*****************************************************************************

    NAME */
#include <langinfo.h>

        char *nl_langinfo(

/*  SYNOPSIS */
        nl_item item)

/*  FUNCTION
        Returns a string describing an aspect of the current locale.

    INPUTS
        item - CODESET (LC_CTYPE); RADIXCHAR, THOUSEP (LC_NUMERIC);
               D_T_FMT, D_FMT, T_FMT, T_FMT_AMPM, AM_STR, PM_STR, DAY_1-7,
               ABDAY_1-7, MON_1-12, ABMON_1-12, ERA, ERA_D_FMT, ALT_DIGITS,
               ERA_D_T_FMT, ERA_T_FMT (LC_TIME); YESEXPR, NOEXPR, YESSTR,
               NOSTR (LC_MESSAGES); CRNCYSTR (LC_MONETARY)

    RESULT
        The string, which must not be modified. An unknown item gives "".

    NOTES
        CODESET is the name of the multibyte encoding of LC_CTYPE:
        "ISO-8859-1" in the "C"/"POSIX" locale, "UTF-8" in "C.UTF-8".

    EXAMPLE
        if (strcmp(nl_langinfo(CODESET), "UTF-8") == 0)
            ...

    BUGS
        Only the C locale's LC_TIME, LC_NUMERIC and LC_MESSAGES data is
        available.

    SEE ALSO
        nl_langinfo_l(), setlocale(), localeconv()

    INTERNALS

******************************************************************************/
{
    return (char *)__posixc_langinfo(item, __stdc_curlocale());
}
