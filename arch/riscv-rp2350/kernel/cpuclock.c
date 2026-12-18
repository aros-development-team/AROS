/*
    Copyright (c) 2026, The AROS Development Team. All rights reserved.

    Desc: clk_sys from PLL_SYS at 150 MHz.

    clk_sys moves from the 12 MHz crystal to PLL_SYS at 150 MHz, the
    RP2350's rated clock: flash and PSRAM accesses run on clk_sys, and
    the PSRAM's window timing (psram.h) is worked out for 150 MHz. Only
    clk_sys moves: clk_ref and clk_peri stay on the crystal,
    so the UART divisor and the 1 MHz mtime tick are as plat_init() set
    them.

    The sequence and the register fields are the RP2350 datasheet's
    (PLL and clocks chapters), read through pico-sdk 2.3.1 hardware_regs
    as documentation; pico-sdk's clocks_init() is the reference for the
    order. No pico-sdk code is copied.
*/

#include <asm/cpu.h>

#include "kernel_intern.h"
#include "../board/board.h"

/* FBDIV 125 is worked out for a 12 MHz reference */
#if RP2350_BOARD_XOSC_KHZ != 12000
#error "cpuclock.c handles only a 12 MHz crystal (RP2350_BOARD_XOSC_KHZ)"
#endif

/* VCO 12 MHz / 1 * 125 = 1500 MHz (within 750-1600), / 5 / 2 = 150 MHz */
#define PLL_REFDIV      1
#define PLL_FBDIV       125
#define PLL_POSTDIV1    5
#define PLL_POSTDIV2    2

/* wait_reg() polls for at most WAIT_US of mtime and WAIT_POLLS reads */
#define WAIT_US         10000
#define WAIT_POLLS      1000000

/* Wait until (reg & mask) == want; 1 if it got there */
static int wait_reg(uintptr_t reg, uint32_t mask, uint32_t want)
{
    UQUAD t0 = krnMTimeRead();
    uint32_t n;

    for (n = 0; n < WAIT_POLLS; n++)
    {
        if ((RP2350_REG(reg) & mask) == want)
            return 1;
        if (krnMTimeRead() - t0 > WAIT_US)
            break;
    }
    return (RP2350_REG(reg) & mask) == want;
}

/*
 * The flash's QMI M0 divider must be at least 2 before clk_sys reaches
 * 150 MHz, or the flash would be clocked past its rating. Only a
 * divisor of 1 is too small (CLKDIV 0 encodes 256): it is raised to 2,
 * and RXDELAY set to 2 with it, the pair pico-sdk's boot2_w25q080
 * programs.
 * In SRAM, with interrupts off: the flash's own timing changes under it.
 */
RP2350_SRAMCODE static void qmi_m0_floor(void)
{
    unsigned long ie = csr_read(RV_CSR_STATUS) & RV_STATUS_IE;
    uint32_t m0;

    csr_clear(RV_CSR_STATUS, RV_STATUS_IE);
    m0 = RP2350_REG(RP2350_QMI_M0_TIMING);
    if ((m0 & RP2350_QMI_TIMING_CLKDIV_MASK) == 1)
    {
        RP2350_REG(RP2350_QMI_M0_TIMING) =
            (m0 & ~(RP2350_QMI_TIMING_CLKDIV_MASK | RP2350_QMI_TIMING_RXDELAY_MASK))
            | RP2350_QMI_TIMING_RXDELAY(2) | RP2350_QMI_TIMING_CLKDIV(2);
        asm volatile("fence rw, rw" ::: "memory");
    }
    if (ie)
        csr_set(RV_CSR_STATUS, RV_STATUS_IE);
}

int krnPLLSysUp(void)
{
    qmi_m0_floor();
    /* A raised divisor takes effect with the next access to a window:
       one that misses the XIP cache, before clk_sys changes */
    (void)RP2350_REG(RP2350_FLASH_UNCACHED);
    asm volatile("fence rw, rw" ::: "memory");

    /* clk_sys runs from clk_ref (plat_init()), so PLL_SYS can be reset
       under it; that also drops whatever an earlier image left in it
       across a debugger reset */
    RP2350_REG(RP2350_RESETS_RESET) |= RP2350_RESET_PLL_SYS;
    RP2350_REG(RP2350_RESETS_RESET) &= ~RP2350_RESET_PLL_SYS;
    if (!wait_reg(RP2350_RESETS_RESET_DONE, RP2350_RESET_PLL_SYS, RP2350_RESET_PLL_SYS))
        return 0;

    /* The VCO first: program the dividers, power it up, wait for lock */
    RP2350_REG(RP2350_PLL_SYS_CS) = RP2350_PLL_CS_REFDIV(PLL_REFDIV);
    RP2350_REG(RP2350_PLL_SYS_FBDIV_INT) = PLL_FBDIV;
    RP2350_REG(RP2350_PLL_SYS_PWR) &= ~(RP2350_PLL_PWR_PD | RP2350_PLL_PWR_VCOPD);
    if (!wait_reg(RP2350_PLL_SYS_CS, RP2350_PLL_CS_LOCK, RP2350_PLL_CS_LOCK))
        return 0;

    /* Then the post dividers, and power them up */
    RP2350_REG(RP2350_PLL_SYS_PRIM) = RP2350_PLL_PRIM_POSTDIV1(PLL_POSTDIV1)
                                      | RP2350_PLL_PRIM_POSTDIV2(PLL_POSTDIV2);
    RP2350_REG(RP2350_PLL_SYS_PWR) &= ~RP2350_PLL_PWR_POSTDIVPD;

    /* clk_sys's glitchless mux: the aux source may change only while
       clk_ref is selected, then switch to aux */
    RP2350_REG(RP2350_CLK_SYS_CTRL) = RP2350_CLK_SYS_CTRL_AUXSRC_PLL_SYS;
    RP2350_REG(RP2350_CLK_SYS_CTRL) = RP2350_CLK_SYS_CTRL_AUXSRC_PLL_SYS
                                      | RP2350_CLK_SYS_CTRL_SRC_AUX;
    return wait_reg(RP2350_CLK_SYS_SELECTED, ~0UL, RP2350_CLK_SYS_SELECTED_AUX);
}

/* clk_sys in kHz: mcycle counted over 10 ms of mtime; 0 if either
   wait reaches WAIT_POLLS reads */
uint32_t krnClkSysKHz(void)
{
    UQUAD t0;
    uint32_t c0, c1, n;

    csr_write(mcountinhibit, 0);
    t0 = krnMTimeRead();
    for (n = 0; krnMTimeRead() == t0; n++)
        if (n >= WAIT_POLLS)
            return 0;
    t0 = krnMTimeRead();
    c0 = csr_read(mcycle);
    for (n = 0; krnMTimeRead() - t0 < 10000; n++)
        if (n >= WAIT_POLLS)
            return 0;
    c1 = csr_read(mcycle);
    return (c1 - c0) / 10;
}
