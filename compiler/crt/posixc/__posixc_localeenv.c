/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    The POSIX locale environment: setlocale(..., "") and newlocale(..., "")
    take each category from LC_ALL, then LC_<category>, then LANG (POSIX.1-2024
    8.2), and from the native locale (stdc's "") when none is set.
*/

#include <stdlib.h>
#include <string.h>
#include <locale.h>

#include "__locale.h"
#include "__posixc_locale.h"

static const char *const __posixc_lcnames[] = {
    "LC_ALL", "LC_COLLATE", "LC_CTYPE", "LC_MONETARY", "LC_NUMERIC", "LC_TIME", "LC_MESSAGES"
};


/* The name the environment selects for a category (LC_COLLATE ..
   LC_MESSAGES), or "" for the native locale */
const char *__posixc_locale_envname(int category)
{
    const char *vars[3] = { "LC_ALL", __posixc_lcnames[category], "LANG" };

    for(int i = 0; i < 3; i++) {
        const char *v = getenv(vars[i]);

        if(__lc_is_posix_name(v))
            return v;
    }
    return "";
}

/* Fill loc as __stdc_initlocale() does, with "" meaning the environment's
   choice for each category */
int __posixc_initlocale(locale_t loc, int mask, const char *name, locale_t base)
{
    struct __locale acc;

    if(!name || *name)
        return __stdc_initlocale(loc, mask, name, base);
    if((mask & ~LC_ALL_MASK) || !loc)
        return __stdc_initlocale(loc, mask, name, base);

    if(!__stdc_initlocale(&acc, 0, "C", base))
        return 0;
    for(int c = 1; c <= LC_MESSAGES; c++)
        if((mask & (1 << c)) && !__stdc_initlocale(&acc, 1 << c, __posixc_locale_envname(c), &acc))
            return 0;
    *loc = acc;
    return 1;
}
