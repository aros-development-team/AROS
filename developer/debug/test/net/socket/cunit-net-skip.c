/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    CUnit tests for how the tests of this directory say that something was
    not tested, ST_SKIP() and ST_SKIP_PART() of socktest.h: every skip has
    its line, with the test's name and the reason, also several in one test
    and in both runs; a test that fails before or after a skip is reported
    as failed; the tests after it run.

    The tests that skip and fail on purpose run first, in a registry of
    their own, with their output in a file; what they left is then tested.
    Needs no stack.

    Usage:  cunit-net-skip
*/

#include "socktest.h"

#include <proto/dos.h>
#include <fcntl.h>
#include <unistd.h>

struct Library *SocketBase = NULL;

#define LOGFILE     "T:cunit-net-skip.log"

static char text[8192];
static unsigned int ran[2], failed[2], asserts[2];
static int logged;

/* ------------------------------------------------- the tests looked at */

static void inGOOD(void) { CU_ASSERT(1); }
static void inWHOLE(void) { ST_SKIP("no such thing"); }
static void inPART(void) { CU_ASSERT(1); ST_SKIP_PART("half of it"); }
static void inFAIL_FIRST(void) { CU_ASSERT(0); ST_SKIP("gone after"); }
static void inFAIL_LAST(void) { ST_SKIP_PART("gone before"); CU_ASSERT(0); }
static void inMANY(void) { ST_SKIP_PART("first"); CU_ASSERT(1); ST_SKIP_PART("second"); ST_SKIP_PART("third"); }
static void inMANY_FAIL(void) { ST_SKIP_PART("one"); CU_ASSERT(0); ST_SKIP_PART("two"); }

static void counts(int i)
{
    ran[i] = CU_get_number_of_tests_run();
    failed[i] = CU_get_number_of_tests_failed();
    asserts[i] = CU_get_number_of_asserts();
}

/* Run them twice, as the programs here do, their output in LOGFILE. */
static void look(void)
{
    CU_pSuite p;
    int out, file;
    long n;

    fflush(stdout);
    out = dup(STDOUT_FILENO);
    file = open(LOGFILE, O_CREAT | O_TRUNC | O_RDWR, 0644);
    if (out < 0 || file < 0 || dup2(file, STDOUT_FILENO) < 0)
        return;
    if (CU_initialize_registry() == CUE_SUCCESS) {
        p = CU_add_suite("INNER", NULL, NULL);
        CU_add_test(p, "good", inGOOD);
        CU_add_test(p, "whole", inWHOLE);
        CU_add_test(p, "part", inPART);
        CU_add_test(p, "fail first", inFAIL_FIRST);
        CU_add_test(p, "fail last", inFAIL_LAST);
        CU_add_test(p, "many", inMANY);
        CU_add_test(p, "many, failed", inMANY_FAIL);
        CU_add_test(p, "good again", inGOOD);
        CU_basic_set_mode(CU_BRM_VERBOSE);
        CU_basic_run_tests();
        counts(0);
        CU_basic_run_tests();
        counts(1);
        CU_cleanup_registry();
    }
    fflush(stdout);
    dup2(out, STDOUT_FILENO);
    close(out);
    lseek(file, 0, SEEK_SET);
    n = read(file, text, sizeof(text) - 1);
    close(file);
    remove(LOGFILE);
    logged = n > 0 && n < (long)sizeof(text) - 1;
}

/* How often line is a whole line of the output. */
static int lines(const char *line)
{
    const char *p = text;
    size_t len = strlen(line);
    int n = 0;

    while ((p = strstr(p, line)) != NULL) {
        if ((p == text || p[-1] == '\n') && (p[len] == '\n' || p[len] == '\0'))
            n++;
        p += len;
    }
    return n;
}

/* ----------------------------------------------------------------- tests */

static void testSKIP_LINES(void)
{
    CU_ASSERT_FATAL(logged);
    CU_ASSERT_EQUAL(lines("SKIP whole: no such thing"), 2);
    CU_ASSERT_EQUAL(lines("SKIP part of part: half of it"), 2);
}

static void testSKIP_MANY(void)
{
    CU_ASSERT_FATAL(logged);
    CU_ASSERT_EQUAL(lines("SKIP part of many: first"), 2);
    CU_ASSERT_EQUAL(lines("SKIP part of many: second"), 2);
    CU_ASSERT_EQUAL(lines("SKIP part of many: third"), 2);
}

/* A failure is reported whichever came first, and its skips too. */
static void testSKIP_FAILED(void)
{
    CU_ASSERT_FATAL(logged);
    CU_ASSERT_EQUAL(failed[0], 3);
    CU_ASSERT_EQUAL(failed[1], 3);
    CU_ASSERT_EQUAL(lines("SKIP fail first: gone after"), 2);
    CU_ASSERT_EQUAL(lines("SKIP part of fail last: gone before"), 2);
    CU_ASSERT_EQUAL(lines("SKIP part of many, failed: one"), 2);
    CU_ASSERT_EQUAL(lines("SKIP part of many, failed: two"), 2);
}

/* A skip stops nothing: every test runs, in both runs, each skip a pass. */
static void testSKIP_GOES_ON(void)
{
    CU_ASSERT_FATAL(logged);
    CU_ASSERT_EQUAL(ran[0], 8);
    CU_ASSERT_EQUAL(ran[1], 8);
    CU_ASSERT_EQUAL(asserts[0], 16);
    CU_ASSERT_EQUAL(asserts[1], 16);
}

int main(void)
{
    CU_pSuite p;

    look();
    if (CU_initialize_registry() != CUE_SUCCESS)
        return CU_get_error();
    p = CU_add_suite("SKIP_Suite", NULL, NULL);
    if (p == NULL ||
        !CU_add_test(p, "a skip prints its line", testSKIP_LINES) ||
        !CU_add_test(p, "each of several in one test", testSKIP_MANY) ||
        !CU_add_test(p, "a failed test stays failed", testSKIP_FAILED) ||
        !CU_add_test(p, "every test runs, in both runs", testSKIP_GOES_ON))
    {
        CU_cleanup_registry();
        return CU_get_error();
    }
    CU_basic_set_mode(CU_BRM_VERBOSE);
    CU_basic_run_tests();
    CU_basic_set_mode(CU_BRM_SILENT);
    CU_automated_package_name_set("NetUnitTests");
    CU_set_output_filename("Net-SKIP");
    CU_automated_enable_junit_xml(CU_TRUE);
    CU_automated_run_tests();
    CU_cleanup_registry();
    return CU_get_error();
}
