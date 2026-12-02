/*
    Copyright (C) 2009-2026, The AROS Development Team. All rights reserved.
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
static OOP_Object *pciOwnedDev      = NULL;

/* Name this driver claims its card under. More than one driver can match
   the same display controller, so the claim is what stops a second one
   reprogramming a card that is already being driven. */
#define DRM_AROS_PCI_OWNER          "nvgfx.hidd"

AROS_UFH3(void, Enumerator,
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
    struct pci_dev **ppdev = (struct pci_dev **)hook->h_Data;
    struct pci_dev *pdev;

    if (*ppdev != NULL)
    {
        D(bug("Device already found\n"));
        return;
    }

    /* Check interrupt line. If it is not set, just skip the device */
    OOP_GetAttr(pciDevice, aHidd_PCIDevice_INTLine, &INTLine);
    if ((INTLine == 0) || (INTLine >= 255))
    {
        bug("INT line is not set. Skipping device.\n");
        return;
    }

    /* Get the Device's ProductID */
    OOP_GetAttr(pciDevice, aHidd_PCIDevice_ProductID,           &ProductID);
    OOP_GetAttr(pciDevice, aHidd_PCIDevice_VendorID,            &VendorID);
    OOP_GetAttr(pciDevice, aHidd_PCIDevice_SubsystemID,         &SubSystemProductID);
    OOP_GetAttr(pciDevice, aHidd_PCIDevice_SubsystemVendorID,   &SubSystemVendorID);

    D(bug("VendorID: %x, ProductID: %x\n", VendorID, ProductID));

    struct TagItem attrs[] =
    {
        { aHidd_PCIDevice_isIO,     FALSE },    /* Don't listen IO transactions */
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

    pdev = kzalloc(sizeof(struct pci_dev), GFP_KERNEL);
    if (!pdev)
        return;

    /* Claim the card before touching it - the attributes set below enable
       bus mastering, which must not happen on hardware another driver owns */
    if (HIDD_PCIDevice_Obtain(pciDevice, DRM_AROS_PCI_OWNER) != NULL)
    {
        D(bug("[" DRM_AROS_PCI_OWNER "] display controller already owned\n"));
        kfree(pdev);
        return;
    }
    pciOwnedDev = pciDevice;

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
        NVidia would be the second card in the system, it may stay
        uninitialized.
    */
    OOP_SetAttrs(pciDevice, (struct TagItem*)&attrs);

    OOP_GetAttr(pciDevice, aHidd_PCIDevice_Driver, (APTR)&driver);
    pciDriver = driver;

    pdev->pcie_cap = pci_find_capability(pdev, PCI_CAP_ID_EXP);
    pdev->is_pcie = (pdev->pcie_cap != 0);
    pdev->pm_cap = pci_find_capability(pdev, PCI_CAP_ID_PM);

    D(bug("Acquired pcidriver\n"));

    (*ppdev) = pdev;

    return;

    AROS_USERFUNC_EXIT
}

static struct pci_dev *drm_aros_pci_find_card()
{
    struct pci_dev *_return = NULL;

    if (pciBus)
    {
        struct Hook FindHook =
        {
            h_Entry:    (IPTR (*)())Enumerator,
            h_Data:     &_return,
        };

        struct TagItem Requirements[] =
        {
            { tHidd_PCI_Interface,  0x00 },
            { tHidd_PCI_Class,      0x03 }, /* Display controller */
            { tHidd_PCI_SubClass,   0x00 },
            { tHidd_PCI_VendorID,   0x10de }, /* Nvidia */
            { TAG_DONE,             0UL }
        };
    
        struct pHidd_PCI_EnumDevices enummsg =
        {
            mID:        OOP_GetMethodID(IID_Hidd_PCI, moHidd_PCI_EnumDevices),
            callback:   &FindHook,
            requirements:   (struct TagItem*)&Requirements,
        }, *msg = &enummsg;
        D(bug("Calling search Hook\n"));
        OOP_DoMethod(pciBus, (OOP_Msg)msg);
    }

    return _return;
}

struct pci_dev *drm_aros_pci_find_supported_video_card()
{
    struct pci_dev *pdev = NULL;
    pciDriver = NULL;
    
    pdev = drm_aros_pci_find_card();

    /* If objects are set, detection was successful */
    if (pciBus && pciDriver && pdev)
    {
        compat_pci_card = pdev;
        D(bug("Detected card: 0x%x/0x%x - %s\n",
            pdev->vendor, pdev->device,
            pci_is_pcie(pdev) ? "PCIe" :
            pci_find_capability(pdev, PCI_CAP_ID_AGP) ? "AGP" : "PCI"));
        return pdev;
    }
    else
    {
        D(bug("Failed detecting card for VendorID: 0x10de\n"));
        drm_aros_pci_shutdown();
        return NULL;
    }
}

LONG drm_aros_pci_init()
{
    HiddPCIDeviceAttrBase = OOP_ObtainAttrBase(IID_Hidd_PCIDevice);
    HiddPCIDriverAttrBase = OOP_ObtainAttrBase(IID_Hidd_PCIDriver);

    if (!pciBus)
    {
        pciBus = OOP_NewObject(NULL, CLID_Hidd_PCI, NULL);
        if (!pciBus) return -1;
    }
    
    return 0;
}

VOID drm_aros_pci_shutdown()
{
    /* Release AROS-specific PCI objects. Should be called at driver shutdown */

    if (pciOwnedDev)
    {
        HIDD_PCIDevice_Release(pciOwnedDev);
        pciOwnedDev = NULL;
    }

    if (pciBus)
    {
        OOP_DisposeObject(pciBus);
        pciBus = NULL;
    }

    pciDriver = NULL;
    
    if (HiddPCIDeviceAttrBase != 0)
    {
        OOP_ReleaseAttrBase(IID_Hidd_PCIDevice);
        HiddPCIDeviceAttrBase = 0;
    }
    if (HiddPCIDriverAttrBase != 0)
    {
        OOP_ReleaseAttrBase(IID_Hidd_PCIDriver);
        HiddPCIDriverAttrBase = 0;
    }
}

