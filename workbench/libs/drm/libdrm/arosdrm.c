/*
    Copyright 2009-2027, The AROS Development Team. All rights reserved.
*/

#include <aros/debug.h>
#include <aros/symbolsets.h>
#include <proto/exec.h>
#include <exec/memory.h>

#include <libdrm/arosdrm.h>

#include <linux/kernel.h>
#include <linux/slab.h>
#include <linux/err.h>
#include <linux/pci.h>

#include <drm/drm_drv.h>
#include <drm/drm_gem.h>
#include <drm/drm_file.h>
#include <drm/drm_ioctl.h>

#include "drm_crtc_internal.h"
#include "drm_internal.h"
#include <xf86drm.h>

#include <drm-compat/drm_compat_funcs.h>
#include <drm-aros/drm_aros_pci.h>
#include <drm-aros/drm_aros_libdrm.h>

/*
 * The in-process libdrm: what a program gets from the device node of a DRM
 * driver on Linux, it gets here by calls. The devices are those the drivers
 * registered with drm_dev_register(), a file descriptor is a slot in the
 * table below, and an ioctl is a call of the DRM core's handler or of the
 * driver's.
 */

#define drm_file_dev(file)  ((file)->minor->dev)

/* --- registered devices -------------------------------------------------- */

static struct drm_aros_card
{
    struct drm_device *dev;
    const struct drm_aros_libdrm_ops *ops;
    BOOL registered;
} drm_aros_devs[DRM_AROS_MAX_CARDS];
static struct SignalSemaphore drm_devs_lock;

static struct drm_aros_card *drm_aros_card_of(struct drm_device *dev, BOOL create)
{
    struct drm_aros_card *free = NULL;
    int i;

    for (i = 0; i < DRM_AROS_MAX_CARDS; i++)
    {
        if (drm_aros_devs[i].dev == dev)
            return &drm_aros_devs[i];
        if (!drm_aros_devs[i].dev && !free)
            free = &drm_aros_devs[i];
    }
    if (create && free)
    {
        free->dev = dev;
        free->ops = NULL;
        free->registered = FALSE;
    }
    return create ? free : NULL;
}

/* drm_dev_register() / drm_dev_unregister() */
void drm_aros_device_add(struct drm_device *dev)
{
    struct drm_aros_card *card;

    ObtainSemaphore(&drm_devs_lock);
    card = drm_aros_card_of(dev, TRUE);
    if (card)
        card->registered = TRUE;
    ReleaseSemaphore(&drm_devs_lock);
}

void drm_aros_device_remove(struct drm_device *dev)
{
    struct drm_aros_card *card;

    ObtainSemaphore(&drm_devs_lock);
    card = drm_aros_card_of(dev, FALSE);
    if (card)
        card->dev = NULL;
    ReleaseSemaphore(&drm_devs_lock);
}

void drm_aros_libdrm_set_ops(struct drm_device *dev, const struct drm_aros_libdrm_ops *ops)
{
    struct drm_aros_card *card;

    ObtainSemaphore(&drm_devs_lock);
    card = drm_aros_card_of(dev, TRUE);
    if (card)
        card->ops = ops;
    ReleaseSemaphore(&drm_devs_lock);
}

static const struct drm_aros_libdrm_ops *drm_aros_ops(struct drm_device *dev)
{
    struct drm_aros_card *card = drm_aros_card_of(dev, FALSE);

    return card ? card->ops : NULL;
}

struct drm_device *drm_aros_find_device(const char *driver, const char *busid)
{
    struct drm_device *found = NULL;
    int i;

    if (busid && !strncmp(busid, "pci:", 4))
        busid += 4;
    if (busid && !*busid)
        busid = NULL;
    if (driver && !*driver)
        driver = NULL;

