/*
    Copyright (c) 2026, The AROS Development Team. All rights reserved.

    Desc: rp2350-riscv kernel internals (RP2350, Hazard3 core 0, M-mode).

    Adapted from arch/riscv-virt/kernel/kernel_intern.h: SIO's machine
    timer instead of a CLINT, no device tree, no exit device.
*/

#ifndef KERNEL_INTERN_H_
#define KERNEL_INTERN_H_

#include <aros/libcall.h>
#include <inttypes.h>
#include <exec/lists.h>
#include <exec/execbase.h>
#include <exec/memory.h>
#include <utility/tagitem.h>
#include <stdio.h>
#include <stdarg.h>

#include "kernel_riscv.h"
#include "kernel_mmode.h"
#include "hardware.h"

#undef KernelBase
struct KernelBase;

#define __STR(x) #x
#define STR(x) __STR(x)

/* The machine-mode files' contract (riscv-native/mmode, kernel_mmode.h) */
#define MMODE_TIMEBASE_HZ   1000000UL       /* clk_ref 12 MHz / 12 */
#define MMODE_MTIME         RP2350_MTIME
#define MMODE_MTIMECMP      RP2350_MTIMECMP

/* The hart we were booted on */
extern unsigned long __boot_hartid;

/* The time counter (riscv-native calls RVI_ReadTime = krnMTimeRead) */
static inline uint64_t krnReadTime(void)
{
    return krnRVReadTime();
}

/* The console (kernel_mmode.h's krnUart*) is UART0, a polled PL011
   (kernel_console.c); this waits until it has sent everything */
void krnUartDrain(void);

/* The platform's FAIL bits, after kernel_mmode.h's */
#define FAIL_ATOMIC         64      /* testatomic */

/* testatomic (atomic_test.c): runs if its word is on the command line;
   returns 1 if it ran */
int krnAtomicTests(const char *cmdline, unsigned int *fail);

/* Trap entry (riscv-native's traps.S) */
extern void __trap_entry(void);

/* One hart: the logical CPU number is always 0 */
static inline int GetCPUNumber(void)
{
    return (int)krnRVCPUNumber();
}

#endif /* KERNEL_INTERN_H_ */
