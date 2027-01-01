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
extern const struct drm_aros_libdrm_ops amdgpu_libdrm_ops;

APTR KernelBase;

/* the cards one driver instance brings up */
#define AMDGPU_AROS_MAX_CARDS   DRM_AROS_MAX_CARDS

/* --- driver bring-up ---------------------------------------------------- */

/* What is known of each card: its PCI device and, once its probe has
   succeeded, its DRM device */
static struct {
    struct pci_dev *pdev;
    struct drm_device *ddev;
} amdgpu_aros_cards[AMDGPU_AROS_MAX_CARDS];
static int amdgpu_aros_ncards;

int amdgpu_aros_probe(struct pci_dev *pdev);
void amdgpu_aros_remove(struct pci_dev *pdev);
int __aros_module_init_amdgpu_init(void);

/* the driver's module initcall; those of the DRM core are drm.library's */
static int amdgpu_aros_initcalls(void)
{
    return __aros_module_init_amdgpu_init();
}

/*
 * The probe runs on its own process: whoever installs the driver has a
 * default-sized stack, and the driver's bring-up (KMS in particular) is
 * deep. The cards are brought up one after the other.
 */
struct probe_start {
    struct Task *parent;
    ULONG sigbit;
    int ret;
};

static void probe_main(void)
{
    struct probe_start *ps = FindTask(NULL)->tc_UserData;
    int card;

    ps->ret = amdgpu_aros_initcalls();
    for (card = 0; ps->ret == 0 && card < amdgpu_aros_ncards; card++)
    {
        struct pci_dev *pdev = amdgpu_aros_cards[card].pdev;

        if (amdgpu_aros_probe(pdev) == 0)
        {
            amdgpu_aros_cards[card].ddev = pci_get_drvdata(pdev);
            drm_aros_libdrm_set_ops(amdgpu_aros_cards[card].ddev, &amdgpu_libdrm_ops);
        }
    }
    Signal(ps->parent, 1UL << ps->sigbit);
}

/* Claim the cards; the number found */
int amdgpu_aros_findcards(void)
{
    /* Every AMD display controller on the bus, whatever its subclass.
       Without an interrupt line the driver polls. */
    static const struct drm_aros_pci_match match =
    {
        .owner  = "amdgpu.hidd",
        .vendor = 0x1002,   /* AMD */
        .flags  = DRM_AROS_PCI_IO,
    };

    if (!amdgpu_aros_ncards)
    {
        struct pci_dev *pdevs[AMDGPU_AROS_MAX_CARDS];
        int n, i;

        /* the spinlocks of the Linux headers lock through kernel.resource */
        if (!KernelBase)
            KernelBase = OpenResource("kernel.resource");

        n = drm_aros_pci_claim(&match, pdevs, AMDGPU_AROS_MAX_CARDS);
        for (i = 0; i < n; i++)
        {
            /* the interrupt handlers of the driver sleep: MSI vectors are
               served in a task */
            pdevs[i]->irq_in_task = 1;
            amdgpu_aros_cards[i].pdev = pdevs[i];
        }
        amdgpu_aros_ncards = n;
    }
    return amdgpu_aros_ncards;
}

int amdgpu_aros_card_count(void)
{
    return amdgpu_aros_ncards;
}

/* The DRM device of a card; NULL when the card did not come up */
struct drm_device *amdgpu_aros_card_drm(int card)
{
    return (card >= 0 && card < amdgpu_aros_ncards) ? amdgpu_aros_cards[card].ddev : NULL;
}

/* The card a DRM device is, -1 when it is none */
int amdgpu_aros_drm_card(struct drm_device *ddev)
{
    int card;

    for (card = 0; ddev && card < amdgpu_aros_ncards; card++)
        if (amdgpu_aros_cards[card].ddev == ddev)
            return card;
    return -1;
}

/* A card's bus ID, as drmOpen() takes it */
const char *amdgpu_aros_card_busid(int card)
{
    return (card >= 0 && card < amdgpu_aros_ncards) ? dev_name(&amdgpu_aros_cards[card].pdev->dev) : NULL;
}

/* The pci.hidd object of a card, for the hidd to declare as its device */
void *amdgpu_aros_pcidevice(int card)
{
    return (card >= 0 && card < amdgpu_aros_ncards && amdgpu_aros_cards[card].ddev)
           ? amdgpu_aros_cards[card].pdev->oopdev : NULL;
}

/* Bring up every card found; 0 when at least one is running */
int amdgpu_aros_init(void)
{
    struct probe_start ps;
    int card;

    if (!amdgpu_aros_findcards())
        return -1;

    if (!workqueue_init())
        return -1;

    ps.parent = FindTask(NULL);
    ps.ret = -1;
    ps.sigbit = AllocSignal(-1);
    if (ps.sigbit == (ULONG)-1)
        return -1;

    if (!CreateNewProcTags(
            NP_Name, (IPTR)"amdgpu probe",
            NP_Entry, (IPTR)probe_main,
            NP_StackSize, 512 * 1024,
            NP_UserData, (IPTR)&ps,
            TAG_DONE)) {
        FreeSignal(ps.sigbit);
        return -1;
    }
    Wait(1UL << ps.sigbit);
    FreeSignal(ps.sigbit);

    /* a card that did not come up - one this driver does not support, say -
       is not kept from others */
    ps.ret = -1;
    for (card = 0; card < amdgpu_aros_ncards; card++)
    {
        if (amdgpu_aros_cards[card].ddev)
            ps.ret = 0;
        else
            drm_aros_pci_release(amdgpu_aros_cards[card].pdev);
    }
    return ps.ret;
}

/*
 * A full unload, with everything it waits for. Not used from the reset
 * callback, where amdgpu_aros_reset() does the minimum instead.
 */
void amdgpu_aros_shutdown(void)
{
    int card;

    for (card = 0; card < amdgpu_aros_ncards; card++)
    {
        if (amdgpu_aros_cards[card].ddev)
        {
            amdgpu_aros_remove(amdgpu_aros_cards[card].pdev);
            amdgpu_aros_cards[card].ddev = NULL;
        }
    }
}
