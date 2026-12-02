/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    POSIX.1-2008 function duplocale().
*/

#include <errno.h>
#include <locale.h>

#include "__posixc_locale.h"

/*****************************************************************************

    NAME */
#include <locale.h>

        locale_t duplocale(

/*  SYNOPSIS */
        locale_t loc)

/*  FUNCTION
        Returns a copy of a locale object.

    INPUTS
        loc - a locale object, or LC_GLOBAL_LOCALE for a copy of the
              current global locale

    RESULT
        The copy, or 0 with errno set.

    NOTES
        Locale objects are immutable and shared (see newlocale()), so a
        copy of an object is another reference to it; release it with
        freelocale() like the original. A copy of the global locale is an
        object with the categories it has at the time of the call.

    EXAMPLE

    BUGS

    SEE ALSO
        newlocale(), freelocale(), uselocale()

    INTERNALS

******************************************************************************/
{
    if(loc == (locale_t)0) {
        errno = EINVAL;
        return (locale_t)0;
    }
    if(loc != LC_GLOBAL_LOCALE)
        return __posixc_locale_ref(loc);
    return __posixc_locale_new(0, "C", LC_GLOBAL_LOCALE);
}
