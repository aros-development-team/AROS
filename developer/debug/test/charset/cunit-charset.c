/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    charset.library: lookups, sharing, charsets.prefs, and use from tasks.
    Needs LOCALE:Charsets and the default ENV:Sys/charsets.prefs.
*/

#include <exec/memory.h>
#include <exec/tasks.h>
#include <libraries/charset.h>
#include <proto/exec.h>
#include <proto/charset.h>
#include <proto/alib.h>

#include <string.h>

#include <CUnit/Basic.h>
#include <CUnit/Automated.h>

struct Library *CharsetBase;

static int init_suite(void)
{
    CharsetBase = OpenLibrary(CHARSETNAME, 1);
    return CharsetBase ? 0 : -1;
}

static int clean_suite(void)
{
    CloseLibrary(CharsetBase);
    return 0;
}

static void test_names(void)
{
    const struct CharsetInfo *a, *b, *c, *d;

    a = ObtainCharset("KOI8-R");
    CU_ASSERT_PTR_NOT_NULL_FATAL(a);
    CU_ASSERT_STRING_EQUAL(a->ci_Name, "KOI8-R");
    CU_ASSERT_EQUAL(a->ci_MIBenum, 2084);
    CU_ASSERT_EQUAL(a->ci_Kind, CHK_8BIT);

    /* One copy for everybody, whatever name it is asked by */
    b = ObtainCharset("koi8r");
    c = ObtainCharsetMIB(2084);
    CU_ASSERT_PTR_EQUAL(b, a);
    CU_ASSERT_PTR_EQUAL(c, a);

    /* An alias that is not the file's name */
    d = ObtainCharset("CP1252");
    CU_ASSERT_PTR_NOT_NULL(d);
    if(d)
        CU_ASSERT_STRING_EQUAL(d->ci_Name, "windows-1252");

    CU_ASSERT_PTR_NULL(ObtainCharset("NO-SUCH-CODESET"));
    CU_ASSERT_PTR_NULL(ObtainCharset("../Unicode"));
    CU_ASSERT_PTR_NULL(ObtainCharset(""));
    CU_ASSERT_PTR_NULL(ObtainCharsetMIB(0));
    CU_ASSERT_PTR_NULL(ObtainCharsetMIB(65000));

    ReleaseCharset(d);
    ReleaseCharset(c);
    ReleaseCharset(b);
    ReleaseCharset(a);
    ReleaseCharset(NULL);
}

static void test_tables(void)
{
    const struct CharsetInfo *ci = ObtainCharset("KOI8-R");
    int sorted = 1, inverse = 1;

    CU_ASSERT_PTR_NOT_NULL_FATAL(ci);
    /* KOI8-R 0xC1 is U+0430 CYRILLIC SMALL LETTER A, 0xE1 its capital */
    CU_ASSERT_EQUAL(ci->ci_ToUCS[0xC1 - 0x80], 0x0430);
    CU_ASSERT_EQUAL(ci->ci_ToUCS[0xE1 - 0x80], 0x0410);
    CU_ASSERT(ci->ci_Classes[0xC1] & CHCF_LOWER);
    CU_ASSERT(ci->ci_Classes[0xE1] & CHCF_UPPER);
    CU_ASSERT_EQUAL(ci->ci_ToUpper[0xC1], 0xE1);
    CU_ASSERT_EQUAL(ci->ci_ToLower[0xE1], 0xC1);
    CU_ASSERT(ci->ci_Classes['a'] & CHCF_LOWER);
    CU_ASSERT_EQUAL(ci->ci_ToUpper['a'], 'A');

    CU_ASSERT_EQUAL(ci->ci_FromUCSCount, 128);
    for(int i = 0; i < ci->ci_FromUCSCount; i++) {
        const struct CharsetFromUCS *f = &ci->ci_FromUCS[i];

        if(i && ci->ci_FromUCS[i - 1].cf_UCS >= f->cf_UCS)
            sorted = 0;
        if(f->cf_Byte < 0x80 || ci->ci_ToUCS[f->cf_Byte - 0x80] != f->cf_UCS)
            inverse = 0;
    }
    CU_ASSERT(sorted);
    CU_ASSERT(inverse);
    ReleaseCharset(ci);
}

