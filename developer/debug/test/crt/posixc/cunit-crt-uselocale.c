/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    CUnit tests for the per-thread locale: uselocale(), the reference
    counted locale objects of newlocale(), duplocale() and freelocale(),
    the global locale a program's threads share, and setlocale(..., "")
    with the POSIX locale environment variables.
*/

#define _GNU_SOURCE
#include <string.h>
#include <stdlib.h>
#include <stdio.h>
#include <errno.h>
#include <locale.h>
#include <langinfo.h>
#include <ctype.h>
#include <wchar.h>
#include <wctype.h>
#include <pthread.h>

#include <CUnit/Basic.h>
#include <CUnit/Automated.h>

/* KOI8-R 0xC1 is U+0430 CYRILLIC SMALL LETTER A, 0xE1 its capital */
#define KOI8_SMALL_A    0xC1
#define KOI8_CAPITAL_A  0xE1

/* Back to the state every test starts from: the C global locale, and the
   calling thread using it */
static void restore_c(void)
{
    uselocale(LC_GLOBAL_LOCALE);
    setlocale(LC_ALL, "C");
}

static void unset_locale_env(void)
{
    unsetenv("LC_ALL");
    unsetenv("LC_CTYPE");
    unsetenv("LC_NUMERIC");
    unsetenv("LANG");
}

int init_suite(void)
{
    unset_locale_env();
    restore_c();
    return 0;
}

int clean_suite(void)
{
    unset_locale_env();
    restore_c();
    return 0;
}

/* ---------------------------------------------------------------------- */
/* Worker threads. CUnit is not thread safe: workers only record what they
   see, the main thread asserts. */

struct gate {
    pthread_mutex_t     lock;
    pthread_cond_t      cond;
    int                 stage;
};

static void gate_init(struct gate *g)
{
    pthread_mutex_init(&g->lock, NULL);
    pthread_cond_init(&g->cond, NULL);
    g->stage = 0;
}

static void gate_destroy(struct gate *g)
{
    pthread_cond_destroy(&g->cond);
    pthread_mutex_destroy(&g->lock);
}

static void gate_set(struct gate *g, int stage)
{
    pthread_mutex_lock(&g->lock);
    g->stage = stage;
    pthread_cond_broadcast(&g->cond);
    pthread_mutex_unlock(&g->lock);
}

static void gate_wait(struct gate *g, int stage)
{
    pthread_mutex_lock(&g->lock);
    while(g->stage < stage)
        pthread_cond_wait(&g->cond, &g->lock);
    pthread_mutex_unlock(&g->lock);
}

struct worker {
    locale_t            use;            /* in: uselocale() this, if not 0 */
    struct gate         *gate;          /* in: report stage 1, then wait for 2 */

    locale_t            initial;        /* out: uselocale(0) on entry */
    locale_t            prev;           /* out: uselocale(use)'s result */
    locale_t            current;        /* out: uselocale(0) after it */
    size_t              mb_cur_max;     /* out */
    size_t              mb_cur_max_late;/* out: after stage 2 */
    int                 isalpha_c1;     /* out: isalpha(0xC1) */
    char                ctype[64];      /* out: setlocale(LC_CTYPE, NULL) */
    char                codeset[32];    /* out: nl_langinfo(CODESET) */
    locale_t            restored;       /* out: uselocale(LC_GLOBAL_LOCALE) */
};

static void copy_str(char *dst, size_t size, const char *src)
{
    if(!src)
        src = "(null)";
    strncpy(dst, src, size - 1);
    dst[size - 1] = '\0';
}

