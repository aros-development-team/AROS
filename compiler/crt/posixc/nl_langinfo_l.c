/*
    Copyright (C) 2025-2026, The AROS Development Team. All rights reserved.

    POSIX.1-2008 function nl_langinfo_l().
*/

#include <langinfo.h>
#include <locale.h>

#include "__locale.h"
#include "__langinfo.h"

/*****************************************************************************

    NAME */
#include <langinfo.h>

        char *nl_langinfo_l(

/*  SYNOPSIS */
        nl_item item,
        locale_t locale)

/*  FUNCTION
        Returns a string describing an aspect of a locale object.

    INPUTS
        item   - as for nl_langinfo()
        locale - a locale from newlocale(), or LC_GLOBAL_LOCALE for the
                 current locale

    RESULT
        The string, which must not be modified.

    NOTES

    EXAMPLE

    BUGS
        As nl_langinfo().

    SEE ALSO
        nl_langinfo(), newlocale()

    INTERNALS

******************************************************************************/
{
    if(locale == LC_GLOBAL_LOCALE || locale == (locale_t)0)
        return (char *)__posixc_langinfo(item, __stdc_globallocale());
    return (char *)__posixc_langinfo(item, locale);
}