static void test_unicode(void)
{
    const struct UnicodeData *a = ObtainUnicodeData(), *b = ObtainUnicodeData();
    ULONG i;
    int found = 0;

    CU_ASSERT_PTR_NOT_NULL_FATAL(a);
    CU_ASSERT_PTR_EQUAL(a, b);
    CU_ASSERT(a->ud_ClassCount > 1000);
    CU_ASSERT(a->ud_ToUpperCount > 0);
    CU_ASSERT(a->ud_ToLowerCount > 0);
    /* U+0105 LATIN SMALL LETTER A WITH OGONEK */
    for(i = 0; i < a->ud_ClassCount; i++) {
        if(a->ud_Classes[i].ucr_First <= 0x105 && a->ud_Classes[i].ucr_Last >= 0x105) {
            found = (a->ud_Classes[i].ucr_Flags & (CHCF_ALPHA | CHCF_LOWER)) == (CHCF_ALPHA | CHCF_LOWER);
            break;
        }
    }
    CU_ASSERT(found);
    ReleaseUnicodeData(b);
    ReleaseUnicodeData(a);
    ReleaseUnicodeData(NULL);
}

static void test_language(void)
{
    ULONG mib = 0;
    char name[32];

    CU_ASSERT_EQUAL(LanguageCharset("polish", &mib, name, sizeof(name)), LCS_LANGUAGE);
    CU_ASSERT_EQUAL(mib, 5);
    CU_ASSERT_STRING_EQUAL(name, "ISO-8859-2");

    mib = 0;
    CU_ASSERT_EQUAL(LanguageCharset("Russian.language", &mib, name, sizeof(name)), LCS_LANGUAGE);
    CU_ASSERT_EQUAL(mib, 2104);
    CU_ASSERT_STRING_EQUAL(name, "Amiga-1251");

    /* No entry of its own: the default */
    mib = 0;
    CU_ASSERT_EQUAL(LanguageCharset("klingon", &mib, name, sizeof(name)), LCS_DEFAULT);
    CU_ASSERT_EQUAL(mib, 4);
    CU_ASSERT_STRING_EQUAL(name, "ISO-8859-1");
    mib = 0;
    CU_ASSERT_EQUAL(LanguageCharset(NULL, &mib, NULL, 0), LCS_DEFAULT);
    CU_ASSERT_EQUAL(mib, 4);

    /* A short buffer is truncated, not overrun */
    memset(name, 'x', sizeof(name));
    CU_ASSERT_EQUAL(LanguageCharset("polish", &mib, name, 4), LCS_LANGUAGE);
    CU_ASSERT_STRING_EQUAL(name, "ISO");
    CU_ASSERT_EQUAL(name[4], 'x');
}

/* Plain tasks (not processes), all asking at once for sets that are not
   loaded yet */
#define NTASKS  6

static struct Task *parent;
static ULONG donesig;
static const struct CharsetInfo *task_ci[NTASKS];
static const struct UnicodeData *task_ud[NTASKS];
static volatile int task_next, task_done;

static void task_func(void)
{
    int me;

    Forbid();
    me = task_next++;
    Permit();

    if(me & 1)
        task_ci[me] = ObtainCharsetMIB(2257);           /* windows-1257 */
    else
        task_ci[me] = ObtainCharset("CP1257");
    task_ud[me] = ObtainUnicodeData();

    Forbid();
    task_done++;
    Signal(parent, donesig);
    Permit();
}