    ObtainSemaphore(&drm_devs_lock);
    for (i = 0; i < DRM_AROS_MAX_CARDS && !found; i++)
    {
        struct drm_device *dev = drm_aros_devs[i].dev;

        if (!dev || !drm_aros_devs[i].registered || !dev->driver)
            continue;
        if (driver && strcmp(driver, dev->driver->name))
            continue;
        if (busid && (!dev->dev || strcmp(busid, dev_name(dev->dev))))
            continue;
        found = dev;
    }
    ReleaseSemaphore(&drm_devs_lock);

    return found;
}

/* --- file descriptors ---------------------------------------------------- */

#define MAX_DRM_FILES 128
/* fds are slots here; a dup'd fd shares its source's drm_file, which is
   freed when the last slot naming it is closed */
static struct drm_file *drm_files[MAX_DRM_FILES] = { NULL };
static struct SignalSemaphore drm_files_lock;

struct drm_file *drm_aros_fd_file(int fd)
{
    return (fd >= 0 && fd < MAX_DRM_FILES) ? drm_files[fd] : NULL;
}

struct drm_device *drm_aros_fd_device(int fd)
{
    struct drm_file *file = drm_aros_fd_file(fd);

    return file ? drm_file_dev(file) : NULL;
}

int drmOpen(const char *name, const char *busid)
{
    struct drm_device *dev = drm_aros_find_device(name, busid);
    struct drm_file *file;
    int i;

    if (!dev)
        return -ENODEV;

    /* this can sleep, so the slot is taken afterwards */
    file = drm_file_alloc(dev->primary);
    if (IS_ERR(file))
        return PTR_ERR(file);

    ObtainSemaphore(&drm_files_lock);
    for (i = 0; i < MAX_DRM_FILES; i++)
    {
        if (drm_files[i] == NULL)
        {
            drm_files[i] = file;
            ReleaseSemaphore(&drm_files_lock);
            return i;
        }
    }
    ReleaseSemaphore(&drm_files_lock);

    drm_file_free(file);
    return -EMFILE;
}

int drmDupFd(int fd)
{
    int i;

    ObtainSemaphore(&drm_files_lock);
    if (fd < 0 || fd >= MAX_DRM_FILES || !drm_files[fd])
    {
        ReleaseSemaphore(&drm_files_lock);
        return -EBADF;
    }
    for (i = 0; i < MAX_DRM_FILES; i++)
    {
        if (drm_files[i] == NULL)
        {
            drm_files[i] = drm_files[fd];
            ReleaseSemaphore(&drm_files_lock);
            return i;
        }
    }
    ReleaseSemaphore(&drm_files_lock);

    return -EMFILE;
}

int drmClose(int fd)
{
    struct drm_file *f;
    BOOL last = TRUE;
    int i;

    ObtainSemaphore(&drm_files_lock);
    if (fd < 0 || fd >= MAX_DRM_FILES || !(f = drm_files[fd]))
    {
        ReleaseSemaphore(&drm_files_lock);
        return 0;
    }
    drm_files[fd] = NULL;
    for (i = 0; i < MAX_DRM_FILES; i++)
        if (drm_files[i] == f)
            last = FALSE;
    ReleaseSemaphore(&drm_files_lock);

    if (last)
        drm_file_free(f);
    return 0;
}

/* --- calls into the Linux code ------------------------------------------- */

#define DRM_STACK_SIZE  (256 * 1024)
#define DRM_STACK_MIN   (128 * 1024)

static struct SignalSemaphore drm_stack_lock;
static struct MinList drm_stack_pool;

static APTR drm_stack_get(void)
{
    struct MinNode *n;

    ObtainSemaphore(&drm_stack_lock);
    n = (struct MinNode *)REMHEAD((struct List *)&drm_stack_pool);
    ReleaseSemaphore(&drm_stack_lock);
    return n ? (APTR)n : AllocMem(DRM_STACK_SIZE, MEMF_ANY);
}

