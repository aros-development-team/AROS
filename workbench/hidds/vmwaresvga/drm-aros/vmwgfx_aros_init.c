/*
    Copyright 2009-2027, The AROS Development Team. All rights reserved.
*/

#include <aros/debug.h>
#include <proto/exec.h>
#include <proto/dos.h>
#include <dos/dostags.h>

#include <linux/kernel.h>
#include <linux/pci.h>

#include <drm/drm_device.h>

#include <drm-compat/drm_compat_funcs.h>
#include <drm-aros/drm_aros_pci.h>
#include <drm-aros/drm_aros_libdrm.h>

/* libdrm/arosdrm.c */
extern const struct drm_aros_libdrm_ops vmwgfx_libdrm_ops;

APTR KernelBase;

/* --- driver bring-up ---------------------------------------------------- */

struct drm_device *current_drm_device;
struct pci_dev *vmwgfx_aros_pdev;
int vmw_aros_probe(struct pci_dev *pdev);
void vmw_aros_remove(struct pci_dev *pdev);

/*
 * The probe runs on its own process: whoever installs the driver has a
 * default-sized stack, and the driver's bring-up (KMS in particular) is
 * deep.
 */
struct probe_start {
    struct pci_dev *pdev;
    struct Task *parent;
    ULONG sigbit;
    int ret;
};

static void probe_main(void)
{
    struct probe_start *ps = FindTask(NULL)->tc_UserData;

    ps->ret = vmw_aros_probe(ps->pdev);
    if (ps->ret == 0)
    {
        current_drm_device = pci_get_drvdata(ps->pdev);
        drm_aros_libdrm_set_ops(current_drm_device, &vmwgfx_libdrm_ops);
    }
    Signal(ps->parent, 1UL << ps->sigbit);
}

static struct pci_dev *found_pdev;

struct pci_dev *vmwgfx_init_findcard(void)
{
    /* The SVGA registers are I/O ports; without an interrupt line the
       driver polls, so the device is still usable */
    static const struct drm_aros_pci_match match =
    {
        .owner  = "vmwaresvga.hidd",
        .vendor = 0x15ad,   /* VMware */
        .flags  = DRM_AROS_PCI_IO | DRM_AROS_PCI_VGA_ONLY,
    };

    if (found_pdev)
        return found_pdev;

    /* the spinlocks of the Linux headers lock through kernel.resource */
    if (!KernelBase)
        KernelBase = OpenResource("kernel.resource");

    if (drm_aros_pci_claim(&match, &found_pdev, 1) != 1)
        found_pdev = NULL;
    return found_pdev;
}

/* The pci.hidd object of the card, for the hidd to declare as its device */
void *vmwgfx_aros_pcidevice(void)
{
    return found_pdev ? found_pdev->oopdev : NULL;
}

int vmwgfx_init_probe(struct pci_dev *pdev)
{
    struct probe_start ps;

    if (!pdev)
        return -1;

    if (!workqueue_init())
        return -1;

    vmwgfx_aros_pdev = pdev;
    ps.pdev = pdev;
    ps.parent = FindTask(NULL);
    ps.ret = -1;
    ps.sigbit = AllocSignal(-1);
    if (ps.sigbit == (ULONG)-1)
        return -1;

    if (!CreateNewProcTags(
            NP_Name, (IPTR)"vmwgfx probe",
            NP_Entry, (IPTR)probe_main,
            NP_StackSize, 512 * 1024,
            NP_UserData, (IPTR)&ps,
            TAG_DONE)) {
        FreeSignal(ps.sigbit);
        return -1;
    }
    Wait(1UL << ps.sigbit);
    FreeSignal(ps.sigbit);

    return ps.ret ? -1 : 0;
}

int vmwgfx_init(void)
{
    return vmwgfx_init_probe(vmwgfx_init_findcard());
}

/*
 * A full unload, with everything it waits for. Not used from the reset
 * callback, where vmwgfx_aros_reset() does the minimum instead.
 */
void vmwgfx_shutdown(void)
{
    if (!current_drm_device || !vmwgfx_aros_pdev)
        return;

    vmw_aros_remove(vmwgfx_aros_pdev);
    current_drm_device = NULL;
}
