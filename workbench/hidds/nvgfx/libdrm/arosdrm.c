/*
    Copyright 2009-2027, The AROS Development Team. All rights reserved.
*/

#include <aros/debug.h>

#include <libdrm/arosdrm.h>

#include <linux/kernel.h>
#include <linux/slab.h>
#include <linux/err.h>
#include <linux/spinlock.h>

#include <drm/drm_drv.h>
#include <drm/drm_gem.h>
#include <drm/drm_file.h>
#include <drm/drm_ioctl.h>
#include <uapi/drm/nouveau_drm.h>

#include <xf86drm.h>
#include <linux/pci.h>

#include <drm-aros/drm_aros_libdrm.h>
#include <drm-aros/drm_aros_diag.h>

/*
 * The nouveau side of the in-process libdrm. The file table, drmOpen(),
 * the ioctls of the DRM core and the KMS wrappers are drm.library's
 * (drm-aros/drm_aros_libdrm.h); what is here is what only this driver has.
 */

void *drm_gem_nouveau_mmap(struct drm_device *dev, struct drm_file *f, uint32_t handle, VOID (*unmapped)(APTR), APTR data);
void drm_gem_nouveau_munmap(struct drm_device *dev, struct drm_file *f, uint32_t handle);
BOOL drm_nouveau_get_monitor_name(struct drm_device *dev, uint32_t connector_id, char *name, int namelen);
int nouveau_abi16_ioctl(struct drm_file *filp, void __user *user, u32 size);

extern struct drm_device *current_drm_device;

static int nouveau_libdrm_ioctl(struct drm_device *dev, struct drm_file *file, unsigned int nr, void *arg, unsigned long size)
{
    /* the NVIF channel is dispatched ahead of the table in the driver too */
    if (nr == DRM_COMMAND_BASE + DRM_NOUVEAU_NVIF)
        return nouveau_abi16_ioctl(file, arg, size);

    return DRM_AROS_IOCTL_DEFAULT;
}

/* attached to the device once it has been probed (drm-aros/nouveau/nouveau_aros_init.c) */
const struct drm_aros_libdrm_ops nouveau_libdrm_ops =
{
    .ioctl = nouveau_libdrm_ioctl,
    .flags = DRM_AROS_LIBDRM_LOG_FAILURES,
};

/* The card the driver probed; drm-aros records it during bring-up. */
extern struct pci_dev *nouveau_aros_pdev;

int drmGetDevice2(int fd, uint32_t flags, drmDevicePtr *device)
{
    struct pci_dev *pdev = nouveau_aros_pdev;
    struct {
        drmDevice dev;
        drmPciBusInfo bus;
        drmPciDeviceInfo info;
    } *d;

    if (!drm_aros_fd_file(fd) || !pdev)
        return -ENODEV;

    d = kzalloc(sizeof(*d), GFP_KERNEL);
    if (!d)
        return -ENOMEM;

    d->dev.bustype = DRM_BUS_PCI;
    d->dev.businfo.pci = &d->bus;
    d->dev.deviceinfo.pci = &d->info;
    d->bus.domain = 0;
    d->bus.bus = pdev->bus ? pdev->bus->number : 0;
    d->bus.dev = PCI_SLOT(pdev->devfn);
    d->bus.func = PCI_FUNC(pdev->devfn);
    d->info.vendor_id = pdev->vendor;
    d->info.device_id = pdev->device;
    d->info.subvendor_id = pdev->subsystem_vendor;
    d->info.subdevice_id = pdev->subsystem_device;
    d->info.revision_id = pdev->revision;

    *device = &d->dev;
    return 0;
}

void drmFreeDevice(drmDevicePtr *device)
{
    if (device && *device)
    {
        kfree(*device);
        *device = NULL;
    }
}

int drm_gem_nouveau_selfsync(struct drm_device *dev, struct drm_file *f, uint32_t handle);
int drmNVGfxBoSelfSync(int fd, uint32_t handle)
{
    if (!drm_aros_fd_file(fd))
        return -EINVAL;
    return drm_gem_nouveau_selfsync(current_drm_device, drm_aros_fd_file(fd), handle);
}

void *drmMMap(int fd, uint32_t handle, VOID (*unmapped)(APTR), APTR data)
{
    if (!drm_aros_fd_file(fd))
        return NULL;
    return drm_gem_nouveau_mmap(current_drm_device, drm_aros_fd_file(fd), handle, unmapped, data);
}

void drmMUnmap(int fd, uint32_t handle)
{
    if (!drm_aros_fd_file(fd))
        return;
    drm_gem_nouveau_munmap(current_drm_device, drm_aros_fd_file(fd), handle);
}

BOOL drm_nouveau_get_chip_name(struct drm_device *dev, char *name, int namelen);

BOOL drmGetChipName(int fd, char *name, int namelen)
{
    if (!drm_aros_fd_file(fd))
        return FALSE;

    return drm_nouveau_get_chip_name(current_drm_device, name, namelen);
}

BOOL drmGetMonitorName(int fd, uint32_t connector_id, char *name, int namelen)
{
    if (!drm_aros_fd_file(fd))
        return FALSE;

    return drm_nouveau_get_monitor_name(current_drm_device, connector_id, name, namelen);
}
