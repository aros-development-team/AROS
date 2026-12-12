/*
    Copyright (c) 2026, The AROS Development Team. All rights reserved.
    $Id$

    Desc: ESP32-P4 register blocks used by kernel.resource.

    Addresses are those of ESP-IDF's components/soc/esp32p4; the ones
    named here are identical in the hw_ver1 and hw_ver3 register trees.
    Kept private to the kernel until a second subsystem needs them, at
    which point they move to an exported include.
*/

#ifndef ESP32P4_HARDWARE_H
#define ESP32P4_HARDWARE_H

#include <stdint.h>

/* Upper bound of early flash reads through the scratch MMU mapping. */
#define P4_BOOT_FLASH_LIMIT (16UL << 20)

#include "../board/board.h"

/*
 * The complete exact-reference AROS trial.  It reproduces the combined state
 * in one name so a later diagnostic cannot accidentally omit one part of the
 * measured lifecycle.  It is not a working profile: repeated D1001 runs are
 * technically active but visually black.
 *
 * P4_B5_FULL_EXACT_TRIAL deliberately overrides the visual-gate helper's
 * historical non-burst selection.  It otherwise refuses a conflicting lane
 * rate instead of silently changing an experiment.
 */

/* High-power peripheral group 1 */
#define P4_HPPERIPH1_BASE       0x500C0000UL

#define P4_UART0_BASE           (P4_HPPERIPH1_BASE + 0xA000)

/*
 * UART. The transmit FIFO is 128 bytes deep and its fill level is the
 * only thing the console needs: the first stage loader leaves UART0
 * configured and running at the rate it printed its own messages with,
 * so nothing here reprograms the divisor or the pin matrix.
 */
#define P4_UART_FIFO            0x0000  /* write pushes one byte        */
#define P4_UART_STATUS          0x001C
#define  P4_UART_TXFIFO_CNT_S   16
#define  P4_UART_TXFIFO_CNT_M   0xFF
/* Same register, bits 7:0 - uart_struct.h calls it rxfifo_cnt, "Stores the
   byte number of valid data in Rx-FIFO". */
#define  P4_UART_RXFIFO_CNT_S   0
#define  P4_UART_RXFIFO_CNT_M   0xFF
#define P4_UART_FIFO_DEPTH      128

#define P4_USJ_BASE             (P4_HPPERIPH1_BASE + 0x12000)

/*
 * USB serial/JTAG. This is the peripheral behind the board's USB-C
 * socket: the ESP32-P4 enumerates as Espressif "USB JTAG_serial debug
 * unit", 303a:1001, and a host sees a CDC device without any bridge chip
 * in between. Output goes into the 64 byte IN endpoint buffer and is
 * handed to the host by writing WR_DONE; DATA_FREE reads back as zero
 * from then until the host has collected it, which is also how an
 * unattached host is recognised.
 */
#define P4_USJ_EP1              0x0000  /* write pushes one byte        */
#define P4_USJ_EP1_CONF         0x0004
#define  P4_USJ_WR_DONE         (1 << 0)
#define  P4_USJ_IN_EP_DATA_FREE (1 << 1)
/* components/soc/esp32p4/register/hw_ver1/soc/usb_serial_jtag_struct.h:
   serial_out_ep_data_avail, "1'b1: Indicate there is data in UART Rx FIFO".
   Reading P4_USJ_EP1 pops one byte from that FIFO. */
#define  P4_USJ_OUT_EP_DATA_AVAIL (1 << 2)
#define P4_USJ_EP1_DEPTH        64

/*
 * Which of the two the kernel debug output goes to. The board profile names
 * the USB peripheral when its board brings it out (both supported boards
 * do); UART0 needs an adapter on the board's pins, and is selected by
 * defining this to 0.
 */
#ifndef P4_CONSOLE_USB
#define P4_CONSOLE_USB          P4_BOARD_CONSOLE_USB
#endif

/*
 * Where the heap may go, which is not the same question as where the
 * image may be linked.
 *
 * The link ceiling exists because of who loads the image: the first stage
 * ROM loader has its own stack somewhere above, and a second stage
 * bootloader would be sitting at 0x4FF29ED0. Once this kernel is running
 * neither is true any more - the loader is finished and the stack is ours
 * - so at runtime the low window reaches further up. It stops at
 * 0x4FF3AFC0, below what the ROM still uses (ESP-IDF's bootloader.ld.in):
 * 0x4FF3AFC0 - 0x4FF3FBA4 is the stack the second core runs on while it
 * starts in the ROM, which happens after Exec has the heap, and
 * 0x4FF3FBA4 - 0x4FF40000 is the ROM's own .bss and .data, which its
 * cache and flash routines use. A heap reaching into the first had its
 * contents overwritten by hart 1's ROM start-up frames.
 *
 * The high window at 0x4FF40000 is whatever the L2 cache has not taken.
 * The cache is carved from the top of SRAM on this silicon and its size
 * is set by software - not by us, so far - which is why it is read from
 * the controller rather than assumed.
 */
#define P4_HEAP_LOW_END         0x4FF3AFC0UL
#define P4_HEAP_HIGH_BASE       0x4FF40000UL
#define P4_HEAP_HIGH_SPAN       0x80000UL

#define P4_CACHE_BASE           0x3FF10000UL
#define P4_L2_CACHESIZE_CONF    0x0278
#define  P4_L2_CACHESIZE_256    (1U << 0)
#define  P4_L2_CACHESIZE_512    (1U << 1)

