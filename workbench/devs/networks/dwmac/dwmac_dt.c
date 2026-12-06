/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    Desc: Finding a DesignWare MAC on a machine described by a device tree.

    Everything that knows how this platform describes its hardware lives
    here. A machine offering openfirmware.resource could answer the same
    questions through OF_FindProperty without the rest of the driver
    noticing.
*/

#include <aros/debug.h>

#include <proto/exec.h>
#include <proto/kernel.h>
#include <proto/utility.h>

#include <aros/kernel.h>
#include <utility/tagitem.h>

#include <fdt.h>

#include <string.h>

#include "dwmac.h"

/* The unversioned "snps,dwmac" cannot distinguish the register layouts. */
static const CONST_STRPTR dwmac_matches[] = {
    "snps,dwmac-5.10a",
    "snps,dwmac-5.00a",
    "snps,dwmac-4.20a",
    "snps,dwmac-4.10a",
    "snps,dwmac-4.00"
};

#define DWMAC_P4_GMAC_COMPATIBLE "espressif,esp32p4-gmac"
#define DWMAC_P4_GMAC_VERSION    "snps,dwmac-3.70a"
#define DWMAC_P4_CLIC_COMPATIBLE "espressif,esp32p4-clic"
/* Exclusive end of the last GMAC3 DMA register used at offset 0x101c. */
#define DWMAC_GMAC3_REG_SIZE_MIN   0x1020

static fdt_node_t dwmac_findphandle(ULONG phandle)
{
    fdt_node_t n;

    if (!phandle)
        return FDT_NONE;

    for (n = FDT_Root(); n != FDT_NONE; n = FDT_NextNode(n))
    {
        if (FDT_GetPropU32(n, "phandle", 0) == phandle ||
            FDT_GetPropU32(n, "linux,phandle", 0) == phandle)
            return n;
    }
    return FDT_NONE;
}

/*
 * The mdio divider is derived from the clock feeding the block's control
 * registers, so the right one is the clock named "stmmaceth" - the name
 * the binding uses for it whatever the SoC calls its clock nodes.
 */
static ULONG dwmac_csrclock(fdt_node_t node)
{
    const ULONG *clocks;
    CONST_STRPTR names;
    ULONG len = 0, nlen = 0, index = 0, i;

    names = FDT_GetProp(node, "clock-names", &nlen);
    if (names)
    {
        ULONG off = 0;

        for (i = 0; off < nlen; i++)
        {
            CONST_STRPTR nm = &names[off];

            if (nm[0] == 's' && nm[1] == 't' && nm[2] == 'm')
            {
                index = i;
                break;
            }
            while ((off < nlen) && names[off])
                off++;
            off++;
        }
    }

    clocks = FDT_GetProp(node, "clocks", &len);
    if (clocks && (len >= (index + 1) * 4))
    {
        fdt_node_t src = dwmac_findphandle(
                             (ULONG)FDT_ReadCells(&clocks[index], 1));

        if (src != FDT_NONE)
            return FDT_GetPropU32(src, "clock-frequency", 0);
    }

    return 0;
}

static BOOL dwmac_enabled(fdt_node_t node)
{
    CONST_STRPTR status = FDT_GetPropStr(node, "status");

    /* Absent means usable; anything but "ok"/"okay" means it is not. */
    if (!status)
        return TRUE;

    return !strcmp(status, "ok") || !strcmp(status, "okay");
}

static BOOL dwmac_phyaddr(fdt_node_t phy, ULONG *phyAddr)
{
    UQUAD addr, size;

    if (!FDT_GetReg(phy, 0, &addr, &size) || addr > 31)
        return FALSE;

    *phyAddr = (ULONG)addr;
    return TRUE;
}

/*
 * Honor an explicit phy-handle when present. P4 firmware can also identify
 * its PHY by having exactly one enabled MDIO child. Keep the older first-PHY
 * fallback for GMAC4/5, and use address zero when the tree has no usable PHY.
 */
