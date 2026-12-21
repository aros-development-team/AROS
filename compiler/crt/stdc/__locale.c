/*
    Copyright (C) 2025-2026, The AROS Development Team. All rights reserved.

    Locale objects: the named locales, their byte classification tables,
    the global locale of each library base, and newlocale()'s objects.
*/

#include <aros/debug.h>
#include <aros/symbolsets.h>
#include <exec/lists.h>
#include <exec/semaphores.h>
#include <proto/exec.h>
#include <proto/dos.h>

#include <string.h>
#include <locale.h>
#include <errno.h>

#define STDC_NOINLINE_WCTYPE
#include <wctype.h>

#include "__stdc_intbase.h"
#include "__locale.h"
#include "debug.h"

/* The C locale's LC_TIME names (strftime()) */
CONST_STRPTR DefaultAbDay[7] = {"Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat"};
CONST_STRPTR DefaultDay[7]   = {"Sunday", "Monday", "Tuesday", "Wednesday", "Thursday", "Friday", "Saturday"};
CONST_STRPTR DefaultAbMon[12] = {
    "Jan", "Feb", "Mar", "Apr", "May", "Jun",
    "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"
};
CONST_STRPTR DefaultMon[12] = {
    "January", "February", "March", "April", "May", "June",
    "July", "August", "September", "October", "November", "December"
};
CONST_STRPTR DefaultAM = "AM";
CONST_STRPTR DefaultPM = "PM";

/* Static table for known transformations */
static const struct __wctrans stdc_wctrans_list[] = {
    { "tolower", towlower },
    { "toupper", towupper },
    { NULL, NULL }
};

/* The Unicode classes and case mappings of the locales other than C/POSIX:
   the built-in ASCII tables until the first such locale is made, then the
   tables from LOCALE:Charsets/Unicode.uctbl (or still ASCII, if that cannot
   be read). See __lc_need_unicode(). */
struct __unidata __lc_unidata;
static int __lc_unicode_tried;

static struct __lc_bytetab __lc_bytes_posix;
static struct __lc_bytetab __lc_bytes_utf8;
static int __lc_bytes_utf8_ready;

const struct __lc_named __lc_named_C = {
    { NULL, NULL }, "C", __LCF_POSIX, &__enc_latin1, &__lc_bytes_posix, NULL, NULL
};

const struct __lc_named __lc_named_C_UTF8 = {
    { NULL, NULL }, "C.UTF-8", 0, &__enc_utf8, &__lc_bytes_utf8, NULL, NULL
};

/* Named locales and newlocale() objects created at run time. They are
   immutable and live until the library is expunged, so a locale_t or a
   stream that refers to one can never dangle. */
struct SignalSemaphore __lc_sem;
/* The task storage slot posixc's uselocale() uses (see __stdc_curlocale()) */
static LONG __lc_threadslot;
/* The global locale of the root base, which belongs to no program */
static struct __locale __lc_root_global;
/* Serialises the first __lc_need_unicode() calls */
static struct SignalSemaphore __lc_uni_sem;
struct MinList __lc_named_list;

/* Byte tables of the encodings other than C's and C.UTF-8's, made on
   first use */
struct __lc_bytes_node {
    struct MinNode              node;
    const struct __encoding     *enc;
    struct __lc_bytetab         tab;
};
static struct MinList __lc_bytes_list;


static const char *const __lc_catnames[__LC_NCAT] = {
    "LC_ALL", "LC_COLLATE", "LC_CTYPE", "LC_MONETARY", "LC_NUMERIC", "LC_TIME", "LC_MESSAGES"
};

/* The order setlocale(LC_ALL, NULL) lists the categories in */
static const int __lc_catorder[__LC_NCAT - 1] = {
    LC_CTYPE, LC_NUMERIC, LC_TIME, LC_COLLATE, LC_MONETARY, LC_MESSAGES
};

