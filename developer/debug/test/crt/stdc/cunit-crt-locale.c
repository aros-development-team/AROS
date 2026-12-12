/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    CUnit tests for locales and multibyte encodings: the C/POSIX locale,
    C.UTF-8 and the 8-bit C.<codeset> locales, setlocale() names and
    categories, and the encoding binding of wide streams. (newlocale(), the
    *_l functions and nl_langinfo() are in posixc/cunit-crt-locale-posix.)
*/

#define _GNU_SOURCE
#include <string.h>
#include <stdlib.h>
#include <stdio.h>
#include <errno.h>
#include <limits.h>
#include <locale.h>
#include <ctype.h>
#include <wchar.h>
#include <wctype.h>

#include <CUnit/Basic.h>
#include <CUnit/Automated.h>

int init_suite(void)
{
    return 0;
}

int clean_suite(void)
{
    setlocale(LC_ALL, "C");
    return 0;
}

/* Every program starts in "C"; querying never changes the locale */
void test_startup_and_query(void)
{
    CU_ASSERT_STRING_EQUAL(setlocale(LC_ALL, NULL), "C");
    CU_ASSERT_STRING_EQUAL(setlocale(LC_CTYPE, NULL), "C");

    /* wchar_t values are Unicode code points in every locale */
#ifdef __STDC_ISO_10646__
    CU_ASSERT(__STDC_ISO_10646__ >= 201706L);
#else
    CU_FAIL("__STDC_ISO_10646__ is not defined");
#endif

    CU_ASSERT_PTR_NOT_NULL_FATAL(setlocale(LC_CTYPE, "C.UTF-8"));
    CU_ASSERT_STRING_EQUAL(setlocale(LC_CTYPE, NULL), "C.UTF-8");
    CU_ASSERT_STRING_EQUAL(setlocale(LC_CTYPE, NULL), "C.UTF-8");
    CU_ASSERT_EQUAL(MB_CUR_MAX, 4);

    setlocale(LC_ALL, "C");
    CU_ASSERT_EQUAL(MB_CUR_MAX, 1);
}

/* The C locale: one byte per character, every byte valid, byte b is
   U+00b, POSIX character classes */
void test_c_locale(void)
{
    mbstate_t st;
    char buf[MB_LEN_MAX];
    wchar_t wc, wbuf[4];
    int bad = 0;

    setlocale(LC_ALL, "C");
    for(int b = 1; b < 256; b++) {
        char ch = (char)b;

        memset(&st, 0, sizeof(st));
        if(mbrtowc(&wc, &ch, 1, &st) != 1 || (unsigned)wc != (unsigned)b)
            bad++;
        if(btowc(b) != (wint_t)b || wctob((wint_t)b) != b)
            bad++;
        if(mblen(&ch, 1) != 1)
            bad++;
    }
    CU_ASSERT_EQUAL(bad, 0);

    /* Above U+00FF nothing can be represented */
    memset(&st, 0, sizeof(st));
    errno = 0;
    CU_ASSERT_EQUAL(wcrtomb(buf, 0x100, &st), (size_t) -1);
    CU_ASSERT_EQUAL(errno, EILSEQ);
    CU_ASSERT_EQUAL(wctob(0x100), EOF);

    /* Strings with high bytes convert */
    CU_ASSERT_EQUAL(mbstowcs(wbuf, "a\xE9z", 4), 3);
    CU_ASSERT_EQUAL(wbuf[1], 0xE9);

    /* POSIX classes: Latin-1 letters have no class and no case */
    CU_ASSERT_FALSE(isalpha(0xE9));
    CU_ASSERT_FALSE(iswalpha(0xE9));
    CU_ASSERT_EQUAL(towupper(0xE9), 0xE9);
    CU_ASSERT_TRUE(isalpha('a'));
    CU_ASSERT_TRUE(iswpunct(L'$'));
    CU_ASSERT_TRUE(ispunct('$'));
    CU_ASSERT_EQUAL(toupper('q'), 'Q');
}

