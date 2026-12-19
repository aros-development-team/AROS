/*
    Copyright (c) 2026, The AROS Development Team. All rights reserved.

    Desc: The board's PSRAM on QMI chip-select 1, as external memory.

    The Olimex RP2350pc carries an 8 MB APS6404L on chip-select 1 of the
    QMI, the interface behind the XIP window that also serves the flash.
    Bringing it up means talking to it in QMI direct mode, and while
    direct mode is on every XIP access is a bus error: the kernel runs
    from flash, so that part runs from SRAM (RP2350_SRAMCODE) with
    interrupts off, touches only device registers and its own stack, and
    prints nothing. Its callers print.

    Then the memory is checked through the uncached alias before exec
    sees it: through the write-back cached alias a test would read its
    own writes back from the cache and miss an address or timing fault.
    The XIP cache is invalidated before that check, which drops any
    dirty lines an earlier image left across a debugger reset before
    they could be written back over it, and again once it is done.

    The memory goes to exec as "External Memory" at priority -20, as
    esp32p4 publishes its PSRAM: untyped allocations fill the SRAM first
    and spill into the PSRAM. Code may land and run there (the cached
    alias runs code after the usual fence.i).

    The sequence is this port's own, written from the RP2350 datasheet,
    the APS6404L datasheet and measurements on the board, with pico-sdk's
    hardware_psram as the reference. No pico-sdk code is copied.
*/

#include <asm/cpu.h>
#include <exec/memory.h>

#include "kernel_intern.h"
#include "psram.h"
#include "../board/board.h"

/* rom/kernel/kernel_memory.c provides no header for this */
void krnCreateMemHeader(CONST_STRPTR name, BYTE pri, APTR start, IPTR size,
                        ULONG flags);

#ifdef RP2350_BOARD_PSRAM_CS_GPIO

/*
 * Waits are bounded by mtime and by a count of polls (mtime may not be
 * running). A wait that runs out fails the bring-up: no PSRAM.
 */
#define WAIT_POLLS      100000

/* mtime's low word, read in place: no call into flash */
RP2350_SRAMCODE static uint32_t sram_mtime(void)
{
    return RP2350_REG(RP2350_MTIME);
}

RP2350_SRAMCODE static void sram_delay_us(uint32_t us)
{
    uint32_t t0 = sram_mtime();
    uint32_t n;

    for (n = 0; n < WAIT_POLLS; n++)
        if (sram_mtime() - t0 > us)
            break;
}

/* Wait until the transfer in flight is done; 0 on a timeout */
RP2350_SRAMCODE static int qmi_idle(void)
{
    uint32_t n;

    for (n = 0; n < WAIT_POLLS; n++)
        if (!(RP2350_REG(RP2350_QMI_DIRECT_CSR) & RP2350_QMI_DIRECT_BUSY))
            return 1;
    return 0;
}

/*
 * One byte of a transfer whose chip-select is held (ASSERT_CS1N);
 * returns the byte read, or -1 on a timeout. Held by hand because the
 * automatic select follows BUSY and would drop between waited bytes.
 */
RP2350_SRAMCODE static int qmi_byte(uint32_t tx)
{
    uint32_t n;

    RP2350_REG(RP2350_QMI_DIRECT_TX) = tx;
    for (n = 0; n < WAIT_POLLS; n++)
        if (RP2350_REG(RP2350_QMI_DIRECT_CSR) & RP2350_QMI_DIRECT_TXEMPTY)
            break;
    if (!qmi_idle())
        return -1;
    return (int)(RP2350_REG(RP2350_QMI_DIRECT_RX) & 0xff);
}

/* A one-byte command on its own chip-select cycle, then a short gap */
RP2350_SRAMCODE static int qmi_cmd(uint32_t tx)
{
    int r;

    RP2350_REG(RP2350_QMI_DIRECT_CSR) |= RP2350_QMI_DIRECT_ASSERT_CS1N;
    r = qmi_byte(tx);
    RP2350_REG(RP2350_QMI_DIRECT_CSR) &= ~RP2350_QMI_DIRECT_ASSERT_CS1N;
    sram_delay_us(2);
    return r >= 0;
}