static void drm_stack_put(APTR stack)
{
    ObtainSemaphore(&drm_stack_lock);
    ADDHEAD((struct List *)&drm_stack_pool, (struct Node *)stack);
    ReleaseSemaphore(&drm_stack_lock);
}

/* the Linux code expects a kernel-sized stack; callers such as
   input.device have a few tens of KB */
IPTR drm_aros_call(APTR func, IPTR a, IPTR b, IPTR c, IPTR d)
{
    struct Task *me = FindTask(NULL);
    UBYTE *sp = (UBYTE *)__builtin_frame_address(0);
    struct StackSwapStruct sss;
    struct StackSwapArgs args;
    APTR stack;
    IPTR ret;

    if (sp - (UBYTE *)me->tc_SPLower >= DRM_STACK_MIN || !(stack = drm_stack_get()))
        return ((IPTR (*)(IPTR, IPTR, IPTR, IPTR))func)(a, b, c, d);

    sss.stk_Lower = stack;
    sss.stk_Upper = (UBYTE *)stack + DRM_STACK_SIZE;
    sss.stk_Pointer = sss.stk_Upper;
    memset(&args, 0, sizeof(args));
    args.Args[0] = a;
    args.Args[1] = b;
    args.Args[2] = c;
    args.Args[3] = d;
    ret = NewStackSwap(&sss, func, &args);
    drm_stack_put(stack);
    return ret;
}

void drm_aros_libdrm_setup(void)
{
    InitSemaphore(&drm_devs_lock);
    InitSemaphore(&drm_files_lock);
    InitSemaphore(&drm_stack_lock);
    NEWLIST((struct List *)&drm_stack_pool);
}

/* --- the driver's own commands ------------------------------------------- */

static int drm_driver_ioctl_impl(int fd, unsigned long index, void *data, unsigned long size)
{
    struct drm_file *file = drm_aros_fd_file(fd);
    struct drm_device *dev;
    const struct drm_driver *drv;
    const struct drm_ioctl_desc *desc;
    const struct drm_aros_libdrm_ops *ops;

    if (!file)
        return -EINVAL;

    dev = drm_file_dev(file);
    ops = drm_aros_ops(dev);
    if (ops && ops->ioctl)
    {
        int ret = ops->ioctl(dev, file, DRM_COMMAND_BASE + index, data, size);

        if (ret != DRM_AROS_IOCTL_DEFAULT)
            return ret;
    }

    drv = dev->driver;
    if (!drv || !drv->ioctls)
        return -EINVAL;

    if (index >= drv->num_ioctls)
        return -EINVAL;
    desc = &drv->ioctls[index];
    if (!desc->func)
        return -EINVAL;

    return desc->func(dev, data, file);
}

static int drm_driver_ioctl(int fd, unsigned long index, void *data, unsigned long size)
{
    return (int)drm_aros_call(drm_driver_ioctl_impl, fd, index, (IPTR)data, size);
}

int drmCommandNone(int fd, unsigned long drmCommandIndex)
{
    return drm_driver_ioctl(fd, drmCommandIndex, NULL, 0);
}

int drmCommandRead(int fd, unsigned long drmCommandIndex, void *data, unsigned long size)
{
    return drm_driver_ioctl(fd, drmCommandIndex, data, size);
}

int drmCommandWrite(int fd, unsigned long drmCommandIndex, void *data, unsigned long size)
{
    return drm_driver_ioctl(fd, drmCommandIndex, data, size);
}

int drmCommandWriteRead(int fd, unsigned long drmCommandIndex, void *data, unsigned long size)
{
    return drm_driver_ioctl(fd, drmCommandIndex, data, size);
}

/* --- the core's requests -------------------------------------------------- */

