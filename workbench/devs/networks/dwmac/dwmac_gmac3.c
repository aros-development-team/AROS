/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    Desc: DMA and MAC operations for the DesignWare GMAC 3.70a.
*/

#include "dwmac_unit_hw.h"

static void gmac3_init_rings(struct DWMACUnit *unit)
{
    struct dwmac_hw *hw = unit->dwu_HW;
    ULONG i;

    for (i = 0; i < GMAC3_TXDESC; i++)
    {
        volatile struct gmac3_desc *desc = GMAC3_TXD(unit, i);

        desc->des0 = GMAC3_TDES0_TCH;
        desc->des1 = 0;
        desc->des2 = (ULONG)(IPTR)(unit->dwu_TXBuf + i * unit->dwu_BufSize);
        desc->des3 = (ULONG)(IPTR)GMAC3_TXD(unit,
                                            (i + 1) % GMAC3_TXDESC);
        desc->des4 = 0;
        desc->des5 = 0;
        desc->des6 = 0;
        desc->des7 = 0;
    }

    for (i = 0; i < GMAC3_RXDESC; i++)
    {
        volatile struct gmac3_desc *desc = GMAC3_RXD(unit, i);

        desc->des0 = GMAC3_RDES0_OWN;
        desc->des1 = GMAC3_RDES1_RCH |
                     (unit->dwu_BufSize & GMAC3_RDES1_B1L_MASK);
        desc->des2 = (ULONG)(IPTR)(unit->dwu_RXBuf + i * unit->dwu_BufSize);
        desc->des3 = (ULONG)(IPTR)GMAC3_RXD(unit,
                                            (i + 1) % GMAC3_RXDESC);
        desc->des4 = 0;
        desc->des5 = 0;
        desc->des6 = 0;
        desc->des7 = 0;
    }

    unit->dwu_TXHead = 0;
    unit->dwu_TXTail = 0;
    unit->dwu_RXCurrent = 0;

    DWMAC_TO_DEVICE(unit->dwu_TXDesc,
        (GMAC3_TXDESC + GMAC3_RXDESC) * GMAC3_DESC_STRIDE);
    DWMAC_TO_DEVICE(unit->dwu_RXBuf,
        GMAC3_RXDESC * unit->dwu_BufSize);

    DWMAC_Write(hw, GMAC3_DMA_TXDESC_LIST, (ULONG)(IPTR)unit->dwu_TXDesc);
    DWMAC_Write(hw, GMAC3_DMA_RXDESC_LIST, (ULONG)(IPTR)unit->dwu_RXDesc);
}

static inline BOOL gmac3_rx_fetch(struct DWMACUnit *unit, ULONG slot,
                                  ULONG *length, BOOL *bad)
{
    volatile struct gmac3_desc *desc = GMAC3_RXD(unit, slot);
    UBYTE *buffer = unit->dwu_RXBuf + slot * unit->dwu_BufSize;
    ULONG status;

    /* The P4 cache API invalidates full lines; each descriptor owns one slot. */
    DWMAC_FROM_DEVICE((APTR)desc, GMAC3_DESC_STRIDE);
    status = desc->des0;
    if (status & GMAC3_RDES0_OWN)
        return FALSE;

    DWMAC_FROM_DEVICE(buffer, unit->dwu_BufSize);
    *length = 0;
    *bad = FALSE;
    if ((status & (GMAC3_RDES0_FS | GMAC3_RDES0_LS)) ==
        (GMAC3_RDES0_FS | GMAC3_RDES0_LS) &&
        !(status & GMAC3_RDES0_ES))
    {
        /* Gen3 includes the FCS in the frame-length field. */
        ULONG frame_length = (status >> GMAC3_RDES0_FL_SHIFT) &
                             GMAC3_RDES0_FL_MASK;
        /* Validate the on-wire length, including FCS, against the DMA slot. */
        if (frame_length < ETH_HEADERSIZE + ETH_CRCSIZE ||
            frame_length > unit->dwu_BufSize)
            *bad = TRUE;
        else
            *length = frame_length - ETH_CRCSIZE;
    }
    else
        *bad = TRUE;

    return TRUE;
}

