/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.
    Author: Fabian Schmieder (@metaneutrons)

    Raspberry Pi 5 RP1 Southbridge definitions
*/

#ifndef RP1_H
#define RP1_H

#include <exec/types.h>
#include <exec/libraries.h>
#include <oop/oop.h>

#define RP1_PCIE_VENDOR_ID      0x1DE4
#define RP1_PCIE_DEVICE_ID      0x0001
#define RP1_BAR1_SIZE           0x400000  /* 4MB peripheral space */

#define RP1_UART0_OFFSET        0x030000
#define RP1_UART1_OFFSET        0x034000
#define RP1_SPI0_OFFSET         0x050000
#define RP1_I2C0_OFFSET         0x070000
#define RP1_I2C1_OFFSET         0x074000
#define RP1_I2C2_OFFSET         0x078000
#define RP1_GPIO_OFFSET         0x0D0000
#define RP1_USB0_OFFSET         0x200000
#define RP1_USB1_OFFSET         0x300000
/* Per-controller wrapper config (datasheet 5.1) */
#define RP1_USB0_CFG_OFFSET     0x160000
#define RP1_USB1_CFG_OFFSET     0x164000
#define RP1_ETH_OFFSET          0x100000

/* RP1 interrupt-to-message block in BAR1; REG_SET is an atomic set alias.
   Datasheet 6.2, register layout from edk2-platforms Rp1BusDxe. */
#define RP1_PCIE_BASE           0x00108000
#define RP1_PCIE_REG_SET        (RP1_PCIE_BASE + 0x800)
#define RP1_PCIE_MSIX_CFG(irq)  (0x008 + ((irq) * 4))
#define  RP1_MSIX_CFG_ENABLE    (1 << 0)
#define  RP1_MSIX_CFG_IACK      (1 << 2)    /* resend if still asserted */
#define  RP1_MSIX_CFG_IACK_EN   (1 << 3)    /* level source: wait for IACK */
#define RP1_INT_IO_BANK0        0

struct RP1Base {
    struct Library  rp1_Lib;
    BOOL            rp1_Present;
    IPTR            rp1_BAR1;       /* PCIe BAR1 base address */

    /* RP1 as pci.hidd sees it, and the root complex it hangs off - which
       is what translates DMA addresses for anything behind RP1. */
    OOP_Object     *rp1_PCIDevice;
    OOP_Object     *rp1_PCIDriver;

    /* GIC INTIDs of the xHCIs and the GEM, 0 if MSI is not up. */
    ULONG           rp1_USBIrq0;
    ULONG           rp1_USBIrq1;
    ULONG           rp1_EthIrq;

    /* Pre-computed peripheral base addresses */
    IPTR            rp1_USB0;
    IPTR            rp1_USB1;
    IPTR            rp1_ETH;
    IPTR            rp1_GPIO;
    IPTR            rp1_I2C0;
    IPTR            rp1_I2C1;
    IPTR            rp1_UART0;

    ULONG           rp1_GPIOIrq0;   /* GIC INTID of IO_BANK0 (GPIO 0-27), 0 if no MSI */
};

#endif /* RP1_H */
