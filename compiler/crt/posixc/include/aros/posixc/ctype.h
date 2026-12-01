#ifndef _POSIXC_CTYPE_H_
#define _POSIXC_CTYPE_H_

/*
    Copyright (C) 2025-2026, The AROS Development Team. All rights reserved.
    $Id$

    Desc: Posix header file ctype.h
    Lang: english
*/

#include <aros/features.h>
#include <aros/system.h>
#include <aros/types/locale_t.h>
#include <aros/types/locale_s.h>

/* The <ctype.h> functions use the calling thread's locale: its own one
   (uselocale()), otherwise the global locale's tables */
#ifdef __cplusplus
extern "C" {
#endif
locale_t __posixc_curlocale(void);
extern const unsigned short int *const *const __ctype_b_ptr;
extern const unsigned char      *const *const __ctype_toupper_ptr;
extern const unsigned char      *const *const __ctype_tolower_ptr;

static __inline__ unsigned short __posixc_ctype_class(int c)
{
    locale_t l = __posixc_curlocale();
    return l ? (unsigned short)l->__lc_tbl_clsfy[c] : (*__ctype_b_ptr)[c];
}
static __inline__ int __posixc_ctype_toupper(int c)
{
    locale_t l = __posixc_curlocale();
    return l ? (int)l->__lc_tbl_l2u[c] : (int)(*__ctype_toupper_ptr)[c];
}
static __inline__ int __posixc_ctype_tolower(int c)
{
    locale_t l = __posixc_curlocale();
    return l ? (int)l->__lc_tbl_u2l[c] : (int)(*__ctype_tolower_ptr)[c];
}
#ifdef __cplusplus
}
#endif
#define __ctype_class(c)        __posixc_ctype_class(c)
#define __ctype_toupper_of(c)   __posixc_ctype_toupper(c)
#define __ctype_tolower_of(c)   __posixc_ctype_tolower(c)

#include <aros/stdc/ctype.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Internal helper macros. LC_GLOBAL_LOCALE ((locale_t)-1) uses the
   global <ctype.h> tables. */
#define __is_lglobal(loc) ((loc) == (locale_t)0 || (loc) == (locale_t)-1)
#define __get_lctype(loc, c) \
    (__is_lglobal(loc) ? ((unsigned)(c) <= 255 ? (*__ctype_b_ptr)[(c)] : 0) : \
     ((unsigned)(c) < (unsigned)(loc)->__lc_tbl_size) ? (loc)->__lc_tbl_clsfy[(unsigned char)(c)] : 0)

#if !defined(POSIXC_NOINLINE) && !defined(POSIXC_NOINLINE_CTYPE)
#define __ctype_make_func_l(__name__, __body__)    \
__header_inline int __name__(int c, locale_t locale)  \
{ __body__ }
#else
#define __ctype_make_func_l(__name__, __body__)    \
int __name__(int c, locale_t locale);
#endif

#if defined(_POSIX_C_SOURCE) && _POSIX_C_SOURCE >= 200809L
#include <aros/types/locale_t.h>
#if !defined(POSIXC_NOINLINE) && !defined(POSIXC_NOINLINE_CTYPE)
#include <aros/types/locale_s.h>
#endif

/* Classification functions */
__ctype_make_func_l(isalpha_l,  return (__get_lctype(locale, c) & _ctype_alpha) != 0;)
__ctype_make_func_l(isdigit_l, return (__get_lctype(locale, c) & _ctype_digit) != 0;)
__ctype_make_func_l(isalnum_l, return (__get_lctype(locale, c) & (_ctype_alpha | _ctype_digit)) != 0;)
__ctype_make_func_l(isspace_l, return (__get_lctype(locale, c) & _ctype_space) != 0;)
__ctype_make_func_l(islower_l, return (__get_lctype(locale, c) & _ctype_lower) != 0;)
__ctype_make_func_l(isupper_l, return (__get_lctype(locale, c) & _ctype_upper) != 0;)
__ctype_make_func_l(iscntrl_l, return (__get_lctype(locale, c) & _ctype_cntrl) != 0;)
__ctype_make_func_l(ispunct_l, return (__get_lctype(locale, c) & _ctype_punct) != 0;)
__ctype_make_func_l(isxdigit_l, return (__get_lctype(locale, c) & _ctype_xdigit) != 0;)
__ctype_make_func_l(isprint_l, return (__get_lctype(locale, c) & _ctype_print) != 0;)
__ctype_make_func_l(isgraph_l, return (__get_lctype(locale, c) & _ctype_graph) != 0;)
__ctype_make_func_l(isblank_l, return (__get_lctype(locale, c) & _ctype_blank) != 0;)

/* Conversion functions */
__ctype_make_func_l(toupper_l, if(__is_lglobal(locale))
                    return (unsigned)c <= 255 ? (int)(*__ctype_toupper_ptr)[c] : c;
                    if((unsigned)c < (unsigned)locale->__lc_tbl_size && locale->__lc_tbl_l2u)
                        return locale->__lc_tbl_l2u[(unsigned char)c];
                        return c;)
        __ctype_make_func_l(tolower_l, if(__is_lglobal(locale))
                            return (unsigned)c <= 255 ? (int)(*__ctype_tolower_ptr)[c] : c;
                            if((unsigned)c < (unsigned)locale->__lc_tbl_size && locale->__lc_tbl_u2l)
                                return locale->__lc_tbl_u2l[(unsigned char)c];
                                return c;)

#endif

#ifdef __cplusplus
            }
#endif

#endif /* _POSIXC_CTYPE_H_ */