drmVersionPtr drmGetVersion(int fd)
{
    static drmVersion ver;
    struct drm_device *dev = drm_aros_fd_device(fd);

    if (dev && dev->driver)
    {
        ver.version_major = dev->driver->major;
        ver.version_minor = dev->driver->minor;
        ver.version_patchlevel = dev->driver->patchlevel;
        ver.name = (char *)dev->driver->name;
        ver.name_len = strlen(ver.name);
    }
    else
    {
        memset(&ver, 0, sizeof(ver));
    }

    return &ver;
}

void drmFreeVersion(drmVersionPtr ptr)
{
}

int drmCreateContext(int fd, drm_context_t *handle)
{
    return 0;
}

int drmDestroyContext(int fd, drm_context_t handle)
{
    return 0;
}

/* DRM_IOCTL_VERSION: the lengths come back always, the strings when there is room */
static int drm_version_ioctl(struct drm_device *dev, struct drm_version *v)
{
    const struct drm_driver *drv = dev->driver;
    size_t len;

    v->version_major = drv->major;
    v->version_minor = drv->minor;
    v->version_patchlevel = drv->patchlevel;

    len = strlen(drv->name);
    if (v->name && v->name_len >= len)
        memcpy(v->name, drv->name, len);
    v->name_len = len;

    /* drivers no longer carry a date */
    v->date_len = 0;

    len = drv->desc ? strlen(drv->desc) : 0;
    if (v->desc && v->desc_len >= len && len)
        memcpy(v->desc, drv->desc, len);
    v->desc_len = len;

    return 0;
}

static int drm_getcap_ioctl(struct drm_device *dev, struct drm_get_cap *cap)
{
    cap->value = 0;
    switch (cap->capability)
    {
        case DRM_CAP_DUMB_BUFFER:
        case DRM_CAP_PRIME:
            return 0;
        case DRM_CAP_TIMESTAMP_MONOTONIC:
        case DRM_CAP_SYNCOBJ:
        case DRM_CAP_SYNCOBJ_TIMELINE:
            cap->value = 1;
            return 0;
        case DRM_CAP_CURSOR_WIDTH:
            cap->value = dev->mode_config.cursor_width ? dev->mode_config.cursor_width : 64;
            return 0;
        case DRM_CAP_CURSOR_HEIGHT:
            cap->value = dev->mode_config.cursor_height ? dev->mode_config.cursor_height : 64;
            return 0;
        default:
            return -EINVAL;
    }
}

/* dumb buffers: the driver's hooks, as the core's ioctls call them */
static int drm_dumb_create(struct drm_device *dev, void *arg, struct drm_file *file)
{
    if (!dev->driver->dumb_create)
        return -ENOSYS;
    return dev->driver->dumb_create(file, dev, arg);
}

static int drm_dumb_destroy(struct drm_device *dev, void *arg, struct drm_file *file)
{
    struct drm_mode_destroy_dumb *args = arg;

    return drm_gem_handle_delete(file, args->handle);
}