static BOOL dwmac_phyaddress(fdt_node_t node, BOOL singleFallback,
                             ULONG *phyAddr)
{
    const ULONG *handle;
    ULONG len = 0, phandle = 0, found = 0, candidate = 0;
    fdt_node_t phy, mdio, selected = FDT_NONE;

    handle = FDT_GetProp(node, "phy-handle", &len);
    if (handle)
    {
        if (len != 4)
            return FALSE;

        phandle = (ULONG)FDT_ReadCells(handle, 1);
        selected = dwmac_findphandle(phandle);
        if (selected == FDT_NONE || !dwmac_enabled(selected))
            return FALSE;
    }

    for (mdio = FDT_FirstChild(node); mdio != FDT_NONE;
         mdio = FDT_NextSibling(mdio))
    {
        if (!FDT_IsCompatible(mdio, "snps,dwmac-mdio") ||
            !dwmac_enabled(mdio))
            continue;

        for (phy = FDT_FirstChild(mdio); phy != FDT_NONE;
             phy = FDT_NextSibling(phy))
        {
            if (!dwmac_enabled(phy))
                continue;

            if (selected != FDT_NONE)
            {
                if (phy == selected)
                    return dwmac_phyaddr(phy, phyAddr);
                continue;
            }

            /* GMAC4/5 retain their legacy skip-over-missing-reg fallback. */
            if (!singleFallback && !FDT_HasProp(phy, "reg"))
                continue;

            if (!dwmac_phyaddr(phy, &candidate))
            {
                if (singleFallback)
                    return FALSE;
                continue;
            }

            if (!singleFallback)
            {
                *phyAddr = candidate;
                return TRUE;
            }

            found++;
            if (found > 1)
                return FALSE;
        }
    }

    if (selected != FDT_NONE)
        return FALSE;

    *phyAddr = found ? candidate : 0;
    return TRUE;
}

static BOOL dwmac_p4_irq(fdt_node_t node, ULONG *irq)
{
    fdt_node_t root, parent;
    const ULONG *prop;
    ULONG len, phandle;

    /* P4's generated tree inherits its one-cell CLIC from the root. */
    root = FDT_Root();
    if (!FDT_IsCompatible(root, "espressif,esp32p4"))
        return FALSE;

    prop = FDT_GetProp(node, "interrupt-parent", &len);
    if (!prop)
        prop = FDT_GetProp(root, "interrupt-parent", &len);
    if (!prop || len != 4)
        return FALSE;

    phandle = (ULONG)FDT_ReadCells(prop, 1);
    parent = dwmac_findphandle(phandle);
    if (parent == FDT_NONE ||
        !dwmac_enabled(parent) ||
        !FDT_IsCompatible(parent, DWMAC_P4_CLIC_COMPATIBLE) ||
        FDT_GetPropU32(parent, "#interrupt-cells", 0) != 1)
        return FALSE;

    prop = FDT_GetProp(node, "interrupts", &len);
    if (!prop || len != 4)
        return FALSE;

    *irq = (ULONG)FDT_ReadCells(prop, 1);
    return TRUE;
}

static fdt_node_t dwmac_find_p4_gmac(void)
{
    fdt_node_t root, node;

    root = FDT_Root();
    if (!FDT_IsCompatible(root, "espressif,esp32p4"))
        return FDT_NONE;

    for (node = FDT_FirstChild(root); node != FDT_NONE;
         node = FDT_NextSibling(node))
    {
        if (dwmac_enabled(node) &&
            FDT_IsCompatible(node, DWMAC_P4_GMAC_COMPATIBLE) &&
            FDT_IsCompatible(node, DWMAC_P4_GMAC_VERSION))
            return node;
    }

    return FDT_NONE;
}

#undef UtilityBase

