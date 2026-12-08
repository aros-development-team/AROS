/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    Desc: Private hardware operations for the dwmac unit.
*/

#ifndef DWMAC_UNIT_HW_H
#define DWMAC_UNIT_HW_H

#include "dwmac.h"

#define DWMAC_IRQ_RX                    (1UL << 0)
#define DWMAC_IRQ_RX_OVERRUN            (1UL << 1)
#define DWMAC_IRQ_TX                    (1UL << 2)
#define DWMAC_IRQ_FATAL                 (1UL << 3)

struct DWMACUnitOps
{
    void (*probe)(struct DWMACUnit *unit);
    void (*init_rings)(struct DWMACUnit *unit);
    void (*rx_process)(struct DWMACUnit *unit);
    void (*tx_submit)(struct DWMACUnit *unit, ULONG slot,
                      UBYTE *buffer, ULONG length);
    void (*tx_kick)(struct DWMACUnit *unit, ULONG next);
    BOOL (*tx_complete)(struct DWMACUnit *unit, ULONG slot, BOOL *error);
    ULONG (*interrupt)(struct DWMACUnit *unit);
    ULONG (*limit_mtu)(struct DWMACUnit *unit, ULONG mtu);
    void (*set_filter)(struct DWMACUnit *unit, BOOL promiscuous);
    void (*set_speed)(struct DWMACUnit *unit, ULONG mbps, BOOL fullduplex);
    void (*start)(struct DWMACUnit *unit);
    void (*stop)(struct DWMACUnit *unit);
};

extern const struct DWMACUnitOps DWMAC_GMAC45_Ops;

/* Shared SANA packet dispatch called directly by the RX loop. */
void DWMAC_RXPacket(struct DWMACBase *base, struct DWMACUnit *unit,
                    struct eth_frame *frame, ULONG length);

#endif /* DWMAC_UNIT_HW_H */
