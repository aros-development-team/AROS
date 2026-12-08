/*
    Copyright (c) 2026, The AROS Development Team. All rights reserved.

    Desc: virt-riscv kernel internals (QEMU virt, RV32, M-mode, one hart).

    Adapted from arch/riscv64-sbi/kernel/kernel_intern.h: no SBI, MMU,
    PLIC, ACPI, device tree parse or boot package.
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

#undef KernelBase
struct KernelBase;

#define __STR(x) #x
#define STR(x) __STR(x)

/*
 * Machine-mode timer bits: asm/cpu.h names only the bits shared code
 * uses (FS sits at the same bits in mstatus as in sstatus).
 */
#define MIE_MTIE            0x00000080UL    /* mie: machine timer enable  */
#define MIP_MTIP            0x00000080UL    /* mip: machine timer pending */

/* QEMU virt's fixed memory map (qemu-system-riscv32 -M virt,dumpdtb=) */
#define VIRT_RAM_BASE       0x80000000UL
#define VIRT_RAM_SIZE       (128UL << 20)   /* rv32/virt/run.sh: -m 128M   */
#define VIRT_CLINT_BASE     0x02000000UL
#define VIRT_CLINT_MTIMECMP (VIRT_CLINT_BASE + 0x4000)  /* hart 0           */
#define VIRT_CLINT_MTIME    (VIRT_CLINT_BASE + 0xbff8)
#define VIRT_TIMEBASE_HZ    10000000UL      /* /cpus timebase-frequency    */
#define VIRT_TEST_BASE      0x00100000UL    /* sifive_test: exit QEMU      */

/* sifive_test: 0x5555 = exit 0, (n << 16) | 0x3333 = exit n */
static inline void __attribute__((noreturn)) krnVirtExit(unsigned int code)
{
    *(volatile uint32_t *)VIRT_TEST_BASE = code ? ((code << 16) | 0x3333)
                                                : 0x5555;
    for (;;)
        asm volatile("wfi");
}

/* The hart we were booted on, as QEMU's reset code passed it */
extern unsigned long __boot_hartid;

/* The time counter (riscv-native reads the time CSR) */
static inline uint64_t krnReadTime(void)
{
    return krnRVReadTime();
}

/* Polled 16550 console (kernel_console.c) */
void krnUartPutC(char c);
int  krnUartGetC(void);
void krnUartPutStr(const char *s);
void krnUartPutHex(uint32_t val);
void krnUartPutHex64(uint64_t val);
void krnUartPutHex8(unsigned char val);
void krnUartPutDec(uint32_t val);

/* Trap entry (riscv-native's traps.S) */
extern void __trap_entry(void);
struct ExceptionContext;

/* Timer tick (kernel_timer.c), from the CLINT */
extern volatile uint32_t __timer_ticks;
extern uint32_t __timebase_freq;
void krnTimerInit(uint32_t timebase_hz, uint32_t tick_hz);
void krnTimerTick(struct ExceptionContext *ctx);

/* Command line words (kernel_startup.c) */
int krnArgMatch(const char *args, const char *word);

/* Self-tests (kernel_tests.c); the verdict bits are the QEMU exit code */
#define FAIL_SCHED      1
#define FAIL_FPU        2
#define FAIL_PREEMPT    4
#define FAIL_EXEC       8
#define FAIL_DISABLE    16
#define FAIL_CACHE      32
int krnRunTests(const char *cmdline, unsigned int *fail);

/* One hart: the logical CPU number is always 0 */
static inline int GetCPUNumber(void)
{
    return (int)krnRVCPUNumber();
}

#endif /* KERNEL_INTERN_H_ */
