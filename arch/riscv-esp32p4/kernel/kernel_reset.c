/*
    Copyright (c) 2026, The AROS Development Team. All rights reserved.

    Desc: Stop external-memory users and restart the ESP32-P4.
*/

#include "hardware.h"
#include "kernel_intern.h"

#define P4_ROM_SET_APP_BOOT       0x4FC000A8UL
#define P4_ROM_WRITEBACK_ALL      0x4FC00414UL
#define P4_ROM_DISABLE_L2         0x4FC00500UL
#define P4_CACHE_L1_DATA          (1UL << 4)
#define P4_CACHE_L2               (1UL << 5)

#define P4_LP_SLOW_CLK_SEL        (P4_LP_CLKRST_BASE + 0x00)
#define P4_LP_CPU_RESET           (P4_LP_CLKRST_BASE + 0x14)
#define P4_RESET_CORE0            (1UL << 13)
#define P4_RESET_CORE1            (1UL << 29)
#define P4_CPU_SW_STALL           (P4_PMU_BASE + 0x200)
#define P4_STALL_CORE0_SHIFT      24
#define P4_STALL_CORE1_SHIFT      16
#define P4_STALL_CODE             0x86UL

#define P4_LPWDT_STAGE0_TICKS     0x04
#define P4_LPWDT_STAGE1_TICKS     0x08
#define P4_LPWDT_FEED             0x14
#define P4_LPWDT_FEED_TRIGGER     (1UL << 31)
#define P4_LPWDT_RESET_SYSTEM     (3UL << 28)
#define P4_LPWDT_RESET_RTC        (4UL << 25)
#define P4_LPWDT_RESET_LENGTHS    ((7UL << 16) | (7UL << 13))

#define P4_AXI_DMA_CLK_EN         (1UL << 4)
#define P4_DMA2D_CLK_EN           (1UL << 6)
#define P4_EMAC_CLK_EN            (1UL << 13)
#define P4_EMAC_BASE              (P4_HPPERIPH0_BASE + 0x98000)
#define P4_EMAC_MAC_CONFIG        (P4_EMAC_BASE + 0x0000)
#define P4_EMAC_MAC_ENABLE        ((1UL << 2) | (1UL << 3))
#define P4_EMAC_DMA_STATUS        (P4_EMAC_BASE + 0x1014)
#define P4_EMAC_DMA_ACTIVE        (0x3FUL << 17)
#define P4_EMAC_DMA_OPMODE        (P4_EMAC_BASE + 0x1018)
#define P4_EMAC_DMA_ENABLE        ((1UL << 13) | (1UL << 1))
#define P4_EMAC_DMA_INTERRUPTS    (P4_EMAC_BASE + 0x101C)
#define P4_AXI_DMA_BASE           (P4_HPPERIPH0_BASE + 0x8A000)
#define P4_AXI_DMA_CHANNELS       3
#define P4_AXI_DMA_RX_CONFIG      (P4_AXI_DMA_BASE + 0x010)
#define P4_AXI_DMA_TX_CONFIG      (P4_AXI_DMA_BASE + 0x148)
#define P4_AXI_DMA_CONFIG_STRIDE  0x68
#define P4_AXI_DMA_RX_ABORT       (1UL << 7)
#define P4_AXI_DMA_TX_ABORT       (1UL << 8)
#define P4_AXI_DMA_RX_READY       (P4_AXI_DMA_BASE + 0x28C)
#define P4_AXI_DMA_TX_READY       (P4_AXI_DMA_BASE + 0x298)

#define P4_DMA2D_BASE             (P4_HPPERIPH0_BASE + 0x88000)
#define P4_DMA2D_RX_CHANNELS      2
#define P4_DMA2D_TX_CHANNELS      3
#define P4_DMA2D_RX_CONFIG        (P4_DMA2D_BASE + 0x500)
#define P4_DMA2D_TX_CONFIG        P4_DMA2D_BASE
#define P4_DMA2D_CHANNEL_STRIDE   0x100
#define P4_DMA2D_ABORT            (1UL << 25)
#define P4_DMA2D_STATUS_OFFSET    0x24
#define P4_DMA2D_RX_READY         (1UL << 23)
#define P4_DMA2D_TX_READY         (1UL << 24)

