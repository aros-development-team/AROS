/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    The character encodings (LC_CTYPE codecs) of the C runtime, and lookup
    by name or IANA MIBenum; and the other data stdc gets from
    charset.library.

    ISO-8859-1 (the C locale's byte mapping) and UTF-8 (an algorithm, not a
    table) are built in. Every other encoding comes from charset.library,
    which loads each from LOCALE:Charsets once for all its users; stdc maps
    the library's tables directly. An encoding stdc has obtained is held
    until stdc.library is expunged, so the encoding pointers locale objects
    and streams hold never dangle.
*/

#include <aros/debug.h>
#include <exec/lists.h>
#include <exec/memory.h>
#include <libraries/charset.h>
#include <proto/exec.h>

/* charset.library's base: shared by every opener of stdc.library, and not
   opened by autoinit (stdc opens it on first need) */
#define CharsetBase __lc_CharsetBase
#include <proto/charset.h>

#include <stddef.h>
#include <string.h>

#include "__stdc_intbase.h"
#include "__locale.h"

/* stdc maps charset.library's tables without copying them */
_Static_assert(sizeof(struct __enc_rev) == sizeof(struct CharsetFromUCS) &&
               offsetof(struct __enc_rev, ucs) == offsetof(struct CharsetFromUCS, cf_UCS) &&
               offsetof(struct __enc_rev, byte) == offsetof(struct CharsetFromUCS, cf_Byte),
               "struct __enc_rev must match struct CharsetFromUCS");
_Static_assert(sizeof(struct __uni_range) == sizeof(struct UnicodeClassRange) &&
               offsetof(struct __uni_range, first) == offsetof(struct UnicodeClassRange, ucr_First) &&
               offsetof(struct __uni_range, last) == offsetof(struct UnicodeClassRange, ucr_Last) &&
               offsetof(struct __uni_range, flags) == offsetof(struct UnicodeClassRange, ucr_Flags),
               "struct __uni_range must match struct UnicodeClassRange");
_Static_assert(sizeof(struct __uni_casemap) == sizeof(struct UnicodeCaseRun) &&
               offsetof(struct __uni_casemap, first) == offsetof(struct UnicodeCaseRun, ucc_First) &&
               offsetof(struct __uni_casemap, delta) == offsetof(struct UnicodeCaseRun, ucc_Delta) &&
               offsetof(struct __uni_casemap, len) == offsetof(struct UnicodeCaseRun, ucc_Count) &&
               offsetof(struct __uni_casemap, stride) == offsetof(struct UnicodeCaseRun, ucc_Stride),
               "struct __uni_casemap must match struct UnicodeCaseRun");
_Static_assert(_WCTYPE_UPPER == CHCF_UPPER &&_WCTYPE_LOWER == CHCF_LOWER &&
               _WCTYPE_ALPHA == CHCF_ALPHA &&_WCTYPE_DIGIT == CHCF_DIGIT &&
               _WCTYPE_XDIGIT == CHCF_XDIGIT &&_WCTYPE_SPACE == CHCF_SPACE &&
               _WCTYPE_PRINT == CHCF_PRINT &&_WCTYPE_GRAPH == CHCF_GRAPH &&
               _WCTYPE_BLANK == CHCF_BLANK &&_WCTYPE_CNTRL == CHCF_CNTRL &&
               _WCTYPE_PUNCT == CHCF_PUNCT, "_WCTYPE_* must match CHCF_*");

struct Library *__lc_CharsetBase;
static int __lc_charset_tried;
static const struct UnicodeData *__lc_unicode_held;

/* ISO-8859-1 is also the encoding of the C/POSIX locale: every byte is a
   character, byte b being U+00b (POSIX.1-2024 requires all 256 byte values
   to be valid characters of the POSIX locale and leaves their mapping to the
   implementation). */
const struct __encoding __enc_latin1 = {
    "ISO-8859-1", "ISO_8859-1\0LATIN1\0L1\0CP819\0IBM819\0\0",
    4, __ENC_8BIT, 1, NULL, NULL, 0, NULL, NULL, NULL
};