static int drmIoctl_impl(int fd, unsigned long request, void *arg)
{
    struct drm_file *file = drm_aros_fd_file(fd);
    const struct drm_aros_libdrm_ops *ops;
    struct drm_device *dev;
    unsigned int nr = DRM_IOCTL_NR(request);
    int ret = -EINVAL;

    if (!file)
        return ret;
    dev = drm_file_dev(file);
    ops = drm_aros_ops(dev);

    if (nr >= DRM_COMMAND_BASE && nr < DRM_COMMAND_END)
        return drm_driver_ioctl_impl(fd, nr - DRM_COMMAND_BASE, arg, _IOC_SIZE(request));

    do
    {
        ret = DRM_AROS_IOCTL_DEFAULT;
        if (ops && ops->ioctl)
            ret = ops->ioctl(dev, file, nr, arg, _IOC_SIZE(request));
        if (ret != DRM_AROS_IOCTL_DEFAULT)
        {
            /* the driver's own answer; it reports what it wants reported */
            if (ret != -EINTR && ret != -EAGAIN)
                return ret;
            continue;
        }

        /* by command number, as Linux does: AROS has two ioctl encodings */
        switch (nr)
        {
            case DRM_IOCTL_NR(DRM_IOCTL_VERSION):         ret = drm_version_ioctl(dev, arg); break;
            case DRM_IOCTL_NR(DRM_IOCTL_GET_CAP):         ret = drm_getcap_ioctl(dev, arg); break;
            case DRM_IOCTL_NR(DRM_IOCTL_GET_CLIENT):
            {
                struct drm_client *client = arg;

                /* only the caller's own file, which is always authenticated */
                if (client->idx != 0)
                    return -EINVAL;
                client->auth = 1;
                client->pid = 0;
                client->uid = 0;
                client->magic = 0;
                client->iocs = 0;
                ret = 0;
                break;
            }
            case DRM_IOCTL_NR(DRM_IOCTL_SYNCOBJ_CREATE):  ret = drm_syncobj_create_ioctl(dev, arg, file); break;
            case DRM_IOCTL_NR(DRM_IOCTL_SYNCOBJ_DESTROY): ret = drm_syncobj_destroy_ioctl(dev, arg, file); break;
            case DRM_IOCTL_NR(DRM_IOCTL_SYNCOBJ_HANDLE_TO_FD): ret = drm_syncobj_handle_to_fd_ioctl(dev, arg, file); break;
            case DRM_IOCTL_NR(DRM_IOCTL_SYNCOBJ_FD_TO_HANDLE): ret = drm_syncobj_fd_to_handle_ioctl(dev, arg, file); break;
            case DRM_IOCTL_NR(DRM_IOCTL_SYNCOBJ_TRANSFER): ret = drm_syncobj_transfer_ioctl(dev, arg, file); break;
            case DRM_IOCTL_NR(DRM_IOCTL_SYNCOBJ_WAIT):    ret = drm_syncobj_wait_ioctl(dev, arg, file); break;
            case DRM_IOCTL_NR(DRM_IOCTL_SYNCOBJ_TIMELINE_WAIT): ret = drm_syncobj_timeline_wait_ioctl(dev, arg, file); break;
            case DRM_IOCTL_NR(DRM_IOCTL_SYNCOBJ_EVENTFD): ret = drm_syncobj_eventfd_ioctl(dev, arg, file); break;
            case DRM_IOCTL_NR(DRM_IOCTL_SYNCOBJ_RESET):   ret = drm_syncobj_reset_ioctl(dev, arg, file); break;
            case DRM_IOCTL_NR(DRM_IOCTL_SYNCOBJ_SIGNAL):  ret = drm_syncobj_signal_ioctl(dev, arg, file); break;
            case DRM_IOCTL_NR(DRM_IOCTL_SYNCOBJ_TIMELINE_SIGNAL): ret = drm_syncobj_timeline_signal_ioctl(dev, arg, file); break;
            case DRM_IOCTL_NR(DRM_IOCTL_SYNCOBJ_QUERY):   ret = drm_syncobj_query_ioctl(dev, arg, file); break;
            case DRM_IOCTL_NR(DRM_IOCTL_PRIME_HANDLE_TO_FD):
            case DRM_IOCTL_NR(DRM_IOCTL_PRIME_FD_TO_HANDLE):
                return -ENOSYS;
            case DRM_IOCTL_NR(DRM_IOCTL_GEM_CLOSE):       ret = drm_gem_close_ioctl(dev, arg, file); break;
            case DRM_IOCTL_NR(DRM_IOCTL_GEM_OPEN):        ret = drm_gem_open_ioctl(dev, arg, file); break;
            case DRM_IOCTL_NR(DRM_IOCTL_GEM_FLINK):       ret = drm_gem_flink_ioctl(dev, arg, file); break;
            case DRM_IOCTL_NR(DRM_IOCTL_MODE_CREATE_DUMB): ret = drm_dumb_create(dev, arg, file); break;
            case DRM_IOCTL_NR(DRM_IOCTL_MODE_DESTROY_DUMB): ret = drm_dumb_destroy(dev, arg, file); break;
            case DRM_IOCTL_NR(DRM_IOCTL_MODE_ADDFB):      ret = drm_mode_addfb_ioctl(dev, arg, file); break;
            case DRM_IOCTL_NR(DRM_IOCTL_MODE_ADDFB2):     ret = drm_mode_addfb2_ioctl(dev, arg, file); break;
            case DRM_IOCTL_NR(DRM_IOCTL_MODE_RMFB):       ret = drm_mode_rmfb_ioctl(dev, arg, file); break;
            case DRM_IOCTL_NR(DRM_IOCTL_MODE_GETFB):      ret = drm_mode_getfb(dev, arg, file); break;
            case DRM_IOCTL_NR(DRM_IOCTL_MODE_DIRTYFB):    ret = drm_mode_dirtyfb_ioctl(dev, arg, file); break;
            case DRM_IOCTL_NR(DRM_IOCTL_MODE_SETCRTC):    ret = drm_mode_setcrtc(dev, arg, file); break;
            case DRM_IOCTL_NR(DRM_IOCTL_MODE_GETCRTC):    ret = drm_mode_getcrtc(dev, arg, file); break;
            case DRM_IOCTL_NR(DRM_IOCTL_MODE_GETRESOURCES): ret = drm_mode_getresources(dev, arg, file); break;
            case DRM_IOCTL_NR(DRM_IOCTL_MODE_GETCONNECTOR): ret = drm_mode_getconnector(dev, arg, file); break;
            case DRM_IOCTL_NR(DRM_IOCTL_MODE_CURSOR):     ret = drm_mode_cursor_ioctl(dev, arg, file); break;
            case DRM_IOCTL_NR(DRM_IOCTL_MODE_CURSOR2):    ret = drm_mode_cursor2_ioctl(dev, arg, file); break;
            case DRM_IOCTL_NR(DRM_IOCTL_MODE_GETENCODER): ret = drm_mode_getencoder(dev, arg, file); break;
            case DRM_IOCTL_NR(DRM_IOCTL_MODE_GETPLANERESOURCES): ret = drm_mode_getplane_res(dev, arg, file); break;
            case DRM_IOCTL_NR(DRM_IOCTL_MODE_GETPLANE):   ret = drm_mode_getplane(dev, arg, file); break;
            case DRM_IOCTL_NR(DRM_IOCTL_MODE_SETPLANE):   ret = drm_mode_setplane(dev, arg, file); break;
            case DRM_IOCTL_NR(DRM_IOCTL_MODE_GETPROPERTY): ret = drm_mode_getproperty_ioctl(dev, arg, file); break;
            case DRM_IOCTL_NR(DRM_IOCTL_MODE_GETPROPBLOB): ret = drm_mode_getblob_ioctl(dev, arg, file); break;
            case DRM_IOCTL_NR(DRM_IOCTL_MODE_OBJ_GETPROPERTIES): ret = drm_mode_obj_get_properties_ioctl(dev, arg, file); break;
            case DRM_IOCTL_NR(DRM_IOCTL_MODE_OBJ_SETPROPERTY): ret = drm_mode_obj_set_property_ioctl(dev, arg, file); break;
            case DRM_IOCTL_NR(DRM_IOCTL_MODE_ATOMIC):     ret = drm_mode_atomic_ioctl(dev, arg, file); break;
            case DRM_IOCTL_NR(DRM_IOCTL_MODE_GETGAMMA):   ret = drm_mode_gamma_get_ioctl(dev, arg, file); break;
            case DRM_IOCTL_NR(DRM_IOCTL_MODE_SETGAMMA):   ret = drm_mode_gamma_set_ioctl(dev, arg, file); break;
            case DRM_IOCTL_NR(DRM_IOCTL_MODE_PAGE_FLIP):  ret = drm_mode_page_flip_ioctl(dev, arg, file); break;
            case DRM_IOCTL_NR(DRM_IOCTL_WAIT_VBLANK):     ret = drm_wait_vblank_ioctl(dev, arg, file); break;
            default:
                bug("[drm] %s: drmIoctl: request 0x%lx not implemented\n", dev->driver->name, request);
                return -EINVAL;
        }
    } while (ret == -EINTR || ret == -EAGAIN);

    /* a wait running out of time is an answer, not a failure */
    if (ret && ret != -ETIME && ops && (ops->flags & DRM_AROS_LIBDRM_LOG_FAILURES))
        drm_compat_log("[%s] drmIoctl: request 0x%lx failed, %d\n", dev->driver->name, request, ret);

    return ret;
}