#define QUAD(c)     (RP2350_QMI_DIRECT_TX_OE | RP2350_QMI_DIRECT_TX_QUAD | (c))

/*
 * The direct-mode part. Returns 1 if the read-ID matched; the ID bytes
 * go to *mf/*kgd either way (0 on a timeout). Direct mode is off again
 * when it returns, and interrupts are as they were.
 */
RP2350_SRAMCODE static int psram_bringup(UBYTE *mf, UBYTE *kgd)
{
    unsigned long ie = csr_read(RV_CSR_STATUS) & RV_STATUS_IE;
    int ok = 1, b, i;

    *mf = 0;
    *kgd = 0;
    csr_clear(RV_CSR_STATUS, RV_STATUS_IE);

    RP2350_REG(RP2350_QMI_DIRECT_CSR) = RP2350_QMI_DIRECT_CLKDIV(RP2350_PSRAM_DIRECT_CLKDIV)
                                        | RP2350_QMI_DIRECT_EN;
    ok = qmi_idle();

    /*
     * Reset, in quad and in SPI: an earlier image may have left the
     * part in QPI mode across a debugger reset, and a cold part is in
     * SPI mode. Then the power-up and reset time (150 us and 50 us;
     * 300 us covers both).
     */
    if (ok)
        ok = qmi_cmd(QUAD(APS6404_RESET_ENABLE)) && qmi_cmd(QUAD(APS6404_RESET))
             && qmi_cmd(APS6404_RESET_ENABLE) && qmi_cmd(APS6404_RESET);
    sram_delay_us(300);

    /* Leave QPI in case the reset didn't, then read the ID in SPI:
       0x9f, 24 address bits, then the manufacturer ID and KGD */
    if (ok)
        ok = qmi_cmd(QUAD(APS6404_EXIT_QPI));
    if (ok)
    {
        RP2350_REG(RP2350_QMI_DIRECT_CSR) |= RP2350_QMI_DIRECT_ASSERT_CS1N;
        for (i = 0; i < 6 && ok; i++)
        {
            b = qmi_byte(i == 0 ? APS6404_READ_ID : 0xff);
            if (b < 0)
                ok = 0;
            else if (i == 4)
                *mf = (UBYTE)b;
            else if (i == 5)
                *kgd = (UBYTE)b;
        }
        RP2350_REG(RP2350_QMI_DIRECT_CSR) &= ~RP2350_QMI_DIRECT_ASSERT_CS1N;
        sram_delay_us(2);
    }
    if (ok)
        ok = (*mf == APS6404_MF_ID && *kgd == APS6404_KGD_PASS);

    /* Reset once more, then into quad (QPI) mode for the XIP formats */
    if (ok)
        ok = qmi_cmd(APS6404_RESET_ENABLE) && qmi_cmd(APS6404_RESET);
    if (ok)
    {
        sram_delay_us(300);
        ok = qmi_cmd(APS6404_ENTER_QPI);
    }

    RP2350_REG(RP2350_QMI_DIRECT_CSR) = 0;          /* direct mode off */

    if (ok)
    {
        RP2350_REG(RP2350_QMI_M1_TIMING) = RP2350_QMI_TIMING_COOLDOWN(1)
                                           | RP2350_QMI_TIMING_PAGEBREAK_1024
                                           | RP2350_QMI_TIMING_MAX_SELECT(RP2350_PSRAM_MAX_SELECT)
                                           | RP2350_QMI_TIMING_MIN_DESELECT(RP2350_PSRAM_MIN_DESELECT)
                                           | RP2350_QMI_TIMING_RXDELAY(RP2350_PSRAM_RXDELAY)
                                           | RP2350_QMI_TIMING_CLKDIV(RP2350_PSRAM_CLKDIV);
        RP2350_REG(RP2350_QMI_M1_RFMT) = RP2350_QMI_FMT_ALL_QUAD | RP2350_QMI_FMT_PREFIX_8
                                         | RP2350_QMI_FMT_DUMMY_BITS(24);
        RP2350_REG(RP2350_QMI_M1_RCMD) = APS6404_QUAD_READ;
        RP2350_REG(RP2350_QMI_M1_WFMT) = RP2350_QMI_FMT_ALL_QUAD | RP2350_QMI_FMT_PREFIX_8;
        RP2350_REG(RP2350_QMI_M1_WCMD) = APS6404_QUAD_WRITE;
        RP2350_REG(RP2350_XIP_CTRL) |= RP2350_XIP_CTRL_WRITABLE_M1;
    }

    if (ie)
        csr_set(RV_CSR_STATUS, RV_STATUS_IE);
    return ok;
}