static void *worker_main(void *arg)
{
    struct worker *w = arg;

    w->initial = uselocale((locale_t)0);
    w->prev = w->use ? uselocale(w->use) : (locale_t)0;
    w->current = uselocale((locale_t)0);
    w->mb_cur_max = MB_CUR_MAX;
    w->isalpha_c1 = isalpha(KOI8_SMALL_A) != 0;
    copy_str(w->ctype, sizeof(w->ctype), setlocale(LC_CTYPE, NULL));
    copy_str(w->codeset, sizeof(w->codeset), nl_langinfo(CODESET));

    if(w->gate) {
        gate_set(w->gate, 1);
        gate_wait(w->gate, 2);
    }
    w->mb_cur_max_late = MB_CUR_MAX;
    w->restored = w->use ? uselocale(LC_GLOBAL_LOCALE) : (locale_t)0;
    return NULL;
}

static int run_worker(struct worker *w, pthread_t *thread)
{
    return pthread_create(thread, NULL, worker_main, w);
}

/* ---------------------------------------------------------------------- */

/* A thread starts using the global locale */
void test_initial(void)
{
    CU_ASSERT_PTR_EQUAL(uselocale((locale_t)0), LC_GLOBAL_LOCALE);
    CU_ASSERT_PTR_EQUAL(uselocale((locale_t)0), LC_GLOBAL_LOCALE);
    CU_ASSERT_EQUAL(MB_CUR_MAX, 1);
    CU_ASSERT_STRING_EQUAL(setlocale(LC_ALL, NULL), "C");
    CU_ASSERT_STRING_EQUAL(nl_langinfo(CODESET), "ISO-8859-1");
}

/* The thread's own locale is the one the locale dependent functions use,
   and uselocale() returns the locale it replaces */