/*
 * The system timer, and the matrix that carries its interrupt to a core.
 *
 * There is no mtime/mtimecmp on this chip, so the periodic tick has to
 * come from a peripheral. SYSTIMER is a 52-bit up counter with three
 * comparators; comparator 0 in period mode reloads itself, which is
 * exactly a tick and needs no arithmetic per interrupt.
 *
 * Its clock is the crystal through a fixed divider of 2.5. The crystal on
 * this board is 40 MHz, so the counter advances at 16 MHz and one tick of
 * 100 Hz is 160000 counts. The counter is also the only clock available
 * for measuring anything at this stage.
 *
 * The interrupt matrix maps a peripheral source to a core interrupt line:
 * one 6-bit register per source at base + source*4, holding the line
 * number. Line numbers there are 0 to 31 and appear on the CLIC 16 higher,
 * after the sixteen lines the core keeps for itself.
 */
#define P4_SYSTIMER_BASE        (P4_HPPERIPH1_BASE + 0x22000)
#define P4_ST_CONF              0x0000
#define  P4_ST_CLK_EN           (1U << 31)
#define  P4_ST_UNIT0_WORK_EN    (1U << 30)
#define  P4_ST_TARGET0_WORK_EN  (1U << 24)
#define P4_ST_UNIT0_OP          0x0004
#define  P4_ST_UNIT0_UPDATE     (1U << 30)
#define  P4_ST_UNIT0_VALID      (1U << 29)
#define P4_ST_TARGET0_CONF      0x0034
#define  P4_ST_TARGET0_PERIOD_M 0x03FFFFFFU
#define  P4_ST_TARGET0_PERIODIC (1U << 30)
#define P4_ST_UNIT0_VALUE_HI    0x0040
#define P4_ST_UNIT0_VALUE_LO    0x0044
#define P4_ST_COMP0_LOAD        0x0050
#define  P4_ST_COMP0_LOAD_BIT   (1U << 0)
#define P4_ST_INT_ENA           0x0064
#define P4_ST_INT_CLR           0x006C
#define  P4_ST_TARGET0_INT      (1U << 0)

#define P4_SYSTIMER_HZ          16000000UL
#define P4_TICK_HZ              100
#define P4_TICK_PERIOD          (P4_SYSTIMER_HZ / P4_TICK_HZ)

#define P4_INTMTX_CORE0_BASE    (P4_HPPERIPH1_BASE + 0x16000)
#define P4_INTMTX_MAP(source)   (P4_INTMTX_CORE0_BASE + (source) * 4)
#define P4_SOURCE_SYSTIMER_T0   53
#define P4_SOURCE_DW_GDMA       24

/*
 * Which line the tick is routed to. The number written into the matrix
 * map register is the CLIC line index itself, not an external-interrupt
 * index that the controller then offsets by sixteen - established by
 * enabling both candidates and seeing which one the hardware raised.
 * Anything from P4_CLIC_EXT_OFFSET up is available.
 */
#define P4_TIMER_LINE           20
#define P4_DSI_DMA_LINE         21

/*
 * The core local interrupt controller. Not a PLIC: this is a CLIC, and on
 * silicon before revision 3 it is a non-standard one - the threshold
 * lives in a memory mapped register rather than in the mintthresh CSR,
 * and mintstatus sits at CSR 0x346 instead of 0xFB1. ESP-IDF selects
 * between the two on the same revision switch that decides the SRAM
 * layout, so one boundary governs both.
 *
 * Each interrupt has one 32-bit control word: pending at bit 0, enable at
 * bit 8, hardware vectoring at bit 16, trigger at bits 18:17 and the
 * level at bits 31:24. With NLBITS at 3 only the top three of those eight
 * level bits are compared against the threshold.
 *
 * The register block is per core, the other core's copy sitting one
 * DUALCORE offset further on. Only core 0 runs so far.
 */
#define P4_CLIC_BASE            0x20800000UL
#define P4_CLIC_CTRL_BASE       0x20801000UL
#define P4_CLIC_DUALCORE_OFF    0x10000

#define P4_CLIC_INT_CONFIG      0x0000
#define  P4_CLIC_NLBITS_S       1
#define  P4_CLIC_NLBITS_M       0xF
#define P4_CLIC_INT_THRESH      0x0008
#define  P4_CLIC_THRESH_S       24

#define P4_CLIC_CTRL(i)         (P4_CLIC_CTRL_BASE + (i) * 4)
#define  P4_CLIC_INT_IP         (1U << 0)
#define  P4_CLIC_INT_IE         (1U << 8)
#define  P4_CLIC_INT_SHV        (1U << 16)
#define  P4_CLIC_INT_TRIG_S     17
#define  P4_CLIC_INT_TRIG_LEVEL 0
#define  P4_CLIC_INT_TRIG_EDGE  1
#define  P4_CLIC_INT_CTL_S      24

/* How many level bits are compared, and the level everything is given */
#define P4_CLIC_NLBITS          3
#define P4_CLIC_LEVEL_DEFAULT   1

/* The first sixteen lines are internal to the core; peripherals start here */
#define P4_CLIC_EXT_OFFSET      16
#define P4_CLIC_LINES           48

/*
 * Watchdogs. The first stage ROM loader arms these in "flashboot" mode
 * before it enters the image, so that something which never finishes
 * booting gets reset rather than hanging. Software is expected to turn
 * that off once it has booted - the note in ESP-IDF's lpwdt_ll.h says as
 * much - and until it does, a kernel that settles into wfi is restarted
 * about once a second.
 *
 * Two of the three are timer group main watchdogs, one per group; the
 * reset this board was observed taking, cause 0x07, is CORE_MWDT, so at
 * least one of them is armed. The third is in the always-on low power
 * domain, together with the super watchdog, which cannot be turned off
 * and is instead told to feed itself.
 *
 * All four registers are write protected by the same key.
 */