const struct __encoding __enc_utf8 = {
    "UTF-8", "\0",
    106, __ENC_UTF8, 4, NULL, NULL, 0, NULL, NULL, NULL
};

static const struct __encoding *const __enc_builtin[] = {
    &__enc_latin1,
    &__enc_utf8,
    NULL
};

/* An encoding from charset.library */
struct __enc_file {
    struct MinNode              node;
    struct __encoding           enc;
    const struct CharsetInfo    *ci;
};

static struct MinList __enc_loaded;

void __enc_init(void)
{
    NEWLIST((struct List *)&__enc_loaded);
}

void __enc_expunge(void)
{
    struct __enc_file *f, *tmp;

    ForeachNodeSafe(&__enc_loaded, f, tmp) {
        ReleaseCharset(f->ci);
        FreeVec(f);
    }
    if(__lc_unicode_held)
        ReleaseUnicodeData(__lc_unicode_held);
    __lc_unicode_held = NULL;
    if(CharsetBase)
        CloseLibrary(CharsetBase);
    CharsetBase = NULL;
    __lc_charset_tried = 0;
}

/* charset.library, opened on first need. Without it only the built-in
   data is available. */
static int __lc_charset(void)
{
    ObtainSemaphore(&__lc_sem);
    if(!__lc_charset_tried) {
        __lc_charset_tried = 1;
        if(!(CharsetBase = OpenLibrary(CHARSETNAME, 1)))
            D(bug("[%s] no %s: only C/POSIX and UTF-8 data\n", STDCNAME, CHARSETNAME));
    }
    ReleaseSemaphore(&__lc_sem);
    return CharsetBase != NULL;
}

/* Compare charset names the way IANA and glibc do in practice: case
   insensitively, ignoring '-', '_', '.' and ' ' (so "UTF-8", "utf8" and
   "UTF_8" are all the same name). */
static int __enc_namecmp(const char *a, const char *b, size_t alen)
{
    const char *aend = a + alen;

    for(;;) {
        while(a < aend && (*a == '-' || *a == '_' || *a == '.' || *a == ' '))
            a++;
        while(*b == '-' || *b == '_' || *b == '.' || *b == ' ')
            b++;
        if(a == aend || *b == '\0')
            return !(a == aend && *b == '\0');
        {
            char ca = *a, cb = *b;

            if(ca >= 'a' && ca <= 'z')
                ca -= 'a' - 'A';
            if(cb >= 'a' && cb <= 'z')
                cb -= 'a' - 'A';
            if(ca != cb)
                return 1;
        }
        a++;
        b++;
    }
}

static int __enc_matches(const struct __encoding *e, const char *name, size_t len)
{
    const char *alias;

    if(__enc_namecmp(name, e->name, len) == 0)
        return 1;
    for(alias = e->aliases; *alias; alias += strlen(alias) + 1)
        if(__enc_namecmp(name, alias, len) == 0)
            return 1;
    return 0;
}

/* The encodings already known (built in or loaded) */
static const struct __encoding *__enc_known(const char *name, size_t len, unsigned int mibenum)
{
    struct __enc_file *f;

    for(int i = 0; __enc_builtin[i]; i++)
        if(name ? __enc_matches(__enc_builtin[i], name, len) : __enc_builtin[i]->mibenum == mibenum)
            return __enc_builtin[i];
    ForeachNode(&__enc_loaded, f) {
        if(name ? __enc_matches(&f->enc, name, len) : f->enc.mibenum == mibenum)
            return &f->enc;
    }
    return NULL;
}

/* name need not be NUL-terminated: the codeset part of a locale name ends at
   '@' or the end of the string */