int drmIoctl(int fd, unsigned long request, void *arg)
{
    return (int)drm_aros_call(drmIoctl_impl, fd, request, (IPTR)arg, 0);
}

int drmGetCap(int fd, uint64_t capability, uint64_t *value)
{
    struct drm_get_cap cap = { .capability = capability };
    int ret = drmIoctl(fd, DRM_IOCTL_GET_CAP, &cap);

    if (ret)
        return ret;
    *value = cap.value;
    return 0;
}

/* --- sync objects: the libdrm entry points over the ioctls -------------- */

int drmSyncobjCreate(int fd, uint32_t flags, uint32_t *handle)
{
    struct drm_syncobj_create args = { .flags = flags };
    int ret = drmIoctl(fd, DRM_IOCTL_SYNCOBJ_CREATE, &args);

    if (ret)
        return ret;
    *handle = args.handle;
    return 0;
}

int drmSyncobjDestroy(int fd, uint32_t handle)
{
    struct drm_syncobj_destroy args = { .handle = handle };

    return drmIoctl(fd, DRM_IOCTL_SYNCOBJ_DESTROY, &args);
}

int drmSyncobjHandleToFD(int fd, uint32_t handle, int *obj_fd)
{
    struct drm_syncobj_handle args = { .handle = handle };
    int ret = drmIoctl(fd, DRM_IOCTL_SYNCOBJ_HANDLE_TO_FD, &args);

    if (ret)
        return ret;
    *obj_fd = args.fd;
    return 0;
}

