#ifndef _AROS_TYPES_LOCALE_S_H
#define _AROS_TYPES_LOCALE_S_H

/*
    Copyright (C) 2025-2026, The AROS Development Team. All rights reserved.
    $Id$

    Desc: __locale struct definition
*/

#include <aros/types/size_t.h>
#include <aros/types/wchar_t.h>
#include <aros/types/wctype_t.h>
#include <aros/types/wctrans_t.h>

struct __lc_named;
struct __unidata;

struct __locale {
    const char              *__lc_name;
    size_t                  __lc_mb_max;
    const struct __wctrans  *__lc_wctrans_list;

    int                     __lc_tbl_size;
    const wctype_t          *__lc_tbl_clsfy;
    const wchar_t           *__lc_tbl_u2l;
    const wchar_t           *__lc_tbl_l2u;

    /* Fields above this line are read by inline code (posixc <ctype.h>
       *_l functions) and by objects in libstdc.a: never reorder, retype or
       remove them. New fields go at the end; the runtime allocates every
       locale object, programs only hold pointers.

       The fields above describe LC_CTYPE: __lc_tbl_* are indexed by byte
       ((unsigned char)c) in that category's encoding. */

    /* The named locale each category was taken from, indexed by LC_*
       (LC_ALL unused). Private to the C runtime. */
    const struct __lc_named *__lc_cat[7];
    /* Wide character classification and case mapping, for an LC_CTYPE
       other than C/POSIX. Private to the C runtime. */
    const struct __unidata  *__lc_uni;
};

#endif /* _AROS_TYPES_LOCALE_S_H */
