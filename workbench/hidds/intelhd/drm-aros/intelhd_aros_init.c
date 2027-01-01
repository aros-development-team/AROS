/*
    Copyright (C) 2009-2027, The AROS Development Team. All rights reserved.
*/

#include <aros/debug.h>
#include <proto/exec.h>

#include <linux/kernel.h>
#include <linux/pci.h>

#include <drm-compat/drm_compat_funcs.h>
#include <drm-aros/drm_aros_pci.h>

APTR KernelBase;

/* the card this driver has claimed */
static struct pci_dev *intelhd_pdev;

struct pci_dev *intelhd_aros_pdev(void)
{
    return intelhd_pdev;
}

/* Forward declarations for i915 AROS probe */
struct IntelHDCardData;
extern int i915_aros_probe(struct IntelHDCardData *carddata);
extern int i915_fb_test(struct IntelHDCardData *carddata);
extern BOOL i915_display_supported(UWORD device_id);
extern struct IntelHDCardData *globalcarddataptr;

/* PCI-based DRM initialization for IntelHD */
int intelhd_drm_pci_init()
{
    static const struct drm_aros_pci_match match =
    {
        .owner  = "intelhd.hidd",
        .vendor = 0x8086,   /* Intel */
        .flags  = DRM_AROS_PCI_NEED_IRQ | DRM_AROS_PCI_VGA_ONLY,
    };
    struct pci_dev *pdev = NULL;

    /* the spinlocks of the Linux headers lock through kernel.resource */
    if (!KernelBase)
        KernelBase = OpenResource("kernel.resource");

    drm_compat_log("[i915] intelhd_drm_pci_init: starting\n");

    if (drm_aros_pci_claim(&match, &pdev, 1) != 1)
        return -1;
    intelhd_pdev = pdev;

    /*
     * Only the generations wired up in i915_display_supported() may drive the
     * display: Gen 9+ via PLANE_CTL/shared DPLLs, Gen 7/7.5 via DDI with
     * DSPCNTR planes, and Gen 5/6 via the legacy engine. Older GPUs use a
     * different display engine and are skipped here (before the workqueue is
     * created), so the driver does not register and another monitor driver
     * (e.g. VESA) can handle the machine.
     */
    if (!i915_display_supported(pdev->device))
    {
        drm_compat_log("[i915] Device 0x%04x is a pre-Gen9 IntelHD GPU - IntelHD display not "
            "supported yet, skipping driver (VESA fallback)\n", pdev->device);
        intelhd_pdev = NULL;
        drm_aros_pci_release(pdev);
        return -1;
    }

    if (!workqueue_init())
        return -1;

    bug("\003\n"); /* Tell vga text mode debug output to die */

    if (i915_aros_probe(globalcarddataptr))
        return -1;

    /* Test: program a framebuffer on the display */
    i915_fb_test(globalcarddataptr);

    return 0;
}
