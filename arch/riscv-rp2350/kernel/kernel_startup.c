/*
    Copyright (c) 2026, The AROS Development Team. All rights reserved.

    Desc: Kernel startup for the rp2350-riscv target.

    Entered from startup.S in M-mode on hart 0 (Hazard3 core 0), from
    flash or from a debugger's SRAM load. Sets up the clocks, UART0, the
    machine timer and the interrupt controller (kernel_irq.c), prints a
    banner, moves clk_sys to PLL_SYS at 150 MHz (cpuclock.c), brings up
    the board's PSRAM if it has one (psram_init.c), builds the memory
    headers over the SRAM after the image and over the PSRAM, and brings
    exec up from the romtags in the image (kernel, exec, task, utility).
    Self-tests named on the command line (psram_test.c, atomic_test.c,
    irq_test.c, kernel_tests.c) then run and the boot prints their
    verdict; either way it halts.

    Adapted from arch/riscv-virt/kernel/kernel_startup.c: no device
    tree (the command line is built in) and no exit device.
*/

#include <inttypes.h>

#include <exec/execbase.h>
#include <exec/memory.h>
#include <exec/resident.h>
#include <exec/tasks.h>
#include <utility/tagitem.h>
#include <aros/kernel.h>
#include <aros/riscv/cpucontext.h>
#include <asm/cpu.h>
#include <proto/exec.h>

#include "kernel_intern.h"
#include "kernel_romtags.h"
#include "psram.h"
#include "../board/board.h"

#define __KERNEL_NOLIBBASE__
#include <kernel_base.h>
#include <kernel_globals.h>
#include <proto/kernel.h>
#include "tlsf.h"

unsigned long __boot_hartid;

/* kernel.resource publishes the boot tags through KrnGetBootInfo() */
extern struct TagItem *BootMsg;

struct ExecBase *SysBase __attribute__((section(".data"))) = NULL;

/* The PSRAM's header once it is on exec's MemList (psram.h) */
struct MemHeader *__rp2350_mh_psram = NULL;

/* Linker script symbols (ldscript.lds, ldscript-sram.lds) */
extern char __text_start[], __rodata_end[];
extern char __data_start[], __data_end[];
extern char __kernel_end[], _end[];
extern char __boot_stack[], __boot_stack_end[];

/*
 * The command line is built in (no loader, no device tree): the make
 * variable RP2350_CMDLINE sets it. exec's module init log (DINITCODE,
 * DINITRESIDENT) prints only with sysdebug= in KRN_CmdLine
 * (rom/exec/prepareexecbase.c).
 */
#ifndef RP2350_CMDLINE
#define RP2350_CMDLINE "sysdebug=InitCode,InitResident"
#endif
static const char cmdLine[] = RP2350_CMDLINE;

#define BOOTTAG_MAX 12
static struct TagItem BootTags[BOOTTAG_MAX];

/* ---------------------------------------------------------------- */
/* Clocks, resets, pins, UART0 and the machine timer                 */
/*
 * Registers are named in hardware.h, the board's crystal and pins in
 * ../board. Every block used is reset or rewritten: a debugger reset
 * restarts the core through the boot ROM but keeps the previous
 * image's clocks and peripherals (and mtime counting).
 */

/* The rates below (XOSC startup delay, UART divisor, the 1 MHz tick)
   are worked out for a 12 MHz crystal */
#if RP2350_BOARD_XOSC_KHZ != 12000
#error "kernel_startup.c handles only a 12 MHz crystal (RP2350_BOARD_XOSC_KHZ)"
#endif

static void plat_delay(uint32_t n)
{
    volatile uint32_t i;

    for (i = 0; i < n; i++)
        ;
}

/* The 12 MHz crystal: CTRL takes only valid codes (1-15 MHz, ENABLE) */
static void xosc_start(void)
{
    RP2350_REG(RP2350_XOSC_STARTUP) = 282;  /* ((12000 + 128) / 256) * 6 */
    RP2350_REG(RP2350_XOSC_CTRL) = RP2350_XOSC_CTRL_RANGE_1_15MHZ | RP2350_XOSC_CTRL_ENABLE;
    while (!(RP2350_REG(RP2350_XOSC_STATUS) & RP2350_XOSC_STATUS_STABLE))
        ;
}

