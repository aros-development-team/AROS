/*
    Copyright (c) 2026, The AROS Development Team. All rights reserved.

    Desc: RP2350 register blocks used by kernel.resource.

    Addresses, offsets and field values are those of the RP2350
    datasheet, read through pico-sdk 2.3.1's src/rp2350/hardware_regs
    as documentation; nothing here is a pico-sdk source file. Only the
    registers and fields the kernel touches are named. Kept private to
    the kernel until another module needs them.

    Chip only: what depends on the board (pins, the crystal) is in
    ../board, included by the files that use it.
*/

#ifndef RP2350_HARDWARE_H
#define RP2350_HARDWARE_H

#include <inttypes.h>

/* One 32-bit device register */
#define RP2350_REG(addr)                (*(volatile uint32_t *)(addr))

/* Main SRAM (SRAM0-9); AMOs and LR/SC work only here */
#define RP2350_SRAM_BASE                0x20000000UL
#define RP2350_SRAM_END                 0x20082000UL

/* CLOCKS: clk_ref, clk_sys and clk_peri */
#define RP2350_CLOCKS_BASE              0x40010000UL
#define RP2350_CLK_REF_CTRL             (RP2350_CLOCKS_BASE + 0x30)
#define   RP2350_CLK_REF_CTRL_SRC_MASK  0x3UL
#define   RP2350_CLK_REF_CTRL_SRC_XOSC  2
#define RP2350_CLK_REF_DIV              (RP2350_CLOCKS_BASE + 0x34)
#define RP2350_CLK_REF_SELECTED         (RP2350_CLOCKS_BASE + 0x38)
#define   RP2350_CLK_REF_SELECTED_XOSC  0x4     /* one-hot: source 2 */
#define RP2350_CLK_SYS_CTRL             (RP2350_CLOCKS_BASE + 0x3c)
#define   RP2350_CLK_SYS_CTRL_SRC_AUX   0x1UL   /* clear: clk_ref */
#define   RP2350_CLK_SYS_CTRL_AUXSRC_PLL_SYS (0UL << 5)
#define RP2350_CLK_SYS_DIV              (RP2350_CLOCKS_BASE + 0x40)
#define RP2350_CLK_SYS_SELECTED         (RP2350_CLOCKS_BASE + 0x44)
#define   RP2350_CLK_SYS_SELECTED_REF   0x1     /* one-hot: source 0 */
#define   RP2350_CLK_SYS_SELECTED_AUX   0x2     /* one-hot: source 1 */
#define RP2350_CLK_PERI_CTRL            (RP2350_CLOCKS_BASE + 0x48)
#define   RP2350_CLK_PERI_CTRL_AUXSRC_XOSC (4UL << 5)
#define   RP2350_CLK_PERI_CTRL_ENABLE   0x800UL
#define RP2350_CLK_PERI_DIV             (RP2350_CLOCKS_BASE + 0x4c)
/* The DIV registers' integer part */
#define   RP2350_CLK_DIV_INT(n)         ((unsigned long)(n) << 16)

/* RESETS */
#define RP2350_RESETS_BASE              0x40020000UL
#define RP2350_RESETS_RESET             (RP2350_RESETS_BASE + 0x0)
#define RP2350_RESETS_RESET_DONE        (RP2350_RESETS_BASE + 0x8)
#define   RP2350_RESET_IO_BANK0         0x40UL
#define   RP2350_RESET_PADS_BANK0       0x200UL
#define   RP2350_RESET_PLL_SYS          0x4000UL
#define   RP2350_RESET_UART0            0x04000000UL

/* IO_BANK0: GPIOn_CTRL */
#define RP2350_IO_BANK0_BASE            0x40028000UL
#define RP2350_IO_GPIO_CTRL(n)          (RP2350_IO_BANK0_BASE + (0x04 + 8 * (n)))
#define   RP2350_GPIO_FUNC_UART         2
#define   RP2350_GPIO_FUNC_XIP_CS1      9      /* QMI chip-select 1 */

