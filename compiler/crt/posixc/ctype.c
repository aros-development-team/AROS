/*
    Copyright (C) 2025-2026, The AROS Development Team. All rights reserved.
    $Id$

    Desc: Stub locale aware ctype functions for inclusion in the linklib only.
		    used when inlines cannot be.

    Lang: english
*/

#define POSIXC_NOINLINE_CTYPE

#include <locale.h>
#include <ctype.h>
#include <aros/types/locale_s.h>

int isupper_l(int c, locale_t loc)
{
    return (__get_lctype(loc, c) & _ctype_upper) != 0;
}

int islower_l(int c, locale_t loc)
{
    return (__get_lctype(loc, c) & _ctype_lower) != 0;
}

int isalpha_l(int c, locale_t loc)
{
    return (__get_lctype(loc, c) & _ctype_alpha) != 0;
}

int isdigit_l(int c, locale_t loc)
{
    return (__get_lctype(loc, c) & _ctype_digit) != 0;
}

int isxdigit_l(int c, locale_t loc)
{
    return (__get_lctype(loc, c) & _ctype_xdigit) != 0;
}

int isspace_l(int c, locale_t loc)
{
    return (__get_lctype(loc, c) & _ctype_space) != 0;
}

int isprint_l(int c, locale_t loc)
{
    return (__get_lctype(loc, c) & _ctype_print) != 0;
}

int isgraph_l(int c, locale_t loc)
{
    return (__get_lctype(loc, c) & _ctype_graph) != 0;
}

int isblank_l(int c, locale_t loc)
{
    return (__get_lctype(loc, c) & _ctype_blank) != 0;
}

int iscntrl_l(int c, locale_t loc)
{
    return (__get_lctype(loc, c) & _ctype_cntrl) != 0;
}

int ispunct_l(int c, locale_t loc)
{
    return (__get_lctype(loc, c) & _ctype_punct) != 0;
}

int isalnum_l(int c, locale_t loc)
{
    return (__get_lctype(loc, c) & (_ctype_alpha | _ctype_digit)) != 0;
}

int toupper_l(int c, locale_t loc)
{
    if(__is_lglobal(loc))
        return (unsigned)c <= 255 ? (int)(*__ctype_toupper_ptr)[c] : c;
    if((unsigned)c < (unsigned)loc->__lc_tbl_size && loc->__lc_tbl_l2u)
        return loc->__lc_tbl_l2u[(unsigned char)c];
    return c;
}

int tolower_l(int c, locale_t loc)
{
    if(__is_lglobal(loc))
        return (unsigned)c <= 255 ? (int)(*__ctype_tolower_ptr)[c] : c;
    if((unsigned)c < (unsigned)loc->__lc_tbl_size && loc->__lc_tbl_u2l)
        return loc->__lc_tbl_u2l[(unsigned char)c];
    return c;
}