static const struct __encoding *__enc_lookup(const char *name, size_t len, unsigned int mibenum)
{
    const struct __encoding *e;
    const struct CharsetInfo *ci;
    struct __enc_file *f, *other;
    char buf[64];

    ObtainSemaphore(&__lc_sem);
    e = __enc_known(name, len, mibenum);
    ReleaseSemaphore(&__lc_sem);
    if(e || !__lc_charset())
        return e;

    /* charset.library may read the disk: not under __lc_sem */
    if(name) {
        if(len >= sizeof(buf))
            return NULL;
        memcpy(buf, name, len);
        buf[len] = '\0';
        ci = ObtainCharset((CONST_STRPTR)buf);
    } else
        ci = ObtainCharsetMIB(mibenum);
    if(!ci)
        return NULL;
    if(ci->ci_Kind != CHK_8BIT || ci->ci_MIBenum > 0xFFFF || !(f = AllocVec(sizeof(*f), MEMF_PUBLIC | MEMF_CLEAR))) {
        ReleaseCharset(ci);
        return NULL;
    }

    f->ci = ci;
    f->enc.name = (const char *)ci->ci_Name;
    f->enc.aliases = (const char *)ci->ci_Aliases;
    f->enc.mibenum = (uint16_t)ci->ci_MIBenum;
    f->enc.kind = __ENC_8BIT;
    f->enc.mb_max = 1;
    f->enc.to_ucs = ci->ci_ToUCS;
    f->enc.from_ucs = (const struct __enc_rev *)ci->ci_FromUCS;
    f->enc.from_ucs_count = ci->ci_FromUCSCount;
    f->enc.byte_cls = ci->ci_Classes;
    f->enc.byte_upper = ci->ci_ToUpper;
    f->enc.byte_lower = ci->ci_ToLower;

    /* Another thread may have got the same set meanwhile (by another of
       its names): charset.library hands out one copy, so compare that */
    ObtainSemaphore(&__lc_sem);
    ForeachNode(&__enc_loaded, other) {
        if(other->ci == ci) {
            ReleaseSemaphore(&__lc_sem);
            ReleaseCharset(ci);
            FreeVec(f);
            return &other->enc;
        }
    }
    AddTail((struct List *)&__enc_loaded, (struct Node *)f);
    ReleaseSemaphore(&__lc_sem);
    D(bug("[%s] encoding %s (MIBenum %u) from %s\n", STDCNAME, f->enc.name, f->enc.mibenum, CHARSETNAME));
    return &f->enc;
}

const struct __encoding *__enc_find(const char *name)
{
    return name ? __enc_lookup(name, strcspn(name, "@"), 0) : NULL;
}

const struct __encoding *__enc_find_mib(unsigned int mibenum)
{
    return mibenum ? __enc_lookup(NULL, 0, mibenum) : NULL;
}

/* The Unicode classes and case mappings, from charset.library. Called
   once, not under __lc_sem (it may read the disk). */
int __uni_load(struct __unidata *u)
{
    const struct UnicodeData *ud;

    if(!__lc_charset() || !(ud = ObtainUnicodeData()))
        return 0;
    __lc_unicode_held = ud;
    u->cls = (const struct __uni_range *)ud->ud_Classes;
    u->cls_count = ud->ud_ClassCount;
    u->toupper = (const struct __uni_casemap *)ud->ud_ToUpper;
    u->toupper_count = ud->ud_ToUpperCount;
    u->tolower = (const struct __uni_casemap *)ud->ud_ToLower;
    u->tolower_count = ud->ud_ToLowerCount;
    return 1;
}

/* A language's codeset from ENV:Sys/charsets.prefs (charset.library's
   LanguageCharset()): 2 for the language's own entry, 1 for the default
   entry, 0 for neither. */
int __lc_language_charset(const char *language, unsigned long *mibenum, char *name, size_t namesize)
{
    ULONG mib = 0, r;

    if(!__lc_charset())
        return 0;
    r = LanguageCharset((CONST_STRPTR)language, &mib, (STRPTR)name, namesize);
    if(r == LCS_NONE)
        return 0;
    *mibenum = mib;
    return r == LCS_LANGUAGE ? 2 : 1;
}