#define P4_TIMG0_BASE           (P4_HPPERIPH1_BASE + 0x2000)
#define P4_TIMG1_BASE           (P4_HPPERIPH1_BASE + 0x3000)
#define P4_TIMG_WDTCONFIG0      0x0048
#define  P4_TIMG_WDT_EN         (1U << 31)
#define  P4_TIMG_WDT_FLASHBOOT  (1U << 14)
#define P4_TIMG_WDTWPROTECT     0x0064
/* The rest of what arming one takes (ESP-IDF's timer_group_reg.h) */
#define  P4_TIMG_WDT_CONF_UPDATE (1U << 22)     /* write-only trigger */
#define  P4_TIMG_WDT_STG0(a)    ((uint32_t)(a) << 29)   /* 2 bits per stage */
#define  P4_TIMG_WDT_SYS_RST_LEN(n) ((uint32_t)(n) << 15)
#define  P4_TIMG_WDT_CPU_RST_LEN(n) ((uint32_t)(n) << 18)
#define  P4_TIMG_WDT_ACT_RESET_SYSTEM 3
#define P4_TIMG_WDTCONFIG1      0x004C          /* prescaler in bits 31:16 */
#define P4_TIMG_WDTCONFIG2      0x0050          /* stage 0 hold */
#define P4_TIMG_WDTFEED         0x0060

#define P4_LPAON_BASE           0x50110000UL
#define P4_LPWDT_BASE           (P4_LPAON_BASE + 0x6000)
#define P4_LPWDT_CONFIG0        0x0000
#define  P4_LPWDT_EN            (1U << 31)
#define  P4_LPWDT_FLASHBOOT     (1U << 12)
#define P4_LPWDT_WPROTECT       0x0018
#define P4_LPWDT_SWD_CONFIG     0x001C
#define  P4_LPWDT_SWD_AUTO_FEED (1U << 18)
#define P4_LPWDT_SWD_WPROTECT   0x0020

#define P4_WDT_WKEY             0x50D83AA1UL

/*
 * The ROM's reset-reason function, rtc_get_reset_reason(cpu): the same
 * answer the ROM prints in its banner, "rst:0x7 (HP_SYS_HP_WDT_RESET)".
 * Address from ESP-IDF's esp32p4.rom.ld.
 */
#define P4_ROM_GET_RESET_REASON 0x4FC00018UL
#define P4_ROM_SOFTWARE_RESET   0x4FC00094UL

/*
 * Internal SRAM, as the address map sees it. How much of this the kernel
 * may actually use is smaller and not a constant: the L2 cache is carved
 * out of the low end (128, 256 or 512 KB, set at startup), and on
 * silicon older than revision 3 the remainder is split into two disjoint
 * windows. See the memory milestone in the port README.
 */
#define P4_SRAM_BASE            0x4FF00000UL
#define P4_SRAM_END             0x4FFC0000UL

/* External PSRAM window. 64 MB of address space; how much answers
   depends on what the board populated and on MSPI bring-up. */
#define P4_PSRAM_BASE           0x48000000UL
#define P4_PSRAM_END            0x4C000000UL

/*
 * Native SD/MMC host and the reTerminal D1001 socket.
 *
 * The ESP32-P4 contains a Synopsys DesignWare MMC host in high-power
 * peripheral group 0.  Slot 0 has dedicated IOMUX pins: D0..D3 on
 * GPIO39..42, CLK on GPIO43 and CMD on GPIO44.  The D1001 uses what would
 * otherwise be D4/D5 as a mechanical card-detect input and an external
 * power-enable output, so this board must never select the host's 8-bit
 * mode.
 */
#define P4_HPPERIPH0_BASE       0x50000000UL
#define P4_SDMMC_BASE           (P4_HPPERIPH0_BASE + 0x83000)

#define P4_GPIO_BASE            (P4_HPPERIPH1_BASE + 0x20000)
/* The low bank, pins 0..31.  The SD host needed only the high bank, so these
   arrived with the first pin below 32 this port had to drive. */
#define P4_GPIO_OUT             0x0004
#define P4_GPIO_OUT_W1TS        0x0008
#define P4_GPIO_OUT_W1TC       0x000C
#define P4_GPIO_ENABLE_W1TS     0x0024
#define P4_GPIO_ENABLE_W1TC     0x0028
#define P4_GPIO_IN              0x003C
#define P4_GPIO_OUT1_W1TS       0x0014
#define P4_GPIO_OUT1_W1TC       0x0018
#define P4_GPIO_ENABLE1_W1TS    0x0030
#define P4_GPIO_ENABLE1_W1TC    0x0034
#define P4_GPIO_IN1             0x0040

#define P4_IOMUX_BASE           (P4_HPPERIPH1_BASE + 0x21000)
#define P4_IOMUX_GPIO39         0x00A0
#define P4_IOMUX_GPIO40         0x00A4
#define P4_IOMUX_GPIO41         0x00A8
#define P4_IOMUX_GPIO42         0x00AC
#define P4_IOMUX_GPIO43         0x00B0
#define P4_IOMUX_GPIO44         0x00B4
#define P4_IOMUX_GPIO45         0x00B8
#define P4_IOMUX_GPIO46         0x00BC
#define  P4_IOMUX_FUN_PD        (1U << 7)
#define  P4_IOMUX_FUN_PU        (1U << 8)
#define  P4_IOMUX_FUN_IE        (1U << 9)
#define  P4_IOMUX_FUN_DRV_S     10
#define  P4_IOMUX_FUN_DRV_M     (3U << P4_IOMUX_FUN_DRV_S)
#define  P4_IOMUX_MCU_SEL_S     12
#define  P4_IOMUX_MCU_SEL_M     (7U << P4_IOMUX_MCU_SEL_S)
#define  P4_IOMUX_FUNC_SDMMC    0
#define  P4_IOMUX_FUNC_GPIO     1

