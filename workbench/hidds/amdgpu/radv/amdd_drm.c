/*
    Copyright 2026, The AROS Development Team. All rights reserved.

    radv.amdd's libdrm: the drm* calls its copy of libdrm_amdgpu
    (libdrm/amdgpu), Mesa's amd/common DRM layer and the Vulkan runtime's
    syncobj code make, answered through the driver's DRM entry table
    (libdrm/drm_entry.h). Each drmOpen() is a DRM client of its own.

    The kernel driver is built with the C library's <errno.h>, so its
    error numbers are the callers'. Return values follow the driver's
    in-process libdrm (libdrm/arosdrm.c), which libdrm_amdgpu and Mesa's
    drm_ioctl() on AROS are written against: the negative errno. errno is
    set as well, which the runtime's syncobj code tests for ETIME.

    There are no device nodes: a card is described with the node names
    a Linux card would have, and nothing opens them: a card is
    opened by its bus ID (drmOpenDevice()), and a device ID is made of its
    PCI address. The driver may run several cards; while an instance
    enumerates, only its own is listed (amdd_drm_select()). There are no
    sync files or dma-bufs either; what exports or imports one fails.
*/

#include <aros/debug.h>
#include <proto/exec.h>
#include <errno.h>
#include <stddef.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <xf86drm.h>
#include <libdrm/drm_entry.h>

#include "amdd_vulkan.h"

const struct amdgpu_drm_entry *amdd_drm;

/* ---- results ---- */

/*
 * The kernel driver is built with <errno.h> of the C library (include/linux/errno.h
 * only adds what that lacks), so its error numbers are the ones Mesa tests:
 * a negative result is returned as it is and copied to errno.
 */
static int amdd_result(int ret)
{
    if (ret < 0)
        errno = -ret;
    return ret;
}

/* ---- device access ---- */

#define ENTRY_HAS(entry) \
    (amdd_drm && amdd_drm->size >= offsetof(struct amdgpu_drm_entry, entry) + sizeof(amdd_drm->entry) \
     && amdd_drm->entry)

int drmOpen(const char *name, const char *busid)
{
    (void)name;
    if (!amdd_drm)
        return -ENODEV;
    if (busid && *busid && ENTRY_HAS(open_busid))
        return amdd_result(amdd_drm->open_busid(busid));
    return amdd_result(amdd_drm->open());
}

int drmClose(int fd)
{
    if (!amdd_drm)
        return -ENODEV;
    return amdd_result(amdd_drm->close(fd));
}

int drmDupFd(int fd)
{
    if (!amdd_drm || amdd_drm->size < offsetof(struct amdgpu_drm_entry, dup) + sizeof(amdd_drm->dup)
        || !amdd_drm->dup)
        return -ENOSYS;
    return amdd_result(amdd_drm->dup(fd));
}

int drmIoctl(int fd, unsigned long request, void *arg)
{
    if (!amdd_drm)
    {
        errno = ENODEV;
        return -ENODEV;
    }
    return amdd_result(amdd_drm->ioctl(fd, request, arg));
}

/* what needs a sync file or a dma-buf */
static int amdd_nosys(void)
{
    errno = ENOSYS;
    return -ENOSYS;
}

static int amdd_command(int fd, unsigned long index, void *data, unsigned long size)
{
    if (!amdd_drm)
        return -ENODEV;
    return amdd_result(amdd_drm->command(fd, index, data, size));
}

int drmCommandNone(int fd, unsigned long index)
{
    return amdd_command(fd, index, NULL, 0);
}

int drmCommandRead(int fd, unsigned long index, void *data, unsigned long size)
{
    return amdd_command(fd, index, data, size);
}

int drmCommandWrite(int fd, unsigned long index, void *data, unsigned long size)
{
    return amdd_command(fd, index, data, size);
}

int drmCommandWriteRead(int fd, unsigned long index, void *data, unsigned long size)
{
    return amdd_command(fd, index, data, size);
}

drmVersionPtr drmGetVersion(int fd)
{
    struct { drmVersion v; char name[64]; } *ver;

    if (!amdd_drm)
        return NULL;
    ver = calloc(1, sizeof(*ver));
    if (!ver)
        return NULL;
    if (amdd_drm->get_version(fd, &ver->v.version_major, &ver->v.version_minor,
                              &ver->v.version_patchlevel, ver->name, sizeof(ver->name)))
    {
        free(ver);
        return NULL;
    }
    ver->v.name = ver->name;
    ver->v.name_len = strlen(ver->name);
    ver->v.date = ver->v.desc = (char *)"";
    return &ver->v;
}

