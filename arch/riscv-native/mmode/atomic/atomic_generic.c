/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    Desc: The size-argument forms gcc calls for objects that are not 1,
          2, 4 or 8 bytes, and __atomic_is_lock_free (see
          atomic_intern.h). The bytes are
          copied one at a time with interrupts off: no library calls.
*/

#include "atomic_intern.h"

#if !defined(__riscv_atomic)

static inline __attribute__((always_inline)) void copy(volatile U1 *d, const volatile U1 *s,
                                                       size_t n)
{
    while (n--)
        *d++ = *s++;
}

void atomic_load(size_t n, const volatile void *mem, void *ret, int mo)
    ATOMIC_SYMBOL(__atomic_load);
void atomic_load(size_t n, const volatile void *mem, void *ret, int mo)
{
    unsigned long mie = atomic_begin(mo);

    copy(ret, mem, n);
    atomic_end(mie, mo);
}

void atomic_store(size_t n, volatile void *mem, void *val, int mo)
    ATOMIC_SYMBOL(__atomic_store);
void atomic_store(size_t n, volatile void *mem, void *val, int mo)
{
    unsigned long mie = atomic_begin(mo);

    copy(mem, val, n);
    atomic_end(mie, mo);
}

/* ret may be val: each byte is read from val before ret's is written */
void atomic_exchange(size_t n, volatile void *mem, void *val, void *ret, int mo)
    ATOMIC_SYMBOL(__atomic_exchange);
void atomic_exchange(size_t n, volatile void *mem, void *val, void *ret, int mo)
{
    volatile U1 *m = mem;
    U1 *v = val, *r = ret;
    unsigned long mie = atomic_begin(mo);

    while (n--)
    {
        U1 old = *m, b = *v++;

        *m++ = b;
        *r++ = old;
    }
    atomic_end(mie, mo);
}

/* On a mismatch the bytes found go to *expected, as the builtin asks */
bool atomic_compare_exchange(size_t n, volatile void *mem, void *expected,
                             void *desired, int smo, int fmo)
    ATOMIC_SYMBOL(__atomic_compare_exchange);
bool atomic_compare_exchange(size_t n, volatile void *mem, void *expected,
                             void *desired, int smo, int fmo)
{
    int mo = ATOMIC_ORDERED(smo) ? smo : fmo;
    const volatile U1 *m = mem;
    U1 *e = expected;
    unsigned long mie = atomic_begin(mo);
    size_t i;
    bool ok = true;

    for (i = 0; i < n; i++)
        if (m[i] != e[i])
        {
            ok = false;
            break;
        }
    if (ok)
        copy(mem, desired, n);
    else
        copy(e, m, n);
    atomic_end(mie, mo);
    return ok;
}

/* Lock-free for the sizes gcc has sized helpers for */
bool atomic_is_lock_free(size_t n, const volatile void *ptr)
    ATOMIC_SYMBOL(__atomic_is_lock_free);
bool atomic_is_lock_free(size_t n, const volatile void *ptr)
{
    (void)ptr;
    return n == 1 || n == 2 || n == 4 || n == 8;
}

#endif