void test_thread_locale(void)
{
    locale_t koi8, utf8;
    mbstate_t st;
    wchar_t wc;
    char buf[8];

    koi8 = newlocale(LC_ALL_MASK, "C.KOI8-R", (locale_t)0);
    CU_ASSERT_PTR_NOT_NULL_FATAL(koi8);
    utf8 = newlocale(LC_CTYPE_MASK, "C.UTF-8", (locale_t)0);
    CU_ASSERT_PTR_NOT_NULL_FATAL(utf8);

    /* C: byte b is U+00b, ASCII classes only */
    CU_ASSERT_FALSE(isalpha(KOI8_SMALL_A));
    CU_ASSERT_EQUAL(toupper(KOI8_SMALL_A), KOI8_SMALL_A);
    CU_ASSERT_FALSE(iswalpha(0x430));
    CU_ASSERT_STRING_EQUAL(nl_langinfo(CODESET), "ISO-8859-1");

    /* KOI8-R */
    CU_ASSERT_PTR_EQUAL(uselocale(koi8), LC_GLOBAL_LOCALE);
    CU_ASSERT_PTR_EQUAL(uselocale((locale_t)0), koi8);
    CU_ASSERT_EQUAL(MB_CUR_MAX, 1);
    CU_ASSERT_TRUE(isalpha(KOI8_SMALL_A));
    CU_ASSERT_TRUE(islower(KOI8_SMALL_A));
    CU_ASSERT_FALSE(isupper(KOI8_SMALL_A));
    CU_ASSERT_EQUAL(toupper(KOI8_SMALL_A), KOI8_CAPITAL_A);
    CU_ASSERT_EQUAL(tolower(KOI8_CAPITAL_A), KOI8_SMALL_A);
    CU_ASSERT_EQUAL(toupper('a'), 'A');
    CU_ASSERT_TRUE(iswalpha(0x430));
    CU_ASSERT_EQUAL(towupper(0x430), 0x410);
    memset(&st, 0, sizeof(st));
    wc = 0;
    CU_ASSERT_EQUAL(mbrtowc(&wc, "\xC1", 1, &st), 1);
    CU_ASSERT_EQUAL(wc, 0x430);
    CU_ASSERT_STRING_EQUAL(nl_langinfo(CODESET), "KOI8-R");
    /* The global locale is untouched */
    CU_ASSERT_STRING_EQUAL(setlocale(LC_CTYPE, NULL), "C");

    /* UTF-8 */
    CU_ASSERT_PTR_EQUAL(uselocale(utf8), koi8);
    CU_ASSERT_PTR_EQUAL(uselocale((locale_t)0), utf8);
    CU_ASSERT_EQUAL(MB_CUR_MAX, 4);
    CU_ASSERT_FALSE(isalpha(KOI8_SMALL_A));     /* not a character in UTF-8 */
    CU_ASSERT_TRUE(iswalpha(0x430));
    memset(&st, 0, sizeof(st));
    wc = 0;
    CU_ASSERT_EQUAL(mbrtowc(&wc, "\xD0\xB0", 2, &st), 2);
    CU_ASSERT_EQUAL(wc, 0x430);
    memset(&st, 0, sizeof(st));
    wc = 0;
    CU_ASSERT_EQUAL(mbrtowc(&wc, "\xE2\x82\xAC", 3, &st), 3);
    CU_ASSERT_EQUAL(wc, 0x20AC);
    memset(&st, 0, sizeof(st));
    memset(buf, 0, sizeof(buf));
    CU_ASSERT_EQUAL(wcrtomb(buf, 0x20AC, &st), 3);
    CU_ASSERT_EQUAL(memcmp(buf, "\xE2\x82\xAC", 3), 0);
    memset(&st, 0, sizeof(st));
    CU_ASSERT_EQUAL(wcrtomb(buf, 0x430, &st), 2);
    CU_ASSERT_EQUAL(memcmp(buf, "\xD0\xB0", 2), 0);
    CU_ASSERT_STRING_EQUAL(nl_langinfo(CODESET), "UTF-8");
    CU_ASSERT_STRING_EQUAL(setlocale(LC_CTYPE, NULL), "C");

    /* Back to the global locale: C again */
    CU_ASSERT_PTR_EQUAL(uselocale(LC_GLOBAL_LOCALE), utf8);
    CU_ASSERT_PTR_EQUAL(uselocale((locale_t)0), LC_GLOBAL_LOCALE);
    CU_ASSERT_EQUAL(MB_CUR_MAX, 1);
    CU_ASSERT_FALSE(isalpha(KOI8_SMALL_A));
    CU_ASSERT_EQUAL(toupper(KOI8_SMALL_A), KOI8_SMALL_A);
    CU_ASSERT_FALSE(iswalpha(0x430));
    memset(&st, 0, sizeof(st));
    wc = 0;
    CU_ASSERT_EQUAL(mbrtowc(&wc, "\xD0\xB0", 2, &st), 1);
    CU_ASSERT_EQUAL(wc, 0xD0);
    memset(&st, 0, sizeof(st));
    errno = 0;
    CU_ASSERT_EQUAL(wcrtomb(buf, 0x20AC, &st), (size_t) -1);
    CU_ASSERT_EQUAL(errno, EILSEQ);
    CU_ASSERT_STRING_EQUAL(nl_langinfo(CODESET), "ISO-8859-1");
    /* Already global: still returns LC_GLOBAL_LOCALE */
    CU_ASSERT_PTR_EQUAL(uselocale(LC_GLOBAL_LOCALE), LC_GLOBAL_LOCALE);

    freelocale(koi8);
    freelocale(utf8);
    restore_c();
}

