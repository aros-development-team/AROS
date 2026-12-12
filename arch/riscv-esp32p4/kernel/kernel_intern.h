/*
    Copyright (c) 2026, The AROS Development Team. All rights reserved.
    $Id$

    Desc: esp32p4-riscv kernel internals.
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

#undef KernelBase
struct KernelBase;

#define __STR(x) #x
#define STR(x) __STR(x)

/* The hart this image was entered on, read from mhartid in startup.S */
extern unsigned long __boot_hartid;

/*
 * Which hart this is. The shared rv32 layer's getcpunumber.c calls this
 * and expects the platform to supply it. mhartid is readable here, so
 * this answers for whichever hart asks rather than for the boot one -
 * the supervisor mode ports have to cache the boot hart id instead,
 * because mhartid is out of their reach.
 */
static inline int GetCPUNumber(void)
{
    int hartid;

    __asm__ volatile("csrr %0, mhartid" : "=r"(hartid));
    return hartid;
}

/* The core local interrupt controller (kernel_clic.c) */
void krnCLICInit(void);
void krnCLICEnable(unsigned int line, int edge);
void krnCLICDisable(unsigned int line);
void krnCLICPend(unsigned int line);
void krnCLICClear(unsigned int line);
int  krnCLICPending(unsigned int line);

/* What memory there is (kernel_ram.c) */
void krnRAMInit(void);
void krnRAMReport(void);
extern struct MemHeader *__esp32p4_mh_low;
extern struct MemHeader *__esp32p4_mh_high;

/* The periodic tick and the only clock there is (kernel_timer.c) */

/* Stop a display scanout the previous firmware left running (kernel_quiesce.c) */
void krnP4ScanoutQuiesce(void);
void krnP4ScanoutStopBridge(void);
void krnP4Reset(void) __attribute__((noreturn));
int krnP4CPUClockReset(void);

/* The SoC clock-tree root dividers, as read back from the registers. */
unsigned char krnP4SupplyLevel(void);
unsigned char krnP4SupplyUp(void);

struct P4CPUClock
{
    unsigned char source;           /* 0 XTAL, 1 CPLL, 2 fast RC */
    unsigned char cpu_div;
    unsigned char cpu_numerator;
    unsigned char cpu_denominator;
    unsigned char mem_div;
    unsigned char sys_div;
    unsigned char apb_div;
};

/* Read boot flash before starting the other hart. */
int krnP4FlashBootCopy(unsigned long offset, void *target, unsigned long size);
int krnP4BSPSHA256Matches(const void *data, unsigned long size,
                         const unsigned char expected[32]);
int krnP4BSPPartition(unsigned long *offset, unsigned long *size);
#ifdef P4_FLASH_LAYOUT_AB
unsigned long krnP4RunningFlashOffset(void);
int krnP4ABBoot(void);
void krnP4ABReady(int bsp_ready);
int krnP4ABStop(const char *reason);
void krnP4ABFail(const char *reason);
int krnP4ABFailed(void);
int krnP4ABConfirm(void);
int krnP4ABExpired(uint64_t now);
int krnP4ParkPeer(void);
void krnP4ReleasePeer(void);
enum P4OtaConfirmResult
{
    P4_OTA_RETRY,    /* Failed before attempting to erase the record. */
    P4_OTA_CONFIRMED,
    P4_OTA_FAILED    /* Erase attempted; only the other sector is trusted. */
};
int krnP4ConfirmOtaRecord(unsigned long address, const void *before, const void *after);
#endif
int platform_boot_watchdog_armed(void);
void platform_boot_watchdog_off(void);
int krnLoadPackage(void *pkg, IPTR size, IPTR memlow, IPTR memhigh,
                   IPTR *lo, IPTR *hi, IPTR *used);
extern void *__ks_debuginfo;

void krnP4CPUClockRead(struct P4CPUClock *out);
int krnP4CPUClockSet(unsigned int mhz);

void krnTimerInit(void);
void krnTimerAck(void);
uint64_t krnTimerCount(void);
unsigned long krnTimerTicks(void);
int  krnTimerWait(unsigned long ticks);
extern volatile unsigned long __esp32p4_ticks;

/* Cache maintenance shared by Exec and the secondary-hart boot code. */
BOOL krnP4SyncCode(void *addr, unsigned long len);
BOOL krnP4CacheClearAll(void);
BOOL krnP4CacheClearData(void *addr, unsigned long len);
unsigned long krnP4CacheWritebackData(void *addr, unsigned long len);
unsigned long krnP4CacheSyncData(void *addr, unsigned long len);
unsigned long krnP4CacheCleanInvalidateData(void *addr, unsigned long len);
unsigned long krnP4CacheInvalidateData(void *addr, unsigned long len);
extern unsigned long __esp32p4_psram_size;

