/*
    Copyright (C) 2025-2026, The AROS Development Team. All rights reserved.

    Private: locale objects of the C runtime.

    A struct __locale (locale_t) is a set of categories. Each category comes
    from a named locale (struct __lc_named): "C" (also "POSIX"), "C.UTF-8",
    "C.<codeset>", or the native locale. Named locales are immutable and
    live until stdc.library is expunged. The global locale (setlocale()) is
    the program's: a struct __locale in the program context all its stdc
    bases share (StdCBase.__locale_cur), which setlocale() updates. The
    locale_t objects of newlocale()/duplocale() are posixc.library's, which
    counts references to them and fills them through __stdc_initlocale().
    A task's own locale (posixc's uselocale()) is in the task storage slot
    StdCBase.__locale_slot; __stdc_curlocale() prefers it.

    The fields of struct __locale that old binaries read (__lc_name,
    __lc_mb_max, __lc_tbl_*) always describe the LC_CTYPE category.
*/
#ifndef ___LOCALE_H
#define ___LOCALE_H

#include <aros/debug.h>
#include <exec/nodes.h>
#include <locale.h>
#include <wctype.h>
#include <aros/types/locale_s.h>
#include <proto/task.h>
#include <string.h>
#include <libraries/stdc.h>

#include "__encoding.h"
#include "__unicode.h"

#ifndef LC_MESSAGES
#define LC_MESSAGES     6
#endif
#define __LC_NCAT       7       /* LC_ALL .. LC_MESSAGES */

/* struct __lc_named flags */
#define __LCF_POSIX     0x0001  /* C/POSIX character classes (portable set only) */
#define __LCF_NATIVE    0x0002  /* built from the system's locale.library settings */
#define __LCF_NOCODEC   0x0004  /* native, but its codeset has no codec here:
                                   not usable for LC_CTYPE */

/* Byte classification for one LC_CTYPE: wide-character style tables for
   the locale_t fields, narrow tables for <ctype.h> */
struct __lc_bytetab {
    wctype_t            cls[256];
    wchar_t             toupper[256];
    wchar_t             tolower[256];
    unsigned short      ncls[256];
    unsigned char       ntoupper[256];
    unsigned char       ntolower[256];
};

/* LC_NUMERIC and LC_MONETARY data (struct lconv) */
struct __lc_numeric {
    const char          *decimal_point;
    const char          *thousands_sep;
    const char          *grouping;
    const char          *mon_decimal_point;
    const char          *mon_thousands_sep;
    const char          *mon_grouping;
    const char          *currency_symbol;
    const char          *int_curr_symbol;
    const char          *positive_sign;
    const char          *negative_sign;
    char                frac_digits;
    char                int_frac_digits;
    char                p_cs_precedes;
    char                n_cs_precedes;
    char                p_sep_by_space;
    char                n_sep_by_space;
    char                p_sign_posn;
    char                n_sign_posn;
};

/* LC_TIME names, as Unicode so they can be written in any LC_CTYPE
   encoding (the strings come from locale.library in the native encoding) */
struct __lc_time {
    const wchar_t       *abday[7];
    const wchar_t       *day[7];
    const wchar_t       *abmon[12];
    const wchar_t       *mon[12];
    const wchar_t       *am_pm[2];
};

struct __lc_named {
    struct MinNode              node;
    const char                  *name;
    unsigned int                flags;
    const struct __encoding     *enc;           /* LC_CTYPE: the codeset */
    const struct __lc_bytetab   *bytes;         /* LC_CTYPE: byte classes */
    const struct __lc_numeric   *numeric;       /* LC_NUMERIC/LC_MONETARY data, NULL = C */
    const struct __lc_time      *time;          /* LC_TIME data, NULL = C */
};

extern const struct __lc_named __lc_named_C;
extern const struct __lc_named __lc_named_C_UTF8;
extern struct __unidata __lc_unidata;

/* The LC_CTYPE encoding of a locale object */
static inline const struct __encoding *__locale_enc(const struct __locale *loc)
{
    return loc->__lc_cat[LC_CTYPE]->enc;
}

/* stdc internal */

/* A language's codeset from charsets.prefs, through charset.library: 2 for
   the language's own entry, 1 for the default entry, 0 for neither */
int __lc_language_charset(const char *language, unsigned long *mibenum, char *name,
                          size_t namesize);