/*
 * Any pin's IOMUX register, and the GPIO matrix.
 *
 * The eight offsets above were written out one by one when the SD host was
 * the only thing that needed them, and its pins happen to have a dedicated
 * IOMUX function.  I2C does not on this board: SCL and SDA sit on GPIO21 and
 * GPIO20, which reach the peripheral only through the matrix, so a general
 * form is needed.  The pattern the eight follow is 0x4 + n*4, which
 * P4_IOMUX_GPIO39 at 0xA0 confirms.
 *
 * The matrix is two arrays.  One entry per pin says which peripheral signal
 * drives it, one entry per signal says which pin it is read from, and a
 * bidirectional line like SDA needs both pointing at each other.
 */
#define P4_IOMUX_PIN(n)         (0x4 + (n) * 4)
#define P4_GPIO_FUNC_OUT_SEL(pin) (0x558 + (pin) * 4)
#define  P4_GPIO_OUT_SEL_MASK   0x1FFUL
#define  P4_GPIO_OEN_SEL        (1UL << 10)
/*
 * The out-select value that means "the GPIO output register drives this pin"
 * rather than a peripheral signal.  256 is outside the signal map on purpose,
 * and the field is nine bits wide precisely so it can hold it.
 */
#define  P4_GPIO_OUT_SEL_GPIO   256UL
#define P4_GPIO_FUNC_IN_SEL(sig)  (0x158 + (sig) * 4)
#define  P4_GPIO_IN_SEL_MASK    0x3FUL

/*
 * I2C1, the bus the D1001 puts its port expander, codec, IMU and clock on.
 *
 * Espressif's I2C is not a shift register with a status bit: it takes a list
 * of up to eight commands - start, write, read, stop - in COMD0..COMD7, with
 * the payload in a 32-byte FIFO, and runs the whole list on one trigger.  So
 * a transfer is built, started once and waited for once, which is why the
 * byte-level methods of AROS's i2c HIDD class cannot be implemented on it and
 * WriteRead can.
 */
#define P4_I2C1_BASE            (P4_HPPERIPH1_BASE + 0x5000)
#define P4_I2C_SCL_LOW_PERIOD   0x00
#define P4_I2C_CTR              0x04
#define   P4_I2C_SDA_FORCE_OUT  (1UL << 0)
#define   P4_I2C_SCL_FORCE_OUT  (1UL << 1)
#define   P4_I2C_MS_MODE        (1UL << 4)
#define   P4_I2C_TRANS_START    (1UL << 5)
#define   P4_I2C_TX_LSB_FIRST   (1UL << 6)
#define   P4_I2C_RX_LSB_FIRST   (1UL << 7)
#define   P4_I2C_CLK_EN         (1UL << 8)
#define   P4_I2C_ARBITRATION_EN (1UL << 9)
#define   P4_I2C_FSM_RST        (1UL << 10)
#define   P4_I2C_CONF_UPGATE    (1UL << 11)
#define P4_I2C_SR               0x08
#define   P4_I2C_RESP_REC       (1UL << 0)
#define   P4_I2C_ARB_LOST       (1UL << 3)
#define   P4_I2C_BUS_BUSY       (1UL << 4)
#define   P4_I2C_RXFIFO_CNT_S   8
#define   P4_I2C_RXFIFO_CNT_M   0x3FUL
#define P4_I2C_TO               0x0C
#define   P4_I2C_TIME_OUT_MAX   0x1FUL
#define   P4_I2C_TIME_OUT_EN    (1UL << 5)
#define P4_I2C_FIFO_ST          0x14
#define P4_I2C_FIFO_CONF        0x18
#define   P4_I2C_NONFIFO_EN     (1UL << 10)
#define   P4_I2C_FIFO_ADDR_CFG_EN (1UL << 11)
#define   P4_I2C_RX_FIFO_RST    (1UL << 12)
#define   P4_I2C_TX_FIFO_RST    (1UL << 13)
#define   P4_I2C_FIFO_PRT_EN    (1UL << 14)
#define P4_I2C_DATA             0x1C
#define P4_I2C_INT_RAW          0x20
#define P4_I2C_INT_CLR          0x24
#define   P4_I2C_END_DETECT_INT (1UL << 3)
#define   P4_I2C_ARB_LOST_INT   (1UL << 5)
#define   P4_I2C_TRANS_COMPLETE_INT (1UL << 7)
#define   P4_I2C_TIME_OUT_INT   (1UL << 8)
#define   P4_I2C_NACK_INT       (1UL << 10)
#define P4_I2C_INT_ENA          0x28
#define P4_I2C_SDA_HOLD         0x30
#define P4_I2C_SDA_SAMPLE       0x34
#define P4_I2C_SCL_HIGH_PERIOD  0x38
#define   P4_I2C_SCL_WAIT_HIGH_S 9
#define P4_I2C_SCL_START_HOLD   0x40
#define P4_I2C_SCL_RSTART_SETUP 0x44
#define P4_I2C_SCL_STOP_HOLD    0x48
#define P4_I2C_SCL_STOP_SETUP   0x4C
#define P4_I2C_FILTER_CFG       0x50
#define P4_I2C_COMD(n)          (0x58 + (n) * 4)
#define P4_I2C_SCL_SP_CONF      0x80
#define   P4_I2C_SCL_RST_SLV_EN (1UL << 0)
#define   P4_I2C_SCL_RST_SLV_NUM_S 1

/* The command opcodes, in bits 13:11 of a COMD entry. */
#define P4_I2C_CMD_RSTART       6
#define P4_I2C_CMD_WRITE        1
#define P4_I2C_CMD_READ         3
#define P4_I2C_CMD_STOP         2
#define P4_I2C_CMD_END          4
#define P4_I2C_CMD_OP_S         11
#define P4_I2C_CMD_ACK_VALUE    (1UL << 10)
#define P4_I2C_CMD_ACK_EXP      (1UL << 9)
#define P4_I2C_CMD_ACK_CHECK_EN (1UL << 8)

