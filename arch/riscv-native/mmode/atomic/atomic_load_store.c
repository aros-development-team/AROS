/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    Desc: __atomic_load_N and __atomic_store_N (see atomic_intern.h).
          gcc calls them for 64-bit objects; smaller ones are inline
          loads and stores, and these serve any caller that names them.
*/

#include "atomic_intern.h"

#if !defined(__riscv_atomic)

#define LOAD_STORE(N)                                                           \
U##N atomic_load_##N(const volatile void *mem, int mo)                          \
    ATOMIC_SYMBOL(__atomic_load_##N);                                           \
U##N atomic_load_##N(const volatile void *mem, int mo)                          \
{                                                                               \
    unsigned long mie = atomic_begin(mo);                                       \
    U##N v = *(const volatile U##N *)mem;                                       \
    atomic_end(mie, mo);                                                        \
    return v;                                                                   \
}                                                                               \
void atomic_store_##N(volatile void *mem, U##N val, int mo)                     \
    ATOMIC_SYMBOL(__atomic_store_##N);                                          \
void atomic_store_##N(volatile void *mem, U##N val, int mo)                     \
{                                                                               \
    unsigned long mie = atomic_begin(mo);                                       \
    *(volatile U##N *)mem = val;                                                \
    atomic_end(mie, mo);                                                        \
}

LOAD_STORE(1)
LOAD_STORE(2)
LOAD_STORE(4)
LOAD_STORE(8)

#endif