static inline void gmac3_rx_rearm(struct DWMACUnit *unit, ULONG slot)
{
    volatile struct gmac3_desc *desc = GMAC3_RXD(unit, slot);

    desc->des1 = GMAC3_RDES1_RCH |
                 (unit->dwu_BufSize & GMAC3_RDES1_B1L_MASK);
    desc->des0 = GMAC3_RDES0_OWN;
    DWMAC_TO_DEVICE((APTR)desc, sizeof(*desc));

    /* A suspended receiver notices the refilled chained descriptor here. */
    DWMAC_Write(unit->dwu_HW, GMAC3_DMA_RX_POLL, 0);
}

static void gmac3_rx_process(struct DWMACUnit *unit)
{
    for (;;)
    {
        ULONG slot = unit->dwu_RXCurrent;
        UBYTE *buffer = unit->dwu_RXBuf + slot * unit->dwu_BufSize;
        ULONG length;
        BOOL bad;

        if (!gmac3_rx_fetch(unit, slot, &length, &bad))
            break;
        if (length != 0)
            DWMAC_RXPacket(unit->dwu_Base, unit,
                           (struct eth_frame *)buffer, length);
        else if (bad)
            unit->dwu_Stats.BadData++;

        gmac3_rx_rearm(unit, slot);
        unit->dwu_RXCurrent = (slot + 1) % GMAC3_RXDESC;
    }
}

static void gmac3_tx_submit(struct DWMACUnit *unit, ULONG slot,
                            UBYTE *buffer, ULONG length)
{
    volatile struct gmac3_desc *desc = GMAC3_TXD(unit, slot);

    DWMAC_TO_DEVICE(buffer, length);
    desc->des1 = length & GMAC3_TDES1_B1L_MASK;
    desc->des2 = (ULONG)(IPTR)buffer;
    desc->des0 = GMAC3_TDES0_OWN | GMAC3_TDES0_IC |
                 GMAC3_TDES0_LS | GMAC3_TDES0_FS | GMAC3_TDES0_TCH;
    DWMAC_TO_DEVICE((APTR)desc, sizeof(*desc));
}

static void gmac3_tx_kick(struct DWMACUnit *unit, ULONG next)
{
    (void)next;
    /* The chained engine resumes when the transmit poll register is written. */
    DWMAC_Write(unit->dwu_HW, GMAC3_DMA_TX_POLL, 0);
}

static BOOL gmac3_tx_complete(struct DWMACUnit *unit, ULONG slot, BOOL *error)
{
    volatile struct gmac3_desc *desc = GMAC3_TXD(unit, slot);
    ULONG status;

    DWMAC_FROM_DEVICE((APTR)desc, GMAC3_DESC_STRIDE);
    status = desc->des0;
    if (status & GMAC3_TDES0_OWN)
        return FALSE;

    *error = (status & GMAC3_TDES0_ES) != 0;
    return TRUE;
}

static ULONG gmac3_interrupt(struct DWMACUnit *unit)
{
    struct dwmac_hw *hw = unit->dwu_HW;
    ULONG status = DWMAC_Read(hw, GMAC3_DMA_STATUS);
    ULONG events = 0;

    if ((status & GMAC3_DMA_STAT_CAUSES) == 0)
        return 0;

    DWMAC_Write(hw, GMAC3_DMA_STATUS,
                (status & GMAC3_DMA_STAT_CAUSES) |
                GMAC3_DMA_STAT_NIS | GMAC3_DMA_STAT_AIS);

    if (status & (GMAC3_DMA_STAT_RI | GMAC3_DMA_STAT_RBU))
        events |= DWMAC_IRQ_RX;
    if (status & GMAC3_DMA_STAT_RBU)
        events |= DWMAC_IRQ_RX_OVERRUN;
    if (status & (GMAC3_DMA_STAT_TI | GMAC3_DMA_STAT_TBU |
                  GMAC3_DMA_STAT_TPS))
        events |= DWMAC_IRQ_TX;
    if (status & GMAC3_DMA_STAT_FBE)
        events |= DWMAC_IRQ_FATAL;

    return events;
}

static void gmac3_set_filter(struct DWMACUnit *unit, BOOL promiscuous)
{
    ULONG filter = GMAC3_FILTER_PM;

    if (promiscuous)
        filter |= GMAC3_FILTER_PR;
    DWMAC_Write(unit->dwu_HW, GMAC3_MAC_PKT_FILTER, filter);
}