/*
 * Both controllers' gates, source selects, dividers and resets.
 *
 * The two are not laid out symmetrically: I2C0's enable and source select sit
 * in PERI_CLK_CTRL10 with its divider, while I2C1's enable and source select
 * are in the same register but its divider is in CTRL11.  So the tables below
 * carry a register per field rather than assuming an offset.
 *
 * I2C0's divider is bits [9:2] of CTRL10, after its source select (bit 0)
 * and enable (bit 1); ESP-IDF v6.0.1 hw_ver1 hp_sys_clkrst_struct.h,
 * reg_i2c0_clk_div_num.  Until 2026-10-04 it was written at [7:0], which at
 * 100 kHz (divider field 0) cleared the enable and at 10 kHz (field 3) set
 * the fast-RC source: the "controller 0 only answers at 10 kHz" record.
 */
#define P4_I2C0_BASE            (P4_HPPERIPH1_BASE + 0x4000)
#define P4_CLKRST_SOC_CLK_CTRL2 (P4_HP_SYS_CLKRST_BASE + 0x1C)
#define   P4_I2C0_APB_CLK_EN    (1UL << 12)
#define   P4_I2C1_APB_CLK_EN    (1UL << 13)
#define P4_CLKRST_PERI_CLK_CTRL10 (P4_HP_SYS_CLKRST_BASE + 0x40)
#define   P4_I2C0_CLK_SRC_SEL   (1UL << 0)    /* 0 XTAL, 1 fast RC */
#define   P4_I2C0_CLK_EN        (1UL << 1)
#define   P4_I2C1_CLK_SRC_SEL   (1UL << 26)
#define   P4_I2C1_CLK_EN        (1UL << 27)
#define   P4_I2C0_CLK_DIV_NUM_S 2
#define P4_CLKRST_PERI_CLK_CTRL11 (P4_HP_SYS_CLKRST_BASE + 0x44)
#define   P4_I2C1_CLK_DIV_NUM_S 0
#define   P4_I2C_CLK_DIV_NUM_M  0xFFUL
#define P4_CLKRST_HP_RST_EN1    (P4_HP_SYS_CLKRST_BASE + 0xC4)
#define   P4_RST_EN_I2C1        (1UL << 21)
#define   P4_RST_EN_I2C0        (1UL << 22)

/* The matrix signal indices, from the SoC's signal map. */
#define P4_SIG_I2C0_SCL         68
#define P4_SIG_I2C0_SDA         69
#define P4_SIG_I2C1_SCL         70
#define P4_SIG_I2C1_SDA         71

/* Board wiring and port-expander signals live in board/<name>.h. */
/*
 * LEDC, for the backlight, because a static level does not light it.
 *
 * Driving GPIO14 high with the expander's enable bit set left the panel dark
 * with every register in the path reading back asserted.  The reference puts a
 * 5 kHz PWM there, and a backlight driver whose dimming input needs a switching
 * signal rather than a DC level is exactly what that difference produces.
 *
 * The source is the crystal, again for the reason the I2C bus uses it: it is
 * the one clock no divider this port sets can move.  At 40 MHz, ten bits of
 * resolution and 5 kHz, one counter step is 40e6 / 5000 / 1024 = 7.8125 source
 * ticks, and the divider is that in Q8, so 2000 exactly.  The duty register is
 * Q4, so a duty value is written shifted left four.
 */
#define P4_LEDC_BASE            (P4_HPPERIPH1_BASE + 0x13000)
#define P4_LEDC_CH0_CONF0       0x000
#define   P4_LEDC_TIMER_SEL_MASK 0x3UL
#define   P4_LEDC_SIG_OUT_EN    (1UL << 2)
#define   P4_LEDC_IDLE_LV       (1UL << 3)
#define   P4_LEDC_PARA_UP       (1UL << 4)
#define P4_LEDC_CH0_HPOINT      0x004
#define P4_LEDC_CH0_DUTY        0x008
#define P4_LEDC_CH0_CONF1       0x00C
#define   P4_LEDC_DUTY_START    (1UL << 31)
#define P4_LEDC_TIMER0_CONF     0x0A0
#define   P4_LEDC_DUTY_RES_MASK 0x1FUL
#define   P4_LEDC_CLK_DIV_SHIFT 5
#define   P4_LEDC_CLK_DIV_MASK  (0x3FFFFUL << P4_LEDC_CLK_DIV_SHIFT)
#define   P4_LEDC_TIMER_PAUSE   (1UL << 23)
#define   P4_LEDC_TIMER_RST     (1UL << 24)
#define   P4_LEDC_TICK_SEL      (1UL << 25)
/*
 * The timer's own parameter-commit bit, which is not the channel's.  Writing
 * the divider and the resolution without it leaves the timer not counting, and
 * a channel whose timer does not count holds its output at whatever the
 * comparison gives with the counter at zero - which is high, and looks exactly
 * like a working full-brightness backlight that does not light anything.
 */
#define   P4_LEDC_TIMER_PARA_UP (1UL << 26)
#define P4_LEDC_CONF            0x170
#define   P4_LEDC_APB_CLK_SEL_MASK 0x3UL
#define   P4_LEDC_GLOBAL_CLK_EN (1UL << 31)

#define P4_CLKRST_SOC_CLK_CTRL3 (P4_HP_SYS_CLKRST_BASE + 0x20)
#define   P4_LEDC_APB_CLK_EN    (1UL << 0)
#define P4_CLKRST_PERI_CLK_CTRL22 (P4_HP_SYS_CLKRST_BASE + 0x9C)
#define   P4_LEDC_CLK_SRC_MASK  0x3UL      /* 0 XTAL, 1 fast RC, 2 PLL */
#define   P4_LEDC_CLK_EN        (1UL << 2)
#define   P4_RST_EN_LEDC        (1UL << 29)

