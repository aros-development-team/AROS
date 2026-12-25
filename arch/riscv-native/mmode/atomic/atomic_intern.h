#ifndef RISCV_MMODE_ATOMIC_INTERN_H
#define RISCV_MMODE_ATOMIC_INTERN_H

/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    Desc: Atomic operations for RV32 machine-mode RISC-V built without
          the A extension.

    Without A, gcc turns every atomic read-modify-write (and 64-bit
    atomic load or store on RV32) into a call to an __atomic_* or
    __sync_* function. These provide them for a single hart running in
    machine mode: the operation is a plain load, op and store with
    mstatus.MIE cleared, so no interrupt and no other task can run
    between them. MIE is restored to what it was, so they can be called
    with interrupts already off and from an interrupt handler.

    A memory order stronger than relaxed adds a fence rw,rw before and
    after the access, which orders it against other bus masters (DMA) as
    the A extension's .aqrl forms would; the hart's own accesses are in
    program order anyway.

    The C functions get other names and the library symbols through asm
    labels: the compare-exchange calls drop the builtin's weak argument,
    so a definition under the builtin's own name conflicts with gcc's
    prototype for it. The symbols are weak, so a program that brings its
    own (Mesa defines the 64-bit __sync functions where the target has
    no 64-bit atomics) keeps it.

    Built with A, the library is empty: such a target uses gcc's own
    instructions and libatomic.
*/

#if !defined(__riscv_atomic)

#include <aros/config.h>
#include <asm/riscv/csr.h>
#include <stddef.h>
#include <stdbool.h>

#if !defined(__AROSPLATFORM_RISCV_MMODE__)
#error "atomic helpers without the A extension need machine mode (mstatus.MIE)"
#endif
#if __riscv_xlen != 32
#error "atomic helpers without the A extension are written for RV32"
#endif
#if defined(__AROSEXEC_SMP__)
#error "atomic helpers without the A extension are atomic on one hart only"
#endif

typedef __UINT8_TYPE__  U1;
typedef __UINT16_TYPE__ U2;
typedef __UINT32_TYPE__ U4;
typedef __UINT64_TYPE__ U8;

#define ATOMIC_SYMBOL(name) __asm__(#name) __attribute__((weak))

/* gcc's memory model argument: the order is in the low 16 bits */
#define ATOMIC_ORDERED(mo)  (((mo) & 0xffff) != __ATOMIC_RELAXED)

static inline __attribute__((always_inline)) unsigned long atomic_begin(int mo)
{
    unsigned long mie;

    __asm__ __volatile__("csrrci %0, mstatus, %1" : "=r"(mie) : "i"(MSTATUS_MIE) : "memory");
    if (ATOMIC_ORDERED(mo))
        __asm__ __volatile__("fence rw, rw" ::: "memory");
    return mie;
}

static inline __attribute__((always_inline)) void atomic_end(unsigned long mie, int mo)
{
    if (ATOMIC_ORDERED(mo))
        __asm__ __volatile__("fence rw, rw" ::: "memory");
    if (mie & MSTATUS_MIE)
        __asm__ __volatile__("csrsi mstatus, %0" :: "i"(MSTATUS_MIE) : "memory");
    else
        __asm__ __volatile__("" ::: "memory");
}

#endif /* !__riscv_atomic */

#endif /* RISCV_MMODE_ATOMIC_INTERN_H */
