/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    Desc: DesignWare MAC register, mdio and PHY access.
*/

#include <aros/debug.h>

#include <proto/exec.h>

#include "dwmac.h"

/*
 * Registers are reached through a plain volatile long. A struct laid
 * over the block would have to be packed to pin the offsets down, and
 * packing tells the compiler to assume nothing about alignment - on a
 * strict alignment target it then splits every access into bytes, which
 * a register does not accept.
 */
/*
 * Register access. RISC-V orders device (I/O) accesses separately from
 * memory accesses: a plain store to the tail-pointer register may reach
 * the engine before the descriptor and frame stores (and their cache
 * cleans) it is meant to publish - the engine then fetches a descriptor
 * it does not own, suspends on TBU, and once the ring is full nothing
 * rings it again (the Titan's TX stalls after a few hundred MB). So:
 * every write is preceded by a fence ordering prior memory writes before
 * this I/O write, and every read is followed by one ordering it before
 * later memory reads (status first, then the descriptors it refers to).
 */
ULONG DWMAC_Read(struct dwmac_hw *hw, ULONG reg)
{
    ULONG val = *(volatile ULONG *)(hw->base + reg);

#if defined(__riscv)
    __asm__ __volatile__ ("fence i, r" ::: "memory");
#endif
    return val;
}

void DWMAC_Write(struct dwmac_hw *hw, ULONG reg, ULONG val)
{
#if defined(__riscv)
    __asm__ __volatile__ ("fence w, o" ::: "memory");
#endif
    *(volatile ULONG *)(hw->base + reg) = val;
}

/* Clause 22 transactions have the same sequencing but different encodings. */
struct dwmac_mdio {
    ULONG address, data;
    ULONG phyShift, regShift, clockShift;
    ULONG readCommand, writeCommand;
    ULONG maxClockRange;
};

static const struct dwmac_mdio gmac3_mdio = {
    GMAC3_MAC_MDIO_ADDR, GMAC3_MAC_MDIO_DATA,
    GMAC3_MDIO_ADDR_SHIFT, GMAC3_MDIO_REG_SHIFT, GMAC3_MDIO_CR_SHIFT,
    0, GMAC3_MDIO_WRITE, 5
};

static const struct dwmac_mdio gmac4_mdio = {
    DWMAC_MAC_MDIO_ADDR, DWMAC_MAC_MDIO_DATA,
    DWMAC_MDIO_ADDR_SHIFT, DWMAC_MDIO_REG_SHIFT, DWMAC_MDIO_CR_SHIFT,
    DWMAC_MDIO_GOC_READ, DWMAC_MDIO_GOC_WRITE, 7
};

/*
 * The mdio bus runs at a divided version of the clock feeding the
 * control registers, and the divider is chosen by naming the band that
 * clock falls in rather than the ratio itself.
 */
static ULONG dwmac_csrrange(ULONG hz, ULONG maxRange)
{
    const ULONG mhz = hz / 1000000;

    if (mhz >= 20 && mhz < 35)
        return 2;
    if (mhz >= 35 && mhz < 60)
        return 3;
    if (mhz >= 60 && mhz < 100)
        return 0;
    if (mhz >= 100 && mhz < 150)
        return 1;
    if (mhz >= 150 && mhz < 250)
        return 4;
    if (mhz >= 250 && mhz < 300)
        return 5;
    if (maxRange > 5 && mhz >= 300 && mhz < 500)
        return 6;

    /* Fall back to the slowest divider supported by this register map. */
    return maxRange;
}

/*
 * Wait for the bus to go idle. A transfer takes a handful of
 * microseconds; this spins rather than sleeping because it is also
 * wanted before the timer is available.
 */
static BOOL dwmac_mdiowait(struct dwmac_hw *hw, const struct dwmac_mdio *mdio)
{
    ULONG spins = DWMAC_MDIO_TIMEOUT;

    while (spins--)
    {
        if (!(DWMAC_Read(hw, mdio->address) & DWMAC_MDIO_BUSY))
            return TRUE;
    }

    D(bug("[dwmac] mdio bus stayed busy\n");)

    return FALSE;
}

static ULONG dwmac_mdioaddr(const struct dwmac_mdio *mdio, ULONG hz, ULONG phy, ULONG reg)
{
    return ((phy & 0x1f) << mdio->phyShift)
         | ((reg & 0x1f) << mdio->regShift)
         | (dwmac_csrrange(hz, mdio->maxClockRange) << mdio->clockShift)
         | DWMAC_MDIO_BUSY;
}