int drmSyncobjFDToHandle(int fd, int obj_fd, uint32_t *handle)
{
    struct drm_syncobj_handle args = { .fd = obj_fd };
    int ret = drmIoctl(fd, DRM_IOCTL_SYNCOBJ_FD_TO_HANDLE, &args);

    if (ret)
        return ret;
    *handle = args.handle;
    return 0;
}

int drmSyncobjImportSyncFile(int fd, uint32_t handle, int sync_file_fd)
{
    struct drm_syncobj_handle args = {
        .handle = handle,
        .flags = DRM_SYNCOBJ_FD_TO_HANDLE_FLAGS_IMPORT_SYNC_FILE,
        .fd = sync_file_fd,
    };

    return drmIoctl(fd, DRM_IOCTL_SYNCOBJ_FD_TO_HANDLE, &args);
}

int drmSyncobjExportSyncFile(int fd, uint32_t handle, int *sync_file_fd)
{
    struct drm_syncobj_handle args = {
        .handle = handle,
        .flags = DRM_SYNCOBJ_HANDLE_TO_FD_FLAGS_EXPORT_SYNC_FILE,
    };
    int ret = drmIoctl(fd, DRM_IOCTL_SYNCOBJ_HANDLE_TO_FD, &args);

    if (ret)
        return ret;
    *sync_file_fd = args.fd;
    return 0;
}