/*
 * Brings the part up (the board has set the chip-select pin to QMI CS1);
 * 1 with info->size set if it is the APS6404L expected, else 0. Only
 * the ID is checked: other parts and sizes are not supported yet.
 */
int krnPSRAMUp(struct RP2350PSRAMInfo *info)
{
    UBYTE mf, kgd;
    int ok = psram_bringup(&mf, &kgd);

    info->mf = mf;
    info->kgd = kgd;
    info->size = ok ? APS6404_SIZE : 0;
    return ok;
}

#else /* !RP2350_BOARD_PSRAM_CS_GPIO */

/* A board without PSRAM */
int krnPSRAMUp(struct RP2350PSRAMInfo *info)
{
    info->mf = 0;
    info->kgd = 0;
    info->size = 0;
    return 0;
}

#endif /* RP2350_BOARD_PSRAM_CS_GPIO */

/*
 * Before exec trusts it: patterns at both ends, and every power of two
 * from 1 MB distinct from offset 0 (a short or miswired part mirrors).
 * Through the uncached alias, so that every read comes from the part.
 */
#define CHECK_WORDS     256

int krnPSRAMCheck(ULONG size)
{
    volatile ULONG *p = (volatile ULONG *)RP2350_PSRAM_UNCACHED;
    ULONG n = size / sizeof(ULONG), i, off, pass;

    for (pass = 0; pass < 2; pass++)
    {
        ULONG key = pass ? 0x5a5a5a5aUL : 0xa5a5a5a5UL;

        for (i = 0; i < CHECK_WORDS; i++)
        {
            p[i] = (i * 4) ^ key;
            p[n - CHECK_WORDS + i] = ((n - CHECK_WORDS + i) * 4) ^ key;
        }
        for (i = 0; i < CHECK_WORDS; i++)
        {
            if (p[i] != ((i * 4) ^ key))
                return 0;
            if (p[n - CHECK_WORDS + i] != (((n - CHECK_WORDS + i) * 4) ^ key))
                return 0;
        }
    }

    /* Offset 0 first, then each power of two: a mirror overwrites 0 */
    p[0] = 0x0badf00dUL;
    for (off = 1UL << 20; off < size; off <<= 1)
        p[off / sizeof(ULONG)] = off;
    if (p[0] != 0x0badf00dUL)
        return 0;
    for (off = 1UL << 20; off < size; off <<= 1)
        if (p[off / sizeof(ULONG)] != off)
            return 0;
    return 1;
}

/*
 * Drop every line of the XIP cache, dirty ones included, without
 * writing them back. Runs from flash: a maintenance write is not a QMI
 * access, and the code lines it drops are fetched again.
 */
void krnXIPCacheInvalidate(void)
{
    ULONG off;

    for (off = RP2350_XIP_SPACE - RP2350_XIP_CACHE_SIZE; off < RP2350_XIP_SPACE;
         off += RP2350_XIP_CACHE_LINE)
        *(volatile UBYTE *)(RP2350_XIP_MAINTENANCE + off) = 0;
    asm volatile("fence rw, rw" ::: "memory");
}

/*
 * The header at the start of the cached alias. MEMF_FAST means ordinary
 * RAM, as on esp32p4 and every other port; MEMF_31BIT as the SRAM's.
 */
struct MemHeader *krnPSRAMHeader(ULONG size)
{
    krnCreateMemHeader("External Memory", -20, (APTR)RP2350_PSRAM_CACHED, size,
                       MEMF_FAST | MEMF_PUBLIC | MEMF_KICK | MEMF_LOCAL | MEMF_31BIT);
    return (struct MemHeader *)RP2350_PSRAM_CACHED;
}