/* Returns the register contents, or -1 if the bus did not answer */
LONG DWMAC_MDIORead(struct dwmac_hw *hw, ULONG phy, ULONG reg)
{
    const struct dwmac_mdio *mdio = hw->gmac3 ? &gmac3_mdio : &gmac4_mdio;

    if (!dwmac_mdiowait(hw, mdio))
        return -1;

    DWMAC_Write(hw, mdio->address,
                dwmac_mdioaddr(mdio, hw->csrClock, phy, reg) | mdio->readCommand);

    if (!dwmac_mdiowait(hw, mdio))
        return -1;

    return (LONG)(DWMAC_Read(hw, mdio->data) & DWMAC_MDIO_DATA_MASK);
}

BOOL DWMAC_MDIOWrite(struct dwmac_hw *hw, ULONG phy, ULONG reg, UWORD val)
{
    const struct dwmac_mdio *mdio = hw->gmac3 ? &gmac3_mdio : &gmac4_mdio;

    if (!dwmac_mdiowait(hw, mdio))
        return FALSE;

    DWMAC_Write(hw, mdio->data, (ULONG)val);
    DWMAC_Write(hw, mdio->address,
                dwmac_mdioaddr(mdio, hw->csrClock, phy, reg) | mdio->writeCommand);

    return dwmac_mdiowait(hw, mdio);
}

static void gmac3_init_dma(struct dwmac_hw *hw)
{
    /* The counter blocks would otherwise raise interrupts of their own */
    DWMAC_Write(hw, GMAC3_MMC_RX_INT_MASK, 0xffffffff);
    DWMAC_Write(hw, GMAC3_MMC_TX_INT_MASK, 0xffffffff);
    DWMAC_Write(hw, GMAC3_MMC_RX_IPC_INT_MASK, 0xffffffff);
    DWMAC_Write(hw, GMAC3_MAC_INT_MASK, GMAC3_MAC_INT_MASK_ALL);

    /* 32-byte descriptors, bursts of up to 8 beats, aligned and fixed */
    DWMAC_Write(hw, GMAC3_DMA_BUS_MODE,
                GMAC3_DMA_BUS_ATDS | (8 << GMAC3_DMA_BUS_PBL_SHIFT) |
                GMAC3_DMA_BUS_FB | GMAC3_DMA_BUS_AAL);

    /*
     * Store and forward where a whole frame fits the fifo, or where nobody
     * said it does not; otherwise the 64-byte threshold, or every frame
     * longer than the fifo is lost to an overflow (the ESP32-P4's receive
     * fifo holds 256 bytes). The engines are started when online.
     */
    {
        ULONG opmode = GMAC3_DMA_OP_OSF;

        if (!hw->rxFifo || hw->rxFifo >= ETH_MAXPACKETSIZE + ETH_CRCSIZE)
            opmode |= GMAC3_DMA_OP_RSF;
        if (!hw->txFifo || hw->txFifo >= ETH_MAXPACKETSIZE + ETH_CRCSIZE)
            opmode |= GMAC3_DMA_OP_TSF;
        DWMAC_Write(hw, GMAC3_DMA_OPMODE, opmode);
    }

    DWMAC_Write(hw, GMAC3_DMA_INT_ENABLE, 0);
}