BOOL DWMAC_Discover(struct DWMACBase *base, struct dwmac_hw *hw)
{
    APTR KernelBase = base->dwm_KernelBase;
    struct Library *UtilityBase = base->dwm_UtilityBase;
    fdt_node_t node = FDT_NONE;
    UQUAD addr = 0, size = 0;
    const ULONG *prop;
    ULONG len = 0, i;
    APTR dtb, bootinfo;

    bootinfo = KrnGetBootInfo();
    dtb = (APTR)GetTagData(KRN_FlattenedDeviceTree, 0,
                           (struct TagItem *)bootinfo);
    if (!dtb || !FDT_Open(dtb))
    {
        D(bug("[dwmac] no device tree to search\n");)
        return FALSE;
    }

    for (i = 0; i < sizeof(dwmac_matches) / sizeof(dwmac_matches[0]); ++i)
    {
        node = FDT_NONE;
        do {
            node = FDT_FindCompatible(node, dwmac_matches[i]);
        } while (node != FDT_NONE && !dwmac_enabled(node));
        if (node != FDT_NONE)
            break;
    }
    if (node != FDT_NONE)
        hw->gmac3 = FALSE;
    else
    {
        node = dwmac_find_p4_gmac();
        if (node != FDT_NONE)
            hw->gmac3 = TRUE;
    }
    if (node == FDT_NONE)
    {
        D(bug("[dwmac] no enabled controller with a supported register map\n");)
        return FALSE;
    }
    if (!FDT_GetReg(node, 0, &addr, &size) || !addr || !size)
    {
        D(bug("[dwmac] %s has no registers\n", FDT_NodeName(node));)
        return FALSE;
    }

    if (hw->gmac3 &&
        (FDT_ParentAddressCells(node) != 1 ||
         addr > 0xffffffffULL || size < DWMAC_GMAC3_REG_SIZE_MIN ||
         size > 0xffffffffULL || size > 0x100000000ULL - addr))
    {
        D(bug("[dwmac] %s has an unsupported P4 register range\n",
              FDT_NodeName(node));)
        return FALSE;
    }

    if (hw->gmac3)
    {
        if (!dwmac_p4_irq(node, &hw->irq))
        {
            D(bug("[dwmac] %s has an unsupported P4 interrupt encoding\n",
                  FDT_NodeName(node));)
            return FALSE;
        }
    }
    else
    {
        /* First cell of "interrupts" is the source at the controller. */
        hw->irq = 0;
        prop = FDT_GetProp(node, "interrupts", &len);
        if (prop && len >= 4)
            hw->irq = (ULONG)FDT_ReadCells(&prop[0], 1);
    }

    hw->phys = (IPTR)addr;
    hw->size = (IPTR)size;

    if (!dwmac_phyaddress(node, hw->gmac3, &hw->phyAddr))
    {
        D(bug("[dwmac] %s has an ambiguous or invalid PHY description\n",
              FDT_NodeName(node));)
        return FALSE;
    }
    hw->csrClock = dwmac_csrclock(node);

    hw->maxSpeed = 1000;
    if (hw->gmac3)
    {
        CONST_STRPTR mode = FDT_GetPropStr(node, "phy-mode");
        hw->maxSpeed = FDT_GetPropU32(node, "max-speed", 1000);
        if (hw->maxSpeed != 10 && hw->maxSpeed != 100 && hw->maxSpeed != 1000)
            hw->maxSpeed = 1000;
        if (mode && !strcmp(mode, "rmii") && hw->maxSpeed > 100)
            hw->maxSpeed = 100;
        hw->rxFifo = FDT_GetPropU32(node, "rx-fifo-depth", 0);
        hw->txFifo = FDT_GetPropU32(node, "tx-fifo-depth", 0);
    }

    /* Firmware sometimes leaves the address it used in the tree */
    hw->haveMacAddr = FALSE;
    prop = FDT_GetProp(node, "local-mac-address", &len);
    if (prop && len == 6)
    {
        CopyMem((APTR)prop, hw->macAddr, 6);
        hw->haveMacAddr = TRUE;
    }

    /*
     * The boot page tables cover RAM and nothing else, so the register
     * block has to be mapped before it can be touched at all. It is
     * mapped where it already lives, so the two addresses are the same.
     */
    if (!KrnMapGlobal((APTR)hw->phys, (APTR)hw->phys, (ULONG)hw->size,
                      MAP_Readable | MAP_Writable))
    {
        D(bug("[dwmac] could not map %p+%p\n", (APTR)hw->phys,
              (APTR)hw->size);)
        return FALSE;
    }

    hw->base = hw->phys;

    D(bug("[dwmac] %s @ %p+%p (mapped %p), irq %u, phy %u, csr %uHz\n",
          FDT_NodeName(node), (APTR)hw->phys, (APTR)hw->size,
          (APTR)hw->base, hw->irq, hw->phyAddr, hw->csrClock);)

    return TRUE;
}
