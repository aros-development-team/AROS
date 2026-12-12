#ifndef _AROS_TYPES_WCHAR_T_H
#define _AROS_TYPES_WCHAR_T_H

/*
    Copyright (C) 2010-2026, The AROS Development Team. All rights reserved.
    $Id$

    Desc: wchar_t definition for the AROS standard C library implementation.

    This header defines wchar_t as part of the AROS standard C runtime library.
    It provides a 32-bit unsigned integer type to represent wide characters,
    enabling full Unicode support (U+0000 to U+10FFFF) consistent with UCS-4.

    wchar_t values are Unicode code points in every locale: each locale's
    multibyte encoding (single-byte ISO-8859-1 in the "C" locale, UTF-8 in
    "C.UTF-8", the codeset of the native locale) maps its characters to and
    from Unicode. __STDC_ISO_10646__ states this (aros/stdc/iso10646.h).

    NOTE:
        - wchar_t is 32 bits wide (UCS-4) on every AROS target; the
          compilers predefine __WCHAR_TYPE__.
        - In hosted environments where wchar_t is predefined by the compiler or
          system headers, this header may be conditionally excluded.
 */

#include <aros/stdc/iso10646.h>

#ifndef __cplusplus

#ifndef __WCHAR_TYPE__
# include <aros/types/int_t.h>
# if defined(__WCHAR_MAX__) && __WCHAR_MAX__ > 255
/* AROS policy: UCS-4 capable */
#  define __WCHAR_TYPE__ uint32_t
# else
#  define __WCHAR_TYPE__ char
# endif
#endif
typedef __WCHAR_TYPE__ wchar_t;

#if defined(__WCHAR_MAX__)
#if __WCHAR_MAX__ >= 0x10FFFF
#define MAX_UNICODE 0x10FFFF
#else
#define MAX_UNICODE __WCHAR_MAX__
#endif
#else
#define MAX_UNICODE 0xFF
#endif

#endif

#endif /* _AROS_TYPES_WCHAR_T_H */
