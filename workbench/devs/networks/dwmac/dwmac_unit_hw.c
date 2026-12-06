/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    Desc: GMAC4/5 DMA and MAC operations for the dwmac unit.
*/

#include <aros/debug.h>

#include <proto/exec.h>
#include "dwmac_unit_hw.h"

/*
 * Cache maintenance for the non-coherent engine (see dwmac.h). The exec
 * calls are the platform's: Zicbom clean/flush on the Titan, fences where
 * the caches are coherent anyway.
 *   DWMAC_TO_DEVICE: the CPU wrote it, push it out (clean).
 *   DWMAC_FROM_DEVICE: the engine wrote it, drop the CPU's copy (flush of
 *   a line the CPU never dirtied = invalidate; descriptors are cleaned
 *   right after every CPU write, so theirs are never dirty here).
 */
static inline void DWMAC_TO_DEVICE(APTR addr, ULONG len)
{
    ULONG l = len;

    CachePreDMA(addr, &l, DMA_ReadFromRAM);
}
static inline void DWMAC_FROM_DEVICE(APTR addr, ULONG len)
{
    ULONG l = len;

    CachePostDMA(addr, &l, 0);
}

static void dwmac45_init_rings(struct DWMACUnit *unit)
{
    struct dwmac_hw *hw = unit->dwu_HW;
    ULONG i;

    for (i = 0; i < DWMAC_TXDESC; i++)
    {
        volatile struct dwmac_desc *d = DWMAC_TXD(unit, i);

        d->des0 = 0;
        d->des1 = 0;
        d->des2 = 0;
        d->des3 = 0;
    }

    for (i = 0; i < DWMAC_RXDESC; i++)
    {
        volatile struct dwmac_desc *d = DWMAC_RXD(unit, i);
        IPTR buf = (IPTR)(unit->dwu_RXBuf + i * unit->dwu_BufSize);

        d->des0 = (ULONG)buf;
        d->des1 = (ULONG)((UQUAD)buf >> 32);
        d->des2 = 0;
        d->des3 = DWMAC_RDES3_OWN | DWMAC_RDES3_IOC | DWMAC_RDES3_BUF1V;
    }

    unit->dwu_TXHead = 0;
    unit->dwu_TXTail = 0;
    unit->dwu_RXCurrent = 0;

    DWMAC_TO_DEVICE(unit->dwu_TXDesc,
                    (DWMAC_TXDESC + DWMAC_RXDESC) * DWMAC_DESC_STRIDE);

    /* The engine steps DWMAC_DESC_STRIDE between descriptors too */
    DWMAC_Write(hw, DWMAC_DMA_CH0_CONTROL,
                unit->dwu_DSL << DWMAC_DMA_CH0_DSL_SHIFT);
    DWMAC_Write(hw, DWMAC_DMA_CH0_TX_CONTROL,
                (8 << DWMAC_DMA_TX_PBL_SHIFT) | DWMAC_DMA_TX_OSF);
    DWMAC_Write(hw, DWMAC_DMA_CH0_RX_CONTROL,
                (8 << DWMAC_DMA_RX_PBL_SHIFT) |
                (unit->dwu_BufSize << DWMAC_DMA_RX_RBSZ_SHIFT));

    DWMAC_Write(hw, DWMAC_DMA_CH0_TXDESC_HI,
                (ULONG)((UQUAD)(IPTR)unit->dwu_TXDesc >> 32));
    DWMAC_Write(hw, DWMAC_DMA_CH0_TXDESC_LO, (ULONG)(IPTR)unit->dwu_TXDesc);
    DWMAC_Write(hw, DWMAC_DMA_CH0_RXDESC_HI,
                (ULONG)((UQUAD)(IPTR)unit->dwu_RXDesc >> 32));
    DWMAC_Write(hw, DWMAC_DMA_CH0_RXDESC_LO, (ULONG)(IPTR)unit->dwu_RXDesc);

    DWMAC_Write(hw, DWMAC_DMA_CH0_TXDESC_RINGLEN, DWMAC_TXDESC - 1);
    DWMAC_Write(hw, DWMAC_DMA_CH0_RXDESC_RINGLEN, DWMAC_RXDESC - 1);

    DWMAC_Write(hw, DWMAC_DMA_CH0_TXDESC_TAIL,
                (ULONG)(IPTR)DWMAC_TXD(unit, 0));
    DWMAC_Write(hw, DWMAC_DMA_CH0_RXDESC_TAIL,
                (ULONG)(IPTR)DWMAC_RXD(unit, DWMAC_RXDESC - 1));
}

