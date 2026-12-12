/*
    Copyright (C) 2025-2026, The AROS Development Team. All rights reserved.

    POSIX.1-2008 function uselocale().
*/

#include <locale.h>

#include <errno.h>

#include "__posixc_locale.h"

/*****************************************************************************

    NAME */
#include <locale.h>

        locale_t uselocale(

/*  SYNOPSIS */
        locale_t newloc)

/*  FUNCTION
        Sets or queries the calling thread's locale. A thread's locale is
        the one all the locale-dependent functions it calls use (the
        <ctype.h> and <wctype.h> functions, MB_CUR_MAX and the multibyte
        conversions, printf()/scanf() and strtod(), strftime(),
        localeconv(), nl_langinfo(), ...). A thread starts with the
        program's global locale (setlocale()).

    INPUTS
        newloc - a locale object from newlocale() or duplocale(): the
                 thread uses it from now on; LC_GLOBAL_LOCALE: the thread
                 uses the global locale again; 0: no change

    RESULT
        The thread's locale before the call (LC_GLOBAL_LOCALE if it used
        the global locale), or 0 with errno set and nothing changed: EINVAL
        if newloc is not a locale object, ENOMEM if the thread's record
        cannot be allocated, ENOSYS if stdc.library is older than 0.54 (no
        task storage slot for thread locales).

    NOTES
        A thread's locale is a task's (task.resource task storage). The
        thread holds a reference to the object while it uses it, so the
        object may be freed with freelocale() meanwhile; the reference
        goes when the thread changes locale again, or when it closes its
        posixc.library base (the program ends, the pthread exits).

    SEE ALSO
        newlocale(), duplocale(), freelocale(), setlocale()

*****************************************************************************/
{
    locale_t prev = __posixc_thread_locale();

    if(!prev)
        prev = LC_GLOBAL_LOCALE;
    if(newloc == (locale_t)0)
        return prev;
    if(!__posixc_set_thread_locale(newloc == LC_GLOBAL_LOCALE ? (locale_t)0 : newloc))
        return (locale_t)0;
    return prev;
}
