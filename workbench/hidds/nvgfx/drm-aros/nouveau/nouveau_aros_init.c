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
extern const struct drm_aros_libdrm_ops nouveau_libdrm_ops;

/* --- driver bring-up ---------------------------------------------------- */

int nouveau_aros_probe(struct pci_dev *pdev, struct drm_device **pdrm_dev);
struct drm_device *current_drm_device;
struct pci_dev *nouveau_aros_pdev;

/*
 * Bring-up is split in two so that the caller gets a look at the card -
 * and in particular at its BARs - after it has been found but before it
 * has been touched. Whoever the firmware left driving this hardware has
 * to be shut down in that gap: nouveau_init_probe() reprograms the card,
 * and any boot-mode driver still writing through the old apertures
 * afterwards writes into the new owner's state.
 */
struct pci_dev *nouveau_init_findcard(void)
{
    static const struct drm_aros_pci_match match =
    {
        .owner  = "nvgfx.hidd",
        .vendor = 0x10de,   /* Nvidia */
        .flags  = DRM_AROS_PCI_NEED_IRQ | DRM_AROS_PCI_VGA_ONLY,
    };
    struct pci_dev *pdev = NULL;

    if (drm_aros_pci_claim(&match, &pdev, 1) != 1)
        return NULL;

    return pdev;
}

/*
 * The probe runs on its own process: whoever installs the driver has a
 * default-sized stack, and nvkm's bring-up (GSP in particular) is deep.
 *
 * It is done in two steps on that process. nouveau_init_construct()
 * identifies the card and constructs its subdevices, loading the firmware
 * they need, without disturbing what is on screen; a card that cannot be
 * driven is found out here, while the boot display still works. The
 * caller then releases the boot display and calls nouveau_init_probe(),
 * which reprograms the card, or nouveau_init_abandon().
 */
int nouveau_aros_construct(struct pci_dev *pdev);
void nouveau_aros_construct_undo(void);

static struct probe_start {
    struct pci_dev *pdev;
    struct Task *parent;
    struct Task *task;
    ULONG sigbit;
    int ret;
    BOOL decided;       /* the parent has said whether the probe follows */
    BOOL go;
} probe_state;

#define PROBE_SIGF_DECIDED  SIGBREAKF_CTRL_F

static void probe_main(void)
{
    struct probe_start *ps = FindTask(NULL)->tc_UserData;

    ps->ret = nouveau_aros_construct(ps->pdev);
    if (ps->ret)
    {
        Signal(ps->parent, 1UL << ps->sigbit);
        return;
    }
    Signal(ps->parent, 1UL << ps->sigbit);

    while (!ps->decided)
        Wait(PROBE_SIGF_DECIDED);

    if (ps->go)
        ps->ret = nouveau_aros_probe(ps->pdev, &current_drm_device);
    else
    {
        nouveau_aros_construct_undo();
        ps->ret = -1;
    }
    Signal(ps->parent, 1UL << ps->sigbit);
}

/* First step: 0 when the card can be driven. Nothing on screen changes. */
int nouveau_init_construct(struct pci_dev *pdev)
{
    struct probe_start *ps = &probe_state;

    if (!pdev || ps->task)
        return -1;

    if (!workqueue_init())
        return -1;

    nouveau_aros_pdev = pdev;
    ps->pdev = pdev;
    ps->parent = FindTask(NULL);
    ps->ret = -1;
    ps->decided = FALSE;
    ps->go = FALSE;
    ps->sigbit = AllocSignal(-1);
    if (ps->sigbit == (ULONG)-1)
        return -1;

    ps->task = (struct Task *)CreateNewProcTags(
            NP_Name, (IPTR)"nouveau probe",
            NP_Entry, (IPTR)probe_main,
            NP_StackSize, 1024 * 1024,
            NP_UserData, (IPTR)ps,
            TAG_DONE);
    if (!ps->task) {
        FreeSignal(ps->sigbit);
        return -1;
    }
    Wait(1UL << ps->sigbit);

    if (ps->ret) {
        /* the process has ended */
        FreeSignal(ps->sigbit);
        ps->task = NULL;
        return -1;
    }
    return 0;
}

/* Ends the probe process, with or without the second step */
static int probe_decide(BOOL go)
{
    struct probe_start *ps = &probe_state;
    int ret;

    if (!ps->task)
        return -1;

    ps->go = go;
    ps->decided = TRUE;
    Signal(ps->task, PROBE_SIGF_DECIDED);
    Wait(1UL << ps->sigbit);
    FreeSignal(ps->sigbit);
    ret = ps->ret;
    ps->task = NULL;

    return ret ? -1 : 0;
}

/* The card is not taken over after all */
void nouveau_init_abandon(void)
{
    probe_decide(FALSE);
}

/* Second step; does the first one too when the caller did not */
int nouveau_init_probe(struct pci_dev *pdev)
{
    if (!pdev)
        return -1;

    if (!probe_state.task && nouveau_init_construct(pdev) < 0)
        return -1;

    bug("\003\n"); /* Tell vga text mode debug output to die */

    return probe_decide(TRUE);
}

int nouveau_init(void)
{
    return nouveau_init_probe(nouveau_init_findcard());
}

int nouveau_aros_shutdown(struct drm_device *dev);
int nouveau_aros_sensor(struct drm_device *dev, int what, long *val);

/* One reading of the card's sensors (include/nouveau_aros_sensors.h) */
int nouveau_sensor(int what, long *value)
{
    if (!current_drm_device)
        return -ENODEV;
    return nouveau_aros_sensor(current_drm_device, what, value);
}

/*
 * Called from the shutdown reset callback, after display work has been
 * stopped and just before the platform reset performer runs. Waits spin
 * from here on: yielding would let the callback chain reach the reset
 * while the unload is still in flight.
 */
void nouveau_shutdown(void)
{
    int ret;

    if (!current_drm_device)
        return;

    drm_compat_atomic = 1;
    bug("[nouveau] shutting down: unloading GSP-RM\n");
    ret = nouveau_aros_shutdown(current_drm_device);
    if (ret < 0)
        bug("[nouveau] GSP-RM partially unloaded - far enough for the "
            "next boot to start it fresh\n");
    else if (ret > 0)
        bug("[nouveau] GSP-RM unloaded, RISC-V still active\n");
    else
        bug("[nouveau] GSP-RM unloaded, RISC-V halted\n");
}

/* libdrm_nouveau's log (libdrm/nouveau/private.h), to the DRM log */
void nouveau_compat_log(const char *fmt, ...)
{
    char buf[256];
    va_list ap;

    va_start(ap, fmt);
    vsnprintk(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    drm_compat_log("%s", buf);
}
