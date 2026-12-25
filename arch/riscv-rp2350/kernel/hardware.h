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

#endif /* RP2350_HARDWARE_H */