/*
 * The descriptor skip length is counted in bus words, and the bus width
 * is not in a register this driver knows. Probe: with a wrong DSL the
 * engine fetches the wrong 16 bytes as its first receive descriptor -
 * zeros, OWN clear - and raises RBU at once; with the right one it owns
 * all DWMAC_RXDESC descriptors and stays quiet. Tried from the widest
 * bus down, before the unit is ever online.
 */
static void dwmac45_probe(struct DWMACUnit *unit)
{
    struct dwmac_hw *hw = unit->dwu_HW;
    static const ULONG try[] = { 3, 6 };    /* 128-bit, 64-bit buses */
    ULONG i;

    for (i = 0; i < sizeof(try) / sizeof(try[0]); i++)
    {
        ULONG spins;
        BOOL rbu = FALSE;

        unit->dwu_DSL = try[i];
        dwmac45_init_rings(unit);
        DWMAC_Write(hw, DWMAC_DMA_CH0_STATUS, 0xffffffff);
        DWMAC_Write(hw, DWMAC_DMA_CH0_RX_CONTROL,
                    DWMAC_Read(hw, DWMAC_DMA_CH0_RX_CONTROL) | DWMAC_DMA_RX_SR);
        DWMAC_Write(hw, DWMAC_DMA_CH0_RXDESC_TAIL,
                    (ULONG)(IPTR)DWMAC_RXD(unit, DWMAC_RXDESC - 1));
        /* a few ms: the first descriptor fetch is immediate */
        for (spins = 0; spins < 200000 && !rbu; spins++)
            if (DWMAC_Read(hw, DWMAC_DMA_CH0_STATUS) & DWMAC_DMA_STAT_RBU)
                rbu = TRUE;
        DWMAC_Write(hw, DWMAC_DMA_CH0_RX_CONTROL,
                    DWMAC_Read(hw, DWMAC_DMA_CH0_RX_CONTROL) & ~DWMAC_DMA_RX_SR);
        DWMAC_Write(hw, DWMAC_DMA_CH0_STATUS, 0xffffffff);
        if (!rbu)
        {
            bug("[dwmac] descriptor skip %lu (%lu-bit bus): one descriptor per %u-byte line\n",
                (unsigned long)try[i],
                (unsigned long)((DWMAC_DESC_STRIDE - sizeof(struct dwmac_desc)) / try[i] * 8),
                DWMAC_DESC_STRIDE);
            return;
        }
    }
    bug("[dwmac] WARNING: no descriptor skip length accepted (RBU on every try) - keeping %lu\n",
        (unsigned long)try[0]);
    unit->dwu_DSL = try[0];
}

static void dwmac45_rx_process(struct DWMACUnit *unit)
{
    struct DWMACBase *base = unit->dwu_Base;
    struct dwmac_hw *hw = unit->dwu_HW;

    for (;;)
    {
        ULONG slot = unit->dwu_RXCurrent;
        volatile struct dwmac_desc *desc = DWMAC_RXD(unit, slot);
        UBYTE *buf = unit->dwu_RXBuf + slot * unit->dwu_BufSize;
        ULONG des3;

        /* The engine may have written the descriptor back: fresh read */
        DWMAC_FROM_DEVICE((APTR)desc, sizeof(*desc));
        des3 = desc->des3;

        if (des3 & DWMAC_RDES3_OWN)
            break;

        /* and the frame it put in the buffer */
        DWMAC_FROM_DEVICE(buf, unit->dwu_BufSize);

        if ((des3 & (DWMAC_RDES3_FD | DWMAC_RDES3_LD)) ==
            (DWMAC_RDES3_FD | DWMAC_RDES3_LD) && !(des3 & DWMAC_RDES3_ES))
        {
            ULONG length = des3 & DWMAC_RDES3_LEN_MASK;

            if (length > unit->dwu_BufSize)
                length = unit->dwu_BufSize;

            if (length >= ETH_HEADERSIZE)
                DWMAC_RXPacket(base, unit, (struct eth_frame *)buf, length);
        }
        else
            unit->dwu_Stats.BadData++;

        desc->des0 = (ULONG)(IPTR)buf;
        desc->des1 = (ULONG)((UQUAD)(IPTR)buf >> 32);
        desc->des2 = 0;
        desc->des3 = DWMAC_RDES3_OWN | DWMAC_RDES3_IOC | DWMAC_RDES3_BUF1V;
        DWMAC_TO_DEVICE((APTR)desc, sizeof(*desc));

        /*
         * The tail is the freshest refilled slot; the engine stops just
         * short of it, so the ring can never be overrun.
         */
        DWMAC_Write(hw, DWMAC_DMA_CH0_RXDESC_TAIL, (ULONG)(IPTR)desc);

        unit->dwu_RXCurrent = (slot + 1) % DWMAC_RXDESC;
    }
}

