/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    CUnit tests for the POSIX locale functions: newlocale(), duplocale(),
    freelocale(), the *_l functions and nl_langinfo().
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
#include <time.h>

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

/* LC_MESSAGES only names a language: any well formed name is taken,
   independently of LC_CTYPE */
void test_messages(void)
{
    CU_ASSERT_STRING_EQUAL(setlocale(LC_MESSAGES, NULL), "C");
    CU_ASSERT_PTR_NOT_NULL_FATAL(setlocale(LC_CTYPE, "C.UTF-8"));
    CU_ASSERT_STRING_EQUAL(setlocale(LC_MESSAGES, "de_DE"), "de_DE");
    CU_ASSERT_STRING_EQUAL(setlocale(LC_MESSAGES, NULL), "de_DE");
    CU_ASSERT_STRING_EQUAL(setlocale(LC_CTYPE, NULL), "C.UTF-8");
    CU_ASSERT_PTR_NULL(setlocale(LC_MESSAGES, "de_DE.NO-SUCH-CODESET"));
    CU_ASSERT_PTR_NOT_NULL(strstr(setlocale(LC_ALL, NULL), "LC_MESSAGES=de_DE"));
    setlocale(LC_ALL, "C");
}

/* nl_langinfo(CODESET) follows LC_CTYPE and changes nothing */
void test_codeset(void)
{
    CU_ASSERT_STRING_EQUAL(nl_langinfo(CODESET), "ISO-8859-1");
    CU_ASSERT_PTR_NOT_NULL_FATAL(setlocale(LC_CTYPE, "C.UTF-8"));
    CU_ASSERT_STRING_EQUAL(nl_langinfo(CODESET), "UTF-8");
    CU_ASSERT_STRING_EQUAL(setlocale(LC_CTYPE, NULL), "C.UTF-8");
    CU_ASSERT_PTR_NOT_NULL_FATAL(setlocale(LC_CTYPE, "C.ISO-8859-2"));
    CU_ASSERT_STRING_EQUAL(nl_langinfo(CODESET), "ISO-8859-2");
    setlocale(LC_ALL, "C");

    CU_ASSERT_STRING_EQUAL(nl_langinfo(RADIXCHAR), ".");
    CU_ASSERT_STRING_EQUAL(nl_langinfo(DAY_1), "Sunday");
    CU_ASSERT_STRING_EQUAL(nl_langinfo(ABMON_12), "Dec");
    CU_ASSERT_STRING_EQUAL(nl_langinfo(D_FMT), "%m/%d/%y");
    CU_ASSERT_STRING_EQUAL(nl_langinfo(YESEXPR), "^[yY]");
}

/* newlocale() objects and the *_l functions */
void test_newlocale(void)
{
    locale_t utf8, utf8b, latin2;

    setlocale(LC_ALL, "C");

    utf8 = newlocale(LC_CTYPE_MASK, "C.UTF-8", (locale_t)0);
    CU_ASSERT_PTR_NOT_NULL_FATAL(utf8);
    utf8b = newlocale(LC_CTYPE_MASK, "C.UTF-8", (locale_t)0);
    CU_ASSERT_PTR_EQUAL(utf8, utf8b);
    CU_ASSERT_PTR_EQUAL(duplocale(utf8), utf8);

    CU_ASSERT_TRUE(iswalpha_l(0xE9, utf8));
    CU_ASSERT_FALSE(iswalpha_l(0xE9, LC_GLOBAL_LOCALE));
    CU_ASSERT_EQUAL(towupper_l(0x3B1, utf8), 0x391);
    CU_ASSERT_EQUAL(towupper_l(0x3B1, LC_GLOBAL_LOCALE), 0x3B1);
    CU_ASSERT_TRUE(iswctype_l(0xE9, wctype_l("lower", utf8), utf8));
    CU_ASSERT_EQUAL(towctrans_l(L'a', wctrans_l("toupper", utf8), utf8), L'A');
    CU_ASSERT_STRING_EQUAL(nl_langinfo_l(CODESET, utf8), "UTF-8");
    CU_ASSERT_STRING_EQUAL(nl_langinfo_l(CODESET, LC_GLOBAL_LOCALE), "ISO-8859-1");

    latin2 = newlocale(LC_ALL_MASK, "C.ISO-8859-2", (locale_t)0);
    CU_ASSERT_PTR_NOT_NULL_FATAL(latin2);
    CU_ASSERT_TRUE(isalpha_l(0xB1, latin2));
    CU_ASSERT_EQUAL(toupper_l(0xB1, latin2), 0xA1);
    CU_ASSERT_TRUE(isprint_l('A', latin2));
    CU_ASSERT_FALSE(isprint_l('\t', latin2));
    CU_ASSERT_TRUE(isblank_l('\t', latin2));
    CU_ASSERT_FALSE(isalpha_l(0xB1, LC_GLOBAL_LOCALE));
    CU_ASSERT_EQUAL(toupper_l('a', LC_GLOBAL_LOCALE), 'A');

    /* A category from base */
    {
        locale_t mixed = newlocale(LC_NUMERIC_MASK, "C", latin2);
        CU_ASSERT_PTR_NOT_NULL_FATAL(mixed);
        CU_ASSERT_STRING_EQUAL(nl_langinfo_l(CODESET, mixed), "ISO-8859-2");
    }

    errno = 0;
    CU_ASSERT_PTR_NULL(newlocale(LC_ALL_MASK, "xx_YY", (locale_t)0));
    CU_ASSERT_EQUAL(errno, ENOENT);
    errno = 0;
    CU_ASSERT_PTR_NULL(newlocale(1 << 30, "C", (locale_t)0));
    CU_ASSERT_EQUAL(errno, EINVAL);

    freelocale(utf8);
    freelocale(latin2);
}