/* C.UTF-8: strict, stateful UTF-8 */
void test_utf8(void)
{
    mbstate_t st;
    wchar_t wc;
    char buf[MB_LEN_MAX];

    CU_ASSERT_PTR_NOT_NULL_FATAL(setlocale(LC_CTYPE, "C.UTF-8"));

    /* A character split across calls is completed from the state */
    memset(&st, 0, sizeof(st));
    CU_ASSERT_EQUAL(mbrtowc(&wc, "\xE2", 1, &st), (size_t) -2);
    CU_ASSERT_FALSE(mbsinit(&st));
    CU_ASSERT_EQUAL(mbrtowc(&wc, "\x82", 1, &st), (size_t) -2);
    CU_ASSERT_EQUAL(mbrtowc(&wc, "\xAC", 1, &st), 1);
    CU_ASSERT_EQUAL(wc, 0x20AC);
    CU_ASSERT_TRUE(mbsinit(&st));

    /* Invalid bytes are errors at once, even with too few bytes for a
       whole character */
    memset(&st, 0, sizeof(st));
    CU_ASSERT_EQUAL(mbrtowc(&wc, "\x80", 1, &st), (size_t) -1);
    memset(&st, 0, sizeof(st));
    CU_ASSERT_EQUAL(mbrtowc(&wc, "\xFF", 1, &st), (size_t) -1);
    memset(&st, 0, sizeof(st));
    CU_ASSERT_EQUAL(mbrtowc(&wc, "\xC0", 1, &st), (size_t) -1);
    memset(&st, 0, sizeof(st));
    CU_ASSERT_EQUAL(mbrtowc(&wc, "\xE2" "A", 2, &st), (size_t) -1);
    memset(&st, 0, sizeof(st));
    CU_ASSERT_EQUAL(mbrtowc(&wc, "\xED\xA0", 2, &st), (size_t) -1);  /* surrogate */

    /* wcrtomb(NULL, ...) is wcrtomb(buf, L'\0', ...): 1 */
    memset(&st, 0, sizeof(st));
    CU_ASSERT_EQUAL(wcrtomb(NULL, 0xE9, &st), 1);
    CU_ASSERT_EQUAL(wcrtomb(buf, 0x10FFFF, &st), 4);
    CU_ASSERT_EQUAL(wcrtomb(buf, 0xD800, &st), (size_t) -1);

    /* btowc: bytes 0x80-0xFF are not characters by themselves */
    CU_ASSERT_EQUAL(btowc(0xC3), WEOF);
    CU_ASSERT_EQUAL(btowc('A'), L'A');
    CU_ASSERT_EQUAL(wctob(0xE9), EOF);

    /* Unicode classes */
    CU_ASSERT_TRUE(iswalpha(0xE9));
    CU_ASSERT_EQUAL(towupper(0x3B1), 0x391);
    /* ... but bytes 0x80-0xFF are not characters for <ctype.h> */
    CU_ASSERT_FALSE(isalpha(0xE9));

    setlocale(LC_CTYPE, "C");
}

/* The string functions: NUL handling, *src, short buffers */
void test_strings(void)
{
    const char *src;
    const wchar_t *wsrc;
    wchar_t wbuf[8];
    char buf[8];
    mbstate_t st;

    CU_ASSERT_PTR_NOT_NULL_FATAL(setlocale(LC_CTYPE, "C.UTF-8"));

    /* mbsrtowcs: *src becomes NULL at the end; unchanged with dst NULL */
    memset(&st, 0, sizeof(st));
    src = "a\xC3\xA9";
    CU_ASSERT_EQUAL(mbsrtowcs(NULL, &src, 0, &st), 2);
    CU_ASSERT_STRING_EQUAL(src, "a\xC3\xA9");
    CU_ASSERT_EQUAL(mbsrtowcs(wbuf, &src, 8, &st), 2);
    CU_ASSERT_PTR_NULL(src);
    CU_ASSERT_EQUAL(wbuf[1], 0xE9);
    CU_ASSERT_EQUAL(wbuf[2], 0);

    /* An invalid byte: -1, *src at it */
    src = "a\xFFz";
    errno = 0;
    CU_ASSERT_EQUAL(mbsrtowcs(wbuf, &src, 8, &st), (size_t) -1);
    CU_ASSERT_EQUAL(errno, EILSEQ);
    CU_ASSERT_EQUAL(*src, '\xFF');

    /* wcstombs stores the terminating NUL when there is room */
    memset(buf, 'X', sizeof(buf));
    CU_ASSERT_EQUAL(wcstombs(buf, L"\xE9z", sizeof(buf)), 3);
    CU_ASSERT_EQUAL(buf[3], '\0');

    /* wcsrtombs never stores part of a character */
    memset(&st, 0, sizeof(st));
    memset(buf, 'X', sizeof(buf));
    wsrc = L"a\xE9";
    CU_ASSERT_EQUAL(wcsrtombs(buf, &wsrc, 2, &st), 1);
    CU_ASSERT_EQUAL(*wsrc, 0xE9);
    CU_ASSERT_EQUAL(buf[1], 'X');

    setlocale(LC_CTYPE, "C");

    /* In the C locale, U+00E9 is one byte and U+0100 cannot be stored */
    CU_ASSERT_EQUAL(wcstombs(buf, L"\xE9", sizeof(buf)), 1);
    CU_ASSERT_EQUAL((unsigned char)buf[0], 0xE9);
    CU_ASSERT_EQUAL(wcstombs(buf, L"\x100", sizeof(buf)), (size_t) -1);
}