/* clk_ref, clk_sys and clk_peri straight from the XOSC (no PLL) */
static void clocks_from_xosc(void)
{
    /* clk_sys onto clk_ref first (glitchless), then clk_ref onto the
       XOSC: clk_sys may be running from a PLL an earlier image set up */
    RP2350_REG(RP2350_CLK_SYS_CTRL) &= ~RP2350_CLK_SYS_CTRL_SRC_AUX;
    while (RP2350_REG(RP2350_CLK_SYS_SELECTED) != RP2350_CLK_SYS_SELECTED_REF)
        ;
    RP2350_REG(RP2350_CLK_REF_CTRL) = (RP2350_REG(RP2350_CLK_REF_CTRL) & ~RP2350_CLK_REF_CTRL_SRC_MASK)
                                      | RP2350_CLK_REF_CTRL_SRC_XOSC;
    while (RP2350_REG(RP2350_CLK_REF_SELECTED) != RP2350_CLK_REF_SELECTED_XOSC)
        ;
    RP2350_REG(RP2350_CLK_REF_DIV) = RP2350_CLK_DIV_INT(1);
    RP2350_REG(RP2350_CLK_SYS_DIV) = RP2350_CLK_DIV_INT(1);

    /* clk_peri has no glitchless mux: stop it, switch AUXSRC, start it */
    RP2350_REG(RP2350_CLK_PERI_CTRL) &= ~RP2350_CLK_PERI_CTRL_ENABLE;
    plat_delay(10);
    RP2350_REG(RP2350_CLK_PERI_CTRL) = RP2350_CLK_PERI_CTRL_AUXSRC_XOSC;
    RP2350_REG(RP2350_CLK_PERI_DIV) = RP2350_CLK_DIV_INT(1);
    RP2350_REG(RP2350_CLK_PERI_CTRL) = RP2350_CLK_PERI_CTRL_AUXSRC_XOSC | RP2350_CLK_PERI_CTRL_ENABLE;
}

static void resets_cycle(void)
{
    const uint32_t bits = RP2350_RESET_UART0 | RP2350_RESET_PADS_BANK0 | RP2350_RESET_IO_BANK0;

    RP2350_REG(RP2350_RESETS_RESET) |= bits;
    RP2350_REG(RP2350_RESETS_RESET) &= ~bits;
    while ((RP2350_REG(RP2350_RESETS_RESET_DONE) & bits) != bits)
        ;
}

/* pico-sdk gpio_set_function order: pad IE on, OD off; FUNCSEL; ISO off */
static void gpio_function(uint32_t gpio, uint32_t fn)
{
    volatile uint32_t *pad = &RP2350_REG(RP2350_PADS_GPIO(gpio));

    *pad = (*pad & ~RP2350_PADS_OD) | RP2350_PADS_IE;
    RP2350_REG(RP2350_IO_GPIO_CTRL(gpio)) = fn;     /* FUNCSEL */
    *pad &= ~RP2350_PADS_ISO;
}

static void uart_start(void)
{
    /* 115200 at clk_peri 12 MHz: div = 8 * clk / baud + 1 = 834 (pico-sdk) */
    RP2350_REG(RP2350_UART0_BASE + PL011_IBRD) = 6;     /* 834 >> 7 */
    RP2350_REG(RP2350_UART0_BASE + PL011_FBRD) = 33;    /* (834 & 0x7f) >> 1 */
    RP2350_REG(RP2350_UART0_BASE + PL011_LCR_H) = PL011_LCR_H_WLEN_8 | PL011_LCR_H_FEN;
    RP2350_REG(RP2350_UART0_BASE + PL011_CR) = PL011_CR_UARTEN | PL011_CR_TXE | PL011_CR_RXE;
    /* No interrupt until krnUartRxInit() asks for one */
    RP2350_REG(RP2350_UART0_BASE + PL011_IMSC) = 0;
    RP2350_REG(RP2350_UART0_BASE + PL011_ICR) = PL011_INT_ALL;
}

/*
 * mtime counts the TICKS block's RISCV tick, clk_ref 12 MHz / 12. The
 * boot ROM leaves TICKS off.
 */
static void timer_start(void)
{
    RP2350_REG(RP2350_TICKS_RISCV_CTRL) = 0;    /* off while CYCLES changes */
    RP2350_REG(RP2350_TICKS_RISCV_CYCLES) = 12;
    RP2350_REG(RP2350_TICKS_RISCV_CTRL) = RP2350_TICKS_CTRL_ENABLE;
    RP2350_REG(RP2350_MTIME_CTRL) = RP2350_MTIME_CTRL_EN | RP2350_MTIME_CTRL_DBGPAUSE_CORE0
                                    | RP2350_MTIME_CTRL_DBGPAUSE_CORE1;
}