/* A thread's own locale is its alone */
void test_thread_isolation(void)
{
    struct worker a, b, c;
    struct gate gate;
    pthread_t ta, tb, tc;
    locale_t utf8, koi8;

    utf8 = newlocale(LC_CTYPE_MASK, "C.UTF-8", (locale_t)0);
    CU_ASSERT_PTR_NOT_NULL_FATAL(utf8);

    /* a uses C.UTF-8 and waits while main and b look at theirs */
    gate_init(&gate);
    memset(&a, 0, sizeof(a));
    a.use = utf8;
    a.gate = &gate;
    CU_ASSERT_EQUAL_FATAL(run_worker(&a, &ta), 0);
    gate_wait(&gate, 1);

    CU_ASSERT_EQUAL(MB_CUR_MAX, 1);
    CU_ASSERT_PTR_EQUAL(uselocale((locale_t)0), LC_GLOBAL_LOCALE);
    CU_ASSERT_STRING_EQUAL(nl_langinfo(CODESET), "ISO-8859-1");

    memset(&b, 0, sizeof(b));
    CU_ASSERT_EQUAL(run_worker(&b, &tb), 0);
    pthread_join(tb, NULL);

    gate_set(&gate, 2);
    pthread_join(ta, NULL);
    gate_destroy(&gate);

    CU_ASSERT_PTR_EQUAL(a.initial, LC_GLOBAL_LOCALE);
    CU_ASSERT_PTR_EQUAL(a.prev, LC_GLOBAL_LOCALE);
    CU_ASSERT_PTR_EQUAL(a.current, utf8);
    CU_ASSERT_EQUAL(a.mb_cur_max, 4);
    CU_ASSERT_EQUAL(a.mb_cur_max_late, 4);
    CU_ASSERT_STRING_EQUAL(a.codeset, "UTF-8");
    CU_ASSERT_STRING_EQUAL(a.ctype, "C");          /* the global locale */
    CU_ASSERT_PTR_EQUAL(a.restored, utf8);

    CU_ASSERT_PTR_EQUAL(b.initial, LC_GLOBAL_LOCALE);
    CU_ASSERT_PTR_EQUAL(b.current, LC_GLOBAL_LOCALE);
    CU_ASSERT_EQUAL(b.mb_cur_max, 1);
    CU_ASSERT_STRING_EQUAL(b.codeset, "ISO-8859-1");

    /* A thread created while its creator uses its own locale starts with
       the global locale all the same */
    koi8 = newlocale(LC_ALL_MASK, "C.KOI8-R", (locale_t)0);
    CU_ASSERT_PTR_NOT_NULL_FATAL(koi8);
    CU_ASSERT_PTR_EQUAL(uselocale(koi8), LC_GLOBAL_LOCALE);
    memset(&c, 0, sizeof(c));
    CU_ASSERT_EQUAL(run_worker(&c, &tc), 0);
    pthread_join(tc, NULL);
    CU_ASSERT_PTR_EQUAL(c.initial, LC_GLOBAL_LOCALE);
    CU_ASSERT_FALSE(c.isalpha_c1);
    CU_ASSERT_STRING_EQUAL(c.codeset, "ISO-8859-1");
    /* and the creator's own one is unaffected */
    CU_ASSERT_PTR_EQUAL(uselocale((locale_t)0), koi8);
    CU_ASSERT_TRUE(isalpha(KOI8_SMALL_A));
    CU_ASSERT_PTR_EQUAL(uselocale(LC_GLOBAL_LOCALE), koi8);

    freelocale(koi8);
    freelocale(utf8);
    restore_c();
}