#define P4_SIG_LEDC_CH0_OUT     126
#define P4_LEDC_BL_DUTY_RES     10
#define P4_LEDC_BL_CLK_DIV      2000
/*
 * Twenty per cent, deliberately low while the display path is under
 * development: a panel that is being driven wrongly should not also be
 * bright.  Overridable from the build so that a run looking for a first image
 * can raise it, because a faint image on an unlit panel and no image at all
 * look the same from across a desk.
 */
/*
 * How long B5 leaves the scanout running before it stops it, in seconds.
 *
 * Zero means indefinitely, which is what this phase did and what cost a
 * working board twice.  A CPU reset does not reset the GDMA, so a scanout left
 * running is still reading PSRAM over AXI when the next boot's bring-up
 * reconfigures the controller, and the board then needs the vendor firmware
 * flashed to recover - a power cycle does not do it.
 *
 * Long enough to look at the panel and photograph it, short enough that a
 * reset a minute later is safe.
 */
#define P4_SCANOUT_SECS         60

/* A board profile may set its own fixed level (P4_BOARD_BACKLIGHT_PERCENT)
   until brightness becomes a runtime setting (ROADMAP D2, J5). */
#ifndef P4_LEDC_BL_PERCENT
#ifdef P4_BOARD_BACKLIGHT_PERCENT
#define P4_LEDC_BL_PERCENT      P4_BOARD_BACKLIGHT_PERCENT
#else
#define P4_LEDC_BL_PERCENT      20
#endif
#endif

#define P4_PCA9535_INPUT        0x00
#define P4_PCA9535_OUTPUT       0x02
#define P4_PCA9535_POLARITY     0x04
#define P4_PCA9535_CONFIG       0x06

#define P4_SD_D0_GPIO           39
#define P4_SD_D1_GPIO           40
#define P4_SD_D2_GPIO           41
#define P4_SD_D3_GPIO           42
#define P4_SD_CLK_GPIO          43
#define P4_SD_CMD_GPIO          44

/* SDMMC module gate and its low-speed PLL160M divider. */
#define P4_HP_SYS_CLKRST_BASE   (P4_HPPERIPH1_BASE + 0x26000)
#define P4_HP_SOC_CLK_CTRL1     0x0018
#define  P4_HP_SDMMC_CLK_EN     (1U << 14)
#define P4_HP_REF_CLK_CTRL2     0x002C
#define  P4_HP_REF_160M_CLK_EN  (1U << 0)
#define  P4_HP_REF_20M_CLK_EN   (1U << 8)
#define P4_HP_PERI_CLK_CTRL01   0x0034
#define  P4_HP_SDIO_HS_MODE     (1U << 22)
#define  P4_HP_SDIO_CLK_SRC     (1U << 23)
#define  P4_HP_SDIO_CLK_EN      (1U << 24)
#define P4_HP_PERI_CLK_CTRL02   0x0038
#define  P4_HP_SDIO_UPDATE      (1U << 8)
#define  P4_HP_SDIO_EDGE_L_S    9
#define  P4_HP_SDIO_EDGE_H_S    13
#define  P4_HP_SDIO_EDGE_N_S    17
#define  P4_HP_SDIO_SLF_EDGE_S  21
#define  P4_HP_SDIO_DRV_EDGE_S  23
#define  P4_HP_SDIO_SAM_EDGE_S  25
#define  P4_HP_SDIO_SLF_EN      (1U << 27)
#define  P4_HP_SDIO_DRV_EN      (1U << 28)
#define  P4_HP_SDIO_SAM_EN      (1U << 29)
#define  P4_HP_SDIO_FIELDS_M    0x3FFFFF00U

#define P4_LP_CLKRST_BASE       (P4_LPAON_BASE + 0x1000)


/*
 * MIPI-DSI: the PHY supply, the clocks, the host and the bridge.
 *
 * Revision matters here and the display contract says why.  Three fields the
 * reference implementation writes do not exist on ESP32-P4 revision 1.x and
 * are hw_ver3 additions: the PHY PLL reference source select, its divider, and
 * the bridge's own soft reset.  So on this board the PHY reference is fixed by
 * hardware rather than chosen, and the bridge is reset only through the system
 * reset register.  Writing the absent fields would be writing reserved bits.
 */
/*
 * The digital supply's active-mode setting.
 *
 * Reset leaves this at 20.  The board vendor's own firmware raises it to 26
 * before it brings PSRAM up, and ESP-IDF does not do this for the P4 by
 * itself - it is a board-level correction, not a chip-level one, so nothing
 * in IDF's PSRAM path reveals it.
 *
 * It matters here because the PMU is not reset by a CPU reset.  A boot that
 * follows the vendor firmware inherits 26 and PSRAM works; a boot from cold,
 * or after any firmware that leaves the default, gets 20 and the chip carries
 * no data at all.  That is the whole of the 23 August failure: the PSRAM
 * registers were correct throughout and the supply underneath them was not.
 *
 * P4_PSRAM_LOW_BIAS forces the default back, which reproduces the failure on
 * demand without needing a power cycle.
 */
/*
 * The digital regulator and the PVT block's system clock.
 *
 * Defined but not written.  ESP-IDF's PVT path sets PMU_DIG_DBIAS_INIT with
 * the comment "start calibration", enables PVT_SYS_CLK_EN before it, and hands
 * the supply to the PVT monitor afterwards - so these looked like the part of
 * pmu_init that could gate another analogue calibration.  Setting all three
 * ahead of the MSPI PLL calibration changed nothing, measured.  They are kept
 * here because the full PVT setup is the remaining candidate and will need
 * them; nothing in this port writes them today.
 */