void drmFreeVersion(drmVersionPtr ver)
{
    free(ver);
}

int drmGetCap(int fd, uint64_t capability, uint64_t *value)
{
    struct drm_get_cap req = { .capability = capability };
    int ret = drmIoctl(fd, DRM_IOCTL_GET_CAP, &req);

    if (ret == 0)
        *value = req.value;
    return ret;
}

int drmGetMagic(int fd, drm_magic_t *magic)
{
    (void)fd;
    *magic = 0;
    return -EINVAL;
}

/* ---- device enumeration: the cards the driver runs ---- */

/* A card's node names carry its PCI address: libdrm_amdgpu tells one
   device from another by the primary node's name */
#define NODE_NAME_LEN   48

static void node_name(const struct amdgpu_drm_pci_info *info, BOOL render, char *name)
{
    snprintf(name, NODE_NAME_LEN, "/dev/dri/by-path/pci-%04x:%02x:%02x.%d-%s", (unsigned)info->domain,
             (unsigned)info->bus, (unsigned)info->dev, (unsigned)info->func, render ? "render" : "card");
}

static char *node_name_of_fd(int fd, BOOL render)
{
    struct amdgpu_drm_pci_info info;
    char name[NODE_NAME_LEN];

    if (!amdd_drm || amdd_drm->get_pci_info(fd, &info))
        return NULL;
    node_name(&info, render, name);
    return strdup(name);
}

/* The card an enumeration is for, NULL for all of them (radv_vulkan.c
   holds its lock around an enumeration) */
static const char *amdd_selected;

void amdd_drm_select(const char *busid)
{
    amdd_selected = (busid && *busid) ? busid : NULL;
}

static int device_describe(int fd, drmDevicePtr *out)
{
    struct amdgpu_drm_pci_info info;
    struct {
        drmDevice dev;
        drmPciBusInfo bus;
        drmPciDeviceInfo pci;
        char *nodes[DRM_NODE_MAX];
        char primary[NODE_NAME_LEN], render[NODE_NAME_LEN];
    } *d;

    if (!amdd_drm || amdd_drm->get_pci_info(fd, &info))
        return -ENODEV;
    d = calloc(1, sizeof(*d));
    if (!d)
        return -ENOMEM;
    node_name(&info, FALSE, d->primary);
    node_name(&info, TRUE, d->render);
    d->nodes[DRM_NODE_PRIMARY] = d->primary;
    d->nodes[DRM_NODE_RENDER] = d->render;
    d->dev.nodes = d->nodes;
    d->dev.available_nodes = (1 << DRM_NODE_PRIMARY) | (1 << DRM_NODE_RENDER);
    d->dev.bustype = DRM_BUS_PCI;
    d->dev.businfo.pci = &d->bus;
    d->dev.deviceinfo.pci = &d->pci;
    d->bus.domain = info.domain;
    d->bus.bus = info.bus;
    d->bus.dev = info.dev;
    d->bus.func = info.func;
    d->pci.vendor_id = info.vendor_id;
    d->pci.device_id = info.device_id;
    d->pci.subvendor_id = info.subvendor_id;
    d->pci.subdevice_id = info.subdevice_id;
    d->pci.revision_id = info.revision_id;
    *out = &d->dev;
    return 0;
}

/* A card's bus ID as the driver names it */
static void device_busid(const drmPciBusInfo *bus, char *busid, int len)
{
    snprintf(busid, len, "%04x:%02x:%02x.%d", (unsigned)bus->domain, (unsigned)bus->bus,
             (unsigned)bus->dev, (unsigned)bus->func);
}

int drmOpenDevice(drmDevicePtr device)
{
    char busid[32];

    if (!device || device->bustype != DRM_BUS_PCI)
        return -ENODEV;
    device_busid(device->businfo.pci, busid, sizeof(busid));
    return drmOpen("amdgpu", busid);
}

/* Never 0: bus 0 device 0 is not a card, and 0 is "no device" to callers */
dev_t drmDeviceId(drmDevicePtr device)
{
    const drmPciBusInfo *bus = device->businfo.pci;

    return (dev_t)(((unsigned)bus->domain << 16) | ((unsigned)bus->bus << 8)
                   | ((unsigned)bus->dev << 3) | (unsigned)bus->func);
}

