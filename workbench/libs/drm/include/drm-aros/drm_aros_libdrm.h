/*
    Copyright (C) 2026-2027, The AROS Development Team. All rights reserved.
*/

#ifndef _DRM_AROS_LIBDRM_
#define _DRM_AROS_LIBDRM_

/*
    The in-process libdrm of drm.library (libdrm/arosdrm.h, xf86drm.h): file
    descriptors are slots of a table in the library, drmOpen() finds the
    device among those the drivers have registered with drm_dev_register(),
    and the ioctls are calls into the DRM core and the driver.

    What a driver adds is declared here.
*/

#include <exec/types.h>

struct drm_device;
struct drm_file;

/* returned by drm_aros_libdrm_ops.ioctl for a request it leaves to the library */
#define DRM_AROS_IOCTL_DEFAULT      0x7fffffff

struct drm_aros_libdrm_ops
{
    /*
     * Called first for every request on a file of the driver's device. nr
     * is the command number of the request (DRM_IOCTL_NR()); the driver's
     * own commands start at DRM_COMMAND_BASE. Returns the result, or
     * DRM_AROS_IOCTL_DEFAULT to have the library answer: the DRM core's
     * handler for a core request, the driver's ioctl table for a command.
     */
    int (*ioctl)(struct drm_device *dev, struct drm_file *file, unsigned int nr, void *arg, unsigned long size);

    unsigned int flags;             /* DRM_AROS_LIBDRM_* */
};

#define DRM_AROS_LIBDRM_LOG_FAILURES    (1 << 0)    /* a failed request is written to the log */

/* Attach ops to a device; before or after it is registered */
void drm_aros_libdrm_set_ops(struct drm_device *dev, const struct drm_aros_libdrm_ops *ops);

/* The DRM file and device behind a descriptor, NULL for one that is not open */
struct drm_file *drm_aros_fd_file(int fd);
struct drm_device *drm_aros_fd_device(int fd);

/*
 * A registered device by the name of its driver and its bus ID
 * ("0000:03:00.0", with or without a "pci:" prefix). Either may be NULL or
 * empty: then the first device that fits the other is returned.
 */
struct drm_device *drm_aros_find_device(const char *driver, const char *busid);

/*
 * Call func(a, b, c, d) on a stack of the size the Linux code expects, if
 * the caller's is smaller (input.device and the like have a few tens of KB).
 * The ioctls go through this already; it is for a driver's own entry points.
 */
IPTR drm_aros_call(APTR func, IPTR a, IPTR b, IPTR c, IPTR d);

#endif /* _DRM_AROS_LIBDRM_ */