/* Machine setup that has to happen before anything else (platform_init.c) */
void platform_init(void);
int  platform_wdt_quiet(void);

/* The main watchdog and the reset cause (kernel_wdt.c) */
void krnWdtArm(void);
void krnWdtBeat(unsigned int hart);
BOOL krnWdtCanaryBeat(unsigned int hart);
void krnWdtStuck(const char *what);
void krnWdtStop(const char *reason);
void krnWdtTick(void);
int  krnWdtArmed(void);
void krnWdtReport(void);
void krnWdtReportReset(void);
uint32_t krnResetCause(void);
const char *krnResetCauseName(uint32_t cause);
/* Stop this hart with interrupts masked, so that it feeds nothing */
void krnP4Halt(void) __attribute__((noreturn));

/* Early UART0 debug console (kernel_console.c) */
/* Switch to nonblocking, lossy output before runtime tasks can print. */
void krnP4ConsoleRuntime(void);
void krnP4ConsoleSenderReady(void);
void krnP4ConsoleSenderFailed(void);
unsigned int krnP4ConsoleDrain(unsigned int budget);
void krnP4ConsoleBlocking(void);

/*
 * The second hart. Hart n raises its peer with
 * CPU_INTR_FROM_CPU_n, interrupt matrix source 79 + n; each hart's map
 * routes the source aimed at it to CLIC line 22.
 */
#define P4_SMP_IPI_LINE         22
#define P4_SMP_IPI_FROM(h)      (0x500e5010UL + (h) * 4)
#define P4_SMP_IPI_SOURCE(h)    (79 + (h))
#define P4_SMP_INTMTX_ROUTE(c, s) (0x500d6000UL + (c) * 0x800UL + (s) * 4)
#define P4_SMP_INTMTX_SOURCES   128

/* The platform under riscv-native (kernel_native.c) */
void krnP4PlatformHooks(void);
unsigned long krnP4LockTake(volatile ULONG *lock);
void krnP4LockRelease(volatile ULONG *lock, unsigned long state);
void krnP4PutC(char c);
void krnP4PutStr(const char *s);
void krnP4PutHex32(uint32_t val);
void krnP4PutDec(uint32_t val);
/* One character from the console, or -1 if none is waiting.  Never blocks. */
int krnP4GetC(void);
void krnP4PutDecS(int32_t val);

/*
 * Code and data that must be in SRAM whatever the link script does.
 *
 * With ldscript-xip.lds the image's .text and .rodata are mapped from
 * flash through the cache, which is fine until something has to touch the
 * controller that serves that cache - reconfiguring MSPI, bringing PSRAM
 * up, changing flash timing. Such code has to be fetched from somewhere
 * else while the cache is off, and so does every byte it reads and every
 * function it calls. ESP-IDF spells this IRAM_ATTR; here it is these two.
 *
 * The discipline they cannot enforce: a P4_SRAMCODE function may only call
 * other P4_SRAMCODE functions and touch P4_SRAMDATA while the cache is
 * disabled. noinline keeps the compiler from copying the body into a
 * caller that lives in flash, which would defeat the point silently.
 */
#define P4_SRAMCODE __attribute__((section(".sramtext"), noinline, used))
#define P4_SRAMDATA __attribute__((section(".sramdata"), used))
/*
 * Constant data in SRAM.  A named section may not hold both const and
 * non-const objects - gcc derives the section's flags from what it puts there
 * first and then refuses the other kind - and the linker script globs
 * .sramdata*, so the two names land in the same output section regardless.
 */
#define P4_SRAMRODATA __attribute__((section(".sramdata.ro"), used))


/*
 * Interrupts off on this hart, and back to how they were. Used where the
 * two harts share state that interrupt handlers also touch.
 */
static inline unsigned long p4_irq_mask(void)
{
    unsigned long status;

    asm volatile("csrrci %0, mstatus, 8" : "=r"(status) :: "memory");
    return status;
}

static inline void p4_irq_unmask(unsigned long status)
{
    asm volatile("csrs mstatus, %0" :: "r"(status & 8) : "memory");
}

/* The high performance harts */
#define P4_HARTS                2

/* Bit n set once hart n runs in the kernel (kernel_native.c) */
extern volatile ULONG __p4_harts_online;

#endif /* KERNEL_INTERN_H_ */
