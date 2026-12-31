/*
    Copyright (C) 2021-2026, The AROS Development Team. All rights reserved.
*/

#include <stdio.h>
#include <assert.h>

#include <CUnit/Basic.h>
#include <CUnit/Automated.h>

/* The suite initialization function.
  * Returns zero on success, non-zero otherwise.
 */
int init_suite(void)
{
    return 0;
}

/* The suite cleanup function.
  * Returns zero on success, non-zero otherwise.
 */
int clean_suite(void)
{
    return 0;
}

void testCHAR(void)
{
    CU_ASSERT(1 == sizeof(char));
    CU_ASSERT(1 == sizeof(signed char));
    CU_ASSERT(1 == sizeof(unsigned char));
}

void testSHORT(void)
{
    CU_ASSERT(2 == sizeof(short));
    CU_ASSERT(2 == sizeof(short int));
    CU_ASSERT(2 == sizeof(signed short));
    CU_ASSERT(2 == sizeof(signed short int));
    CU_ASSERT(2 == sizeof(unsigned short));
    CU_ASSERT(2 == sizeof(unsigned short int));
}

void testINT(void)
{
#if (__WORDSIZE == 16)
    CU_ASSERT(2 == sizeof(int));
    CU_ASSERT(2 == sizeof(signed));
    CU_ASSERT(2 == sizeof(signed int));
    CU_ASSERT(2 == sizeof(unsigned));
    CU_ASSERT(2 == sizeof(unsigned int));
#else
    CU_ASSERT(4 == sizeof(int));
    CU_ASSERT(4 == sizeof(signed));
    CU_ASSERT(4 == sizeof(signed int));
    CU_ASSERT(4 == sizeof(unsigned));
    CU_ASSERT(4 == sizeof(unsigned int));
#endif
}

void testLONG(void)
{
#if (__WORDSIZE == 64)
    CU_ASSERT(8 == sizeof(long));
    CU_ASSERT(8 == sizeof(long int));
    CU_ASSERT(8 == sizeof(signed long));
    CU_ASSERT(8 == sizeof(signed long int));
    CU_ASSERT(8 == sizeof(unsigned long));
    CU_ASSERT(8 == sizeof(unsigned long int));
#else
    CU_ASSERT(4 == sizeof(long));
    CU_ASSERT(4 == sizeof(long int));
    CU_ASSERT(4 == sizeof(signed long));
    CU_ASSERT(4 == sizeof(signed long int));
    CU_ASSERT(4 == sizeof(unsigned long));
    CU_ASSERT(4 == sizeof(unsigned long int));
#endif
}

void testLLONG(void)
{
    CU_ASSERT(8 == sizeof(long long));
    CU_ASSERT(8 == sizeof(long long int));
    CU_ASSERT(8 == sizeof(signed long long));
    CU_ASSERT(8 == sizeof(signed long long int));
    CU_ASSERT(8 == sizeof(unsigned long long));
    CU_ASSERT(8 == sizeof(unsigned long long int));
}

void testFLOAT(void)
{
    CU_ASSERT(4 == sizeof(float));
}

void testDOUBLE(void)
{
    CU_ASSERT(8 == sizeof(double));
}

void testLDOUBLE(void)
{
#if defined(__arm__) || defined(__powerpc__) || defined(__ppc__)
    CU_ASSERT(8 == sizeof(long double));
#else
    CU_ASSERT(8 < sizeof(long double));
#endif
}

/* The operands are volatile, so that the conversion is done at run time */
void testINTTOFP(void)
{
    static const struct
    {
        long long value;
        float f;
        double d;
    } tests[] =
    {
        {                   0LL,          0.0f,           0.0 },
        {                   1LL,          1.0f,           1.0 },
        {                  -7LL,         -7.0f,          -7.0 },
        {                1000LL,       1000.0f,        1000.0 },
        /* ties to even, then a carry into the exponent */
        {            16777217LL,       0x1p24f,    16777217.0 },
        {            16777219LL,   16777220.0f,    16777219.0 },
        {          2147483647LL,       0x1p31f,  2147483647.0 },
        {         -2147483648LL,      -0x1p31f, -2147483648.0 },
        {          5000000000LL, 5000000000.0f,  5000000000.0 },
        {    9007199254740993LL,       0x1p53f,        0x1p53 },
        { 9223372036854775807LL,       0x1p63f,        0x1p63 }
    };
    unsigned int i;

    for (i = 0; i < sizeof(tests) / sizeof(tests[0]); i++)
    {
        volatile long long ll = tests[i].value;
        volatile unsigned long long ull = tests[i].value;
        volatile float f = ll;
        volatile double d = ll;

        CU_ASSERT(f == tests[i].f);
        CU_ASSERT(d == tests[i].d);

        if (tests[i].value >= 0)
        {
            f = ull;
            d = ull;
            CU_ASSERT(f == tests[i].f);
            CU_ASSERT(d == tests[i].d);
        }

        if (tests[i].value == (int)tests[i].value)
        {
            volatile int n = tests[i].value;

            f = n;
            d = n;
            CU_ASSERT(f == tests[i].f);
            CU_ASSERT(d == tests[i].d);
        }
    }
}

int main(void)
{
    CU_pSuite pSuite = NULL;

    /* initialize the CUnit test registry */
    if (CUE_SUCCESS != CU_initialize_registry())
        return CU_get_error();

   /* add a suite to the registry */
    pSuite = CU_add_suite("StandardTypes_Suite", init_suite, clean_suite);
    if (NULL == pSuite) {
        CU_cleanup_registry();
        return CU_get_error();
    }

   /* add the tests to the suite */
    if ((NULL == CU_add_test(pSuite, "test of char type", testCHAR)) ||
        (NULL == CU_add_test(pSuite, "test of short type", testSHORT)) ||
        (NULL == CU_add_test(pSuite, "test of int type", testINT)) ||
        (NULL == CU_add_test(pSuite, "test of long type", testLONG)) ||
        (NULL == CU_add_test(pSuite, "test of long long type", testLLONG)) ||
        (NULL == CU_add_test(pSuite, "test of float type", testFLOAT)) ||
        (NULL == CU_add_test(pSuite, "test of double type", testDOUBLE)) ||
        (NULL == CU_add_test(pSuite, "test of long double type", testLDOUBLE)) ||
        (NULL == CU_add_test(pSuite, "test of integer to floating point", testINTTOFP)))
    {
        CU_cleanup_registry();
        return CU_get_error();
    }

    /* Run all tests using the CUnit Basic & Automated interfaces */
    CU_basic_set_mode(CU_BRM_VERBOSE);
    CU_basic_run_tests();
    CU_basic_set_mode(CU_BRM_SILENT);
    CU_automated_package_name_set("CRTUnitTests");
    CU_set_output_filename("CRT-Types");
    CU_automated_enable_junit_xml(CU_TRUE);
    CU_automated_run_tests();
    CU_cleanup_registry();

    return CU_get_error();
}
