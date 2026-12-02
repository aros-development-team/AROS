/*
    Copyright (C) 2025-2026, The AROS Development Team. All rights reserved.

    POSIX.1-2008 function newlocale().
*/

#include <errno.h>
#include <locale.h>

#include "__posixc_locale.h"

/*****************************************************************************

    NAME */
#include <locale.h>

        locale_t newlocale(

/*  SYNOPSIS */
        int category_mask,
        const char *locale_name,
        locale_t base)

/*  FUNCTION
        Returns a locale object whose categories in category_mask come from
        locale_name and the others from base (or from the "C" locale if
        base is 0).

    INPUTS
        category_mask - LC_*_MASK bits, LC_ALL_MASK for all categories
        locale_name   - a locale name as for setlocale(): "C", "POSIX",
                        "C.UTF-8", "C.<codeset>", "" for the locale the
                        environment selects, or a composite name returned by
                        setlocale(LC_ALL, NULL)
        base          - a locale object to take the other categories from,
                        or 0

    RESULT
        The locale object, or 0 with errno set: EINVAL for an invalid
        category_mask, locale_name or base, ENOENT if a category cannot be
        provided, ENOMEM.

    NOTES
        "" takes each category from the environment, as setlocale() does.

        posixc.library owns the objects and counts the references to
        them: release each one with freelocale(). On success the reference
        to base is passed on to the result (base must not be used or freed
        afterwards); on failure base is untouched. Objects are immutable,
        and requests for the same combination of categories share one.

    EXAMPLE
        locale_t utf8 = newlocale(LC_CTYPE_MASK, "C.UTF-8", (locale_t)0);
        iswalpha_l(0xE9, utf8);     // non-zero

    BUGS
        Only the locales setlocale() supports can be named; see setlocale().

    SEE ALSO
        duplocale(), freelocale(), uselocale(), setlocale()

    INTERNALS

******************************************************************************/
{
    locale_t loc;

    if(category_mask & ~LC_ALL_MASK || locale_name == NULL || base == LC_GLOBAL_LOCALE) {
        errno = EINVAL;
        return (locale_t)0;
    }
    if(base && !__posixc_locale_ref(base))
        return (locale_t)0;
    loc = __posixc_locale_new(category_mask, locale_name, base);
    if(base) {
        __posixc_locale_unref(base);    /* the extra reference taken above */
        if(loc)
            __posixc_locale_unref(base);    /* the caller's, passed on to loc */
    }
    return loc;
}
