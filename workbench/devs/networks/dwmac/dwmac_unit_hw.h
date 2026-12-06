/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    Desc: Private generation-specific DMA interface for the dwmac unit.
*/

#ifndef DWMAC_UNIT_HW_H
#define DWMAC_UNIT_HW_H

#include "dwmac.h"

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

#define DWMAC_IRQ_RX                    (1UL << 0)
#define DWMAC_IRQ_RX_OVERRUN            (1UL << 1)
#define DWMAC_IRQ_TX                    (1UL << 2)
#define DWMAC_IRQ_FATAL                 (1UL << 3)

struct DWMACUnitOps
{
    ULONG tx_count;
    ULONG rx_count;
    ULONG desc_stride;
    ULONG dma_memf;
    ULONG max_mtu;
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
    BOOL (*stop)(struct DWMACUnit *unit);
};

extern const struct DWMACUnitOps DWMAC_GMAC3_Ops;
extern const struct DWMACUnitOps DWMAC_GMAC45_Ops;

/* Mask IRQs under the DMA gate before the GMAC3 stop runs in task context. */
void DWMAC_GMAC3MaskInterrupts(struct DWMACUnit *unit);

/* Shared SANA packet dispatch called directly by each typed RX backend. */
void DWMAC_RXPacket(struct DWMACBase *base, struct DWMACUnit *unit,
                    struct eth_frame *frame, ULONG length);

#endif /* DWMAC_UNIT_HW_H */
