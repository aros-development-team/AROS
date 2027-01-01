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

/* The scheduler tick (krnTimerInit()) */
#define RP2350_TICK_HZ      100

/* The hart we were booted on */
extern unsigned long __boot_hartid;

/* The time counter (riscv-native calls RVI_ReadTime = krnMTimeRead) */
static inline uint64_t krnReadTime(void)
{
    return krnRVReadTime();
}

/* The console (kernel_mmode.h's krnUart*) is UART0, a PL011
   (kernel_console.c). krnUartDrain() waits until it has sent
   everything; krnUartRxInit() moves its input to the receive interrupt
   once kernel.resource is up. */
void krnUartDrain(void);
void krnUartRxInit(void);
/* Bytes the receive interrupt put in the console's ring, bytes it
   dropped with the ring full, and bytes received with an error */
extern volatile ULONG __rp2350_rx_irq;
extern volatile ULONG __rp2350_rx_dropped;
extern volatile ULONG __rp2350_rx_errors;

/* The platform's FAIL bits, after kernel_mmode.h's */
#define FAIL_ATOMIC         64      /* testatomic */
#define FAIL_PLL            128     /* PLL_SYS lock or clk_sys switch */
#define FAIL_PSRAM          256     /* testpsram */
#define FAIL_PSRAMFIRST     512     /* psramfirst */
#define FAIL_IRQ            1024    /* testirq */
#define FAIL_UARTRX         2048    /* testuartrx */

/* testatomic (atomic_test.c): runs if its word is on the command line;
   returns 1 if it ran */
int krnAtomicTests(const char *cmdline, unsigned int *fail);

/* Trap entry (riscv-native's traps.S) */
extern void __trap_entry(void);

/*
 * Code and data that must be in SRAM in both images (ldscript.lds and
 * ldscript-sram.lds).
 *
 * The kernel runs from flash through the XIP cache. While QMI direct
 * mode is on (bringing the PSRAM up, psram_init.c) every XIP access is
 * a bus error, so the code that drives it has to be fetched from SRAM,
 * and so does every byte it reads and every function it calls. The
 * link scripts put these sections at the start of .data, which
 * startup.S copies into SRAM; check-sramtext.sh fails the link if
 * their code refers to the XIP window. After esp32p4's P4_SRAMCODE.
 *
 * What the check cannot see, a pointer loaded from memory and a call
 * or access through it, is left to the code: an RP2350_SRAMCODE
 * function may call only other RP2350_SRAMCODE functions and touch
 * only device registers, its own stack and RP2350_SRAMDATA or
 * RP2350_SRAMRODATA objects. The platform files compile at -O0, so a
 * static inline helper stays a call into flash unless it is
 * RP2350_SRAMCODE itself; noinline keeps the compiler from copying a
 * body into a caller in flash.
 */
#define RP2350_SRAMCODE __attribute__((section(".sramtext"), noinline, used))
#define RP2350_SRAMDATA __attribute__((section(".sramdata"), used))
/* Constant data: gcc refuses const and non-const objects in one named
   section, and the link scripts glob .sramdata* */
#define RP2350_SRAMRODATA __attribute__((section(".sramdata.ro"), used))

/* cpuclock.c */
int krnPLLSysUp(void);
uint32_t krnClkSysKHz(void);

/* psram_test.c: testpsram and psramfirst; returns how many ran */
int krnPSRAMTests(const char *cmdline, unsigned int *fail);

/* kernel_irq.c: Hazard3's external interrupt controller (Xh3irq) */
void krnXh3irqInit(void);
void krnXh3irqDispatch(void);
void krnRP2350TimerTick(struct ExceptionContext *ctx);
/* Deliveries per line, and dispatch hook calls (interrupt traps) */
extern volatile ULONG __rp2350_irq_counts[RP2350_IRQ_COUNT];
extern volatile ULONG __rp2350_irq_traps;
/* Lines throttled for storming, since boot */
extern volatile ULONG __rp2350_irq_throttles;

/* irq_test.c: testirq and testuartrx; returns how many ran */
int krnIRQTests(const char *cmdline, unsigned int *fail);

/* One hart: the logical CPU number is always 0 */
static inline int GetCPUNumber(void)
{
    return (int)krnRVCPUNumber();
}

#endif /* KERNEL_INTERN_H_ */