/* An 8-bit codeset other than Latin-1 */
void test_latin2(void)
{
    char out;
    mbstate_t st;

    CU_ASSERT_PTR_NOT_NULL_FATAL(setlocale(LC_CTYPE, "C.ISO-8859-2"));
    CU_ASSERT_STRING_EQUAL(setlocale(LC_CTYPE, NULL), "C.ISO-8859-2");
    CU_ASSERT_EQUAL(btowc(0xB1), 0x105);                /* a ogonek */
    memset(&st, 0, sizeof(st));
    CU_ASSERT_EQUAL(wcrtomb(&out, 0x105, &st), 1);
    CU_ASSERT_EQUAL((unsigned char)out, 0xB1);
    CU_ASSERT_EQUAL(wcrtomb(&out, 0xE0, &st), (size_t) -1); /* not in Latin-2 */
    CU_ASSERT_TRUE(isalpha(0xB1));
    CU_ASSERT_EQUAL(toupper(0xB1), 0xA1);
    CU_ASSERT_EQUAL(tolower(0xA1), 0xB1);
    setlocale(LC_CTYPE, "C");
    CU_ASSERT_FALSE(isalpha(0xB1));
}

/* Codesets read from LOCALE:Charsets: by file name, by alias (which
   needs the directory scanned), and their byte classes */
void test_disk_codesets(void)
{
    char out;
    mbstate_t st;

    /* KOI8-R: 0xC1 is Cyrillic small a, 0xE1 capital A */
    CU_ASSERT_PTR_NOT_NULL_FATAL(setlocale(LC_CTYPE, "C.KOI8-R"));
    CU_ASSERT_STRING_EQUAL(setlocale(LC_CTYPE, NULL), "C.KOI8-R");
    CU_ASSERT_EQUAL(btowc(0xC1), 0x430);
    CU_ASSERT_TRUE(islower(0xC1));
    CU_ASSERT_EQUAL(toupper(0xC1), 0xE1);
    CU_ASSERT_TRUE(iswupper(0x410));        /* Unicode classes too */

    /* An alias: CP1252 is windows-1252, 0x80 the euro sign */
    CU_ASSERT_PTR_NOT_NULL_FATAL(setlocale(LC_CTYPE, "C.CP1252"));
    CU_ASSERT_STRING_EQUAL(setlocale(LC_CTYPE, NULL), "C.windows-1252");
    CU_ASSERT_EQUAL(btowc(0x80), 0x20AC);
    memset(&st, 0, sizeof(st));
    CU_ASSERT_EQUAL(wcrtomb(&out, 0x20AC, &st), 1);
    CU_ASSERT_EQUAL((unsigned char)out, 0x80);
    CU_ASSERT_EQUAL(btowc(0x81), WEOF);     /* unmapped */

    /* ISO-8859-3 (Esperanto, Maltese): 0xA6 is H circumflex */
    CU_ASSERT_PTR_NOT_NULL_FATAL(setlocale(LC_CTYPE, "C.iso88593"));
    CU_ASSERT_STRING_EQUAL(setlocale(LC_CTYPE, NULL), "C.ISO-8859-3");
    CU_ASSERT_EQUAL(btowc(0xA6), 0x124);
    CU_ASSERT_TRUE(isupper(0xA6));
    CU_ASSERT_EQUAL(tolower(0xA6), 0xB6);

    /* Built in: Latin-1 with the Unicode classes */
    CU_ASSERT_PTR_NOT_NULL_FATAL(setlocale(LC_CTYPE, "C.ISO-8859-1"));
    CU_ASSERT_TRUE(isalpha(0xE9));
    CU_ASSERT_EQUAL(toupper(0xE9), 0xC9);
    setlocale(LC_CTYPE, "C");
}

