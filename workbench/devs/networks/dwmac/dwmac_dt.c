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
 * The PHY hangs off an mdio child node; its "reg" is the address to
 * talk to it on. Absent that, address 0 is the usual place and probing
 * will find out soon enough.
 */
static ULONG dwmac_gmac45_phyaddress(fdt_node_t node)
{
    fdt_node_t n;
    ULONG depth = 0;

    for (n = FDT_NextNode(node); n != FDT_NONE; n = FDT_NextNode(n))
    {
        UQUAD addr = 0, size = 0;

        if (FDT_HasProp(n, "compatible") &&
            FDT_IsCompatible(n, "snps,dwmac-mdio"))
        {
            depth = 1;
            continue;
        }

        if (depth && FDT_HasProp(n, "reg") &&
            FDT_GetReg(n, 0, &addr, &size))
            return (ULONG)addr;

        if (depth)
            break;
    }

    return 0;
}

/* The P4 binding requires a local PHY or a single enabled fallback. */
static BOOL dwmac_p4_phyaddress(fdt_node_t node, ULONG *phyAddr)
{
    const ULONG *handle;
    ULONG len = 0, candidate = 0;
    BOOL found = FALSE;
    fdt_node_t phy, mdio, selected = FDT_NONE;

    handle = FDT_GetProp(node, "phy-handle", &len);
    if (handle)
    {
        if (len != 4)
            return FALSE;
        selected = dwmac_findphandle((ULONG)FDT_ReadCells(handle, 1));
        if (selected == FDT_NONE || !dwmac_enabled(selected))
            return FALSE;
    }

    for (mdio = FDT_FirstChild(node); mdio != FDT_NONE;
         mdio = FDT_NextSibling(mdio))
    {
        if (!FDT_IsCompatible(mdio, "snps,dwmac-mdio") || !dwmac_enabled(mdio))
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

            if (found || !dwmac_phyaddr(phy, &candidate))
                return FALSE;
            found = TRUE;
        }
    }

    if (selected != FDT_NONE)
        return FALSE;

    *phyAddr = candidate;
    return TRUE;
}

static BOOL dwmac_p4_irq(fdt_node_t node, ULONG *irq)
{
    fdt_node_t ancestor, parent;
    const ULONG *prop;
    ULONG len, phandle;

    /* The generated tree inherits its one-cell CLIC from the root. */
    prop = NULL;
    for (ancestor = node; ancestor != FDT_NONE; ancestor = FDT_Parent(ancestor))
    {
        prop = FDT_GetProp(ancestor, "interrupt-parent", &len);
        if (prop)
            break;
    }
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
    fdt_node_t node = FDT_NONE;

    if (!FDT_IsCompatible(FDT_Root(), "espressif,esp32p4"))
        return FDT_NONE;

    while ((node = FDT_FindCompatible(node, DWMAC_P4_GMAC_COMPATIBLE)) != FDT_NONE)
    {
        fdt_node_t ancestor;

        if (!FDT_IsCompatible(node, DWMAC_P4_GMAC_VERSION))
            continue;
        for (ancestor = node; ancestor != FDT_NONE && dwmac_enabled(ancestor);
             ancestor = FDT_Parent(ancestor))
            if (ancestor == FDT_Root())
                return node;
    }
    return FDT_NONE;
}

static BOOL dwmac_p4_translate_bus(fdt_node_t node, fdt_node_t bus,
                                  UQUAD *addr, UQUAD size)
{
    ULONG child_cells = FDT_ParentAddressCells(node);
    ULONG parent_cells = FDT_ParentAddressCells(bus);
    ULONG size_cells = FDT_ParentSizeCells(node);
    const ULONG *ranges;
    ULONG len, stride, i;
    BOOL found = FALSE;
    UQUAD translated = 0;

    if (!FDT_IsCompatible(bus, "simple-bus") ||
        !child_cells || child_cells > 2 || !parent_cells || parent_cells > 2 ||
        !size_cells || size_cells > 2)
        return FALSE;

    ranges = FDT_GetProp(bus, "ranges", &len);
    if (!ranges)
        return FALSE;
    if (!len)
        return TRUE;

    stride = child_cells + parent_cells + size_cells;
    if (len % (stride * sizeof(*ranges)))
        return FALSE;

    for (i = 0; i < len / sizeof(*ranges); i += stride)
    {
        const ULONG *entry = ranges + i;
        UQUAD child = FDT_ReadCells(entry, child_cells);
        UQUAD parent = FDT_ReadCells(entry + child_cells, parent_cells);
        UQUAD extent = FDT_ReadCells(entry + child_cells + parent_cells, size_cells);
        UQUAD offset;

        if (*addr < child)
            continue;
        offset = *addr - child;
        if (offset >= extent || size > extent - offset)
            continue;
        if (found || offset > ~(UQUAD)0 - parent ||
            size - 1 > ~(UQUAD)0 - (parent + offset))
            return FALSE;

        translated = parent + offset;
        found = TRUE;
    }
    if (found)
        *addr = translated;
    return found;
}

static BOOL dwmac_p4_reg(fdt_node_t node, UQUAD *addr, UQUAD *size)
{
    fdt_node_t root = FDT_Root();
    fdt_node_t bus = FDT_Parent(node);
    ULONG ac = FDT_ParentAddressCells(node);
    ULONG sc = FDT_ParentSizeCells(node);

    if (bus == FDT_NONE || !ac || ac > 2 || !sc || sc > 2 ||
        !FDT_GetReg(node, 0, addr, size) || *size < DWMAC_GMAC3_REG_SIZE_MIN)
        return FALSE;
    for (; bus != root; node = bus, bus = FDT_Parent(bus))
        if (bus == FDT_NONE || !dwmac_p4_translate_bus(node, bus, addr, *size))
            return FALSE;

    return *addr && *addr <= 0xffffffffULL && *size <= 0xffffffffULL &&
           *size <= 0x100000000ULL - *addr;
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
    if (hw->gmac3 ? !dwmac_p4_reg(node, &addr, &size) :
        (!FDT_GetReg(node, 0, &addr, &size) || !addr || !size))
    {
        D(bug("[dwmac] %s has an unsupported register range\n", FDT_NodeName(node));)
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

    hw->csrClock = dwmac_csrclock(node);
    hw->maxSpeed = 1000;
    if (hw->gmac3)
    {
        if (!dwmac_p4_phyaddress(node, &hw->phyAddr))
        {
            D(bug("[dwmac] %s has an ambiguous or invalid PHY description\n",
                  FDT_NodeName(node));)
            return FALSE;
        }

        hw->maxSpeed = FDT_GetPropU32(node, "max-speed", 100) == 10 ? 10 : 100;
        hw->rxFifo = FDT_GetPropU32(node, "rx-fifo-depth", 0);
        hw->txFifo = FDT_GetPropU32(node, "tx-fifo-depth", 0);
    }
    else
        hw->phyAddr = dwmac_gmac45_phyaddress(node);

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
