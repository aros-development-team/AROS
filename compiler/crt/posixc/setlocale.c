/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    POSIX setlocale(): C's, with the POSIX locale environment.
*/

#include <stdlib.h>
#include <string.h>

#include "__posixc_locale.h"

/* stdc.library's setlocale() */
char *__stdc_setlocale(int category, const char *locale);
const char *__posixc_locale_envname(int category);

/*****************************************************************************

    NAME */
#include <locale.h>

        char *setlocale(

/*  SYNOPSIS */
        int category,
        const char *locale)

/*  FUNCTION
        Sets or queries the program's global locale, as C's setlocale()
        does. The name "" selects, for each category, the locale named by
        the environment variable LC_ALL, else LC_<category> (LC_CTYPE,
        LC_NUMERIC, ...), else LANG, else the system's own locale (the
        Locale preferences).

    INPUTS
        category - LC_ALL or one of the LC_* categories
        locale   - a locale name, "" for the environment's choice, or NULL
                   to query

    RESULT
        The name of the locale now set for the category (for LC_ALL, a
        composite "LC_CTYPE=...;LC_NUMERIC=..." name if the categories
        differ), or NULL if the request cannot be honoured; nothing is
        changed then.

    NOTES
        Variables whose value is not a POSIX locale name are ignored.
        The global locale is shared by all the threads of the program; a
        thread that has its own locale (uselocale()) does not see it.

    SEE ALSO
        newlocale(), uselocale(), localeconv(), nl_langinfo()

******************************************************************************/
{
    char *prev, *r;
    int c;

    if(!locale || *locale || category < LC_ALL || category > LC_MESSAGES)
        return __stdc_setlocale(category, locale);

    if(category != LC_ALL)
        return __stdc_setlocale(category, __posixc_locale_envname(category));

    /* Each category on its own; undo them all if one fails */
    if(!(r = __stdc_setlocale(LC_ALL, NULL)) || !(prev = strdup(r)))
        return NULL;
    for(c = 1; c <= LC_MESSAGES; c++) {
        if(!__stdc_setlocale(c, __posixc_locale_envname(c))) {
            __stdc_setlocale(LC_ALL, prev);
            free(prev);
            return NULL;
        }
    }
    free(prev);
    return __stdc_setlocale(LC_ALL, NULL);
}
