/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    stdc.static only: posixc's <ctype.h> asks posixc.library for the calling
    thread's locale (uselocale()). Code linked statically has no
    posixc.library and so no per-thread locales: the global locale is used.
*/

#include <locale.h>

locale_t __crt_curlocale(void)
{
    return (locale_t)0;
}