static void gmac4_init_dma(struct dwmac_hw *hw)
{
    ULONG feat1, txfifo, rxfifo;

    /* The counter blocks would otherwise raise interrupts of their own */
    DWMAC_Write(hw, DWMAC_MMC_RX_INT_MASK, 0xffffffff);
    DWMAC_Write(hw, DWMAC_MMC_TX_INT_MASK, 0xffffffff);
    DWMAC_Write(hw, DWMAC_MMC_RX_IPC_INT_MASK, 0xffffffff);

    /* Descriptors carry 64-bit buffer addresses; RAM sits above 2GB */
    DWMAC_Write(hw, DWMAC_DMA_SYSBUS_MODE,
                DWMAC_DMA_SYSBUS_EAME | DWMAC_DMA_SYSBUS_BLEN16 |
                DWMAC_DMA_SYSBUS_BLEN8 | DWMAC_DMA_SYSBUS_BLEN4);

    /*
     * Store and forward both ways, with the queues sized to the fifos
     * the integrator chose. The size fields count 256-byte units, less
     * one.
     */
    feat1 = DWMAC_Read(hw, DWMAC_MAC_HW_FEATURE1);
    txfifo = 128 << DWMAC_HWFEAT1_TXFIFO(feat1);
    rxfifo = 128 << DWMAC_HWFEAT1_RXFIFO(feat1);

    DWMAC_Write(hw, DWMAC_MTL_TXQ0_OPMODE,
                ((txfifo / 256 - 1) << DWMAC_MTL_TXQ_TQS_SHIFT) |
                DWMAC_MTL_TXQ_TSF | DWMAC_MTL_TXQ_EN);
    DWMAC_Write(hw, DWMAC_MTL_RXQ0_OPMODE,
                ((rxfifo / 256 - 1) << DWMAC_MTL_RXQ_RQS_SHIFT) |
                DWMAC_MTL_RXQ_RSF);

    /* Receive traffic lands in queue 0, which must be switched on */
    DWMAC_Write(hw, DWMAC_MAC_RXQ_CTRL0, DWMAC_RXQ0_ENABLE_DCB);

    DWMAC_Write(hw, DWMAC_MAC_INT_ENABLE, 0);
    DWMAC_Write(hw, DWMAC_DMA_CH0_INT_ENABLE, 0);
}

/*
 * Reset the whole block and set up everything that does not depend on
 * the link: bus mode, fifo thresholds, queue routing. The reset clears
 * every register, so this has to run before anything else is written.
 */
BOOL DWMAC_HWInit(struct dwmac_hw *hw)
{
    ULONG spins = 1000000;

    DWMAC_Write(hw, DWMAC_DMA_MODE, DWMAC_DMA_MODE_SWR);
    while (DWMAC_Read(hw, DWMAC_DMA_MODE) & DWMAC_DMA_MODE_SWR)
    {
        if (!spins--)
        {
            D(bug("[dwmac] reset never completed\n");)
            return FALSE;
        }
    }

    if (hw->gmac3)
        gmac3_init_dma(hw);
    else
        gmac4_init_dma(hw);

    return TRUE;
}

void DWMAC_SetMACAddress(struct dwmac_hw *hw, const UBYTE *addr)
{
    DWMAC_Write(hw, hw->gmac3 ? GMAC3_MAC_ADDR_HI(0) : DWMAC_MAC_ADDR_HI(0),
                (1UL << 31) | ((ULONG)addr[5] << 8) | addr[4]);
    DWMAC_Write(hw, hw->gmac3 ? GMAC3_MAC_ADDR_LO(0) : DWMAC_MAC_ADDR_LO(0),
                ((ULONG)addr[3] << 24) | ((ULONG)addr[2] << 16) |
                ((ULONG)addr[1] << 8) | addr[0]);
}

/*
 * Firmware may have left the address it used in the filter registers;
 * all ones or all zeroes mean nobody ever programmed them.
 */
BOOL DWMAC_GetMACAddress(struct dwmac_hw *hw, UBYTE *addr)
{
    ULONG hi = DWMAC_Read(hw, hw->gmac3 ? GMAC3_MAC_ADDR_HI(0) : DWMAC_MAC_ADDR_HI(0));
    ULONG lo = DWMAC_Read(hw, hw->gmac3 ? GMAC3_MAC_ADDR_LO(0) : DWMAC_MAC_ADDR_LO(0));
    ULONG i, all0 = 0, all1 = 0xff;

    addr[0] = lo & 0xff;
    addr[1] = (lo >> 8) & 0xff;
    addr[2] = (lo >> 16) & 0xff;
    addr[3] = (lo >> 24) & 0xff;
    addr[4] = hi & 0xff;
    addr[5] = (hi >> 8) & 0xff;

    for (i = 0; i < ETH_ADDRESSSIZE; i++)
    {
        all0 |= addr[i];
        all1 &= addr[i];
    }

    return (all0 != 0) && (all1 != 0xff);
}

/*
 * Reset the PHY, advertise everything it can do, and set negotiation
 * going. Nobody waits here for the link - that takes seconds, and the
 * unit's process polls for the outcome.
 */