/* The n-th running card, described; -ENODEV past the last */
static int device_of_card(int card, drmDevicePtr *out)
{
    char busid[32];
    int fd, ret;

    if (ENTRY_HAS(card_busid))
    {
        if (amdd_drm->card_busid(card, busid, sizeof(busid)))
            return -ENODEV;
    }
    else if (card == 0)
        busid[0] = 0;
    else
        return -ENODEV;

    fd = drmOpen("amdgpu", busid);
    if (fd < 0)
        return -ENODEV;
    ret = device_describe(fd, out);
    drmClose(fd);
    return ret;
}

int drmGetDevice2(int fd, uint32_t flags, drmDevicePtr *device)
{
    (void)flags;
    return device_describe(fd, device);
}

int drmGetDevices2(uint32_t flags, drmDevicePtr devices[], int max_devices)
{
    int card, n = 0;

    (void)flags;
    for (card = 0; n < max_devices; card++)
    {
        drmDevicePtr dev = NULL;
        char busid[32];

        if (device_of_card(card, &dev))
            break;
        device_busid(dev->businfo.pci, busid, sizeof(busid));
        if (amdd_selected && strcmp(amdd_selected, busid))
        {
            drmFreeDevice(&dev);
            continue;
        }
        devices[n++] = dev;
    }
    return n;
}

int drmGetDeviceFromDevId(dev_t find_rdev, uint32_t flags, drmDevicePtr *device)
{
    int card;

    (void)flags;
    for (card = 0; ; card++)
    {
        drmDevicePtr dev = NULL;

        if (device_of_card(card, &dev))
            return -ENODEV;
        if (drmDeviceId(dev) == find_rdev)
        {
            *device = dev;
            return 0;
        }
        drmFreeDevice(&dev);
    }
}

void drmFreeDevice(drmDevicePtr *device)
{
    if (device && *device)
    {
        free(*device);
        *device = NULL;
    }
}

void drmFreeDevices(drmDevicePtr devices[], int count)
{
    int i;

    for (i = 0; i < count; i++)
        drmFreeDevice(&devices[i]);
}

int drmGetNodeTypeFromFd(int fd)
{
    (void)fd;
    return DRM_NODE_RENDER;
}

char *drmGetDeviceNameFromFd2(int fd)
{
    return node_name_of_fd(fd, TRUE);
}

char *drmGetPrimaryDeviceNameFromFd(int fd)
{
    return node_name_of_fd(fd, FALSE);
}

char *drmGetRenderDeviceNameFromFd(int fd)
{
    return node_name_of_fd(fd, TRUE);
}

char *drmGetFormatModifierName(uint64_t modifier)
{
    (void)modifier;
    return NULL;
}

void drmMsg(const char *format, ...)
{
    char buf[256];
    va_list ap;

    va_start(ap, format);
    vsnprintf(buf, sizeof(buf), format, ap);
    va_end(ap);
    amdd_log("[libdrm] %s", buf);
}

/* ---- buffer objects ---- */

void *drmMMap(int fd, uint32_t handle, VOID (*unmapped)(APTR), APTR data)
{
    (void)unmapped; (void)data;
    if (!amdd_drm)
        return NULL;
    return amdd_drm->map(fd, handle);
}

void drmMUnmap(int fd, uint32_t handle)
{
    if (amdd_drm)
        amdd_drm->unmap(fd, handle);
}

int drmCloseBufferHandle(int fd, uint32_t handle)
{
    struct drm_gem_close args = { .handle = handle };

    return drmIoctl(fd, DRM_IOCTL_GEM_CLOSE, &args);
}

int drmPrimeHandleToFD(int fd, uint32_t handle, uint32_t flags, int *prime_fd)
{
    (void)fd; (void)handle; (void)flags; (void)prime_fd;
    return amdd_nosys();
}

int drmPrimeFDToHandle(int fd, int prime_fd, uint32_t *handle)
{
    (void)fd; (void)prime_fd; (void)handle;
    return amdd_nosys();
}

/* ---- sync objects: the ioctl sequences of libdrm's xf86drm.c ---- */

int drmSyncobjCreate(int fd, uint32_t flags, uint32_t *handle)
{
    struct drm_syncobj_create args = { .flags = flags };
    int ret = drmIoctl(fd, DRM_IOCTL_SYNCOBJ_CREATE, &args);

    if (ret == 0)
        *handle = args.handle;
    return ret;
}

int drmSyncobjDestroy(int fd, uint32_t handle)
{
    struct drm_syncobj_destroy args = { .handle = handle };

    return drmIoctl(fd, DRM_IOCTL_SYNCOBJ_DESTROY, &args);
}

