/*
    Copyright (C) 2009-2027, The AROS Development Team. All rights reserved.
*/

#include <aros/libcall.h>
#include <aros/debug.h>

#include <proto/oop.h>

#include <hidd/pci.h>
#include <hidd/hidd.h>

#include <linux/kernel.h>
#include <linux/pci.h>
#include <linux/slab.h>
#include <drm-aros/drm_aros_pci.h>

OOP_AttrBase HiddPCIDeviceAttrBase  = 0;
OOP_AttrBase HiddPCIDriverAttrBase  = 0;
OOP_Object *pciDriver               = NULL;
OOP_Object *pciBus                  = NULL;

/*
 * Every card a driver has claimed through drm_aros_pci_claim(), whichever
 * driver it was. pci_get_class() and friends look here.
 */
static struct pci_dev *drm_aros_cards[DRM_AROS_MAX_CARDS];
static struct SignalSemaphore drm_aros_pci_lock;
static LONG drm_aros_pci_users;

struct claim_state
{
    const struct drm_aros_pci_match *match;
    struct pci_dev **cards;
    int max;
    int count;
};

AROS_UFH3(static void, Enumerator,
    AROS_UFHA(struct Hook *, hook, A0),
    AROS_UFHA(OOP_Object *, pciDevice, A2),
    AROS_UFHA(APTR, message, A1))
{
    AROS_USERFUNC_INIT

    IPTR ProductID;
    IPTR VendorID;
    IPTR SubSystemProductID;
    IPTR SubSystemVendorID;
    IPTR INTLine;
    IPTR Bus = 0, Dev = 0, Sub = 0, Class = 0, SubClass = 0, Interface = 0, Revision = 0;
    OOP_Object *driver;
    struct claim_state *cs = (struct claim_state *)hook->h_Data;
    const struct drm_aros_pci_match *match = cs->match;
    struct pci_dev *pdev;
    int slot;

    if (cs->count >= cs->max)
        return;

    OOP_GetAttr(pciDevice, aHidd_PCIDevice_INTLine, &INTLine);
    if ((INTLine == 0) || (INTLine >= 255))
    {
        /* a driver that can poll takes the device without an interrupt line */
        if (match->flags & DRM_AROS_PCI_NEED_IRQ)
        {
            bug("[drm] %s: INT line is not set. Skipping device.\n", match->owner);
            return;
        }
        INTLine = 0;
    }

    /* Get the Device's ProductID */
    OOP_GetAttr(pciDevice, aHidd_PCIDevice_ProductID,           &ProductID);
    OOP_GetAttr(pciDevice, aHidd_PCIDevice_VendorID,            &VendorID);
    OOP_GetAttr(pciDevice, aHidd_PCIDevice_SubsystemID,         &SubSystemProductID);
    OOP_GetAttr(pciDevice, aHidd_PCIDevice_SubsystemVendorID,   &SubSystemVendorID);

    D(bug("VendorID: %x, ProductID: %x\n", VendorID, ProductID));

    struct TagItem attrs[] =
    {
        { aHidd_PCIDevice_isIO,     (match->flags & DRM_AROS_PCI_IO) ? TRUE : FALSE },
        { aHidd_PCIDevice_isMEM,    TRUE },     /* Listen to MEM transactions */
        { aHidd_PCIDevice_isMaster, TRUE },     /* Can work in BusMaster */
        { TAG_DONE, 0UL },
    };

    D(bug("Found!\n"));

    OOP_GetAttr(pciDevice, aHidd_PCIDevice_Bus,        &Bus);
    OOP_GetAttr(pciDevice, aHidd_PCIDevice_Dev,        &Dev);
    OOP_GetAttr(pciDevice, aHidd_PCIDevice_Sub,        &Sub);
    OOP_GetAttr(pciDevice, aHidd_PCIDevice_Class,      &Class);
    OOP_GetAttr(pciDevice, aHidd_PCIDevice_SubClass,   &SubClass);
    OOP_GetAttr(pciDevice, aHidd_PCIDevice_Interface,  &Interface);
    OOP_GetAttr(pciDevice, aHidd_PCIDevice_RevisionID, &Revision);

    for (slot = 0; slot < DRM_AROS_MAX_CARDS; slot++)
        if (!drm_aros_cards[slot])
            break;
    if (slot == DRM_AROS_MAX_CARDS)
        return;

    pdev = kzalloc(sizeof(struct pci_dev), GFP_KERNEL);
    if (!pdev)
        return;

    /* Claim the card before touching it - the attributes set below enable
       bus mastering, which must not happen on hardware another driver owns */
    if (HIDD_PCIDevice_Obtain(pciDevice, match->owner) != NULL)
    {
        D(bug("[drm] %s: display controller already owned\n", match->owner));
        kfree(pdev);
        return;
    }

    /* Filling out device properties */
    pdev->vendor            = (UWORD)VendorID;
    pdev->device            = (UWORD)ProductID;
    pdev->subsystem_vendor  = (UWORD)SubSystemVendorID;
    pdev->subsystem_device  = (UWORD)SubSystemProductID;
    pdev->irq               = (UWORD)INTLine;
    pdev->oopdev            = pciDevice;
    pdev->class             = (Class << 16) | (SubClass << 8) | Interface;
    pdev->revision          = (u8)Revision;
    pdev->devfn             = PCI_DEVFN(Dev, Sub);
    pdev->bus               = &pdev->bus_storage;
    pdev->bus->number       = (UBYTE)Bus;
    pdev->dev.is_pci        = true;
    pdev->dev.dma_mask      = &pdev->dev.dma_mask_storage;
    pdev->dev.dma_mask_storage = ~0ULL;
    pdev->dev.coherent_dma_mask = ~0ULL;
    snprintf(pdev->dev.name, sizeof(pdev->dev.name), "0000:%02x:%02x.%d", (int)Bus, (int)Dev, (int)Sub);

    /*
        Fix PCI device attributes (perhaps already set, but if the
        card would be the second one in the system, it may stay
        uninitialized.
    */
    OOP_SetAttrs(pciDevice, (struct TagItem*)&attrs);

    /* one bus driver serves every card: ioremap() and the DMA helpers have
       no device to ask */
    OOP_GetAttr(pciDevice, aHidd_PCIDevice_Driver, (APTR)&driver);
    if (!pciDriver)
        pciDriver = driver;

    pdev->pcie_cap = pci_find_capability(pdev, PCI_CAP_ID_EXP);
    pdev->is_pcie = (pdev->pcie_cap != 0);
    pdev->pm_cap = pci_find_capability(pdev, PCI_CAP_ID_PM);
    pdev->msix_cap = pci_find_capability(pdev, PCI_CAP_ID_MSIX);

    D(bug("[drm] %s: claimed 0x%x/0x%x - %s\n", match->owner, pdev->vendor, pdev->device,
        pci_is_pcie(pdev) ? "PCIe" : pci_find_capability(pdev, PCI_CAP_ID_AGP) ? "AGP" : "PCI"));

    drm_aros_cards[slot] = pdev;
    cs->cards[cs->count++] = pdev;

    return;

    AROS_USERFUNC_EXIT
}