/* The global locale is the program's: its threads share it */
void test_global_shared(void)
{
    struct worker a, b;
    pthread_t ta, tb;
    locale_t c;

    CU_ASSERT_PTR_NOT_NULL_FATAL(setlocale(LC_CTYPE, "C.UTF-8"));
    CU_ASSERT_EQUAL(MB_CUR_MAX, 4);

    memset(&a, 0, sizeof(a));
    CU_ASSERT_EQUAL_FATAL(run_worker(&a, &ta), 0);
    pthread_join(ta, NULL);
    CU_ASSERT_PTR_EQUAL(a.initial, LC_GLOBAL_LOCALE);
    CU_ASSERT_EQUAL(a.mb_cur_max, 4);
    CU_ASSERT_STRING_EQUAL(a.ctype, "C.UTF-8");
    CU_ASSERT_STRING_EQUAL(a.codeset, "UTF-8");

    /* A worker with its own C locale does not see the global C.UTF-8 */
    c = newlocale(LC_ALL_MASK, "C", (locale_t)0);
    CU_ASSERT_PTR_NOT_NULL_FATAL(c);
    memset(&b, 0, sizeof(b));
    b.use = c;
    CU_ASSERT_EQUAL_FATAL(run_worker(&b, &tb), 0);
    pthread_join(tb, NULL);
    CU_ASSERT_PTR_EQUAL(b.current, c);
    CU_ASSERT_EQUAL(b.mb_cur_max, 1);
    CU_ASSERT_STRING_EQUAL(b.codeset, "ISO-8859-1");
    CU_ASSERT_STRING_EQUAL(b.ctype, "C.UTF-8");    /* the global locale's name */
    CU_ASSERT_PTR_EQUAL(b.restored, c);
    freelocale(c);

    /* main still sees it too */
    CU_ASSERT_STRING_EQUAL(setlocale(LC_CTYPE, NULL), "C.UTF-8");
    CU_ASSERT_EQUAL(MB_CUR_MAX, 4);

    restore_c();
    CU_ASSERT_EQUAL(MB_CUR_MAX, 1);
}

/* Objects are shared and reference counted */
void test_references(void)
{
    locale_t a, b, d, base, mixed, g;
    struct {
        char pad[256];
    } fake;

    /* Identical requests share an object; a copy is another reference */
    a = newlocale(LC_CTYPE_MASK, "C.UTF-8", (locale_t)0);
    CU_ASSERT_PTR_NOT_NULL_FATAL(a);
    b = newlocale(LC_CTYPE_MASK, "C.UTF-8", (locale_t)0);
    CU_ASSERT_PTR_EQUAL(a, b);
    d = duplocale(a);
    CU_ASSERT_PTR_EQUAL(d, a);
    CU_ASSERT_STRING_EQUAL(nl_langinfo_l(CODESET, a), "UTF-8");
    freelocale(d);
    freelocale(b);
    /* One reference left: still a live object */
    CU_ASSERT_PTR_EQUAL(uselocale(a), LC_GLOBAL_LOCALE);
    CU_ASSERT_EQUAL(MB_CUR_MAX, 4);
    CU_ASSERT_PTR_EQUAL(uselocale(LC_GLOBAL_LOCALE), a);
    freelocale(a);

    /* newlocale() with a base: the base's reference passes to the result */
    base = newlocale(LC_CTYPE_MASK, "C.UTF-8", (locale_t)0);
    CU_ASSERT_PTR_NOT_NULL_FATAL(base);
    mixed = newlocale(LC_MESSAGES_MASK, "de_DE", base);
    CU_ASSERT_PTR_NOT_NULL_FATAL(mixed);
    CU_ASSERT_STRING_EQUAL(nl_langinfo_l(CODESET, mixed), "UTF-8");
    CU_ASSERT_PTR_EQUAL(uselocale(mixed), LC_GLOBAL_LOCALE);
    CU_ASSERT_EQUAL(MB_CUR_MAX, 4);
    CU_ASSERT_STRING_EQUAL(nl_langinfo(CODESET), "UTF-8");
    CU_ASSERT_PTR_EQUAL(uselocale(LC_GLOBAL_LOCALE), mixed);
    freelocale(mixed);                          /* base is not freed: consumed */

    /* A category of the base's own name: the result may be the base itself */
    base = newlocale(LC_CTYPE_MASK, "C.UTF-8", (locale_t)0);
    CU_ASSERT_PTR_NOT_NULL_FATAL(base);
    mixed = newlocale(LC_NUMERIC_MASK, "C", base);
    CU_ASSERT_PTR_NOT_NULL_FATAL(mixed);
    CU_ASSERT_STRING_EQUAL(nl_langinfo_l(CODESET, mixed), "UTF-8");
    CU_ASSERT_STRING_EQUAL(nl_langinfo_l(RADIXCHAR, mixed), ".");
    freelocale(mixed);

    /* On failure the base is untouched and still the caller's */
    base = newlocale(LC_CTYPE_MASK, "C.UTF-8", (locale_t)0);
    CU_ASSERT_PTR_NOT_NULL_FATAL(base);
    errno = 0;
    CU_ASSERT_PTR_NULL(newlocale(LC_CTYPE_MASK, "xx_YY", base));
    CU_ASSERT_EQUAL(errno, ENOENT);
    CU_ASSERT_PTR_EQUAL(uselocale(base), LC_GLOBAL_LOCALE);
    CU_ASSERT_EQUAL(MB_CUR_MAX, 4);
    CU_ASSERT_PTR_EQUAL(uselocale(LC_GLOBAL_LOCALE), base);
    freelocale(base);

    /* A copy of the global locale has the categories it had then */
    CU_ASSERT_PTR_NOT_NULL_FATAL(setlocale(LC_CTYPE, "C.UTF-8"));
    g = duplocale(LC_GLOBAL_LOCALE);
    CU_ASSERT_PTR_NOT_NULL_FATAL(g);
    CU_ASSERT_PTR_NOT_EQUAL(g, LC_GLOBAL_LOCALE);
    setlocale(LC_ALL, "C");
    CU_ASSERT_STRING_EQUAL(nl_langinfo_l(CODESET, g), "UTF-8");
    CU_ASSERT_STRING_EQUAL(nl_langinfo(CODESET), "ISO-8859-1");
    CU_ASSERT_PTR_EQUAL(uselocale(g), LC_GLOBAL_LOCALE);
    CU_ASSERT_EQUAL(MB_CUR_MAX, 4);
    CU_ASSERT_PTR_EQUAL(uselocale(LC_GLOBAL_LOCALE), g);
    freelocale(g);

    /* Pointers that are not locale objects */
    memset(&fake, 0, sizeof(fake));
    errno = 0;
    CU_ASSERT_PTR_NULL(uselocale((locale_t)&fake));
    CU_ASSERT_EQUAL(errno, EINVAL);
    CU_ASSERT_PTR_EQUAL(uselocale((locale_t)0), LC_GLOBAL_LOCALE);
    errno = 0;
    CU_ASSERT_PTR_NULL(duplocale((locale_t)&fake));
    CU_ASSERT_EQUAL(errno, EINVAL);
    freelocale((locale_t)&fake);                /* ignored */
    freelocale(LC_GLOBAL_LOCALE);               /* ignored */
    CU_ASSERT_EQUAL(MB_CUR_MAX, 1);

    restore_c();
}