/* CHEN1 carries the abort bits and their write enables for all four channels. */
#define P4_DMAC_ABORT             (P4_DMAC_BASE + 0x01C)
#define P4_DMAC_ABORT_ALL         0x0F0FUL
#define P4_RST_EN_MSPI_AXI        ((1UL << 22) | (1UL << 23))
#define P4_CLKRST_HP_RST_EN1      (P4_HP_SYS_CLKRST_BASE + 0xC4)
#define P4_RST_EN_AHB_DMA         (1UL << 1)
#define P4_RST_EN_AXI_DMA         (1UL << 2)
#define P4_RST_EN_DMA2D           (1UL << 31)
#define P4_LP_SDMMC_EMAC_RESET    (P4_LP_CLKRST_BASE + 0x4C)
#define P4_RST_EN_EMAC            (1UL << 30)
#define P4_RST_EN_SDMMC           (1UL << 28)

P4_ALWAYS_INLINE void set_bits(unsigned long reg, unsigned long bits)
{
    p4_w32(reg, p4_r32(reg) | bits);
}

P4_ALWAYS_INLINE void pulse_reset(unsigned long reg, unsigned long bits)
{
    unsigned long value = p4_r32(reg);
    p4_w32(reg, value | bits);
    (void)p4_r32(reg);
    p4_w32(reg, value & ~bits);
}

P4_SRAMCODE static void arm_reset_watchdog(void)
{
    const unsigned long base = P4_LPWDT_BASE;
    unsigned long ticks;

    /* An A/B trial already has an LP watchdog. Preserve its deadline and
       rollback behavior, including the elapsed time. */
    if (p4_r32(base + P4_LPWDT_CONFIG0) & P4_LPWDT_EN)
        return;

    /* The default RC_SLOW is nominally 136 kHz. Both 32 kHz sources use
       the same nominal period. This deadline does not depend on HP clocks. */
    ticks = (p4_r32(P4_LP_SLOW_CLK_SEL) & 3) == 0 ? 136000 : 32768;
    p4_w32(base + P4_LPWDT_WPROTECT, P4_WDT_WKEY);
    p4_w32(base + P4_LPWDT_STAGE0_TICKS, ticks);
    p4_w32(base + P4_LPWDT_STAGE1_TICKS, ticks);
    p4_w32(base + P4_LPWDT_FEED, P4_LPWDT_FEED_TRIGGER);
    p4_w32(base + P4_LPWDT_CONFIG0, P4_LPWDT_EN | P4_LPWDT_FLASHBOOT |
           P4_LPWDT_RESET_SYSTEM | P4_LPWDT_RESET_RTC | P4_LPWDT_RESET_LENGTHS);
    p4_w32(base + P4_LPWDT_WPROTECT, 0);
}

P4_SRAMCODE static void stop_peer(void)
{
    unsigned long hart, shift;

    __asm__ volatile ("csrr %0, mhartid" : "=r"(hart));
    ((void (*)(unsigned long))P4_ROM_SET_APP_BOOT)(0);
    set_bits(P4_LP_CPU_RESET, hart == 0 ? P4_RESET_CORE1 : P4_RESET_CORE0);
    shift = hart == 0 ? P4_STALL_CORE1_SHIFT : P4_STALL_CORE0_SHIFT;
    p4_w32(P4_CPU_SW_STALL, (p4_r32(P4_CPU_SW_STALL) & ~(0xFFUL << shift)) |
           (P4_STALL_CODE << shift));
    /* As in ESP-IDF, the stall status cannot acknowledge a peer in WFI. */
    __asm__ volatile ("fence iorw, iorw" ::: "memory");
}

P4_SRAMCODE static int wait_bits(unsigned long reg, unsigned long mask,
                               unsigned long expected)
{
    unsigned int attempts = 100000;

    do {
        if ((p4_r32(reg) & mask) == expected)
            return 1;
    } while (--attempts);

    return 0;
}