struct SignalSemaphore;
extern struct SignalSemaphore __lc_sem;
extern struct MinList __lc_named_list;
void __lc_need_unicode(void);
const struct __lc_bytetab *__lc_bytes_for(const struct __encoding *enc);
const struct __lc_named *__lc_native(void);
const struct __lc_named *__lc_native_variant(const struct __lc_named *native,
        const struct __encoding *enc);
const struct __lc_named *__lc_find_named(int category, const char *name);
struct StdCIntBase;
char *__lc_setlocale(struct StdCIntBase *StdCBase, int category, const char *name);
int __stdc_initlocale(locale_t loc, int mask, const char *name, locale_t base);
void __lc_set_categories(struct __locale *loc, const struct __lc_named *const cat[__LC_NCAT]);
const char *__lc_query(const struct __locale *loc, int category, char *buf, size_t bufsize);

/* A POSIX locale name: language[_territory][.codeset][@modifier], C or
   POSIX. Shared by stdc (setlocale() names) and posixc (the LANG/LC_*
   environment), so native AROS variables that happen to share a name
   (ENV:Language holds "polski") are not taken for one. */
static inline int __lc_is_posix_name(const char *name)
{
    const char *p = name;
    int n;

    if(!name || !*name)
        return 0;

    if(strncmp(p, "POSIX", 5) == 0)
        p += 5;
    else if(*p == 'C')
        p++;
    else {
        for(n = 0; *p >= 'a' && *p <= 'z'; p++)
            n++;
        if(n < 2 || n > 3)
            return 0;
        if(*p == '_') {
            p++;
            if(p[0] >= 'A' && p[0] <= 'Z' && p[1] >= 'A' && p[1] <= 'Z')
                p += 2;
            else if(p[0] >= '0' && p[0] <= '9' && p[1] >= '0' && p[1] <= '9' &&
                    p[2] >= '0' && p[2] <= '9')
                p += 3;
            else
                return 0;
        }
    }

    if(*p == '.') {
        p++;
        for(n = 0; (*p >= 'A' && *p <= 'Z') || (*p >= 'a' && *p <= 'z') ||
                (*p >= '0' && *p <= '9') || *p == '-' || *p == '_'; p++)
            n++;
        if(!n)
            return 0;
    }
    if(*p == '@') {
        p++;
        for(n = 0; (*p >= 'A' && *p <= 'Z') || (*p >= 'a' && *p <= 'z') ||
                (*p >= '0' && *p <= '9'); p++)
            n++;
        if(!n)
            return 0;
    }
    return *p == '\0';
}

/* The program's global locale (setlocale()), from the public part of the
   stdc base */
#define __stdc_globallocale() (__aros_getbase_StdCBase()->__locale_cur)

/* The calling task's current locale: its own one if posixc's uselocale()
   gave it one, otherwise the program's global locale. Used by stdc, stdcio
   and posixc (through the public StdCBase fields); each has the
   TaskResBase genmodule opens. */
extern APTR TaskResBase;
static inline struct __locale *__stdc_curlocale(void)
{
    struct StdCBase *base = __aros_getbase_StdCBase();

    if(base->__locale_slot > 0) {
        struct __locale *own = (struct __locale *)GetTaskStorageSlot(base->__locale_slot);

        if(own)
            return own;
    }
    return base->__locale_cur;
}

/* FIXME (interim): collation is code point order in every locale (byte
   order in the C locale and in UTF-8 and Latin-1 locales). The native
   locale's LC_COLLATE should order by its language's rules; locale.library
   cannot supply them (every language driver uses the English Latin-1
   collation), so the C runtime needs its own collation data. Until then a
   one-off debug notice marks the first collation in a native LC_COLLATE. */
static inline void __lc_collate_notice(const struct __locale *loc, int *warned, const char *fn)
{
    if((loc->__lc_cat[LC_COLLATE]->flags & __LCF_NATIVE) && !__sync_lock_test_and_set(warned, 1))
        bug("%s: LC_COLLATE %s: language collation not implemented, using code point order\n",
            fn, loc->__lc_cat[LC_COLLATE]->name);
}

/* The decimal point of the current LC_NUMERIC */
static inline const unsigned char *__stdc_decimalpoint(void)
{
    const struct __lc_numeric *num = __stdc_curlocale()->__lc_cat[LC_NUMERIC]->numeric;

    return (const unsigned char *)((num && num->decimal_point[0]) ? num->decimal_point : ".");
}

#endif /* ___LOCALE_H */