#define P4_PMU_HP_REGULATOR0    (P4_PMU_BASE + 0x28)
#define   P4_PMU_DBIAS_SEL      (1UL << 14)
#define   P4_PMU_DBIAS_INIT     (1UL << 15)   /* write-triggered */
#define   P4_PVT_SYS_CLK_EN     (1UL << 25)   /* in SOC_CLK_CTRL1 */

#define P4_PMU_BASE             (P4_LPAON_BASE + 0x5000)
#define P4_PMU_HP_ACTIVE_BIAS   (P4_PMU_BASE + 0x18)
#define   P4_PMU_DCM_VSET_SHIFT 18
#define   P4_PMU_DCM_VSET_MASK  (0x1FUL << P4_PMU_DCM_VSET_SHIFT)
#define   P4_PMU_DCM_VSET_RESET 20
#define   P4_PMU_DCM_VSET_PSRAM 26

#define P4_PMU_EXT_LDO_VO2      (P4_PMU_BASE + 0x1D0)
#define P4_PMU_EXT_LDO_VO2_ANA  (P4_PMU_BASE + 0x1D4)
#define P4_PMU_EXT_LDO_VO3      (P4_PMU_BASE + 0x1C0)
#define P4_PMU_EXT_LDO_VO3_ANA  (P4_PMU_BASE + 0x1C4)
#define   P4_LDO_FORCE_TIEH_SEL (1UL << 7)
#define   P4_LDO_XPD            (1UL << 8)
#define   P4_LDO_TIEH_SEL_SHIFT 9
#define   P4_LDO_TIEH_SEL_MASK  (0x7UL << P4_LDO_TIEH_SEL_SHIFT)
#define   P4_LDO_TIEH           (1UL << 14)
#define   P4_LDO_MUL_SHIFT      23
#define   P4_LDO_MUL_MASK       (0x7UL << P4_LDO_MUL_SHIFT)
#define   P4_LDO_EN_VDET        (1UL << 26)
#define   P4_LDO_DREF_SHIFT     28
#define   P4_LDO_DREF_MASK      (0xFUL << P4_LDO_DREF_SHIFT)
/* The exact uncalibrated fallback for 2500 mV; see the display contract. */
#define   P4_LDO_DREF_2V5       9
#define   P4_LDO_MUL_2V5        6

/* Read-only eFuse fields used by ESP-IDF to calibrate LDO channels 2 and 3. */
#define P4_EFUSE_BASE            0x5012D000UL
#define P4_EFUSE_RD_MAC_SYS_2    (P4_EFUSE_BASE + 0x4C)
#define   P4_EFUSE_BLK_MINOR_SHIFT 8
#define   P4_EFUSE_BLK_MINOR_MASK  (0x7UL << P4_EFUSE_BLK_MINOR_SHIFT)
#define   P4_EFUSE_BLK_MAJOR_SHIFT 11
#define   P4_EFUSE_BLK_MAJOR_MASK  (0x3UL << P4_EFUSE_BLK_MAJOR_SHIFT)
#define   P4_EFUSE_LDO2_DREF_SHIFT 28
#define   P4_EFUSE_LDO2_DREF_MASK (0xFUL << P4_EFUSE_LDO2_DREF_SHIFT)
#define P4_EFUSE_RD_MAC_SYS_3    (P4_EFUSE_BASE + 0x50)
#define   P4_EFUSE_LDO2_MUL_SHIFT 3
#define   P4_EFUSE_LDO2_MUL_MASK  (0x7UL << P4_EFUSE_LDO2_MUL_SHIFT)
#define   P4_EFUSE_LDO3_K_SHIFT  6
#define   P4_EFUSE_LDO3_K_MASK   (0xFFUL << P4_EFUSE_LDO3_K_SHIFT)
#define   P4_EFUSE_LDO3_VOS_SHIFT 14
#define   P4_EFUSE_LDO3_VOS_MASK (0x3FUL << P4_EFUSE_LDO3_VOS_SHIFT)
#define   P4_EFUSE_LDO3_C_SHIFT  20
#define   P4_EFUSE_LDO3_C_MASK   (0x3FUL << P4_EFUSE_LDO3_C_SHIFT)

/* DSI and GDMA registers used to stop inherited scanout before PSRAM setup. */
#define P4_CLKRST_SOC_CLK_CTRL1 (P4_HP_SYS_CLKRST_BASE + 0x18)
#define   P4_DSI_SYS_CLK_EN     (1UL << 12)
#define P4_CLKRST_HP_RST_EN0    (P4_HP_SYS_CLKRST_BASE + 0xC0)
#define   P4_RST_EN_DSI_BRG     (1UL << 26)
#define P4_CLKRST_PERI_CLK_CTRL03 (P4_HP_SYS_CLKRST_BASE + 0x3C)
#define   P4_DSI_DPICLK_EN          (1UL << 7)
#define P4_DSI_BRG_BASE         (P4_HPPERIPH0_BASE + 0xA0800)
#define P4_DSI_BRG_CLK_EN       0x000
#define   P4_DSI_BRG_CLK_EN_BIT (1UL << 0)
#define P4_DSI_BRG_EN           0x004
#define P4_GDMA_CPU_CLK_EN      (1UL << 13)  /* in SOC_CLK_CTRL0 */
#define P4_GDMA_SYS_CLK_EN      (1UL << 5)   /* in SOC_CLK_CTRL1 */
#define P4_RST_EN_GDMA          (1UL << 21)  /* in HP_RST_EN0 */
#define P4_DMAC_BASE            0x50081000UL
#define P4_DMAC_CFG             (P4_DMAC_BASE + 0x010)
#define   P4_DMAC_INT_EN        (1UL << 1)
#define P4_DMAC_CHEN            (P4_DMAC_BASE + 0x018)
#define   P4_DMAC_CH1_EN_WE     (1UL << 8)
#define P4_DMAC_CH1             (P4_DMAC_BASE + 0x100)
#define   P4_DMAC_CH_INTSIGNAL_ENABLE0 0x090
#define   P4_DSI_BRG_DSI_EN     (1UL << 0)

