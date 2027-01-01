/*
    Copyright 2009-2027, The AROS Development Team. All rights reserved.
*/

#ifndef _DRM_AROS_PCI_
#define _DRM_AROS_PCI_

#include <oop/oop.h>

struct pci_dev;

extern OOP_Object *pciDriver;
extern OOP_Object *pciBus;

/* the cards all drivers together can have claimed */
#define DRM_AROS_MAX_CARDS  8

/* What a driver drives, and how its devices are set up when claimed */
struct drm_aros_pci_match
{
    const char *owner;      /* name the devices are owned under, "nvgfx.hidd" */
    unsigned short vendor;  /* PCI vendor ID */
    unsigned int flags;     /* DRM_AROS_PCI_* */
};

#define DRM_AROS_PCI_NEED_IRQ   (1 << 0)    /* skip a device without an interrupt line */
#define DRM_AROS_PCI_IO         (1 << 1)    /* the device decodes I/O ports */
#define DRM_AROS_PCI_VGA_ONLY   (1 << 2)    /* VGA compatible controllers only (subclass 0, interface 0) */

int drm_aros_pci_claim(const struct drm_aros_pci_match *match, struct pci_dev **cards, int max);
void drm_aros_pci_release(struct pci_dev *pdev);
struct pci_dev *drm_aros_pci_card(int card);

#endif /* _DRM_AROS_PCI_ */