static void dwmac45_tx_submit(struct DWMACUnit *unit, ULONG slot,
                              UBYTE *buffer, ULONG length)
{
    volatile struct dwmac_desc *desc = DWMAC_TXD(unit, slot);

    DWMAC_TO_DEVICE(buffer, length);
    desc->des0 = (ULONG)(IPTR)buffer;
    desc->des1 = (ULONG)((UQUAD)(IPTR)buffer >> 32);
    desc->des2 = DWMAC_TDES2_IOC | (length & DWMAC_TDES2_B1L_MASK);
    desc->des3 = DWMAC_TDES3_OWN | DWMAC_TDES3_FD | DWMAC_TDES3_LD |
                 (length & DWMAC_TDES3_LEN_MASK);
    DWMAC_TO_DEVICE((APTR)desc, sizeof(*desc));
}

static void dwmac45_tx_kick(struct DWMACUnit *unit, ULONG next)
{
    DWMAC_Write(unit->dwu_HW, DWMAC_DMA_CH0_TXDESC_TAIL,
                (ULONG)(IPTR)DWMAC_TXD(unit, next));
}

static BOOL dwmac45_tx_complete(struct DWMACUnit *unit, ULONG slot,
                                BOOL *error)
{
    volatile struct dwmac_desc *desc = DWMAC_TXD(unit, slot);
    ULONG status;

    DWMAC_FROM_DEVICE((APTR)desc, sizeof(*desc));
    status = desc->des3;
    if (status & DWMAC_TDES3_OWN)
        return FALSE;

    *error = (status & DWMAC_TDES3_ES) != 0;
    return TRUE;
}

static ULONG dwmac45_interrupt(struct DWMACUnit *unit)
{
    struct dwmac_hw *hw = unit->dwu_HW;
    ULONG status = DWMAC_Read(hw, DWMAC_DMA_CH0_STATUS);
    ULONG events = 0;

    if ((status & (DWMAC_DMA_STAT_NIS | DWMAC_DMA_STAT_AIS)) == 0)
        return 0;

    /* Every Gen4/5 status bit, including both summaries, is W1C. */
    DWMAC_Write(hw, DWMAC_DMA_CH0_STATUS, status);
    if (status & (DWMAC_DMA_STAT_RI | DWMAC_DMA_STAT_RBU))
        events |= DWMAC_IRQ_RX;
    if (status & DWMAC_DMA_STAT_RBU)
        events |= DWMAC_IRQ_RX_OVERRUN;
    if (status & (DWMAC_DMA_STAT_TI | DWMAC_DMA_STAT_TBU |
                  DWMAC_DMA_STAT_TPS))
        events |= DWMAC_IRQ_TX;
    if (status & DWMAC_DMA_STAT_FBE)
        events |= DWMAC_IRQ_FATAL;

    return events;
}

/* In store-and-forward mode, a whole frame must fit in both FIFOs. */
static ULONG dwmac45_limit_mtu(struct DWMACUnit *unit, ULONG mtu)
{
    ULONG feat1 = DWMAC_Read(unit->dwu_HW, DWMAC_MAC_HW_FEATURE1);
    ULONG txf = 128UL << DWMAC_HWFEAT1_TXFIFO(feat1);
    ULONG rxf = 128UL << DWMAC_HWFEAT1_RXFIFO(feat1);
    ULONG fifo = (txf < rxf) ? txf : rxf;

    if (mtu + ETH_HEADERSIZE + ETH_CRCSIZE > fifo)
    {
        ULONG cap = (fifo > ETH_HEADERSIZE + ETH_CRCSIZE)
                  ? fifo - ETH_HEADERSIZE - ETH_CRCSIZE : ETH_MTU;
        if (cap < ETH_MTU)
            cap = ETH_MTU;
        if (mtu > cap)
        {
            D(bug("[dwmac] MTU %lu exceeds FIFO capacity %lu - clamping to %lu\n",
                  (unsigned long)mtu, (unsigned long)fifo,
                  (unsigned long)cap);)
            mtu = cap;
        }
    }
    return mtu;
}