static void test_tasks(void)
{
    BYTE sig = AllocSignal(-1);
    int started = 0, i;

    CU_ASSERT_FATAL(sig != -1);
    parent = FindTask(NULL);
    donesig = 1UL << sig;
    task_next = 0;
    task_done = 0;
    for(i = 0; i < NTASKS; i++) {
        task_ci[i] = NULL;
        task_ud[i] = NULL;
    }

    for(i = 0; i < NTASKS; i++)
        if(CreateTask("charset test task", 0, task_func, 16384))
            started++;
    CU_ASSERT_EQUAL(started, NTASKS);

    /* Signals can merge: count the tasks that are done */
    for(;;) {
        int done;

        Forbid();
        done = task_done;
        Permit();
        if(done == started)
            break;
        Wait(donesig);
    }

    for(i = 0; i < started; i++) {
        CU_ASSERT_PTR_NOT_NULL(task_ci[i]);
        CU_ASSERT_PTR_EQUAL(task_ci[i], task_ci[0]);
        CU_ASSERT_PTR_NOT_NULL(task_ud[i]);
        CU_ASSERT_PTR_EQUAL(task_ud[i], task_ud[0]);
    }
    if(task_ci[0])
        CU_ASSERT_STRING_EQUAL(task_ci[0]->ci_Name, "windows-1257");
    for(i = 0; i < started; i++) {
        ReleaseCharset(task_ci[i]);
        ReleaseUnicodeData(task_ud[i]);
    }
    FreeSignal(sig);
}

/* The low memory handler frees only what nobody holds */
static void test_lowmem(void)
{
    const struct CharsetInfo *held = ObtainCharset("ISO-8859-5"), *again, *loose;
    APTR huge;

    CU_ASSERT_PTR_NOT_NULL_FATAL(held);
    loose = ObtainCharset("ISO-8859-7");
    CU_ASSERT_PTR_NOT_NULL(loose);
    ReleaseCharset(loose);

    /* Fails, after asking every memory handler to free what it can */
    huge = AllocMem(0x7FFFFFF0, MEMF_ANY);
    CU_ASSERT_PTR_NULL(huge);
    if(huge)
        FreeMem(huge, 0x7FFFFFF0);

    CU_ASSERT_STRING_EQUAL(held->ci_Name, "ISO-8859-5");
    CU_ASSERT_EQUAL(held->ci_ToUCS[0xB0 - 0x80], 0x0410);
    again = ObtainCharset("ISO-8859-5");
    CU_ASSERT_PTR_EQUAL(again, held);
    ReleaseCharset(again);

    loose = ObtainCharset("ISO-8859-7");
    CU_ASSERT_PTR_NOT_NULL(loose);
    if(loose)
        CU_ASSERT_STRING_EQUAL(loose->ci_Name, "ISO-8859-7");
    ReleaseCharset(loose);
    ReleaseCharset(held);
}

int main(void)
{
    CU_pSuite pSuite;

    if(CUE_SUCCESS != CU_initialize_registry())
        return CU_get_error();

    pSuite = CU_add_suite("Charset_Suite", init_suite, clean_suite);
    if(NULL == pSuite) {
        CU_cleanup_registry();
        return CU_get_error();
    }

    if((NULL == CU_add_test(pSuite, "lookup by name, alias and MIBenum", test_names)) ||
            (NULL == CU_add_test(pSuite, "character set tables", test_tables)) ||
            (NULL == CU_add_test(pSuite, "Unicode data", test_unicode)) ||
            (NULL == CU_add_test(pSuite, "charsets.prefs", test_language)) ||
            (NULL == CU_add_test(pSuite, "concurrent use from tasks", test_tasks)) ||
            (NULL == CU_add_test(pSuite, "low memory", test_lowmem))) {
        CU_cleanup_registry();
        return CU_get_error();
    }

    CU_basic_set_mode(CU_BRM_VERBOSE);
    CU_basic_run_tests();
    CU_basic_set_mode(CU_BRM_SILENT);
    CU_automated_package_name_set("CharsetUnitTests");
    CU_set_output_filename("Charset");
    CU_automated_enable_junit_xml(CU_TRUE);
    CU_automated_run_tests();
    CU_cleanup_registry();

    return CU_get_error();
}