P4_SRAMCODE static int stop_dma(void)
{
    unsigned long clocks = p4_r32(P4_CLKRST_SOC_CLK_CTRL1);
    unsigned int ch;

    /* Never reset the external-memory bus with an AXI beat outstanding.
       Drain the clocked DMA engines before pulsing the peripheral resets. */
    if ((clocks & P4_AXI_DMA_CLK_EN) &&
        !(p4_r32(P4_CLKRST_HP_RST_EN1) & P4_RST_EN_AXI_DMA))
    {
        for (ch = 0; ch < P4_AXI_DMA_CHANNELS; ch++)
        {
            set_bits(P4_AXI_DMA_RX_CONFIG + ch * P4_AXI_DMA_CONFIG_STRIDE, P4_AXI_DMA_RX_ABORT);
            set_bits(P4_AXI_DMA_TX_CONFIG + ch * P4_AXI_DMA_CONFIG_STRIDE, P4_AXI_DMA_TX_ABORT);
            if (!wait_bits(P4_AXI_DMA_RX_READY + ch * 4, 1, 1) ||
                !wait_bits(P4_AXI_DMA_TX_READY + ch * 4, 1, 1))
                return 0;
        }
    }

    if ((clocks & P4_DMA2D_CLK_EN) &&
        !(p4_r32(P4_CLKRST_HP_RST_EN0) & P4_RST_EN_DMA2D))
    {
        unsigned long config;

        for (ch = 0; ch < P4_DMA2D_RX_CHANNELS; ch++)
        {
            config = P4_DMA2D_RX_CONFIG + ch * P4_DMA2D_CHANNEL_STRIDE;
            set_bits(config, P4_DMA2D_ABORT);
            if (!wait_bits(config + P4_DMA2D_STATUS_OFFSET, P4_DMA2D_RX_READY, P4_DMA2D_RX_READY))
                return 0;
        }
        for (ch = 0; ch < P4_DMA2D_TX_CHANNELS; ch++)
        {
            config = P4_DMA2D_TX_CONFIG + ch * P4_DMA2D_CHANNEL_STRIDE;
            set_bits(config, P4_DMA2D_ABORT);
            if (!wait_bits(config + P4_DMA2D_STATUS_OFFSET, P4_DMA2D_TX_READY, P4_DMA2D_TX_READY))
                return 0;
        }
    }

    if ((clocks & P4_GDMA_SYS_CLK_EN) &&
        !(p4_r32(P4_CLKRST_HP_RST_EN0) & P4_RST_EN_GDMA))
    {
        p4_w32(P4_DMAC_ABORT, P4_DMAC_ABORT_ALL);
        if (!wait_bits(P4_DMAC_ABORT, P4_DMAC_ABORT_ALL, 0))
            return 0;
    }

    if (clocks & P4_DSI_SYS_CLK_EN)
        krnP4ScanoutStopBridge();

    /* Ethernet can still own PSRAM buffers while the reboot callback runs. */
    if ((clocks & P4_EMAC_CLK_EN) &&
        !(p4_r32(P4_LP_SDMMC_EMAC_RESET) & P4_RST_EN_EMAC))
    {
        p4_w32(P4_EMAC_DMA_INTERRUPTS, 0);
        p4_w32(P4_EMAC_DMA_OPMODE, p4_r32(P4_EMAC_DMA_OPMODE) & ~P4_EMAC_DMA_ENABLE);
        p4_w32(P4_EMAC_MAC_CONFIG, p4_r32(P4_EMAC_MAC_CONFIG) & ~P4_EMAC_MAC_ENABLE);
        if (!wait_bits(P4_EMAC_DMA_STATUS, P4_EMAC_DMA_ACTIVE, 0))
            return 0;
    }

    pulse_reset(P4_CLKRST_HP_RST_EN1, P4_RST_EN_AHB_DMA);
    pulse_reset(P4_LP_SDMMC_EMAC_RESET, P4_RST_EN_SDMMC);
    return 1;
}

P4_SRAMCODE __attribute__((noreturn)) void krnP4ResetOnStack(void)
{
    int (*writeback)(unsigned long) = (int (*)(unsigned long))P4_ROM_WRITEBACK_ALL;

    arm_reset_watchdog();
    stop_peer();

    if (stop_dma() && writeback(P4_CACHE_L1_DATA) == 0 &&
        writeback(P4_CACHE_L2) == 0)
    {
        ((unsigned long (*)(void))P4_ROM_DISABLE_L2)();
        pulse_reset(P4_CLKRST_HP_RST_EN0, P4_RST_EN_MSPI_AXI);
        if (krnP4CPUClockReset())
        {
            __asm__ volatile ("fence iorw, iorw" ::: "memory");
            ((void (*)(void))P4_ROM_SOFTWARE_RESET)();
        }
    }

    /* No further bus or clock writes after a failed drain or clock update.
       The LP watchdog also covers a ROM reset that fails to complete. */
    for (;;)
        __asm__ volatile ("wfi");
}