/* PADS_BANK0: the GPIOn pad controls */
#define RP2350_PADS_BANK0_BASE          0x40038000UL
#define RP2350_PADS_GPIO(n)             (RP2350_PADS_BANK0_BASE + (0x04 + 4 * (n)))
#define   RP2350_PADS_IE                0x40UL
#define   RP2350_PADS_OD                0x80UL
#define   RP2350_PADS_ISO               0x100UL

/* XOSC: the crystal oscillator */
#define RP2350_XOSC_BASE                0x40048000UL
#define RP2350_XOSC_CTRL                (RP2350_XOSC_BASE + 0x00)
#define   RP2350_XOSC_CTRL_RANGE_1_15MHZ 0xaa0
#define   RP2350_XOSC_CTRL_ENABLE       (0xfab << 12)
#define RP2350_XOSC_STATUS              (RP2350_XOSC_BASE + 0x04)
#define   RP2350_XOSC_STATUS_STABLE     0x80000000UL
#define RP2350_XOSC_STARTUP             (RP2350_XOSC_BASE + 0x0c)

/* PLL_SYS: VCO = ref / REFDIV * FBDIV, out = VCO / POSTDIV1 / POSTDIV2 */
#define RP2350_PLL_SYS_BASE             0x40050000UL
#define RP2350_PLL_SYS_CS               (RP2350_PLL_SYS_BASE + 0x0)
#define   RP2350_PLL_CS_LOCK            0x80000000UL
#define   RP2350_PLL_CS_REFDIV(n)       ((unsigned long)(n))
#define RP2350_PLL_SYS_PWR              (RP2350_PLL_SYS_BASE + 0x4)
#define   RP2350_PLL_PWR_PD             0x1UL
#define   RP2350_PLL_PWR_POSTDIVPD      0x8UL
#define   RP2350_PLL_PWR_VCOPD          0x20UL
#define RP2350_PLL_SYS_FBDIV_INT        (RP2350_PLL_SYS_BASE + 0x8)
#define RP2350_PLL_SYS_PRIM             (RP2350_PLL_SYS_BASE + 0xc)
#define   RP2350_PLL_PRIM_POSTDIV1(n)   ((unsigned long)(n) << 16)
#define   RP2350_PLL_PRIM_POSTDIV2(n)   ((unsigned long)(n) << 12)

/* QMI: the flash (M0, chip-select 0) and PSRAM (M1, chip-select 1)
   interface behind the XIP window. TIMING's fields are the same for both
   windows; the PSRAM's registers are in psram.h. */
#define RP2350_QMI_BASE                 0x400d0000UL
/* Window 0 (the flash) around the XIP cache: every access reaches the QMI */
#define RP2350_FLASH_UNCACHED           0x14000000UL
#define RP2350_QMI_M0_TIMING            (RP2350_QMI_BASE + 0x0c)
#define   RP2350_QMI_TIMING_CLKDIV_MASK 0xffUL
#define   RP2350_QMI_TIMING_CLKDIV(n)   ((unsigned long)(n))
#define   RP2350_QMI_TIMING_RXDELAY_MASK (0x7UL << 8)
#define   RP2350_QMI_TIMING_RXDELAY(n)  ((unsigned long)(n) << 8)

