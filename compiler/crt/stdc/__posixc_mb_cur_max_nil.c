/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    Linklib only: posixc's <stdlib.h> and <limits.h> ask posixc.library for
    MB_CUR_MAX in the calling thread's locale (uselocale()). Code compiled
    with posixc's headers but linked without posixc.library (-noposixc, or
    -static with stdc.static) has no per-thread locales: this stands in,
    with the global locale's value. In a normal link posixc's own stub
    comes first and is used.
*/

#include <stdlib.h>

int __stdc_mb_cur_max(void);

int __posixc_mb_cur_max(void)
{
    return __stdc_mb_cur_max();
}
