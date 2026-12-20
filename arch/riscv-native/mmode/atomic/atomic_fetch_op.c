/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    Desc: __atomic_fetch_<op>_N, which return the old value, and
          __atomic_<op>_fetch_N, which return the new one, for add, sub,
          and, or, xor and nand (see atomic_intern.h).
*/

#include "atomic_intern.h"

#if !defined(__riscv_atomic)

#define OP_add(a, b)    ((a) + (b))
#define OP_sub(a, b)    ((a) - (b))
#define OP_and(a, b)    ((a) & (b))
#define OP_or(a, b)     ((a) | (b))
#define OP_xor(a, b)    ((a) ^ (b))
#define OP_nand(a, b)   (~((a) & (b)))

#define FETCH_OP(op, N)                                                         \
U##N atomic_fetch_##op##_##N(volatile void *mem, U##N val, int mo)              \
    ATOMIC_SYMBOL(__atomic_fetch_##op##_##N);                                   \
U##N atomic_fetch_##op##_##N(volatile void *mem, U##N val, int mo)              \
{                                                                               \
    unsigned long mie = atomic_begin(mo);                                       \
    U##N old = *(volatile U##N *)mem;                                           \
    *(volatile U##N *)mem = (U##N)OP_##op(old, val);                            \
    atomic_end(mie, mo);                                                        \
    return old;                                                                 \
}                                                                               \
U##N atomic_##op##_fetch_##N(volatile void *mem, U##N val, int mo)              \
    ATOMIC_SYMBOL(__atomic_##op##_fetch_##N);                                   \
U##N atomic_##op##_fetch_##N(volatile void *mem, U##N val, int mo)              \
{                                                                               \
    unsigned long mie = atomic_begin(mo);                                       \
    U##N res = (U##N)OP_##op(*(volatile U##N *)mem, val);                       \
    *(volatile U##N *)mem = res;                                                \
    atomic_end(mie, mo);                                                        \
    return res;                                                                 \
}

#define FETCH_OPS(op) FETCH_OP(op, 1) FETCH_OP(op, 2) FETCH_OP(op, 4) FETCH_OP(op, 8)

FETCH_OPS(add)
FETCH_OPS(sub)
FETCH_OPS(and)
FETCH_OPS(or)
FETCH_OPS(xor)
FETCH_OPS(nand)

#endif