static void gmac3_set_speed(struct DWMACUnit *unit, ULONG mbps,
                            BOOL fullduplex)
{
    struct dwmac_hw *hw = unit->dwu_HW;
    ULONG cfg = DWMAC_Read(hw, GMAC3_MAC_CONFIG);

    cfg &= ~(GMAC3_CONFIG_PS | GMAC3_CONFIG_FES | GMAC3_CONFIG_DM);
    if (mbps != 1000)
    {
        cfg |= GMAC3_CONFIG_PS;
        if (mbps == 100)
            cfg |= GMAC3_CONFIG_FES;
    }
    if (fullduplex)
        cfg |= GMAC3_CONFIG_DM;

    DWMAC_Write(hw, GMAC3_MAC_CONFIG, cfg);
}

static void gmac3_start(struct DWMACUnit *unit)
{
    struct dwmac_hw *hw = unit->dwu_HW;
    ULONG cfg = DWMAC_Read(hw, GMAC3_MAC_CONFIG) |
                GMAC3_CONFIG_TE | GMAC3_CONFIG_RE;

    /* Gen3 leaves FCS in received frames and has no jumbo mode. */
    cfg &= ~(GMAC3_CONFIG_ACS | GMAC3_CONFIG_CST | GMAC3_CONFIG_JE |
             GMAC3_CONFIG_JD | GMAC3_CONFIG_WD);
    DWMAC_Write(hw, GMAC3_MAC_CONFIG, cfg);

    DWMAC_Write(hw, GMAC3_DMA_STATUS, 0xffffffff);
    DWMAC_Write(hw, GMAC3_DMA_INT_ENABLE,
                GMAC3_DMA_INT_NIE | GMAC3_DMA_INT_AIE |
                GMAC3_DMA_INT_RIE | GMAC3_DMA_INT_TIE |
                GMAC3_DMA_INT_RUE | GMAC3_DMA_INT_FBEE);
    DWMAC_Write(hw, GMAC3_DMA_OPMODE,
                DWMAC_Read(hw, GMAC3_DMA_OPMODE) |
                GMAC3_DMA_OP_ST | GMAC3_DMA_OP_SR);
    DWMAC_Write(hw, GMAC3_DMA_RX_POLL, 0);
}

void DWMAC_GMAC3MaskInterrupts(struct DWMACUnit *unit)
{
    DWMAC_Write(unit->dwu_HW, GMAC3_DMA_INT_ENABLE, 0);
}

static BOOL gmac3_stop(struct DWMACUnit *unit)
{
    struct dwmac_hw *hw = unit->dwu_HW;
    ULONG spins;

    DWMAC_GMAC3MaskInterrupts(unit);
    DWMAC_Write(hw, GMAC3_DMA_OPMODE,
                DWMAC_Read(hw, GMAC3_DMA_OPMODE) &
                ~(GMAC3_DMA_OP_ST | GMAC3_DMA_OP_SR));
    DWMAC_Write(hw, GMAC3_MAC_CONFIG,
                DWMAC_Read(hw, GMAC3_MAC_CONFIG) &
                ~(GMAC3_CONFIG_TE | GMAC3_CONFIG_RE));

    /* Stop is asynchronous. DMA can still own the current frame. */
    for (spins = 0; spins < 100000; ++spins)
        if (!(DWMAC_Read(hw, GMAC3_DMA_STATUS) &
              (GMAC3_DMA_STAT_RS_MASK | GMAC3_DMA_STAT_TS_MASK)))
            return TRUE;

    /* Only a completed software reset also proves the bus master is idle. */
    return DWMAC_HWInit(hw);
}

const struct DWMACUnitOps DWMAC_GMAC3_Ops =
{
    .tx_count = GMAC3_TXDESC,
    .rx_count = GMAC3_RXDESC,
    .desc_stride = GMAC3_DESC_STRIDE,
    .dma_memf = GMAC3_DMA_MEMF,
    .max_mtu = GMAC3_MAX_MTU,
    .probe = NULL,
    .init_rings = gmac3_init_rings,
    .rx_process = gmac3_rx_process,
    .tx_submit = gmac3_tx_submit,
    .tx_kick = gmac3_tx_kick,
    .tx_complete = gmac3_tx_complete,
    .interrupt = gmac3_interrupt,
    .limit_mtu = NULL,
    .set_filter = gmac3_set_filter,
    .set_speed = gmac3_set_speed,
    .start = gmac3_start,
    .stop = gmac3_stop
};