/* Fill the byte tables of an LC_CTYPE. POSIX locales classify only the
   portable character set: their other bytes are characters of no class. */
static void __lc_fill_bytes(struct __lc_bytetab *t, const struct __encoding *enc, int posix)
{
    const struct __unidata *u = posix ? &__uni_ascii : &__lc_unidata;

    /* An encoding from LOCALE:Charsets brings its byte tables along */
    if(!posix && enc->byte_cls) {
        for(int b = 0; b < 256; b++) {
            t->cls[b] = enc->byte_cls[b];
            t->toupper[b] = enc->byte_upper[b];
            t->tolower[b] = enc->byte_lower[b];
            t->ncls[b] = enc->byte_cls[b];
            t->ntoupper[b] = enc->byte_upper[b];
            t->ntolower[b] = enc->byte_lower[b];
        }
        return;
    }

    for(int b = 0; b < 256; b++) {
        unsigned char ch = (unsigned char)b;
        wchar_t wc;
        mbstate_t st = { 0 };
        unsigned int flags = 0;
        int up = b, lo = b;

        if(__enc_mbrtowc(enc, &wc, (const char *)&ch, 1, &st) <= 1 &&
                (!posix || (uint32_t)wc < 0x80)) {
            uint32_t m;
            char out;

            flags = __uni_classify(u, (uint32_t)wc);

            m = __uni_casemap(u->toupper, u->toupper_count, (uint32_t)wc);
            if(m != (uint32_t)wc && __enc_wcrtomb(enc, &out, (wchar_t)m, &st) == 1)
                up = (unsigned char)out;
            m = __uni_casemap(u->tolower, u->tolower_count, (uint32_t)wc);
            if(m != (uint32_t)wc && __enc_wcrtomb(enc, &out, (wchar_t)m, &st) == 1)
                lo = (unsigned char)out;
        }

        t->cls[b] = flags;
        t->toupper[b] = up;
        t->tolower[b] = lo;
        t->ncls[b] = (unsigned short)flags;
        t->ntoupper[b] = (unsigned char)up;
        t->ntolower[b] = (unsigned char)lo;
    }
}


/* Every locale other than C/POSIX classifies with the full Unicode tables:
   get them from charset.library before the first such locale is made (and
   only then, so a program that stays in the C locale never touches the
   disk). Must be called WITHOUT __lc_sem held: the first call may wait for
   the disk, and only callers that want the tables should wait for it. */
void __lc_need_unicode(void)
{
    int tried;

    ObtainSemaphore(&__lc_sem);
    tried = __lc_unicode_tried;
    ReleaseSemaphore(&__lc_sem);
    if(tried)
        return;

    ObtainSemaphore(&__lc_uni_sem);
    if(!__lc_unicode_tried) {
        struct __unidata u;
        int ok = __uni_load(&u);

        if(!ok)
            D(bug("[%s] no Unicode tables: wide character classes are ASCII only\n", STDCNAME));
        ObtainSemaphore(&__lc_sem);
        if(ok)
            __lc_unidata = u;
        if(!__lc_bytes_utf8_ready) {
            __lc_fill_bytes(&__lc_bytes_utf8, &__enc_utf8, 0);
            __lc_bytes_utf8_ready = 1;
        }
        __lc_unicode_tried = 1;
        ReleaseSemaphore(&__lc_sem);
    }
    ReleaseSemaphore(&__lc_uni_sem);
}

/* The byte tables of an encoding, with the full (not POSIX) classes.
   Called with __lc_sem held, after __lc_need_unicode(). */
const struct __lc_bytetab *__lc_bytes_for(const struct __encoding *enc)
{
    struct __lc_bytes_node *n;

    if(enc == &__enc_utf8)
        return &__lc_bytes_utf8;
    ForeachNode(&__lc_bytes_list, n) {
        if(n->enc == enc)
            return &n->tab;
    }
    if(!(n = AllocVec(sizeof(*n), MEMF_PUBLIC)))
        return NULL;
    n->enc = enc;
    __lc_fill_bytes(&n->tab, enc, 0);
    AddTail((struct List *)&__lc_bytes_list, (struct Node *)n);
    return &n->tab;
}