static void plat_init(void)
{
    xosc_start();
    clocks_from_xosc();
    resets_cycle();
    gpio_function(RP2350_BOARD_UART0_TX_GPIO, RP2350_GPIO_FUNC_UART);
    gpio_function(RP2350_BOARD_UART0_RX_GPIO, RP2350_GPIO_FUNC_UART);
    uart_start();
    timer_start();
}

/* ---------------------------------------------------------------- */

/* Send what is queued and stop: no exit device, interrupts off */
static void __attribute__((noreturn)) krnRP2350Halt(void)
{
    csr_clear(RV_CSR_STATUS, RV_STATUS_IE);
    krnUartDrain();
    for (;;)
        asm volatile("wfi");
}

/*
 * Misaligned and access faults end the boot with one line (Hazard3
 * traps on misaligned loads and stores, which QEMU hides): mcause and
 * mepc.
 */
static int krnRP2350FatalTrap(void *ctx, void *data, void *data2)
{
    struct ExceptionContext *regs = ctx;

    krnUartPutStr("\n[rp2350] TRAP mcause ");
    krnUartPutHex((uint32_t)(IPTR)data);
    krnUartPutStr(" mepc ");
    krnUartPutHex((uint32_t)regs->pc);
    krnUartPutStr("\n");
    krnRP2350Halt();
    return 1;
}

static const UBYTE fatalTraps[] = { 0, 1, 4, 5, 6, 7 };

/* Every header on exec's MemList, and what is free in all of them */
static void krnPrintMemList(void)
{
    struct MemHeader *m;

    ForeachNode(&SysBase->MemList, m)
    {
        krnUartPutStr("memory:    ");
        krnUartPutHex((IPTR)m->mh_Lower);
        krnUartPutStr(" - ");
        krnUartPutHex((IPTR)m->mh_Upper);
        krnUartPutStr(" pri ");
        if (m->mh_Node.ln_Pri < 0)
            krnUartPutStr("-");
        krnUartPutDec(m->mh_Node.ln_Pri < 0 ? -m->mh_Node.ln_Pri : m->mh_Node.ln_Pri);
        krnUartPutStr(" ");
        krnUartPutStr(m->mh_Node.ln_Name);
        krnUartPutStr("\n");
    }
    krnUartPutStr("memory:    AvailMem(MEMF_ANY) = ");
    krnUartPutDec(AvailMem(MEMF_ANY) >> 10);
    krnUartPutStr(" KiB\n");
}

/* The boot stack is painted below the running frame; its low-water
   mark says how much of it the boot task used */
#define STACK_PAINT 0x5354414bUL        /* "STAK" */

static void krnPaintStack(void)
{
    uint32_t *p = (uint32_t *)__boot_stack;
    uint32_t *sp = (uint32_t *)__builtin_frame_address(0);

    while (p < sp - 64)
        *p++ = STACK_PAINT;
}

static uint32_t krnStackUsed(void)
{
    uint32_t *p = (uint32_t *)__boot_stack;

    while (p < (uint32_t *)__boot_stack_end && *p == STACK_PAINT)
        p++;
    return (uint32_t)((IPTR)__boot_stack_end - (IPTR)p);
}

static struct TagItem *krnPrepareBootTags(const char *cmdline)
{
    struct TagItem *tag = BootTags;

    tag->ti_Tag  = KRN_KernelBase;
    tag->ti_Data = (IPTR)__text_start;
    tag++;
    tag->ti_Tag  = KRN_KernelLowest;
    tag->ti_Data = (IPTR)__text_start;
    tag++;
    tag->ti_Tag  = KRN_KernelHighest;
    tag->ti_Data = (IPTR)__kernel_end;
    tag++;
    tag->ti_Tag  = KRN_MEMLower;
    tag->ti_Data = (IPTR)_end;
    tag++;
    tag->ti_Tag  = KRN_MEMUpper;
    tag->ti_Data = (IPTR)RP2350_SRAM_END;
    tag++;
    tag->ti_Tag  = KRN_BootLoader;
    tag->ti_Data = (IPTR)"RP2350 boot ROM";
    tag++;
    tag->ti_Tag  = KRN_CmdLine;
    tag->ti_Data = (IPTR)cmdline;
    tag++;
    tag->ti_Tag  = TAG_DONE;
    tag->ti_Data = 0;

    return BootTags;
}