/* setlocale() names, categories and composites */
void test_setlocale_names(void)
{
    char saved[200];
    const char *s;

    CU_ASSERT_STRING_EQUAL(setlocale(LC_ALL, "POSIX"), "C");
    CU_ASSERT_STRING_EQUAL(setlocale(LC_CTYPE, "C.utf8"), "C.UTF-8");
    CU_ASSERT_STRING_EQUAL(setlocale(LC_ALL, "C"), "C");

    /* An unknown name fails and changes nothing */
    setlocale(LC_CTYPE, "C.UTF-8");
    CU_ASSERT_PTR_NULL(setlocale(LC_ALL, "xx_YY.UTF-8"));
    CU_ASSERT_PTR_NULL(setlocale(LC_CTYPE, "C.NO-SUCH-CODESET"));
    CU_ASSERT_PTR_NULL(setlocale(LC_CTYPE, "C.../Unicode"));
    CU_ASSERT_PTR_NULL(setlocale(LC_CTYPE, "not a locale"));
    CU_ASSERT_PTR_NULL(setlocale(99, "C"));
    CU_ASSERT_STRING_EQUAL(setlocale(LC_CTYPE, NULL), "C.UTF-8");

    /* Categories are independent; LC_ALL then gives a composite name that
       setlocale() accepts back */
    CU_ASSERT_STRING_EQUAL(setlocale(LC_NUMERIC, NULL), "C");
    s = setlocale(LC_ALL, NULL);
    CU_ASSERT_PTR_NOT_NULL_FATAL(s);
    CU_ASSERT_PTR_NOT_NULL(strstr(s, "LC_CTYPE=C.UTF-8"));
    CU_ASSERT_PTR_NOT_NULL(strstr(s, "LC_NUMERIC=C"));
    strncpy(saved, s, sizeof(saved) - 1);
    saved[sizeof(saved) - 1] = '\0';
    setlocale(LC_ALL, "C");
    CU_ASSERT_PTR_NOT_NULL(setlocale(LC_ALL, saved));
    CU_ASSERT_STRING_EQUAL(setlocale(LC_CTYPE, NULL), "C.UTF-8");
    CU_ASSERT_STRING_EQUAL(setlocale(LC_TIME, NULL), "C");

    /* "" with no locale variables set gives C */
    CU_ASSERT_PTR_NOT_NULL(setlocale(LC_ALL, ""));

    setlocale(LC_ALL, "C");
}

/* A wide stream keeps the encoding it was bound to */
void test_wide_stream(void)
{
    FILE *f = tmpfile();
    int c1, c2;

    CU_ASSERT_PTR_NOT_NULL_FATAL(f);
    CU_ASSERT_PTR_NOT_NULL_FATAL(setlocale(LC_CTYPE, "C.UTF-8"));
    CU_ASSERT_EQUAL(fputwc(0xE9, f), 0xE9);
    CU_ASSERT_EQUAL(fputwc(0x20AC, f), 0x20AC);
    /* Changing the locale does not change the stream's encoding */
    setlocale(LC_CTYPE, "C");
    CU_ASSERT_EQUAL(fputwc(L'z', f), L'z');
    rewind(f);
    CU_ASSERT_EQUAL(fgetwc(f), 0xE9);
    CU_ASSERT_EQUAL(fgetwc(f), 0x20AC);
    CU_ASSERT_EQUAL(fgetwc(f), L'z');
    CU_ASSERT_EQUAL(fgetwc(f), WEOF);
    fclose(f);

    /* The bytes written were UTF-8 */
    f = tmpfile();
    CU_ASSERT_PTR_NOT_NULL_FATAL(f);
    setlocale(LC_CTYPE, "C.UTF-8");
    fputwc(0xE9, f);
    setlocale(LC_CTYPE, "C");
    fflush(f);
    fseek(f, 0, SEEK_SET);
    c1 = fgetc(f);
    c2 = fgetc(f);
    CU_ASSERT_EQUAL(c1, 0xC3);
    CU_ASSERT_EQUAL(c2, 0xA9);
    fclose(f);

    /* A stream bound in the C locale cannot write U+0100 */
    f = tmpfile();
    CU_ASSERT_PTR_NOT_NULL_FATAL(f);
    errno = 0;
    CU_ASSERT_EQUAL(fputwc(0x100, f), WEOF);
    CU_ASSERT_EQUAL(errno, EILSEQ);
    CU_ASSERT_TRUE(ferror(f));
    fclose(f);
}

