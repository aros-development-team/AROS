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

/* Trap entry (riscv-native's traps.S) */
extern void __trap_entry(void);

/*
 * Code and data that must be in SRAM whatever the link script does.
 *
 * The kernel runs from flash through the XIP cache. While QMI direct
 * mode is on (bringing the PSRAM up, psram_init.c) every XIP access is
 * a bus error, so the code that drives it has to be fetched from SRAM,
 * and so does every byte it reads and every function it calls. The
 * link scripts put these sections at the start of .data, which
 * startup.S copies into SRAM; check-sramtext.sh fails the link if
 * their code refers to the XIP window (it reads no data). After esp32p4's
 * P4_SRAMCODE.
 *
 * The discipline they cannot enforce: an RP2350_SRAMCODE function may
 * call only other RP2350_SRAMCODE functions and touch only
 * RP2350_SRAMDATA/RP2350_SRAMRODATA and device registers. The platform
 * files compile at -O0, so a static inline helper stays a call into
 * flash unless it is RP2350_SRAMCODE itself; noinline keeps the
 * compiler from copying a body into a caller in flash.
 */
#define RP2350_SRAMCODE __attribute__((section(".sramtext"), noinline, used))
#define RP2350_SRAMDATA __attribute__((section(".sramdata"), used))
/* Constant data: gcc refuses const and non-const objects in one named
   section, and the link scripts glob .sramdata* */
#define RP2350_SRAMRODATA __attribute__((section(".sramdata.ro"), used))

/* The platform's FAIL bits, after kernel_mmode.h's */
#define FAIL_PLL            64      /* PLL_SYS lock or clk_sys switch */
#define FAIL_PSRAM          128     /* testpsram */
#define FAIL_PSRAMFIRST     256     /* psramfirst */

/* cpuclock.c */
int krnPLLSysUp(void);
uint32_t krnClkSysKHz(void);

/* psram_test.c: testpsram and psramfirst; returns how many ran */
int krnPSRAMTests(const char *cmdline, unsigned int *fail);

/* One hart: the logical CPU number is always 0 */
static inline int GetCPUNumber(void)
{
    return (int)krnRVCPUNumber();
}

#endif /* KERNEL_INTERN_H_ */