/* A newlocale() object of the native locale: its numeric and time
   conventions are used by the *_l functions while the global locale stays
   C. Only meaningful when the Locale preferences select a language whose
   decimal point is not "." (the test then checks it). */
void test_native_l(void)
{
    locale_t nat = newlocale(LC_ALL_MASK, "", (locale_t)0);
    struct tm tm = { 0 };
    char buf[64], num[32], *end;
    const char *dp;

    CU_ASSERT_PTR_NOT_NULL_FATAL(nat);
    CU_ASSERT_STRING_EQUAL(setlocale(LC_ALL, NULL), "C");
    dp = localeconv_l(nat)->decimal_point;
    printf("native locale %s: decimal point \"%s\"\n", nl_langinfo_l(CODESET, nat), dp);
    if(strcmp(dp, ".") == 0)
        return;

    snprintf(num, sizeof(num), "1%s25x", dp);
    CU_ASSERT_EQUAL(strtod_l(num, &end, nat), 1.25);
    CU_ASSERT_EQUAL(*end, 'x');
    CU_ASSERT_EQUAL(strtod_l("1.25", &end, nat), 1.0);      /* '.' ends it */
    CU_ASSERT_EQUAL(strtod(num, &end), 1.0);                /* C: dp ends it */
    CU_ASSERT_EQUAL(strtod_l("1.25", &end, LC_GLOBAL_LOCALE), 1.25);
    CU_ASSERT_STRING_EQUAL(localeconv()->decimal_point, ".");

    tm.tm_wday = 0;
    strftime_l(buf, sizeof(buf), "%A", &tm, nat);
    printf("native %%A of Sunday: %s\n", buf);
    strftime(num, sizeof(num), "%A", &tm);
    CU_ASSERT_STRING_EQUAL(num, "Sunday");
    CU_ASSERT_STRING_NOT_EQUAL(buf, "Sunday");
}

int main(void)
{
    CU_pSuite pSuite = NULL;

    if(CUE_SUCCESS != CU_initialize_registry())
        return CU_get_error();

    pSuite = CU_add_suite("LOCALE_POSIX_Suite", init_suite, clean_suite);
    if(NULL == pSuite) {
        CU_cleanup_registry();
        return CU_get_error();
    }

    if((NULL == CU_add_test(pSuite, "LC_MESSAGES", test_messages)) ||
            (NULL == CU_add_test(pSuite, "nl_langinfo", test_codeset)) ||
            (NULL == CU_add_test(pSuite, "newlocale and *_l", test_newlocale)) ||
            (NULL == CU_add_test(pSuite, "native locale object", test_native_l))) {
        CU_cleanup_registry();
        return CU_get_error();
    }

    CU_basic_set_mode(CU_BRM_VERBOSE);
    CU_basic_run_tests();
    CU_basic_set_mode(CU_BRM_SILENT);
    CU_automated_package_name_set("CRTUnitTests");
    CU_set_output_filename("CRT-LOCALE-POSIX");
    CU_automated_enable_junit_xml(CU_TRUE);
    CU_automated_run_tests();
    CU_cleanup_registry();

    return CU_get_error();
}