/* Guition's 40 MHz crystal supplies the SoC clock tree. */
#define P4_XTAL_HZ              40000000UL

/*
 * The two register accessors every file here uses.
 *
 * They lived in psram.h while PSRAM was the only thing reaching registers
 * this directly.  Moved here when the clock tree needed them, because a
 * CPU-clock file including a PSRAM header reads as a mistake even when it
 * compiles.
 */
#define P4_ALWAYS_INLINE __attribute__((always_inline)) static inline

/* The bootloader configures how much of the high SRAM window is L2. */
P4_ALWAYS_INLINE unsigned long p4_l2_cache_size(void)
{
    uint32_t conf = *(volatile uint32_t *)(P4_CACHE_BASE + P4_L2_CACHESIZE_CONF);

    if (conf & P4_L2_CACHESIZE_512)
        return 512 * 1024;
    if (conf & P4_L2_CACHESIZE_256)
        return 256 * 1024;
    return 128 * 1024;
}

/* ROM cache maintenance entry points from both ESP32-P4 ROM link scripts. */
#define P4_ROM_CACHE_INVALIDATE_ADDR 0x4FC003E4UL
#define P4_ROM_CACHE_WRITEBACK_ADDR  0x4FC003F4UL

/* Explicit ordering around ROM cache maintenance calls and code publication. */
P4_ALWAYS_INLINE void p4_fence_rw(void)
{
    __asm__ volatile("fence rw, rw" ::: "memory");
}

P4_ALWAYS_INLINE void p4_fence_i(void)
{
    __asm__ volatile("fence.i" ::: "memory");
}

P4_ALWAYS_INLINE void p4_w32(unsigned long a, unsigned long v)
{
    *(volatile unsigned long *)a = v;
}

P4_ALWAYS_INLINE unsigned long p4_r32(unsigned long a)
{
    return *(volatile unsigned long *)a;
}

/*
 * The SoC clock tree's root dividers.
 *
 * This port configured no CPU clock at all and inherited what the
 * second-stage bootloader left, which measured 90 MHz on 2026-08-23: the CPLL
 * runs at 360 and the CPU divider sits at four.  ESP-IDF's own comment names
 * the only three configurations the constraints allow, MEM_CLK at most 200 MHz
 * and APB_CLK at most 100:
 *
 *   CPLL     CPU_CLK      MEM_CLK      SYS_CLK      APB_CLK
 *   360  /1      360  /2      180  /1      180  /2       90
 *   360  /2      180  /1      180  /1      180  /2       90
 *   360  /4       90  /1       90  /1       90  /1       90
 *
 * Each stage divides the one before it, so the third row is what a boot
 * arrives in and the first is what this port wants.  Note APB ends at 90
 * either way, which is why nothing clocked from it has to be reconfigured.
 *
 * Upscaling has to move APB first and CPU last, and downscaling the reverse.
 * Otherwise an intermediate state exists in which APB or MEM is above its
 * limit while the CPU is already fast, and a peripheral access in that window
 * is a fault with no obvious cause.  ESP-IDF says the hardware may silently
 * correct an illegal divider without reflecting it in the register, which
 * would leave the real frequencies unknowable; that is the reason the order
 * matters rather than merely being tidy.
 */
#define P4_CLKRST_ROOT_CLK_CTRL0    (P4_HP_SYS_CLKRST_BASE + 0x4)
#define   P4_SOC_CLK_DIV_UPDATE     (1UL << 4)
#define   P4_CPU_CLK_DIV_NUM_SHIFT  5
#define   P4_CPU_CLK_DIV_NUM_MASK   (0xFFUL << P4_CPU_CLK_DIV_NUM_SHIFT)
#define   P4_CPU_CLK_DIV_NUMER_SHIFT 13
#define   P4_CPU_CLK_DIV_NUMER_MASK (0xFFUL << P4_CPU_CLK_DIV_NUMER_SHIFT)
#define   P4_CPU_CLK_DIV_DENOM_SHIFT 21
#define   P4_CPU_CLK_DIV_DENOM_MASK (0xFFUL << P4_CPU_CLK_DIV_DENOM_SHIFT)

#define P4_CLKRST_ROOT_CLK_CTRL1    (P4_HP_SYS_CLKRST_BASE + 0x8)
#define   P4_MEM_CLK_DIV_NUM_SHIFT  0
#define   P4_MEM_CLK_DIV_NUM_MASK   (0xFFUL << P4_MEM_CLK_DIV_NUM_SHIFT)
#define   P4_SYS_CLK_DIV_NUM_SHIFT  24
#define   P4_SYS_CLK_DIV_NUM_MASK   (0xFFUL << P4_SYS_CLK_DIV_NUM_SHIFT)

#define P4_CLKRST_ROOT_CLK_CTRL2    (P4_HP_SYS_CLKRST_BASE + 0xC)
#define   P4_APB_CLK_DIV_NUM_SHIFT  16
#define   P4_APB_CLK_DIV_NUM_MASK   (0xFFUL << P4_APB_CLK_DIV_NUM_SHIFT)

/* Which root the HP domain runs from: 0 XTAL, 1 CPLL, 2 the fast RC */
#define P4_LP_CLKRST_HP_CLK_CTRL_R  (P4_LP_CLKRST_BASE + 0x40)
#define   P4_HP_ROOT_SRC_MASK       0x3UL
#define   P4_HP_ROOT_SRC_XTAL       0
#define   P4_HP_ROOT_SRC_CPLL       1

#endif /* ESP32P4_HARDWARE_H */