/* Look up or create a run-time named locale with the C conventions.
   Called with __lc_sem held. */
static const struct __lc_named *__lc_intern_named(const char *name, unsigned int flags,
        const struct __encoding *enc)
{
    struct __lc_named *n;
    const struct __lc_bytetab *bytes;
    size_t len = strlen(name) + 1;

    ForeachNode(&__lc_named_list, n) {
        if(strcmp(n->name, name) == 0)
            return n;
    }

    if(!(bytes = __lc_bytes_for(enc)))
        return NULL;
    n = AllocVec(sizeof(*n) + len, MEMF_PUBLIC | MEMF_CLEAR);
    if(!n)
        return NULL;
    n->name = (char *)(n + 1);
    memcpy((char *)n->name, name, len);
    n->flags = flags;
    n->enc = enc;
    n->bytes = bytes;
    AddTail((struct List *)&__lc_named_list, (struct Node *)n);
    return n;
}

/* Does a POSIX name ("pl", "pl_PL", "pl_PL.UTF-8", ...) name the native
   locale (in some codeset)? Returns the named locale, or NULL. Called
   without __lc_sem held. */
static const struct __lc_named *__lc_match_native(int category, const char *name)
{
    const struct __lc_named *native = __lc_native();
    const char *nn, *p, *q;
    const struct __encoding *enc;

    if(!native)
        return NULL;
    nn = native->name;

    /* language[_territory] must match; a missing territory matches any */
    for(p = name, q = nn; *p && *p != '_' && *p != '.' && *p != '@'; p++, q++)
        if(*p != *q)
            return NULL;
    if(*q != '_' && *q != '.')
        return NULL;
    if(*p == '_') {
        if(*q != '_')
            return NULL;
        for(; *p && *p != '.' && *p != '@'; p++, q++)
            if(*p != *q)
                return NULL;
        if(*q != '.')
            return NULL;
    }

    /* The codeset: as named, or the native one */
    if(*p == '.') {
        char cs[32];
        size_t len = strcspn(p + 1, "@");

        if(len >= sizeof(cs))
            return NULL;
        memcpy(cs, p + 1, len);
        cs[len] = '\0';
        if(!(enc = __enc_find(cs)))
            return NULL;
        ObtainSemaphore(&__lc_sem);
        native = __lc_native_variant(native, enc);
        ReleaseSemaphore(&__lc_sem);
        return native;
    }
    if((native->flags & __LCF_NOCODEC) && category == LC_CTYPE)
        return NULL;
    return native;
}

const struct __lc_named *__lc_find_named(int category, const char *name)
{
    const struct __lc_named *found = NULL;
    const char *dot;

    if(!name)
        return NULL;
    if(strcmp(name, "C") == 0 || strcmp(name, "POSIX") == 0)
        return &__lc_named_C;
    if(!__lc_is_posix_name(name))
        return NULL;

    dot = strchr(name, '.');

    /* C.<codeset>: the C conventions with that encoding, and the full
       Unicode character classes (only C/POSIX itself is restricted to the
       portable character set) */
    if(name[0] == 'C' || name[0] == 'P') {
        const struct __encoding *enc = dot ? __enc_find(dot + 1) : NULL;
        char cname[32];

        if(!enc)
            return NULL;
        __lc_need_unicode();
        if(enc == &__enc_utf8)
            return &__lc_named_C_UTF8;
        if(strlen(enc->name) + 3 > sizeof(cname))
            return NULL;
        strcpy(cname, "C.");
        strcat(cname, enc->name);
        ObtainSemaphore(&__lc_sem);
        found = __lc_intern_named(cname, 0, enc);
        ReleaseSemaphore(&__lc_sem);
        return found;
    }

    /* The native locale, in its own or another codeset */
    found = __lc_match_native(category, name);
    if(found)
        return found;

    /* LC_MESSAGES only names the language of messages; the runtime has no
       data for it, so any well formed name with a supported (or no) codeset
       is accepted */
    if(category == LC_MESSAGES) {
        const struct __encoding *enc = dot ? __enc_find(dot + 1) : &__enc_latin1;

        if(!enc)
            return NULL;
        __lc_need_unicode();
        ObtainSemaphore(&__lc_sem);
        found = __lc_intern_named(name, 0, enc);
        ReleaseSemaphore(&__lc_sem);
        return found;
    }

    return NULL;
}