static LONG drm_aros_pci_open(void)
{
    if (!pciBus)
    {
        HiddPCIDeviceAttrBase = OOP_ObtainAttrBase(IID_Hidd_PCIDevice);
        HiddPCIDriverAttrBase = OOP_ObtainAttrBase(IID_Hidd_PCIDriver);
        pciBus = OOP_NewObject(NULL, CLID_Hidd_PCI, NULL);
        if (!pciBus)
        {
            OOP_ReleaseAttrBase(IID_Hidd_PCIDevice);
            OOP_ReleaseAttrBase(IID_Hidd_PCIDriver);
            HiddPCIDeviceAttrBase = HiddPCIDriverAttrBase = 0;
            return -1;
        }
    }
    return 0;
}

static void drm_aros_pci_close(void)
{
    if (pciBus)
    {
        OOP_DisposeObject(pciBus);
        pciBus = NULL;
        pciDriver = NULL;
        OOP_ReleaseAttrBase(IID_Hidd_PCIDevice);
        OOP_ReleaseAttrBase(IID_Hidd_PCIDriver);
        HiddPCIDeviceAttrBase = HiddPCIDriverAttrBase = 0;
    }
}

void drm_aros_pci_setup(void)
{
    InitSemaphore(&drm_aros_pci_lock);
}