BOOL DWMAC_PHYInit(struct dwmac_hw *hw)
{
    ULONG phy = hw->phyAddr;
    ULONG spins = 100000;
    LONG bmcr, bmsr;
    UWORD advertised = ANAR_CSMA | ANAR_10HD | ANAR_10FD;
    BOOL ok;

    /* The P4's slowest divider is /124. Above this CSR frequency even
       that divider exceeds the Clause 22 limit. */
    if (hw->gmac3 && hw->csrClock > 2500000UL * 124)
        bug("[dwmac] WARNING: CSR clock %lu Hz exceeds 2.5 MHz MDC at /124\n",
            (unsigned long)hw->csrClock);

    if (!DWMAC_MDIOWrite(hw, phy, MII_BMCR, BMCR_RESET))
        return FALSE;

    do
    {
        bmcr = DWMAC_MDIORead(hw, phy, MII_BMCR);
        if (bmcr < 0)
            return FALSE;
        if (!spins--)
        {
            D(bug("[dwmac] phy stuck in reset\n");)
            return FALSE;
        }
    } while (bmcr & BMCR_RESET);

    if (hw->maxSpeed >= 100)
        advertised |= ANAR_100HD | ANAR_100FD;
    ok = DWMAC_MDIOWrite(hw, phy, MII_ANAR, advertised);
    if (!ok && hw->gmac3)
        return FALSE;

    bmsr = DWMAC_MDIORead(hw, phy, MII_BMSR);
    if (bmsr < 0 && hw->gmac3)
        return FALSE;
    if (bmsr >= 0 && (bmsr & BMSR_ESTATEN))
    {
        ok = DWMAC_MDIOWrite(hw, phy, MII_GBCR,
                             hw->maxSpeed == 1000 ? GBCR_1000FD | GBCR_1000HD : 0);
        if (!ok && hw->gmac3)
            return FALSE;
    }

    return DWMAC_MDIOWrite(hw, phy, MII_BMCR,
                           BMCR_ANENABLE | BMCR_ANRESTART);
}

/*
 * What did negotiation arrive at? The answer is the highest mode both
 * ends advertised. Returns the link state; speed and duplex are only
 * meaningful when it is up.
 */
BOOL DWMAC_PHYGetLink(struct dwmac_hw *hw, ULONG *mbps, BOOL *fullduplex)
{
    ULONG phy = hw->phyAddr;
    LONG bmsr, anar, anlpar, gbcr, gbsr;
    ULONG both;

    /* Link status latches low, so a stale down reading needs rereading */
    bmsr = DWMAC_MDIORead(hw, phy, MII_BMSR);
    if (bmsr >= 0 && !(bmsr & BMSR_LSTATUS))
        bmsr = DWMAC_MDIORead(hw, phy, MII_BMSR);

    if (bmsr < 0 || !(bmsr & BMSR_LSTATUS))
        return FALSE;
    /* The P4 RMII clock follows the negotiated speed; wait for its PHY. */
    if (hw->gmac3 && !(bmsr & BMSR_ANEGCOMPLETE))
        return FALSE;

    *mbps = 10;
    *fullduplex = FALSE;
    if (!(bmsr & BMSR_ANEGCOMPLETE))
        return TRUE;

    if (hw->maxSpeed == 1000 && (bmsr & BMSR_ESTATEN))
    {
        gbcr = DWMAC_MDIORead(hw, phy, MII_GBCR);
        gbsr = DWMAC_MDIORead(hw, phy, MII_GBSR);

        if (gbcr >= 0 && gbsr >= 0)
        {
            if ((gbcr & GBCR_1000FD) && (gbsr & GBSR_LP1000FD))
            {
                *mbps = 1000;
                *fullduplex = TRUE;
                return TRUE;
            }
            if ((gbcr & GBCR_1000HD) && (gbsr & GBSR_LP1000HD))
            {
                *mbps = 1000;
                return TRUE;
            }
        }
    }

    anar = DWMAC_MDIORead(hw, phy, MII_ANAR);
    anlpar = DWMAC_MDIORead(hw, phy, MII_ANLPAR);
    if (anar < 0 || anlpar < 0)
        return !hw->gmac3;

    both = anar & anlpar;

    if (both & ANAR_100FD)
    {
        *mbps = 100;
        *fullduplex = TRUE;
    }
    else if (both & ANAR_100HD)
    {
        *mbps = 100;
    }
    else if (both & ANAR_10FD)
    {
        *fullduplex = TRUE;
    }
    else if (hw->gmac3 && !(both & ANAR_10HD))
        return FALSE;

    return TRUE;
}