/* Resolve one category of a setlocale()/newlocale() request. "" is the
   native environment (C11 7.11.1.1): the system's locale. posixc's
   setlocale() looks at LC_ALL, LC_<category> and LANG first. */
static const struct __lc_named *__lc_resolve(int category, const char *name)
{
    if(name[0] == '\0') {
        /* Without a system locale, or for LC_CTYPE when the runtime has no
           codec for its codeset, the C locale */
        const struct __lc_named *native = __lc_native();

        if(!native || (category == LC_CTYPE && (native->flags & __LCF_NOCODEC)))
            return &__lc_named_C;
        return native;
    }
    return __lc_find_named(category, name);
}

void __lc_set_categories(struct __locale *loc, const struct __lc_named *const cat[__LC_NCAT])
{
    const struct __lc_named *ctype = cat[LC_CTYPE];

    for(int i = 1; i < __LC_NCAT; i++)
        loc->__lc_cat[i] = cat[i];
    loc->__lc_cat[LC_ALL] = NULL;

    loc->__lc_name = ctype->name;
    loc->__lc_mb_max = ctype->enc->mb_max;
    loc->__lc_wctrans_list = stdc_wctrans_list;
    loc->__lc_tbl_size = 256;
    loc->__lc_tbl_clsfy = ctype->bytes->cls;
    loc->__lc_tbl_u2l = ctype->bytes->tolower;
    loc->__lc_tbl_l2u = ctype->bytes->toupper;
    loc->__lc_uni = (ctype->flags & __LCF_POSIX) ? NULL : &__lc_unidata;
}

const char *__lc_query(const struct __locale *loc, int category, char *buf, size_t bufsize)
{
    size_t pos = 0;
    int same = 1;

    if(category != LC_ALL)
        return loc->__lc_cat[category]->name;

    for(int i = 1; i < __LC_NCAT - 1; i++)
        if(loc->__lc_cat[__lc_catorder[i]] != loc->__lc_cat[__lc_catorder[0]])
            same = 0;
    if(same)
        return loc->__lc_cat[LC_CTYPE]->name;

    /* glibc's composite form, which setlocale(LC_ALL, ...) accepts back */
    for(int i = 0; i < __LC_NCAT - 1; i++) {
        int c = __lc_catorder[i];
        size_t need = strlen(__lc_catnames[c]) + 1 + strlen(loc->__lc_cat[c]->name) + 1;

        if(pos + need >= bufsize)
            return NULL;
        if(i)
            buf[pos++] = ';';
        strcpy(buf + pos, __lc_catnames[c]);
        pos += strlen(__lc_catnames[c]);
        buf[pos++] = '=';
        strcpy(buf + pos, loc->__lc_cat[c]->name);
        pos += strlen(loc->__lc_cat[c]->name);
    }
    buf[pos] = '\0';
    return buf;
}

/* Resolve a setlocale(LC_ALL, ...) or newlocale() request into cat[].
   Categories not in mask are left alone. Returns 0 if any category cannot
   be provided; cat[] is then partly updated and must be discarded. */
