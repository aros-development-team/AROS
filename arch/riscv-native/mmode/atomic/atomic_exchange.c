/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    Desc: __atomic_exchange_N, __atomic_compare_exchange_N and
          __atomic_test_and_set (see atomic_intern.h).
*/

#include "atomic_intern.h"

#if !defined(__riscv_atomic)

#define EXCHANGE(N)                                                             \
U##N atomic_exchange_##N(volatile void *mem, U##N val, int mo)                  \
    ATOMIC_SYMBOL(__atomic_exchange_##N);                                       \
U##N atomic_exchange_##N(volatile void *mem, U##N val, int mo)                  \
{                                                                               \
    unsigned long mie = atomic_begin(mo);                                       \
    U##N old = *(volatile U##N *)mem;                                           \
    *(volatile U##N *)mem = val;                                                \
    atomic_end(mie, mo);                                                        \
    return old;                                                                 \
}                                                                               \
/* No weak argument: gcc drops it from the library call. On a mismatch the  \
   value found goes to *expected, as the builtin asks. */                      \
bool atomic_compare_exchange_##N(volatile void *mem, void *expected,            \
                                 U##N desired, int smo, int fmo)                \
    ATOMIC_SYMBOL(__atomic_compare_exchange_##N);                               \
bool atomic_compare_exchange_##N(volatile void *mem, void *expected,            \
                                 U##N desired, int smo, int fmo)                \
{                                                                               \
    int mo = ATOMIC_ORDERED(smo) ? smo : fmo;                                   \
    unsigned long mie;                                                          \
    U##N cur;                                                                   \
    bool ok;                                                                    \
                                                                                \
    mie = atomic_begin(mo);                                                     \
    cur = *(volatile U##N *)mem;                                                \
    ok = (cur == *(U##N *)expected);                                            \
    if (ok)                                                                     \
        *(volatile U##N *)mem = desired;                                        \
    atomic_end(mie, mo);                                                        \
    if (!ok)                                                                    \
        *(U##N *)expected = cur;                                                \
    return ok;                                                                  \
}

EXCHANGE(1)
EXCHANGE(2)
EXCHANGE(4)
EXCHANGE(8)

/*
 * Sets the byte at mem to the "set" value and returns whether it was set
 * before. gcc calls the unsuffixed name; the sized names are for code
 * that calls them by name.
 */
static inline __attribute__((always_inline)) bool test_and_set(volatile void *mem, int mo)
{
    unsigned long mie = atomic_begin(mo);
    U1 old = *(volatile U1 *)mem;

    *(volatile U1 *)mem = __GCC_ATOMIC_TEST_AND_SET_TRUEVAL;
    atomic_end(mie, mo);
    return old != 0;
}

#define TEST_AND_SET(name)                                                      \
bool atomic_##name(volatile void *mem, int mo) ATOMIC_SYMBOL(__atomic_##name);  \
bool atomic_##name(volatile void *mem, int mo)                                  \
{                                                                               \
    return test_and_set(mem, mo);                                               \
}

TEST_AND_SET(test_and_set)
TEST_AND_SET(test_and_set_1)
TEST_AND_SET(test_and_set_2)
TEST_AND_SET(test_and_set_4)
TEST_AND_SET(test_and_set_8)

#endif