int drmSyncobjHandleToFD(int fd, uint32_t handle, int *obj_fd)
{
    (void)fd; (void)handle; (void)obj_fd;
    return amdd_nosys();
}

int drmSyncobjFDToHandle(int fd, int obj_fd, uint32_t *handle)
{
    (void)fd; (void)obj_fd; (void)handle;
    return amdd_nosys();
}

int drmSyncobjImportSyncFile(int fd, uint32_t handle, int sync_file_fd)
{
    (void)fd; (void)handle; (void)sync_file_fd;
    return amdd_nosys();
}

int drmSyncobjExportSyncFile(int fd, uint32_t handle, int *sync_file_fd)
{
    (void)fd; (void)handle; (void)sync_file_fd;
    return amdd_nosys();
}

int drmSyncobjEventfd(int fd, uint32_t handle, uint64_t point, int ev_fd, uint32_t flags)
{
    (void)fd; (void)handle; (void)point; (void)ev_fd; (void)flags;
    return amdd_nosys();
}

int drmSyncobjWait(int fd, uint32_t *handles, unsigned num_handles,
                   int64_t timeout_nsec, unsigned flags, uint32_t *first_signaled)
{
    struct drm_syncobj_wait args = {
        .handles = (uintptr_t)handles,
        .timeout_nsec = timeout_nsec,
        .count_handles = num_handles,
        .flags = flags,
    };
    int ret = drmIoctl(fd, DRM_IOCTL_SYNCOBJ_WAIT, &args);

    if (ret == 0 && first_signaled)
        *first_signaled = args.first_signaled;
    return ret;
}

int drmSyncobjReset(int fd, const uint32_t *handles, uint32_t handle_count)
{
    struct drm_syncobj_array args = { .handles = (uintptr_t)handles, .count_handles = handle_count };

    return drmIoctl(fd, DRM_IOCTL_SYNCOBJ_RESET, &args);
}

int drmSyncobjSignal(int fd, const uint32_t *handles, uint32_t handle_count)
{
    struct drm_syncobj_array args = { .handles = (uintptr_t)handles, .count_handles = handle_count };

    return drmIoctl(fd, DRM_IOCTL_SYNCOBJ_SIGNAL, &args);
}

int drmSyncobjTimelineSignal(int fd, const uint32_t *handles, uint64_t *points, uint32_t handle_count)
{
    struct drm_syncobj_timeline_array args = {
        .handles = (uintptr_t)handles, .points = (uintptr_t)points, .count_handles = handle_count,
    };

    return drmIoctl(fd, DRM_IOCTL_SYNCOBJ_TIMELINE_SIGNAL, &args);
}

int drmSyncobjTimelineWait(int fd, uint32_t *handles, uint64_t *points, unsigned num_handles,
                           int64_t timeout_nsec, unsigned flags, uint32_t *first_signaled)
{
    struct drm_syncobj_timeline_wait args = {
        .handles = (uintptr_t)handles, .points = (uintptr_t)points,
        .timeout_nsec = timeout_nsec, .count_handles = num_handles, .flags = flags,
    };
    int ret = drmIoctl(fd, DRM_IOCTL_SYNCOBJ_TIMELINE_WAIT, &args);

    if (ret == 0 && first_signaled)
        *first_signaled = args.first_signaled;
    return ret;
}

int drmSyncobjQuery2(int fd, uint32_t *handles, uint64_t *points, uint32_t handle_count, uint32_t flags)
{
    struct drm_syncobj_timeline_array args = {
        .handles = (uintptr_t)handles, .points = (uintptr_t)points,
        .count_handles = handle_count, .flags = flags,
    };

    return drmIoctl(fd, DRM_IOCTL_SYNCOBJ_QUERY, &args);
}

int drmSyncobjQuery(int fd, uint32_t *handles, uint64_t *points, uint32_t handle_count)
{
    return drmSyncobjQuery2(fd, handles, points, handle_count, 0);
}

int drmSyncobjTransfer(int fd, uint32_t dst_handle, uint64_t dst_point,
                       uint32_t src_handle, uint64_t src_point, uint32_t flags)
{
    struct drm_syncobj_transfer args = {
        .src_handle = src_handle, .dst_handle = dst_handle,
        .src_point = src_point, .dst_point = dst_point, .flags = flags,
    };

    return drmIoctl(fd, DRM_IOCTL_SYNCOBJ_TRANSFER, &args);
}
