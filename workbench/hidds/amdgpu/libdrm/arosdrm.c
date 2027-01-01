/*
    Copyright 2009-2027, The AROS Development Team. All rights reserved.
*/

#include <aros/debug.h>
#include <proto/exec.h>

#include <libdrm/arosdrm.h>

#include <linux/kernel.h>
#include <linux/slab.h>
#include <linux/err.h>

#include <drm/drm_drv.h>
#include <drm/drm_gem.h>
#include <drm/drm_file.h>
#include <drm/drm_ioctl.h>

#include <xf86drm.h>
#include <linux/pci.h>

#include <drm-aros/drm_aros_libdrm.h>
#include <drm-aros/drm_aros_diag.h>

/*
 * The amdgpu side of the in-process libdrm. The file table, drmOpen(), the
 * ioctls of the DRM core and the KMS wrappers are drm.library's
 * (drm-aros/drm_aros_libdrm.h); what is here is what only this driver has.
 */

void *drm_gem_amdgpu_mmap(struct drm_device *dev, struct drm_file *f, uint32_t handle);
void drm_gem_amdgpu_munmap(struct drm_device *dev, struct drm_file *f, uint32_t handle);

#define drm_file_dev(file)  ((file)->minor->dev)

/* drm-aros/amdgpu_aros_init.c */
int amdgpu_aros_card_count(void);
struct drm_device *amdgpu_aros_card_drm(int card);
int amdgpu_aros_drm_card(struct drm_device *ddev);

/* the capabilities this driver reports */
static int drm_getcap(struct drm_device *dev, struct drm_get_cap *req)
{
    switch (req->capability)
    {
        case DRM_CAP_DUMB_BUFFER:           req->value = 1; break;
        case DRM_CAP_DUMB_PREFERRED_DEPTH:  req->value = 24; break;
        case DRM_CAP_DUMB_PREFER_SHADOW:    req->value = 0; break;
        case DRM_CAP_PRIME:                 req->value = 0; break;
        case DRM_CAP_TIMESTAMP_MONOTONIC:   req->value = 1; break;
        case DRM_CAP_ADDFB2_MODIFIERS:      req->value = 1; break;
        case DRM_CAP_SYNCOBJ:               req->value = 1; break;
        case DRM_CAP_SYNCOBJ_TIMELINE:      req->value = 1; break;
        case DRM_CAP_CURSOR_WIDTH:
        case DRM_CAP_CURSOR_HEIGHT:         req->value = 64; break;
        default:                            req->value = 0; return -EINVAL;
    }
    return 0;
}

static int amdgpu_libdrm_ioctl(struct drm_device *dev, struct drm_file *file, unsigned int nr, void *arg, unsigned long size)
{
    switch (nr)
    {
        case DRM_IOCTL_NR(DRM_IOCTL_GET_CAP):
            return drm_getcap(dev, arg);

        /* sync objects and buffers are not passed between clients as files */
        case DRM_IOCTL_NR(DRM_IOCTL_SYNCOBJ_HANDLE_TO_FD):
        case DRM_IOCTL_NR(DRM_IOCTL_SYNCOBJ_FD_TO_HANDLE):
            return -ENOSYS;
    }

    return DRM_AROS_IOCTL_DEFAULT;
}

/* attached to each device once it has been probed (drm-aros/amdgpu_aros_init.c) */
const struct drm_aros_libdrm_ops amdgpu_libdrm_ops =
{
    .ioctl = amdgpu_libdrm_ioctl,
};

void *drmMMap(int fd, uint32_t handle, VOID (*unmapped)(APTR), APTR data)
{
    if (!drm_aros_fd_file(fd))
        return NULL;
    return (void *)drm_aros_call(drm_gem_amdgpu_mmap, (IPTR)drm_file_dev(drm_aros_fd_file(fd)), (IPTR)drm_aros_fd_file(fd), handle, 0);
}

void drmMUnmap(int fd, uint32_t handle)
{
    if (!drm_aros_fd_file(fd))
        return;
    drm_aros_call(drm_gem_amdgpu_munmap, (IPTR)drm_file_dev(drm_aros_fd_file(fd)), (IPTR)drm_aros_fd_file(fd), handle, 0);
}

BOOL drmGetChipName(int fd, char *name, int namelen)
{
    return FALSE;
}

BOOL drmGetMonitorName(int fd, uint32_t connector_id, char *name, int namelen)
{
    return FALSE;
}

/* --- the rest of libdrm's interface the amdgpu winsys uses ---------------- */

int drmGetDevice2(int fd, uint32_t flags, drmDevicePtr *device)
{
    struct drm_device *dev = drm_aros_fd_device(fd);
    struct pci_dev *pdev;
    drmDevicePtr d;

    if (!dev || !dev->dev || !dev_is_pci(dev->dev))
        return -ENODEV;
    pdev = to_pci_dev(dev->dev);

    d = kzalloc(sizeof(*d) + sizeof(drmPciBusInfo) + sizeof(drmPciDeviceInfo) + 2 * sizeof(char *) + 32, GFP_KERNEL);
    if (!d)
        return -ENOMEM;
    d->businfo.pci = (drmPciBusInfoPtr)(d + 1);
    d->deviceinfo.pci = (drmPciDeviceInfoPtr)(d->businfo.pci + 1);
    d->nodes = (char **)(d->deviceinfo.pci + 1);
    d->nodes[DRM_NODE_PRIMARY] = (char *)(d->nodes + 2);
    snprintf(d->nodes[DRM_NODE_PRIMARY], 32, "/dev/dri/card%d", amdgpu_aros_drm_card(dev));
    d->available_nodes = 1 << DRM_NODE_PRIMARY;
    d->bustype = DRM_BUS_PCI;
    d->businfo.pci->domain = 0;
    d->businfo.pci->bus = pdev->bus->number;
    d->businfo.pci->dev = PCI_SLOT(pdev->devfn);
    d->businfo.pci->func = PCI_FUNC(pdev->devfn);
    d->deviceinfo.pci->vendor_id = pdev->vendor;
    d->deviceinfo.pci->device_id = pdev->device;
    d->deviceinfo.pci->subvendor_id = pdev->subsystem_vendor;
    d->deviceinfo.pci->subdevice_id = pdev->subsystem_device;
    d->deviceinfo.pci->revision_id = pdev->revision;
    *device = d;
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

int drmGetNodeTypeFromFd(int fd)
{
    return DRM_NODE_PRIMARY;
}

char *drmGetPrimaryDeviceNameFromFd(int fd)
{
    char *name = kmalloc(16, GFP_KERNEL);

    if (name)
        strcpy(name, "/dev/dri/card0");
    return name;
}

/* No render nodes on AROS; the amdgpu winsys only asks for one after a
 * failed EACCES open of a primary node, which cannot happen here either. */
char *drmGetRenderDeviceNameFromFd(int fd)
{
    return NULL;
}

char *drmGetFormatModifierName(uint64_t modifier)
{
    return NULL;
}

void drmMsg(const char *format, ...)
{
    char buf[256];
    va_list ap;

    va_start(ap, format);
    vsnprintf(buf, sizeof(buf), format, ap);
    va_end(ap);
    drm_compat_log("[libdrm] %s", buf);
}

