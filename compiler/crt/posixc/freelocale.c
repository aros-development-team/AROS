/*
    Copyright (C) 2025-2026, The AROS Development Team. All rights reserved.

    POSIX.1-2008 function freelocale().
*/

#include "__posixc_locale.h"

/*****************************************************************************

    NAME */
#include <locale.h>

        void freelocale(

/*  SYNOPSIS */
        locale_t loc)

/*  FUNCTION
        Releases a locale object from newlocale() or duplocale().

    INPUTS
        loc - the locale object

    RESULT
        None.

    NOTES
        Drops one reference to the object. posixc.library destroys an
        object nobody refers to any more (no newlocale()/duplocale()
        reference left, no thread using it through uselocale()) when a
        posixc.library base is next closed. LC_GLOBAL_LOCALE, 0 and
        pointers that are not locale objects are ignored.

    EXAMPLE

    BUGS

    SEE ALSO
        newlocale(), duplocale()

    INTERNALS

******************************************************************************/
{
    if(loc && loc != LC_GLOBAL_LOCALE)
        __posixc_locale_unref(loc);
}
