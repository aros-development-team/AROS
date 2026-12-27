/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    Desc: The legacy __sync_*_N functions (see atomic_intern.h). Each
          runs as sequentially consistent.
*/

#include "atomic_intern.h"

#if !defined(__riscv_atomic)

#define SYNC_MO __ATOMIC_SEQ_CST

#define OP_add(a, b)    ((a) + (b))
#define OP_sub(a, b)    ((a) - (b))
#define OP_and(a, b)    ((a) & (b))
#define OP_or(a, b)     ((a) | (b))
#define OP_xor(a, b)    ((a) ^ (b))
#define OP_nand(a, b)   (~((a) & (b)))

#define SYNC_OP(op, N)                                                          \
U##N sync_fetch_and_##op##_##N(volatile void *mem, U##N val)                    \
    ATOMIC_SYMBOL(__sync_fetch_and_##op##_##N);                                 \
U##N sync_fetch_and_##op##_##N(volatile void *mem, U##N val)                    \
{                                                                               \
    unsigned long mie = atomic_begin(SYNC_MO);                                  \
    U##N old = *(volatile U##N *)mem;                                           \
    *(volatile U##N *)mem = (U##N)OP_##op(old, val);                            \
    atomic_end(mie, SYNC_MO);                                                   \
    return old;                                                                 \
}                                                                               \
U##N sync_##op##_and_fetch_##N(volatile void *mem, U##N val)                    \
    ATOMIC_SYMBOL(__sync_##op##_and_fetch_##N);                                 \
U##N sync_##op##_and_fetch_##N(volatile void *mem, U##N val)                    \
{                                                                               \
    unsigned long mie = atomic_begin(SYNC_MO);                                  \
    U##N res = (U##N)OP_##op(*(volatile U##N *)mem, val);                       \
    *(volatile U##N *)mem = res;                                                \
    atomic_end(mie, SYNC_MO);                                                   \
    return res;                                                                 \
}

#define SYNC_SIZE(N)                                                            \
SYNC_OP(add, N) SYNC_OP(sub, N) SYNC_OP(and, N)                                 \
SYNC_OP(or, N) SYNC_OP(xor, N) SYNC_OP(nand, N)                                 \
U##N sync_val_compare_and_swap_##N(volatile void *mem, U##N oldval,             \
                                   U##N newval)                                 \
    ATOMIC_SYMBOL(__sync_val_compare_and_swap_##N);                             \
U##N sync_val_compare_and_swap_##N(volatile void *mem, U##N oldval,             \
                                   U##N newval)                                 \
{                                                                               \
    unsigned long mie = atomic_begin(SYNC_MO);                                  \
    U##N cur = *(volatile U##N *)mem;                                           \
    if (cur == oldval)                                                          \
        *(volatile U##N *)mem = newval;                                         \
    atomic_end(mie, SYNC_MO);                                                   \
    return cur;                                                                 \
}                                                                               \
bool sync_bool_compare_and_swap_##N(volatile void *mem, U##N oldval,            \
                                    U##N newval)                                \
    ATOMIC_SYMBOL(__sync_bool_compare_and_swap_##N);                            \
bool sync_bool_compare_and_swap_##N(volatile void *mem, U##N oldval,            \
                                    U##N newval)                                \
{                                                                               \
    return sync_val_compare_and_swap_##N(mem, oldval, newval) == oldval;        \
}                                                                               \
U##N sync_lock_test_and_set_##N(volatile void *mem, U##N val)                   \
    ATOMIC_SYMBOL(__sync_lock_test_and_set_##N);                                \
U##N sync_lock_test_and_set_##N(volatile void *mem, U##N val)                   \
{                                                                               \
    unsigned long mie = atomic_begin(SYNC_MO);                                  \
    U##N old = *(volatile U##N *)mem;                                           \
    *(volatile U##N *)mem = val;                                                \
    atomic_end(mie, SYNC_MO);                                                   \
    return old;                                                                 \
}                                                                               \
void sync_lock_release_##N(volatile void *mem)                                  \
    ATOMIC_SYMBOL(__sync_lock_release_##N);                                     \
void sync_lock_release_##N(volatile void *mem)                                  \
{                                                                               \
    unsigned long mie = atomic_begin(SYNC_MO);                                  \
    *(volatile U##N *)mem = 0;                                                  \
    atomic_end(mie, SYNC_MO);                                                   \
}

SYNC_SIZE(1)
SYNC_SIZE(2)
SYNC_SIZE(4)
SYNC_SIZE(8)

void sync_synchronize(void) ATOMIC_SYMBOL(__sync_synchronize);
void sync_synchronize(void)
{
    __asm__ __volatile__("fence rw, rw" ::: "memory");
}

#endif