/* A thread keeps a reference to the object it uses: the object outlives
   the freelocale() of its last other reference */
void test_free_in_use(void)
{
    locale_t utf8;
    mbstate_t st;
    wchar_t wc = 0;

    utf8 = newlocale(LC_CTYPE_MASK, "C.UTF-8", (locale_t)0);
    CU_ASSERT_PTR_NOT_NULL_FATAL(utf8);
    CU_ASSERT_PTR_EQUAL(uselocale(utf8), LC_GLOBAL_LOCALE);
    freelocale(utf8);

    CU_ASSERT_EQUAL(MB_CUR_MAX, 4);
    CU_ASSERT_PTR_EQUAL(uselocale((locale_t)0), utf8);
    CU_ASSERT_STRING_EQUAL(nl_langinfo(CODESET), "UTF-8");
    memset(&st, 0, sizeof(st));
    CU_ASSERT_EQUAL(mbrtowc(&wc, "\xD0\xB0", 2, &st), 2);
    CU_ASSERT_EQUAL(wc, 0x430);
    /* Still an object as far as uselocale() is concerned */
    CU_ASSERT_PTR_EQUAL(uselocale(utf8), utf8);
    CU_ASSERT_EQUAL(MB_CUR_MAX, 4);

    /* Releasing the thread's reference; utf8 must not be used after this */
    CU_ASSERT_PTR_EQUAL(uselocale(LC_GLOBAL_LOCALE), utf8);
    CU_ASSERT_EQUAL(MB_CUR_MAX, 1);

    restore_c();
}

