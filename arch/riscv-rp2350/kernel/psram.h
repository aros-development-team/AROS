/*
    Copyright (c) 2026, The AROS Development Team. All rights reserved.

    Desc: QMI chip-select 1 and the APS6404L PSRAM on it.

    Register offsets and fields are the RP2350 datasheet's (QMI, XIP),
    read through pico-sdk 2.3.1 hardware_regs as documentation; nothing
    here is a pico-sdk source file. The commands are the APS6404L's.
    pico-sdk's hardware_psram is the reference for the sequence and the
    timing formula; the sequence in psram_init.c is this port's own,
    written from the two datasheets.
*/

#ifndef RP2350_PSRAM_H
#define RP2350_PSRAM_H

#include <exec/types.h>
#include <exec/memory.h>

#include "hardware.h"

/* QMI direct mode: commands to a chip-select by hand. While EN is set,
   every access to the XIP window is a bus error. */
#define RP2350_QMI_DIRECT_CSR           (RP2350_QMI_BASE + 0x00)
#define   RP2350_QMI_DIRECT_EN          0x1UL
#define   RP2350_QMI_DIRECT_BUSY        0x2UL
#define   RP2350_QMI_DIRECT_ASSERT_CS1N 0x8UL
#define   RP2350_QMI_DIRECT_TXEMPTY     0x800UL
#define   RP2350_QMI_DIRECT_CLKDIV(n)   ((unsigned long)(n) << 22)
#define RP2350_QMI_DIRECT_TX            (RP2350_QMI_BASE + 0x04)
#define   RP2350_QMI_DIRECT_TX_OE       (1UL << 19)
#define   RP2350_QMI_DIRECT_TX_QUAD     (2UL << 16)    /* IWIDTH */
#define RP2350_QMI_DIRECT_RX            (RP2350_QMI_BASE + 0x08)

/* Window 1 (chip-select 1): timing, read and write formats and commands */
#define RP2350_QMI_M1_TIMING            (RP2350_QMI_BASE + 0x20)
#define   RP2350_QMI_TIMING_COOLDOWN(n) ((unsigned long)(n) << 30)
#define   RP2350_QMI_TIMING_PAGEBREAK_1024 (2UL << 28)
#define   RP2350_QMI_TIMING_MAX_SELECT(n) ((unsigned long)(n) << 17)
#define   RP2350_QMI_TIMING_MIN_DESELECT(n) ((unsigned long)(n) << 12)
#define RP2350_QMI_M1_RFMT              (RP2350_QMI_BASE + 0x24)
#define RP2350_QMI_M1_RCMD              (RP2350_QMI_BASE + 0x28)
#define RP2350_QMI_M1_WFMT              (RP2350_QMI_BASE + 0x2c)
#define RP2350_QMI_M1_WCMD              (RP2350_QMI_BASE + 0x30)
/* RFMT/WFMT: every phase quad, an 8-bit command prefix, dummy bits in
   fours */
#define   RP2350_QMI_FMT_ALL_QUAD       (2UL | (2UL << 2) | (2UL << 4) | (2UL << 6) | (2UL << 8))
#define   RP2350_QMI_FMT_PREFIX_8       (1UL << 12)
#define   RP2350_QMI_FMT_DUMMY_BITS(n)  ((unsigned long)((n) / 4) << 16)

/* XIP_CTRL: make chip-select 1's window writable */
#define RP2350_XIP_CTRL                 0x400c8000UL
#define   RP2350_XIP_CTRL_WRITABLE_M1   0x800UL

/*
 * The XIP window: chip-select 1 at +16 MB, through the cache and around
 * it. The cache is write-back, so the two views of one word can differ
 * until a line is written back or dropped. The maintenance window takes
 * a byte write per cache line: offset + operation, 0 = invalidate by
 * set/way, over the last 16 KB of the 64 MB space. Invalidating drops
 * a dirty line without writing it back.
 */
#define RP2350_PSRAM_CACHED             0x11000000UL
#define RP2350_PSRAM_UNCACHED           0x15000000UL
#define RP2350_XIP_MAINTENANCE          0x18000000UL
#define RP2350_XIP_SPACE                0x04000000UL
#define RP2350_XIP_CACHE_SIZE           0x4000UL
#define RP2350_XIP_CACHE_LINE           8

/* APS6404L commands */
#define APS6404_RESET_ENABLE            0x66
#define APS6404_RESET                   0x99
#define APS6404_READ_ID                 0x9f
#define APS6404_ENTER_QPI               0x35
#define APS6404_EXIT_QPI                0xf5
#define APS6404_QUAD_READ               0xeb    /* 6 wait cycles: 24 bits quad */
#define APS6404_QUAD_WRITE              0x38
#define APS6404_MF_ID                   0x0d
#define APS6404_KGD_PASS                0x5d
#define APS6404_SIZE                    (8UL << 20)

/*
 * Window 1's timing at clk_sys 150 MHz: pico-sdk's formula for a
 * 133 MHz part with an 8 us refresh limit (tCEM) and an 18 ns deselect:
 * CLKDIV 2 (75 MHz), MAX_SELECT 18 (units of 64 clk_sys), MIN_DESELECT
 * 2, RXDELAY 2 (half clk_sys cycles: the formula's CLKDIV, plus one
 * only above a 100 MHz serial clock).
 */
#define RP2350_PSRAM_CLKDIV             2
#define RP2350_PSRAM_RXDELAY            2
#define RP2350_PSRAM_MAX_SELECT         18
#define RP2350_PSRAM_MIN_DESELECT       2

/* Direct mode serial clock: clk_sys / 30, 5 MHz, slow enough for the
   ID read in SPI mode */
#define RP2350_PSRAM_DIRECT_CLKDIV      30

/* krnPSRAMUp()'s result: the read-ID bytes and the usable size */
struct RP2350PSRAMInfo
{
    UBYTE mf, kgd;              /* read-ID bytes */
    ULONG size;                 /* 0 if the part is not the one expected */
};

int krnPSRAMUp(struct RP2350PSRAMInfo *info);
int krnPSRAMCheck(ULONG size);
void krnXIPCacheInvalidate(void);
struct MemHeader *krnPSRAMHeader(ULONG size);

/* The PSRAM's header on exec's MemList (kernel_startup.c), NULL if none */
extern struct MemHeader *__rp2350_mh_psram;

#endif /* RP2350_PSRAM_H */
