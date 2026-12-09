/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    Desc: A transfer on a DesignWare SSI controller, master mode, 8-bit
          Motorola SPI frames, polled. The caller holds ctrl->lock.
*/

#include <aros/debug.h>
#include <aros/macros.h>

#include "dwspi_intern.h"

static inline ULONG ssi_rd(struct dwspi_ctrl *ctrl, ULONG reg)
{
    return AROS_LE2LONG(*(volatile ULONG *)(ctrl->base + reg));
}

static inline void ssi_wr(struct dwspi_ctrl *ctrl, ULONG reg, ULONG val)
{
    *(volatile ULONG *)(ctrl->base + reg) = AROS_LONG2LE(val);
}

/* The FIFO depth: TXFTLR only takes values below it */
void DWSPI_HWInit(struct dwspi_ctrl *ctrl)
{
    ULONG n;

    ssi_wr(ctrl, SSI_SSIENR, 0);
    ssi_wr(ctrl, SSI_IMR, 0);
    for (n = 1; n < 256; n++)
    {
        ssi_wr(ctrl, SSI_TXFTLR, n);
        if (ssi_rd(ctrl, SSI_TXFTLR) != n)
            break;
    }
    ssi_wr(ctrl, SSI_TXFTLR, 0);
    ctrl->fifo = n;
}

BOOL DWSPI_HWTransfer(struct dwspi_ctrl *ctrl, ULONG cs, ULONG mode, ULONG speed,
                      const UBYTE *tx, UBYTE *rx, ULONG len)
{
    ULONG div, txn = 0, rxn = 0, spins = 0;
    BOOL ok = TRUE, started = FALSE;

    /* The controller's own select drops whenever the TX FIFO runs dry, as a
       task switch can make it; only a transfer that fits is safe */
    if (!ctrl->setcs && len > ctrl->fifo)
        return FALSE;

    /* SCLK = ssi_clk / BAUDR, BAUDR even; rounding up never runs faster than asked */
    if (!speed)
        speed = DWSPI_DEFAULT_HZ;
    div = (ctrl->inputClock + speed - 1) / speed;
    div = (div + 1) & ~1;
    if (div < 2)
        div = 2;
    if (div > 65534)
        div = 65534;

    /* Mode, speed and the select can only change while disabled */
    ssi_wr(ctrl, SSI_SSIENR, 0);
    ssi_wr(ctrl, SSI_CTRLR0, SSI_CTRLR0_DFS_8 |
           ((mode & 1) ? SSI_CTRLR0_SCPH : 0) | ((mode & 2) ? SSI_CTRLR0_SCPOL : 0));
    ssi_wr(ctrl, SSI_BAUDR, div);
    /* No select yet, so filling the FIFO does not start the transfer */
    ssi_wr(ctrl, SSI_SER, 0);
    ssi_wr(ctrl, SSI_SSIENR, 1);

    if (ctrl->setcs)
        ctrl->setcs(ctrl, cs, TRUE);

    while (ok && rxn < len)
    {
        BOOL progress = FALSE;

        while (txn < len && txn - rxn < ctrl->fifo && (ssi_rd(ctrl, SSI_SR) & SSI_SR_TFNF))
        {
            ssi_wr(ctrl, SSI_DR, tx ? tx[txn] : 0);
            txn++;
            progress = TRUE;
        }
        /* A select bit starts it, even when a GPIO does the selecting */
        if (!started)
        {
            ssi_wr(ctrl, SSI_SER, 1 << (ctrl->setcs ? 0 : cs));
            started = TRUE;
        }
        while (rxn < txn && (ssi_rd(ctrl, SSI_SR) & SSI_SR_RFNE))
        {
            UBYTE v = ssi_rd(ctrl, SSI_DR);

            if (rx)
                rx[rxn] = v;
            rxn++;
            progress = TRUE;
        }
        if (progress)
            spins = 0;
        else if (++spins >= DWSPI_SPIN_LIMIT)
            ok = FALSE;
    }
    for (spins = 0; ok && (ssi_rd(ctrl, SSI_SR) & SSI_SR_BUSY); )
        if (++spins >= DWSPI_SPIN_LIMIT)
            ok = FALSE;

    if (ctrl->setcs)
        ctrl->setcs(ctrl, cs, FALSE);
    ssi_wr(ctrl, SSI_SSIENR, 0);

    D(if (!ok) bug("[DWSPI] %s: transfer stalled at %u/%u\n", ctrl->name, rxn, len));
    return ok;
}