int drmSyncobjWait(int fd, uint32_t *handles, unsigned num_handles, int64_t timeout_nsec,
    unsigned flags, uint32_t *first_signaled)
{
    struct drm_syncobj_wait args = {
        .handles = (uintptr_t)handles,
        .timeout_nsec = timeout_nsec,
        .count_handles = num_handles,
        .flags = flags,
    };
    int ret = drmIoctl(fd, DRM_IOCTL_SYNCOBJ_WAIT, &args);

    if (ret)
        return ret;
    if (first_signaled)
        *first_signaled = args.first_signaled;
    return 0;
}

int drmSyncobjReset(int fd, const uint32_t *handles, uint32_t handle_count)
{
    struct drm_syncobj_array args = {
        .handles = (uintptr_t)handles,
        .count_handles = handle_count,
    };

    return drmIoctl(fd, DRM_IOCTL_SYNCOBJ_RESET, &args);
}

int drmSyncobjSignal(int fd, const uint32_t *handles, uint32_t handle_count)
{
    struct drm_syncobj_array args = {
        .handles = (uintptr_t)handles,
        .count_handles = handle_count,
    };

    return drmIoctl(fd, DRM_IOCTL_SYNCOBJ_SIGNAL, &args);
}

int drmSyncobjTimelineSignal(int fd, const uint32_t *handles, uint64_t *points, uint32_t handle_count)
{
    struct drm_syncobj_timeline_array args = {
        .handles = (uintptr_t)handles,
        .points = (uintptr_t)points,
        .count_handles = handle_count,
    };

    return drmIoctl(fd, DRM_IOCTL_SYNCOBJ_TIMELINE_SIGNAL, &args);
}

int drmSyncobjTimelineWait(int fd, uint32_t *handles, uint64_t *points, unsigned num_handles,
    int64_t timeout_nsec, unsigned flags, uint32_t *first_signaled)
{
    struct drm_syncobj_timeline_wait args = {
        .handles = (uintptr_t)handles,
        .points = (uintptr_t)points,
        .timeout_nsec = timeout_nsec,
        .count_handles = num_handles,
        .flags = flags,
    };
    int ret = drmIoctl(fd, DRM_IOCTL_SYNCOBJ_TIMELINE_WAIT, &args);

    if (ret)
        return ret;
    if (first_signaled)
        *first_signaled = args.first_signaled;
    return 0;
}

int drmSyncobjQuery2(int fd, uint32_t *handles, uint64_t *points, uint32_t handle_count, uint32_t flags)
{
    struct drm_syncobj_timeline_array args = {
        .handles = (uintptr_t)handles,
        .points = (uintptr_t)points,
        .count_handles = handle_count,
        .flags = flags,
    };

    return drmIoctl(fd, DRM_IOCTL_SYNCOBJ_QUERY, &args);
}

int drmSyncobjQuery(int fd, uint32_t *handles, uint64_t *points, uint32_t handle_count)
{
    return drmSyncobjQuery2(fd, handles, points, handle_count, 0);
}

int drmSyncobjTransfer(int fd, uint32_t dst_handle, uint64_t dst_point, uint32_t src_handle,
    uint64_t src_point, uint32_t flags)
{
    struct drm_syncobj_transfer args = {
        .src_handle = src_handle,
        .dst_handle = dst_handle,
        .src_point = src_point,
        .dst_point = dst_point,
        .flags = flags,
    };

    return drmIoctl(fd, DRM_IOCTL_SYNCOBJ_TRANSFER, &args);
}

int drmCloseBufferHandle(int fd, uint32_t handle)
{
    struct drm_gem_close args = { .handle = handle };

    return drmIoctl(fd, DRM_IOCTL_GEM_CLOSE, &args);
}

int drmPrimeHandleToFD(int fd, uint32_t handle, uint32_t flags, int *prime_fd)
{
    return -ENOSYS;
}

int drmPrimeFDToHandle(int fd, int prime_fd, uint32_t *handle)
{
    return -ENOSYS;
}

void *drmMalloc(int size)
{
    return kzalloc(size, GFP_KERNEL);
}

void drmFree(void *pt)
{
    kfree(pt);
}