/* UART0: an ARM PL011 */
#define RP2350_UART0_BASE               0x40070000UL
#define PL011_DR                        0x00    /* data                 */
#define PL011_FR                        0x18    /* flags                */
#define   PL011_FR_BUSY                 0x08    /* still sending        */
#define   PL011_FR_RXFE                 0x10    /* receive FIFO empty   */
#define   PL011_FR_TXFF                 0x20    /* transmit FIFO full   */
#define PL011_IBRD                      0x24    /* baud divisor, integer */
#define PL011_FBRD                      0x28    /* baud divisor, fraction */
#define PL011_LCR_H                     0x2c
#define   PL011_LCR_H_FEN               0x10UL  /* FIFOs on             */
#define   PL011_LCR_H_WLEN_8            (3UL << 5)
#define PL011_CR                        0x30
#define   PL011_CR_UARTEN               0x1UL
#define   PL011_CR_TXE                  0x100UL
#define   PL011_CR_RXE                  0x200UL
#define PL011_IFLS                      0x34    /* FIFO interrupt levels */
#define   PL011_IFLS_RX_HALF            0x10UL  /* receive at half full */
#define PL011_IMSC                      0x38    /* interrupts enabled   */
#define PL011_ICR                       0x44    /* interrupts cleared   */
#define   PL011_INT_RX                  0x10UL  /* receive level        */
#define   PL011_INT_RT                  0x40UL  /* receive timeout      */
#define   PL011_INT_FE                  0x80UL  /* framing error        */
#define   PL011_INT_PE                  0x100UL /* parity error         */
#define   PL011_INT_BE                  0x200UL /* break                */
#define   PL011_INT_OE                  0x400UL /* overrun              */
#define   PL011_INT_ALL                 0x7ffUL
/* DR: a received byte's error bits, above its 8 data bits */
#define   PL011_DR_FE                   0x100UL
#define   PL011_DR_PE                   0x200UL
#define   PL011_DR_BE                   0x400UL
#define   PL011_DR_OE                   0x800UL

/* TICKS: the RISCV tick that mtime counts */
#define RP2350_TICKS_BASE               0x40108000UL
#define RP2350_TICKS_RISCV_CTRL         (RP2350_TICKS_BASE + 0x3c)
#define   RP2350_TICKS_CTRL_ENABLE      1
#define RP2350_TICKS_RISCV_CYCLES       (RP2350_TICKS_BASE + 0x40)

/*
 * SIO's machine timer: 64-bit mtime and core 0's mtimecmp, each as two
 * 32-bit halves (lo, hi), counting the TICKS block's RISCV tick.
 */
#define RP2350_SIO_BASE                 0xd0000000UL
#define RP2350_MTIME_CTRL               (RP2350_SIO_BASE + 0x1a4)
#define   RP2350_MTIME_CTRL_EN          0x1UL
#define   RP2350_MTIME_CTRL_DBGPAUSE_CORE0 0x4UL
#define   RP2350_MTIME_CTRL_DBGPAUSE_CORE1 0x8UL
#define RP2350_MTIME                    (RP2350_SIO_BASE + 0x1b0)
#define RP2350_MTIMECMP                 (RP2350_SIO_BASE + 0x1b8)

/*
 * Hazard3's external interrupt controller (Xh3irq), as CSRs. meiea,
 * meipa and meifa hold one bit per line, meipra four bits per line;
 * each is reached through 16-bit windows: the low bits written by the
 * same CSR instruction pick the window (4:0 for 16 lines a window, 6:0
 * for meipra's 4), bits 31:16 carry its contents.
 */
#define RP2350_CSR_MEIEA                0xbe0   /* line enabled          */
#define RP2350_CSR_MEIPA                0xbe1   /* line pending          */
#define RP2350_CSR_MEIFA                0xbe2   /* line forced pending   */
#define RP2350_CSR_MEIPRA               0xbe3   /* line priority         */
#define RP2350_CSR_MEINEXT              0xbe4   /* next line to serve    */
#define   RP2350_MEINEXT_NOIRQ          0x80000000UL
#define   RP2350_MEINEXT_IRQ(v)         (((v) & 0x7fcUL) >> 2)
#define RP2350_CSR_MEICONTEXT           0xbe5   /* priority stack        */
#define   RP2350_MEICONTEXT_IDLE        0x00008000UL    /* noirq, preempt 0 */
#define   RP2350_MEICONTEXT_MRETEIRQ    0x1UL
/* mie.MEIE: the controller's interrupt to the hart */
#define RP2350_MIE_MEIE                 0x800UL

/* Interrupt lines; 46-51 (SPARE_IRQ_0-5) have no device behind them */
#define RP2350_IRQ_COUNT                52
#define RP2350_IRQ_UART0                33
#define RP2350_IRQ_SPARE0               46
/* A line's meiea/meifa window index and bit, for one csrs or csrc */
#define RP2350_IRQ_WINDOW_BIT(irq)      (((irq) / 16) | (1UL << (16 + (irq) % 16)))

#endif /* RP2350_HARDWARE_H */
