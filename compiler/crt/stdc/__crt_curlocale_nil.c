/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    Linklib only: posixc's <ctype.h> asks posixc.library for the calling
    thread's locale (uselocale()). Code compiled with posixc's headers but
    linked without posixc.library (-noposixc) has no per-thread locales:
    this stands in, and the global locale is used. In a normal link posixc's
    own stub comes first and is used. stdc.static has its own
    (__stdc_static_curlocale.c).
    (One function per file, so this and posixc's are never both linked.)
*/

#include <locale.h>

locale_t __crt_curlocale(void)
{
    return (locale_t)0;
}