/* printf %lc/%ls convert with the current LC_CTYPE; a character it cannot
   represent is an encoding error */
void test_printf_wide(void)
{
    char buf[32];

    setlocale(LC_ALL, "C");
    CU_ASSERT_EQUAL(snprintf(buf, sizeof(buf), "%ls|%lc", L"\xE9z", (wint_t)0xFC), 4);
    CU_ASSERT_STRING_EQUAL(buf, "\xE9z|\xFC");
    errno = 0;
    CU_ASSERT(snprintf(buf, sizeof(buf), "%lc", (wint_t)0x100) < 0);
    CU_ASSERT_EQUAL(errno, EILSEQ);
    CU_ASSERT(snprintf(buf, sizeof(buf), "%ls", L"a\x20AC" L"b") < 0);

    CU_ASSERT_PTR_NOT_NULL_FATAL(setlocale(LC_CTYPE, "C.UTF-8"));
    CU_ASSERT_EQUAL(snprintf(buf, sizeof(buf), "%lc%ls", (wint_t)0xE9, L"\x20AC"), 5);
    CU_ASSERT_STRING_EQUAL(buf, "\xC3\xA9\xE2\x82\xAC");
    /* precision counts bytes; a character is never split */
    CU_ASSERT_EQUAL(snprintf(buf, sizeof(buf), "%.2ls", L"\x20AC"), 0);
    setlocale(LC_CTYPE, "C");
}

/* swscanf() integer conversions */
void test_swscanf_integers(void)
{
    int a = 0, b = 0;
    unsigned int x = 0;
    long l = 0;

    CU_ASSERT_EQUAL(swscanf(L"42 -7 0x1f 123456", L"%d %d %x %ld", &a, &b, &x, &l), 4);
    CU_ASSERT_EQUAL(a, 42);
    CU_ASSERT_EQUAL(b, -7);
    CU_ASSERT_EQUAL(x, 0x1f);
    CU_ASSERT_EQUAL(l, 123456);
    a = 99;
    CU_ASSERT_EQUAL(swscanf(L"abc", L"%d", &a), 0);
    CU_ASSERT_EQUAL(a, 99);
}

int main(void)
{
    CU_pSuite pSuite = NULL;

    if(CUE_SUCCESS != CU_initialize_registry())
        return CU_get_error();

    pSuite = CU_add_suite("LOCALE_Suite", init_suite, clean_suite);
    if(NULL == pSuite) {
        CU_cleanup_registry();
        return CU_get_error();
    }

    if((NULL == CU_add_test(pSuite, "startup and query", test_startup_and_query)) ||
            (NULL == CU_add_test(pSuite, "C locale", test_c_locale)) ||
            (NULL == CU_add_test(pSuite, "C.UTF-8", test_utf8)) ||
            (NULL == CU_add_test(pSuite, "string conversions", test_strings)) ||
            (NULL == CU_add_test(pSuite, "C.ISO-8859-2", test_latin2)) ||
            (NULL == CU_add_test(pSuite, "codesets from LOCALE:Charsets", test_disk_codesets)) ||
            (NULL == CU_add_test(pSuite, "setlocale names", test_setlocale_names)) ||
            (NULL == CU_add_test(pSuite, "wide stream encoding", test_wide_stream)) ||
            (NULL == CU_add_test(pSuite, "printf %lc/%ls", test_printf_wide)) ||
            (NULL == CU_add_test(pSuite, "swscanf integers", test_swscanf_integers))) {
        CU_cleanup_registry();
        return CU_get_error();
    }

    CU_basic_set_mode(CU_BRM_VERBOSE);
    CU_basic_run_tests();
    CU_basic_set_mode(CU_BRM_SILENT);
    CU_automated_package_name_set("CRTUnitTests");
    CU_set_output_filename("CRT-LOCALE");
    CU_automated_enable_junit_xml(CU_TRUE);
    CU_automated_run_tests();
    CU_cleanup_registry();

    return CU_get_error();
}