/*
 * Claim the display controllers a driver drives: every unowned device of
 * the vendor (and, where given, the subclass and programming interface),
 * up to max. The devices are owned under match->owner until they are given
 * back with drm_aros_pci_release(). Returns the number claimed.
 */
int drm_aros_pci_claim(const struct drm_aros_pci_match *match, struct pci_dev **cards, int max)
{
    struct claim_state cs = { match, cards, max, 0 };

    ObtainSemaphore(&drm_aros_pci_lock);
    if (drm_aros_pci_open() == 0)
    {
        struct Hook FindHook =
        {
            h_Entry:    (IPTR (*)())Enumerator,
            h_Data:     &cs,
        };
        struct TagItem Requirements[5];
        int n = 0;

        Requirements[n].ti_Tag = tHidd_PCI_Class;       Requirements[n++].ti_Data = 0x03; /* Display controller */
        Requirements[n].ti_Tag = tHidd_PCI_VendorID;    Requirements[n++].ti_Data = match->vendor;
        if (match->flags & DRM_AROS_PCI_VGA_ONLY)
        {
            Requirements[n].ti_Tag = tHidd_PCI_SubClass;    Requirements[n++].ti_Data = 0x00;
            Requirements[n].ti_Tag = tHidd_PCI_Interface;   Requirements[n++].ti_Data = 0x00;
        }
        Requirements[n].ti_Tag = TAG_DONE;              Requirements[n].ti_Data = 0;

        struct pHidd_PCI_EnumDevices enummsg =
        {
            mID:        OOP_GetMethodID(IID_Hidd_PCI, moHidd_PCI_EnumDevices),
            callback:   &FindHook,
            requirements:   (struct TagItem*)&Requirements,
        }, *msg = &enummsg;

        OOP_DoMethod(pciBus, (OOP_Msg)msg);

        drm_aros_pci_users += cs.count;
        if (!drm_aros_pci_users)
            drm_aros_pci_close();
    }
    ReleaseSemaphore(&drm_aros_pci_lock);

    D(bug("[drm] %s: %d card(s) for VendorID 0x%04x\n", match->owner, cs.count, match->vendor));
    return cs.count;
}

/* Give a card back: its driver is done with it, another may take it */
void drm_aros_pci_release(struct pci_dev *pdev)
{
    int slot;

    if (!pdev)
        return;

    ObtainSemaphore(&drm_aros_pci_lock);
    for (slot = 0; slot < DRM_AROS_MAX_CARDS; slot++)
    {
        if (drm_aros_cards[slot] == pdev)
        {
            drm_aros_cards[slot] = NULL;
            if (pdev->oopdev)
            {
                HIDD_PCIDevice_Release((OOP_Object *)pdev->oopdev);
                pdev->oopdev = NULL;
            }
            if (--drm_aros_pci_users == 0)
                drm_aros_pci_close();
            break;
        }
    }
    ReleaseSemaphore(&drm_aros_pci_lock);
}

/* The n-th claimed card of any driver, for the pci_get_*() lookups */
struct pci_dev *drm_aros_pci_card(int card)
{
    return (card >= 0 && card < DRM_AROS_MAX_CARDS) ? drm_aros_cards[card] : NULL;
}
