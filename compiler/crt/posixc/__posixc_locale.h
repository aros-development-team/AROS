/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    Private: posixc's locale objects (newlocale(), duplocale(),
    freelocale()) and per-thread locales (uselocale()).
*/
#ifndef ___POSIXC_LOCALE_H
#define ___POSIXC_LOCALE_H

#include <locale.h>

/* Get a reference to an object with these categories from name, the others
   from base (see __stdc_initlocale()). Identical objects are shared. */
locale_t __posixc_locale_new(int mask, const char *name, locale_t base);
/* Take another reference to an object; 0 (EINVAL) if it is not one */
locale_t __posixc_locale_ref(locale_t loc);
/* Drop a reference. Objects nobody refers to any more are destroyed when
   a posixc.library base is closed. Returns 0 (EINVAL) if loc is not one
   of posixc's objects. */
int __posixc_locale_unref(locale_t loc);
/* The calling task's own locale (0: it uses the global locale) */
locale_t __posixc_thread_locale(void);
/* Give the calling task its own locale (0: back to the global locale).
   Returns 0 (EINVAL) if loc is not one of posixc's objects. */
int __posixc_set_thread_locale(locale_t loc);

/* __stdc_initlocale(), with "" taking each category from the environment
   (__posixc_localeenv.c) */
int __posixc_initlocale(locale_t loc, int mask, const char *name, locale_t base);
const char *__posixc_locale_envname(int category);

#endif /* ___POSIXC_LOCALE_H */