static int __lc_resolve_mask(const struct __lc_named *cat[__LC_NCAT], int mask, const char *name)
{
    /* LC_CTYPE=...;LC_NUMERIC=...: the composite name __lc_query() returns */
    if(strchr(name, '=') && strchr(name, ';') != name) {
        const char *p = name;

        while(*p) {
            const char *eq = strchr(p, '='), *end;
            char value[64];
            int c;

            if(!eq)
                return 0;
            end = strchr(eq, ';');
            if(!end)
                end = eq + strlen(eq);
            for(c = 1; c < __LC_NCAT; c++)
                if(strlen(__lc_catnames[c]) == (size_t)(eq - p) &&
                        strncmp(p, __lc_catnames[c], eq - p) == 0)
                    break;
            if(c == __LC_NCAT || (size_t)(end - eq - 1) >= sizeof(value))
                return 0;
            memcpy(value, eq + 1, end - eq - 1);
            value[end - eq - 1] = '\0';
            if(mask & (1 << c)) {
                if(!(cat[c] = __lc_find_named(c, value)))
                    return 0;
            }
            p = *end ? end + 1 : end;
        }
        return 1;
    }

    for(int c = 1; c < __LC_NCAT; c++) {
        if(mask & (1 << c)) {
            if(!(cat[c] = __lc_resolve(c, name)))
                return 0;
        }
    }
    return 1;
}

static void __lc_sync_base(struct StdCIntBase *StdCBase);

/* setlocale() */
char *__lc_setlocale(struct StdCIntBase *StdCBase, int category, const char *name)
{
    /* The program's global locale, shared by all its bases (its pthread
       workers' too) */
    struct __locale *loc = StdCBase->StdCBase.__locale_cur;
    const struct __lc_named *cat[__LC_NCAT];

    if(category < LC_ALL || category >= __LC_NCAT)
        return NULL;

    if(name) {
        for(int c = 0; c < __LC_NCAT; c++)
            cat[c] = loc->__lc_cat[c];
        if(!__lc_resolve_mask(cat, category == LC_ALL ? 0x7E : (1 << category), name))
            return NULL;

        /* All categories resolved: apply them together */
        __lc_set_categories(loc, cat);
        __lc_sync_base(StdCBase);
    }

    return (char *)__lc_query(loc, category, StdCBase->locale_name, sizeof(StdCBase->locale_name));
}

/*****i**********************************************************************

    NAME
        int __stdc_initlocale(

    SYNOPSIS
        locale_t loc, int category_mask, const char *locale, locale_t base)

    FUNCTION
        Fill in a locale object for posixc's newlocale() and duplocale():
        the categories in category_mask from the named locale, the others
        from base (the "C" locale when base is NULL; LC_GLOBAL_LOCALE is
        the program's global locale). The object is posixc's; stdc only
        fills it with its (immutable, library-lifetime) named locales.

    RESULT
        1, or 0 with errno EINVAL (a bad mask or name pointer) or ENOENT
        (a category cannot be resolved), leaving loc unchanged.

******************************************************************************/
int __stdc_initlocale(locale_t loc, int mask, const char *name, locale_t base)
{
    const struct __lc_named *cat[__LC_NCAT];

    if((mask & ~0x7E) || !name || !loc) {
        errno = EINVAL;
        return 0;
    }
    if(base == (locale_t) -1)     /* POSIX LC_GLOBAL_LOCALE */
        base = __stdc_globallocale();
    for(int c = 0; c < __LC_NCAT; c++)
        cat[c] = base ? base->__lc_cat[c] : &__lc_named_C;
    if(!__lc_resolve_mask(cat, mask, name)) {
        errno = ENOENT;
        return 0;
    }
    __lc_set_categories(loc, cat);
    return 1;
}

/* The fields of a base that code built against older headers reads
   directly (MB_CUR_MAX, the <ctype.h> tables): the global locale's */