/* setlocale(..., "") and newlocale(..., "") follow LC_ALL, LC_<category>
   and LANG */
void test_environment(void)
{
    const char *r;
    locale_t l;

    unset_locale_env();

    /* LANG alone */
    CU_ASSERT_EQUAL_FATAL(setenv("LANG", "C.UTF-8", 1), 0);
    r = setlocale(LC_ALL, "");
    CU_ASSERT_PTR_NOT_NULL_FATAL(r);
    CU_ASSERT_STRING_EQUAL(r, "C.UTF-8");
    CU_ASSERT_EQUAL(MB_CUR_MAX, 4);
    setlocale(LC_ALL, "C");

    /* A single category */
    r = setlocale(LC_CTYPE, "");
    CU_ASSERT_PTR_NOT_NULL(r);
    if(r)
        CU_ASSERT_STRING_EQUAL(r, "C.UTF-8");
    CU_ASSERT_STRING_EQUAL(setlocale(LC_NUMERIC, NULL), "C");
    setlocale(LC_ALL, "C");

    /* LC_ALL overrides LANG */
    CU_ASSERT_EQUAL(setenv("LC_ALL", "C.KOI8-R", 1), 0);
    r = setlocale(LC_ALL, "");
    CU_ASSERT_PTR_NOT_NULL(r);
    if(r)
        CU_ASSERT_STRING_EQUAL(r, "C.KOI8-R");
    CU_ASSERT_STRING_EQUAL(nl_langinfo(CODESET), "KOI8-R");
    unsetenv("LC_ALL");
    setlocale(LC_ALL, "C");

    /* LC_CTYPE overrides LANG for its category only */
    CU_ASSERT_EQUAL(setenv("LC_CTYPE", "C.KOI8-R", 1), 0);
    r = setlocale(LC_ALL, "");
    CU_ASSERT_PTR_NOT_NULL(r);
    if(r)
        CU_ASSERT_PTR_NOT_NULL(strstr(r, "LC_CTYPE=C.KOI8-R"));
    CU_ASSERT_STRING_EQUAL(setlocale(LC_CTYPE, NULL), "C.KOI8-R");
    CU_ASSERT_STRING_EQUAL(setlocale(LC_NUMERIC, NULL), "C.UTF-8");
    unsetenv("LC_CTYPE");
    setlocale(LC_ALL, "C");

    /* newlocale() too */
    l = newlocale(LC_CTYPE_MASK, "", (locale_t)0);
    CU_ASSERT_PTR_NOT_NULL(l);
    if(l) {
        CU_ASSERT_STRING_EQUAL(nl_langinfo_l(CODESET, l), "UTF-8");
        freelocale(l);
    }
    CU_ASSERT_STRING_EQUAL(setlocale(LC_ALL, NULL), "C");

    /* Not a POSIX locale name (a native AROS language): ignored, so the
       native locale, whatever it is */
    CU_ASSERT_EQUAL(setenv("LANG", "polski", 1), 0);
    r = setlocale(LC_ALL, "");
    CU_ASSERT_PTR_NOT_NULL(r);
    if(r) {
        printf("setlocale(LC_ALL, \"\") with LANG=polski: %s\n", r);
        CU_ASSERT_STRING_NOT_EQUAL(r, "polski");
    }

    unset_locale_env();
    restore_c();
    CU_ASSERT_STRING_EQUAL(setlocale(LC_ALL, NULL), "C");
}

/* The *_l functions take LC_GLOBAL_LOCALE as the global locale, not the
   thread's own one */
