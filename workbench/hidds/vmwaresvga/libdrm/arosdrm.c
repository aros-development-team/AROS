/*
    Copyright 2009-2027, The AROS Development Team. All rights reserved.
*/

#include <aros/debug.h>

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
 * The vmwgfx side of the in-process libdrm. The file table, drmOpen(), the
 * ioctls of the DRM core and the KMS wrappers are drm.library's
 * (drm-aros/drm_aros_libdrm.h); what is here is what only this driver has.
 */

void *drm_gem_vmw_mmap(struct drm_device *dev, struct drm_file *f, uint32_t handle);
void drm_gem_vmw_munmap(struct drm_device *dev, struct drm_file *f, uint32_t handle);

extern struct drm_device *current_drm_device;

static int vmwgfx_libdrm_ioctl(struct drm_device *dev, struct drm_file *file, unsigned int nr, void *arg, unsigned long size)
{
    /* The hidd does not wait for the simulated vblank: it is told that
       there is none and does not wait. */
    if (nr == DRM_IOCTL_NR(DRM_IOCTL_WAIT_VBLANK))
        return -ENOSYS;

    return DRM_AROS_IOCTL_DEFAULT;
}

/* attached to the device once it has been probed (drm-aros/vmwgfx_aros_init.c) */
const struct drm_aros_libdrm_ops vmwgfx_libdrm_ops =
{
    .ioctl = vmwgfx_libdrm_ioctl,
    .flags = DRM_AROS_LIBDRM_LOG_FAILURES,
};

void *drmMMap(int fd, uint32_t handle, VOID (*unmapped)(APTR), APTR data)
{
    if (!drm_aros_fd_file(fd))
        return NULL;
    return drm_gem_vmw_mmap(current_drm_device, drm_aros_fd_file(fd), handle);
}

void drmMUnmap(int fd, uint32_t handle)
{
    if (!drm_aros_fd_file(fd))
        return;
    drm_gem_vmw_munmap(current_drm_device, drm_aros_fd_file(fd), handle);
}

BOOL drmGetChipName(int fd, char *name, int namelen)
{
    return FALSE;
}

BOOL drmGetMonitorName(int fd, uint32_t connector_id, char *name, int namelen)
{
    return FALSE;
}