static void __lc_sync_base(struct StdCIntBase *StdCBase)
{
    const struct __lc_named *ctype = StdCBase->StdCBase.__locale_cur->__lc_cat[LC_CTYPE];

    StdCBase->StdCBase.mb_cur_max = StdCBase->StdCBase.__locale_cur->__lc_mb_max;
    if(ctype->flags & __LCF_POSIX) {
        extern const unsigned short int *const __ctype_b;
        extern const unsigned char *const __ctype_toupper;
        extern const unsigned char *const __ctype_tolower;

        StdCBase->StdCBase.__ctype_b = __ctype_b;
        StdCBase->StdCBase.__ctype_toupper = __ctype_toupper;
        StdCBase->StdCBase.__ctype_tolower = __ctype_tolower;
    } else {
        StdCBase->StdCBase.__ctype_b = ctype->bytes->ncls;
        StdCBase->StdCBase.__ctype_toupper = ctype->bytes->ntoupper;
        StdCBase->StdCBase.__ctype_tolower = ctype->bytes->ntolower;
    }
}

static int __locale_openlib(struct StdCIntBase *StdCBase);

static int __locale_init(struct StdCIntBase *StdCBase)
{
    D(bug("[%s] %s()\n", STDCNAME, __func__));

    __lc_unidata = __uni_ascii;
    __lc_fill_bytes(&__lc_bytes_posix, &__enc_latin1, 1);

    InitSemaphore(&__lc_sem);
    InitSemaphore(&__lc_uni_sem);
    NEWLIST((struct List *)&__lc_named_list);
    NEWLIST((struct List *)&__lc_bytes_list);
    __enc_init();
    /* posixc's uselocale() stores a task's own locale here */
    __lc_threadslot = AllocTaskStorageSlot();

    return __locale_openlib(StdCBase);
}

static void __locale_expunge(struct StdCIntBase *StdCBase)
{
    struct Node *n, *tmp;

    if(__lc_threadslot > 0)
        FreeTaskStorageSlot(__lc_threadslot);
    __lc_threadslot = 0;
    ForeachNodeSafe(&__lc_named_list, n, tmp) {
        FreeVec(n);
    }
    ForeachNodeSafe(&__lc_bytes_list, n, tmp) {
        FreeVec(n);
    }
    __enc_expunge();
}

/* The global locale is the program's: its first base sets it to "C" (C11
   7.11.1.1: "At program startup, the equivalent of setlocale(LC_ALL, "C")
   is executed"), whatever the system's language, and the program's other
   bases (its pthread workers', its vfork() child's) share it. Runs after
   malloc's open hook has found the program (memctx). A base without a
   program (the root base) has one of its own. */
static int __locale_openlib(struct StdCIntBase *StdCBase)
{
    struct __stdc_memctx *ctx = StdCBase->memctx;
    struct __locale *global = ctx ? &ctx->lc_global : &__lc_root_global;
    const struct __lc_named *cat[__LC_NCAT];

    ObtainSemaphore(&__lc_sem);
    if(ctx ? !ctx->lc_ready : !__lc_root_global.__lc_cat[LC_CTYPE]) {
        for(int c = 0; c < __LC_NCAT; c++)
            cat[c] = &__lc_named_C;
        __lc_set_categories(global, cat);
        if(ctx)
            ctx->lc_ready = 1;
    }
    ReleaseSemaphore(&__lc_sem);

    StdCBase->StdCBase.__locale_cur = global;
    StdCBase->StdCBase.__locale_slot = __lc_threadslot;
    __lc_sync_base(StdCBase);
    memset(&StdCBase->mbs_mbrtowc, 0,
           (char *)(&StdCBase->mbs_wcsrtombs + 1) - (char *)&StdCBase->mbs_mbrtowc);
    return 1;
}

ADD2INITLIB(__locale_init, -10);
ADD2EXPUNGELIB(__locale_expunge, -10);
/* After malloc's (0), which finds the program */
ADD2OPENLIB(__locale_openlib, 10);