static void dwmac45_set_filter(struct DWMACUnit *unit, BOOL promiscuous)
{
    ULONG filter = DWMAC_FILTER_PM;

    if (promiscuous)
        filter |= DWMAC_FILTER_PR;
    DWMAC_Write(unit->dwu_HW, DWMAC_MAC_PKT_FILTER, filter);
}

static void dwmac45_set_speed(struct DWMACUnit *unit, ULONG mbps,
                              BOOL fullduplex)
{
    struct dwmac_hw *hw = unit->dwu_HW;
    ULONG cfg = DWMAC_Read(hw, DWMAC_MAC_CONFIG);

    cfg &= ~(DWMAC_CONFIG_PS | DWMAC_CONFIG_FES | DWMAC_CONFIG_DM);
    if (mbps != 1000)
    {
        cfg |= DWMAC_CONFIG_PS;
        if (mbps == 100)
            cfg |= DWMAC_CONFIG_FES;
    }
    if (fullduplex)
        cfg |= DWMAC_CONFIG_DM;
    DWMAC_Write(hw, DWMAC_MAC_CONFIG, cfg);
}

static void dwmac45_start(struct DWMACUnit *unit)
{
    struct dwmac_hw *hw = unit->dwu_HW;
    ULONG cfg = DWMAC_Read(hw, DWMAC_MAC_CONFIG) | DWMAC_CONFIG_ACS |
                DWMAC_CONFIG_CST | DWMAC_CONFIG_TE | DWMAC_CONFIG_RE;

    /* JE raises the frame limit to 9018 bytes; JD/WD disable the
     * transmit jabber and receive watchdog timers for jumbo frames. */
    if (unit->dwu_MTU > ETH_MTU)
        cfg |= DWMAC_CONFIG_JE | DWMAC_CONFIG_JD | DWMAC_CONFIG_WD;
    else
        cfg &= ~(DWMAC_CONFIG_JE | DWMAC_CONFIG_JD | DWMAC_CONFIG_WD);
    DWMAC_Write(hw, DWMAC_MAC_CONFIG, cfg);

    DWMAC_Write(hw, DWMAC_DMA_CH0_INT_ENABLE,
                DWMAC_DMA_INT_NIE | DWMAC_DMA_INT_AIE | DWMAC_DMA_INT_RIE |
                DWMAC_DMA_INT_TIE | DWMAC_DMA_INT_RBUE | DWMAC_DMA_INT_FBEE);
    DWMAC_Write(hw, DWMAC_DMA_CH0_TX_CONTROL,
                DWMAC_Read(hw, DWMAC_DMA_CH0_TX_CONTROL) | DWMAC_DMA_TX_ST);
    DWMAC_Write(hw, DWMAC_DMA_CH0_RX_CONTROL,
                DWMAC_Read(hw, DWMAC_DMA_CH0_RX_CONTROL) | DWMAC_DMA_RX_SR);
    DWMAC_Write(hw, DWMAC_DMA_CH0_RXDESC_TAIL,
                (ULONG)(IPTR)DWMAC_RXD(unit, DWMAC_RXDESC - 1));
}

static void dwmac45_stop(struct DWMACUnit *unit)
{
    struct dwmac_hw *hw = unit->dwu_HW;

    DWMAC_Write(hw, DWMAC_DMA_CH0_INT_ENABLE, 0);
    DWMAC_Write(hw, DWMAC_DMA_CH0_TX_CONTROL,
                DWMAC_Read(hw, DWMAC_DMA_CH0_TX_CONTROL) &
                ~DWMAC_DMA_TX_ST);
    DWMAC_Write(hw, DWMAC_DMA_CH0_RX_CONTROL,
                DWMAC_Read(hw, DWMAC_DMA_CH0_RX_CONTROL) &
                ~DWMAC_DMA_RX_SR);
    DWMAC_Write(hw, DWMAC_MAC_CONFIG,
                DWMAC_Read(hw, DWMAC_MAC_CONFIG) &
                ~(DWMAC_CONFIG_TE | DWMAC_CONFIG_RE));
}

const struct DWMACUnitOps DWMAC_GMAC45_Ops =
{
    .probe = dwmac45_probe,
    .init_rings = dwmac45_init_rings,
    .rx_process = dwmac45_rx_process,
    .tx_submit = dwmac45_tx_submit,
    .tx_kick = dwmac45_tx_kick,
    .tx_complete = dwmac45_tx_complete,
    .interrupt = dwmac45_interrupt,
    .limit_mtu = dwmac45_limit_mtu,
    .set_filter = dwmac45_set_filter,
    .set_speed = dwmac45_set_speed,
    .start = dwmac45_start,
    .stop = dwmac45_stop
};