void __attribute__((noreturn)) kernel_cstart(void)
{
    const char *cmdline = cmdLine;
    struct TagItem *msg;
    struct MemHeader *psram_mh = NULL;
    unsigned int fail = 0;
    int ran;

    __boot_hartid = csr_read(mhartid);
    krnPaintStack();
    plat_init();

    /* Before anything can read the time (krnRVIdleWait, the tick) */
    __riscv_arosintern.RVI_TimebaseFreq = MMODE_TIMEBASE_HZ;
    __riscv_arosintern.RVI_ReadTime = krnMTimeRead;
    /* The machine-mode tick, which also ends interrupt throttling */
    __riscv_arosintern.RVI_TimerTick = krnRP2350TimerTick;

    /* The external interrupt controller (kernel_irq.c): every line off,
       then its hook, then its interrupt to the hart. Lines are enabled
       by KrnAddIRQHandler() once kernel.resource is up. */
    krnXh3irqInit();
    __riscv_arosintern.RVI_ExternalIRQ = krnXh3irqDispatch;
    csr_set(mie, RP2350_MIE_MEIE);

    krnUartPutStr("\n[rp2350] AROS boot core, " __DATE__ " " __TIME__ "\n");
    krnUartPutStr("hart:      ");
    krnUartPutDec(__boot_hartid);
    krnUartPutStr("\nmisa:      ");
    krnUartPutHex(csr_read(misa));
    krnUartPutStr("\nimage:     ");
    krnUartPutHex((IPTR)__text_start);
    krnUartPutStr(" - ");
    krnUartPutHex((IPTR)__kernel_end);
    krnUartPutStr("\nmtime:     ");
    krnUartPutHex64(krnMTimeRead());
    krnUartPutStr("\ncmdline:   ");
    krnUartPutStr(cmdline);
    krnUartPutStr("\n");

    /* clk_sys to 150 MHz (cpuclock.c). A PLL that doesn't lock is a
       hardware fault: stop here, as the PSRAM's window timing (psram.h)
       is set for clk_sys at 150 MHz, not the crystal's 12 MHz */
    if (!krnPLLSysUp())
    {
        krnUartPutStr("[boot] FAIL: PLL_SYS did not lock or clk_sys did not switch\n");
        krnUartPutStr("[rp2350] FAIL, code ");
        krnUartPutDec(FAIL_PLL);
        krnUartPutStr("\n");
        krnRP2350Halt();
    }
    krnUartPutStr("clk_sys:   ");
    krnUartPutDec(krnClkSysKHz());
    krnUartPutStr(" kHz\n");

    /* The PSRAM (psram_init.c), at the PLL's clock: brought up, checked
       through the uncached alias between two cache invalidates, and
       given a header that joins exec's list once exec is up. Any failure
       leaves the boot on SRAM alone. */
#ifdef RP2350_BOARD_PSRAM_CS_GPIO
    gpio_function(RP2350_BOARD_PSRAM_CS_GPIO, RP2350_GPIO_FUNC_XIP_CS1);
#endif
    {
        struct RP2350PSRAMInfo psram;
        const char *why = NULL;

        if (!krnPSRAMUp(&psram))
            why = ((psram.mf == 0x00 && psram.kgd == 0x00) ||
                   (psram.mf == 0xff && psram.kgd == 0xff)) ? "no answer" : "wrong id";
        else
        {
            krnXIPCacheInvalidate();
            if (!krnPSRAMCheck(psram.size))
                why = "check failed";
            krnXIPCacheInvalidate();
        }
        krnUartPutStr("psram:     ");
        if (why)
        {
            krnUartPutStr("none (");
            krnUartPutStr(why);
            krnUartPutStr("), id ");
        }
        else
            krnUartPutStr("id ");
        krnUartPutHex8(psram.mf);
        krnUartPutStr(" ");
        krnUartPutHex8(psram.kgd);
        if (!why)
        {
            psram_mh = krnPSRAMHeader(psram.size);
            krnUartPutStr(", ");
            krnUartPutDec(psram.size >> 10);
            krnUartPutStr(" KiB at ");
            krnUartPutHex(RP2350_PSRAM_CACHED);
        }
        krnUartPutStr("\n");
    }

    /* The 100 Hz tick, and M-mode interrupt delivery */
    krnTimerInit(MMODE_TIMEBASE_HZ, RP2350_TICK_HZ);
    csr_set(RV_CSR_STATUS, RV_STATUS_IE);

    msg = krnPrepareBootTags(cmdline);
    BootMsg = msg;

    /*
     * Hand over to exec: one memory header over the SRAM after the
     * image, scan the image (flash, and .data in SRAM) for residents,
     * create ExecBase and run the resident init chain.
     */
    {
        struct MemHeader *mh;
        UWORD *ranges[5];
        IPTR memlow  = (IPTR)_end;
        IPTR memhigh = RP2350_SRAM_END;

        mh = (struct MemHeader *)memlow;
        krnCreateMemHeader("System Memory", 0, (APTR)memlow, memhigh - memlow,
                           MEMF_FAST | MEMF_PUBLIC | MEMF_KICK | MEMF_LOCAL |
                           MEMF_31BIT);
        {
            struct MemHeader *tmh = krnConvertMemHeaderToTLSF(mh);
            if (tmh)
                mh = tmh;
        }

        ranges[0] = (UWORD *)__text_start;
        ranges[1] = (UWORD *)__rodata_end;
        ranges[2] = (UWORD *)__data_start;
        ranges[3] = (UWORD *)__data_end;
        ranges[4] = (UWORD *)-1;

        krnUartPutStr("exec:      preparing ExecBase (memory ");
        krnUartPutHex(memlow);
        krnUartPutStr(" - ");
        krnUartPutHex(memhigh);
        krnUartPutStr(")\n");

        if (!krnPrepareExecBase(ranges, mh, msg))
        {
            krnUartPutStr("[boot] FAIL: krnPrepareExecBase failed\n");
            krnUartPutStr("[rp2350] FAIL, code ");
            krnUartPutDec(FAIL_EXEC);
            krnUartPutStr("\n");
            krnRP2350Halt();
        }

        krnUartPutStr("exec:      SysBase @ ");
        krnUartPutHex((IPTR)SysBase);
        krnUartPutStr("\n");

        /* Exec owns a memory list now, so the PSRAM can join it,
           converted like the SRAM header (as esp32p4's external memory) */
        if (psram_mh)
        {
            struct MemHeader *tmh = krnConvertMemHeaderToTLSF(psram_mh);

            if (tmh)
                psram_mh = tmh;
            __rp2350_mh_psram = psram_mh;
            Enqueue(&SysBase->MemList, &psram_mh->mh_Node);
        }
        krnPrintMemList();

        krnUartPutStr("[boot] InitCode(RTF_SINGLETASK)\n");
        InitCode(RTF_SINGLETASK, 0);

        /* kernel.resource is up: from here a misaligned or access fault
           ends the boot with its mcause and mepc */
        {
            unsigned int i;

            for (i = 0; i < sizeof(fatalTraps); i++)
                KrnAddExceptionHandler(fatalTraps[i], krnRP2350FatalTrap,
                                       (void *)(IPTR)fatalTraps[i], NULL);
        }

        /* Console input from the UART's receive interrupt
           (kernel_console.c) */
        krnUartRxInit();

        krnUartPutStr("[boot] InitCode(RTF_COLDSTART)\n");
        InitCode(RTF_COLDSTART, 0);

        /* Nothing (like dos.library) takes over the machine, so
           InitCode returns. */
        krnExecSmokeTest(&fail);

        /* Self-tests named on the command line, this platform's
           (psram_test.c, atomic_test.c, irq_test.c) before the shared
           ones (kernel_tests.c): the boot then prints the verdict and
           halts */
        ran = krnPSRAMTests(cmdline, &fail);
        ran += krnAtomicTests(cmdline, &fail);
        ran += krnIRQTests(cmdline, &fail);
        ran += krnRunTests(cmdline, &fail);
        if (ran)
        {
            krnUartPutStr("exec:      after the tests AvailMem(MEMF_ANY) = ");
            krnUartPutDec(AvailMem(MEMF_ANY) >> 10);
            krnUartPutStr(" KiB free, largest ");
            krnUartPutDec(AvailMem(MEMF_ANY | MEMF_LARGEST) >> 10);
            krnUartPutStr(" KiB\nboot stack: ");
            krnUartPutDec(krnStackUsed());
            krnUartPutStr(" of ");
            krnUartPutDec((IPTR)__boot_stack_end - (IPTR)__boot_stack);
            krnUartPutStr(" bytes used\n");
            krnUartPutStr(fail ? "[rp2350] FAIL, code " : "[rp2350] PASS\n");
            if (fail)
            {
                krnUartPutDec(fail);
                krnUartPutStr("\n");
            }
            krnRP2350Halt();
        }
    }

    krnUartPutStr("[rp2350] early startup complete - halting\n");
    krnRP2350Halt();
}
