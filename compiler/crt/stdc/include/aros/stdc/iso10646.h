#ifndef _AROS_STDC_ISO10646_H
#define _AROS_STDC_ISO10646_H

/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    __STDC_ISO_10646__ (C11 6.10.8.2): wchar_t values are ISO 10646 code
    points in every locale. Its value is the Unicode version of the C
    runtime's classification tables (Unicode 17.0, September 2025); update it
    with compiler/crt/stdc's UnicodeData.txt.

    It is defined here rather than with wchar_t because the AROS gcc
    toolchain replaces <aros/types/wchar_t.h> with its own.
*/

#if !defined(__STDC_ISO_10646__) && defined(__WCHAR_MAX__) && __WCHAR_MAX__ >= 0x10FFFF
#define __STDC_ISO_10646__ 202509L
#endif

#endif /* _AROS_STDC_ISO10646_H */