void test_global_l(void)
{
    locale_t koi8;

    koi8 = newlocale(LC_ALL_MASK, "C.KOI8-R", (locale_t)0);
    CU_ASSERT_PTR_NOT_NULL_FATAL(koi8);
    CU_ASSERT_PTR_EQUAL(uselocale(koi8), LC_GLOBAL_LOCALE);

    CU_ASSERT_TRUE(isalpha(KOI8_SMALL_A));
    CU_ASSERT_TRUE(isalpha_l(KOI8_SMALL_A, koi8));
    CU_ASSERT_FALSE(isalpha_l(KOI8_SMALL_A, LC_GLOBAL_LOCALE));
    CU_ASSERT_EQUAL(toupper_l(KOI8_SMALL_A, LC_GLOBAL_LOCALE), KOI8_SMALL_A);
    CU_ASSERT_EQUAL(toupper_l(KOI8_SMALL_A, koi8), KOI8_CAPITAL_A);
    CU_ASSERT_FALSE(iswalpha_l(0x430, LC_GLOBAL_LOCALE));
    CU_ASSERT_TRUE(iswalpha_l(0x430, koi8));
    CU_ASSERT_STRING_EQUAL(nl_langinfo_l(CODESET, LC_GLOBAL_LOCALE), "ISO-8859-1");
    CU_ASSERT_STRING_EQUAL(nl_langinfo_l(CODESET, koi8), "KOI8-R");

    CU_ASSERT_PTR_EQUAL(uselocale(LC_GLOBAL_LOCALE), koi8);
    freelocale(koi8);
    restore_c();
}

int main(int argc, char **argv)
{
    CU_pSuite pSuite = NULL;

    /* "leave": exit while the main thread still uses its own locale and the
       global locale is not C. AROS runs Shell commands in the Shell's
       process, so the next command run there must still start in C with
       no thread locale of its own (test_initial checks that). */
    if(argc > 1 && strcmp(argv[1], "leave") == 0) {
        locale_t utf8 = newlocale(LC_ALL_MASK, "C.UTF-8", (locale_t)0);

        setlocale(LC_ALL, "C.KOI8-R");
        if(!utf8 || uselocale(utf8) != LC_GLOBAL_LOCALE || MB_CUR_MAX != 4) {
            printf("leave: could not set up the thread locale\n");
            return 20;
        }
        printf("leave: exiting with a thread locale (MB_CUR_MAX %d)\n", (int)MB_CUR_MAX);
        return 0;
    }

    if(CUE_SUCCESS != CU_initialize_registry())
        return CU_get_error();

    pSuite = CU_add_suite("USELOCALE_Suite", init_suite, clean_suite);
    if(NULL == pSuite) {
        CU_cleanup_registry();
        return CU_get_error();
    }

    if((NULL == CU_add_test(pSuite, "initial thread locale", test_initial)) ||
            (NULL == CU_add_test(pSuite, "uselocale switches the thread locale", test_thread_locale)) ||
            (NULL == CU_add_test(pSuite, "per-thread isolation", test_thread_isolation)) ||
            (NULL == CU_add_test(pSuite, "global locale shared by threads", test_global_shared)) ||
            (NULL == CU_add_test(pSuite, "object references", test_references)) ||
            (NULL == CU_add_test(pSuite, "freelocale of an object in use", test_free_in_use)) ||
            (NULL == CU_add_test(pSuite, "setlocale environment", test_environment)) ||
            (NULL == CU_add_test(pSuite, "*_l with LC_GLOBAL_LOCALE", test_global_l))) {
        CU_cleanup_registry();
        return CU_get_error();
    }

    CU_basic_set_mode(CU_BRM_VERBOSE);
    CU_basic_run_tests();
    CU_basic_set_mode(CU_BRM_SILENT);
    CU_automated_package_name_set("CRTUnitTests");
    CU_set_output_filename("CRT-USELOCALE");
    CU_automated_enable_junit_xml(CU_TRUE);
    CU_automated_run_tests();
    CU_cleanup_registry();

    return CU_get_error();
}
