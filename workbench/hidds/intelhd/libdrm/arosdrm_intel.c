/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    AROS-native implementation of libdrm_intel buffer management.
    Uses drmIoctl() to communicate with the ported i915 kernel DRM driver.
*/

/*
 * Per-operation logging (bo_alloc/reference/emit_reloc/bo_mrb_exec/... ) is very
 * hot - it fires on every 2D accel command and dominates the debug log (and the
 * wall-clock cost of every draw). Keep it OFF by default; build with
 * -DAROSDRM_INTEL_DEBUG=1 when a full libdrm trace is actually needed.
 */
#ifndef AROSDRM_INTEL_DEBUG
#define AROSDRM_INTEL_DEBUG 0
#endif
#define DEBUG AROSDRM_INTEL_DEBUG

#include <stdarg.h>
#include <string.h>
#include <aros/debug.h>
#include <proto/exec.h>
#include <linux/printk.h>

#include <libdrm/arosdrm.h>
#include <intel_bufmgr.h>
#include <uapi/drm/i915_drm.h>

/* Buffer manager context */
typedef struct _drm_intel_bufmgr_gem
{
    int fd;
    int debug;
} drm_intel_bufmgr_gem;

/* Internal BO structure extending the public one */
typedef struct _drm_intel_bo_gem
{
    drm_intel_bo base;
    uint32_t     tiling_mode;
    uint32_t     swizzle_mode;
    int          mapped;
    int          map_count;

    /* Reference count (starts at 1 on allocation). Relocations recorded on a
     * batch buffer take an extra reference on their targets so a caller can
     * unreference a temporary buffer before submitting the batch without the
     * backing store vanishing under the execbuffer (PutImage/GetImage do
     * exactly this). Target references are released when the batch's relocs
     * are cleared (after a synchronous exec) or at batch teardown. */
    int          refcount;

    /* Relocations recorded against this BO (the batch buffer). The execbuffer
     * ioctl resolves them against the (emulated) GTT offsets of the targets,
     * which is what lets the batch commands address the correct backing store. */
    struct drm_i915_gem_relocation_entry *relocs;
    drm_intel_bo                        **reloc_targets;
    int                                  reloc_count;
    int                                  reloc_size;
} drm_intel_bo_gem;

/* Allocate a new buffer manager */
drm_intel_bufmgr *drm_intel_bufmgr_gem_init(int fd, int batch_size)
{
    drm_intel_bufmgr_gem *bufmgr;

    if (DEBUG) printk(KERN_DEBUG "[AROS libdrm] drm_intel_bufmgr_gem_init(fd=%d, batch_size=%d)\n",
        fd, batch_size);

    bufmgr = (drm_intel_bufmgr_gem *)AllocVec(sizeof(drm_intel_bufmgr_gem), MEMF_CLEAR);
    if (!bufmgr)
        return NULL;

    bufmgr->fd = fd;
    bufmgr->debug = 0;

    return (drm_intel_bufmgr *)bufmgr;
}

void drm_intel_bufmgr_destroy(drm_intel_bufmgr *bufmgr)
{
    if (bufmgr)
        FreeVec(bufmgr);
}

void drm_intel_bufmgr_set_debug(drm_intel_bufmgr *bufmgr, int enable_debug)
{
    drm_intel_bufmgr_gem *bg = (drm_intel_bufmgr_gem *)bufmgr;
    if (bg)
        bg->debug = enable_debug;
}

/* Allocate a buffer object */
drm_intel_bo *drm_intel_bo_alloc(drm_intel_bufmgr *bufmgr,
    const char *name, unsigned long size, unsigned int alignment)
{
    drm_intel_bufmgr_gem *bg = (drm_intel_bufmgr_gem *)bufmgr;
    drm_intel_bo_gem *bo_gem;
    struct drm_i915_gem_create create;
    int ret;

    if (!bufmgr)
        return NULL;

    if (DEBUG) printk(KERN_DEBUG "[AROS libdrm] bo_alloc: size=%lu, align=%u\n", size, alignment);

    bo_gem = (drm_intel_bo_gem *)AllocVec(sizeof(drm_intel_bo_gem), MEMF_CLEAR);
    if (!bo_gem)
        return NULL;

    /* Request GEM buffer from DRM */
    memset(&create, 0, sizeof(create));
    create.size = size;
    ret = drmIoctl(bg->fd, DRM_IOCTL_I915_GEM_CREATE, &create);
    if (ret)
    {
        if (DEBUG) printk(KERN_DEBUG "[AROS libdrm] GEM_CREATE failed: %d\n", ret);
        FreeVec(bo_gem);
        return NULL;
    }

    bo_gem->base.bufmgr = bufmgr;
    bo_gem->base.handle = create.handle;
    bo_gem->base.size = size;
    bo_gem->base.align = alignment ? alignment : 4096;
    bo_gem->base.virtual = NULL;
    bo_gem->base.offset = 0;
    bo_gem->base.offset64 = arosdrm_get_bo_offset(create.handle);
    bo_gem->base.offset = (unsigned long)bo_gem->base.offset64;
    bo_gem->tiling_mode = I915_TILING_NONE;
    bo_gem->refcount = 1;

    if (DEBUG) printk(KERN_DEBUG "[AROS libdrm] bo_alloc: handle=%u size=%lu offset64=0x%llx "
        "refcount=%d\n", bo_gem->base.handle, size,
        (unsigned long long)bo_gem->base.offset64, bo_gem->refcount);

    return &bo_gem->base;
}

void drm_intel_bo_reference(drm_intel_bo *bo)
{
    drm_intel_bo_gem *bo_gem = (drm_intel_bo_gem *)bo;

    if (!bo)
        return;

    bo_gem->refcount++;

    if (DEBUG) printk(KERN_DEBUG "[AROS libdrm] bo_reference: handle=%u refcount=%d\n",
        bo->handle, bo_gem->refcount);
}

void drm_intel_bo_unreference(drm_intel_bo *bo)
{
    drm_intel_bo_gem *bo_gem = (drm_intel_bo_gem *)bo;
    int i;

    if (!bo)
        return;

    if (bo_gem->refcount > 1)
    {
        bo_gem->refcount--;
        if (DEBUG) printk(KERN_DEBUG "[AROS libdrm] bo_unreference: handle=%u refcount=%d\n",
            bo->handle, bo_gem->refcount);
        return;
    }

    if (DEBUG) printk(KERN_DEBUG "[AROS libdrm] bo_unreference/free: handle=%u\n", bo->handle);

    /* Last reference: release the relocation targets this BO (a batch)
     * referenced, then free the backing store and the BO itself. */
    for (i = 0; i < bo_gem->reloc_count; i++)
    {
        if (bo_gem->reloc_targets[i] && bo_gem->reloc_targets[i] != bo)
            drm_intel_bo_unreference(bo_gem->reloc_targets[i]);
    }

    /* Close the GEM handle */
    if (bo->handle)
    {
        struct drm_gem_close close;
        memset(&close, 0, sizeof(close));
        close.handle = bo->handle;
        drmIoctl(((drm_intel_bufmgr_gem *)bo->bufmgr)->fd,
                 DRM_IOCTL_GEM_CLOSE, &close);
    }

    if (bo->virtual)
    {
        /* Unmap if mapped */
        drm_intel_bo_unmap(bo);
    }

    if (bo_gem->relocs)
        FreeVec(bo_gem->relocs);
    if (bo_gem->reloc_targets)
        FreeVec(bo_gem->reloc_targets);

    FreeVec(bo_gem);
}

int drm_intel_bo_map(drm_intel_bo *bo, int write_enable)
{
    /* Map via GTT */
    return drm_intel_gem_bo_map_gtt(bo);
}

int drm_intel_bo_unmap(drm_intel_bo *bo)
{
    drm_intel_bo_gem *bo_gem = (drm_intel_bo_gem *)bo;

    if (!bo || !bo->virtual)
        return 0;

    /* Unmap - AROS doesn't need to munmap GTT mappings */
    bo->virtual = NULL;
    bo_gem->mapped = 0;

    return 0;
}

int drm_intel_bo_subdata(drm_intel_bo *bo, unsigned long offset,
    unsigned long size, const void *data)
{
    struct drm_i915_gem_pwrite pwrite;

    if (!bo || !data)
        return -1;

    if (offset > bo->size || size > bo->size - offset)
    {
        if (DEBUG) printk(KERN_DEBUG "[AROS libdrm] bo_subdata: OOB offset=%lu size=%lu bosize=%lu\n",
            offset, size, bo->size);
        return -1;
    }

    if (DEBUG) printk(KERN_DEBUG "[AROS libdrm] bo_subdata: handle=%u, offset=%lu, size=%lu\n",
        bo->handle, offset, size);

    memset(&pwrite, 0, sizeof(pwrite));
    pwrite.handle = bo->handle;
    pwrite.offset = offset;
    pwrite.size = size;
    pwrite.data_ptr = (uint64_t)(unsigned long)data;

    return drmIoctl(((drm_intel_bufmgr_gem *)bo->bufmgr)->fd,
                    DRM_IOCTL_I915_GEM_PWRITE, &pwrite);
}

int drm_intel_bo_get_subdata(drm_intel_bo *bo, unsigned long offset,
    unsigned long size, void *data)
{
    struct drm_i915_gem_pread pread;

    if (!bo || !data)
        return -1;

    if (offset > bo->size || size > bo->size - offset)
    {
        if (DEBUG) printk(KERN_DEBUG "[AROS libdrm] bo_get_subdata: OOB offset=%lu size=%lu bosize=%lu\n",
            offset, size, bo->size);
        return -1;
    }

    memset(&pread, 0, sizeof(pread));
    pread.handle = bo->handle;
    pread.offset = offset;
    pread.size = size;
    pread.data_ptr = (uint64_t)(unsigned long)data;

    return drmIoctl(((drm_intel_bufmgr_gem *)bo->bufmgr)->fd,
                    DRM_IOCTL_I915_GEM_PREAD, &pread);
}

void drm_intel_bo_wait_rendering(drm_intel_bo *bo)
{
    struct drm_i915_gem_wait wait;

    memset(&wait, 0, sizeof(wait));
    wait.bo_handle = bo->handle;
    wait.timeout_ns = -1; /* Infinite wait */

    drmIoctl(((drm_intel_bufmgr_gem *)bo->bufmgr)->fd,
             DRM_IOCTL_I915_GEM_WAIT, &wait);
}

int drm_intel_bo_mrb_exec(drm_intel_bo *bo, int used,
    struct drm_clip_rect *cliprects, int num_cliprects, int DR4,
    unsigned int flags)
{
    drm_intel_bo_gem *batch_gem = (drm_intel_bo_gem *)bo;
    struct drm_i915_gem_execbuffer2 execbuf;
    struct drm_i915_gem_exec_object2 *exec_objects;
    int nobjects;
    int i, ret;

    if (!bo)
        return -1;

    /*
     * Build the exec object list. The batch buffer is always at index 0 (the
     * arosdrm.c EXECBUFFER2 handler relies on this). Every distinct buffer
     * referenced by the batch's relocations follows, so the emulated
     * "GTT validation" sees the full working set of this batch.
     */
    nobjects = 1 + batch_gem->reloc_count;
    exec_objects = (struct drm_i915_gem_exec_object2 *)AllocVec(
        sizeof(struct drm_i915_gem_exec_object2) * nobjects, MEMF_CLEAR);
    if (!exec_objects)
        return -1;

    memset(&exec_objects[0], 0, sizeof(exec_objects[0]));
    exec_objects[0].handle = bo->handle;
    exec_objects[0].relocation_count = batch_gem->reloc_count;
    exec_objects[0].relocs_ptr = (uint64_t)(unsigned long)batch_gem->relocs;
    exec_objects[0].alignment = bo->align;
    exec_objects[0].offset = bo->offset64;
    exec_objects[0].flags = 0;

    nobjects = 1;
    for (i = 0; i < batch_gem->reloc_count; i++)
    {
        drm_intel_bo *target = batch_gem->reloc_targets[i];
        int j;
        int found = 0;

        if (!target)
            continue;

        for (j = 0; j < nobjects; j++)
        {
            if (exec_objects[j].handle == (uint32_t)target->handle)
            {
                found = 1;
                break;
            }
        }
        if (found)
            continue;

        memset(&exec_objects[nobjects], 0, sizeof(exec_objects[0]));
        exec_objects[nobjects].handle = target->handle;
        exec_objects[nobjects].relocation_count = 0;
        exec_objects[nobjects].relocs_ptr = 0;
        exec_objects[nobjects].alignment = target->align;
        exec_objects[nobjects].offset = target->offset64;
        exec_objects[nobjects].flags = 0;
        nobjects++;
    }

    memset(&execbuf, 0, sizeof(execbuf));
    execbuf.buffers_ptr = (uint64_t)(unsigned long)exec_objects;
    execbuf.buffer_count = nobjects;
    execbuf.batch_start_offset = 0;
    execbuf.batch_len = used;
    execbuf.cliprects_ptr = (uint64_t)(unsigned long)cliprects;
    execbuf.num_cliprects = num_cliprects;
    execbuf.DR1 = 0;
    execbuf.DR4 = DR4;
    execbuf.flags = flags;

    if (DEBUG) printk(KERN_DEBUG "[AROS libdrm] bo_mrb_exec: handle=%u, used=%d, flags=%u, "
        "nobjects=%d, relocs=%d\n", bo->handle, used, flags, nobjects,
        batch_gem->reloc_count);

    ret = drmIoctl(((drm_intel_bufmgr_gem *)bo->bufmgr)->fd,
                    DRM_IOCTL_I915_GEM_EXECBUFFER2, &execbuf);

    /* Free ourselves - caller keeps the BO alive */
    FreeVec(exec_objects);

    return ret;
}

int drm_intel_bo_exec(drm_intel_bo *bo, int used,
    struct drm_clip_rect *cliprects, int num_cliprects, int DR4)
{
    return drm_intel_bo_mrb_exec(bo, used, cliprects, num_cliprects, DR4,
                                  I915_EXEC_DEFAULT);
}

int drm_intel_bufmgr_check_aperture_space(drm_intel_bo **bo_array, int count)
{
    /* FIXME: implement proper aperture checking */
    return 0;
}

int drm_intel_bo_emit_reloc(drm_intel_bo *bo, uint32_t offset,
    drm_intel_bo *target_bo, uint32_t target_offset,
    uint32_t read_domains, uint32_t write_domain)
{
    drm_intel_bo_gem *bo_gem = (drm_intel_bo_gem *)bo;

    if (!bo || !target_bo)
        return -1;

    /* Grow the relocation arrays as needed */
    if (bo_gem->reloc_count == bo_gem->reloc_size)
    {
        int new_size = bo_gem->reloc_size ? bo_gem->reloc_size * 2 : 8;
        struct drm_i915_gem_relocation_entry *new_relocs;
        drm_intel_bo **new_targets;

        new_relocs = (struct drm_i915_gem_relocation_entry *)AllocVec(
            sizeof(*new_relocs) * new_size, MEMF_CLEAR);
        new_targets = (drm_intel_bo **)AllocVec(
            sizeof(*new_targets) * new_size, MEMF_CLEAR);
        if (!new_relocs || !new_targets)
        {
            if (new_relocs)
                FreeVec(new_relocs);
            if (new_targets)
                FreeVec(new_targets);
            return -1;
        }

        if (bo_gem->reloc_count)
        {
            CopyMem(bo_gem->relocs, new_relocs,
                    sizeof(*new_relocs) * bo_gem->reloc_count);
            CopyMem(bo_gem->reloc_targets, new_targets,
                    sizeof(*new_targets) * bo_gem->reloc_count);
        }
        if (bo_gem->relocs)
            FreeVec(bo_gem->relocs);
        if (bo_gem->reloc_targets)
            FreeVec(bo_gem->reloc_targets);

        bo_gem->relocs = new_relocs;
        bo_gem->reloc_targets = new_targets;
        bo_gem->reloc_size = new_size;
    }

    bo_gem->relocs[bo_gem->reloc_count].target_handle = target_bo->handle;
    bo_gem->relocs[bo_gem->reloc_count].delta = target_offset;
    bo_gem->relocs[bo_gem->reloc_count].offset = offset;
    bo_gem->relocs[bo_gem->reloc_count].presumed_offset = target_bo->offset64;
    bo_gem->relocs[bo_gem->reloc_count].read_domains = read_domains;
    bo_gem->relocs[bo_gem->reloc_count].write_domain = write_domain;
    bo_gem->reloc_targets[bo_gem->reloc_count] = target_bo;

    /* The batch now owns a reference on the target: the caller may free its
     * own reference (PutImage/GetImage unreference their temp BO before
     * submitting) without the target vanishing before the execbuffer runs. */
    drm_intel_bo_reference(target_bo);

    if (DEBUG) printk(KERN_DEBUG "[AROS libdrm] emit_reloc: batch=0x%p off=%u target=0x%p "
        "delta=%u rd=0x%x wr=0x%x\n", bo, offset, target_bo,
        target_offset, read_domains, write_domain);

    bo_gem->reloc_count++;
    return 0;
}

int drm_intel_bo_emit_reloc_fence(drm_intel_bo *bo, uint32_t offset,
    drm_intel_bo *target_bo, uint32_t target_offset,
    uint32_t read_domains, uint32_t write_domain)
{
    return drm_intel_bo_emit_reloc(bo, offset, target_bo, target_offset,
                                   read_domains, write_domain);
}

int drm_intel_gem_bo_map_gtt(drm_intel_bo *bo)
{
    drm_intel_bo_gem *bo_gem = (drm_intel_bo_gem *)bo;
    struct drm_i915_gem_mmap_gtt mmap_gtt;
    int ret;

    if (DEBUG) printk(KERN_DEBUG "[AROS libdrm] map_gtt: handle=%u\n", bo->handle);

    if (bo_gem->mapped && bo->virtual)
        return 0;

    memset(&mmap_gtt, 0, sizeof(mmap_gtt));
    mmap_gtt.handle = bo->handle;

    ret = drmIoctl(((drm_intel_bufmgr_gem *)bo->bufmgr)->fd,
                   DRM_IOCTL_I915_GEM_MMAP_GTT, &mmap_gtt);
    if (ret)
    {
        if (DEBUG) printk(KERN_DEBUG "[AROS libdrm] MMAP_GTT failed: %d\n", ret);
        return ret;
    }

    /*
     * The AROS DRM layer stores the CPU address of the GEM backing store in
     * mmap_gtt.offset (see DRM_IOCTL_I915_GEM_MMAP_GTT in arosdrm.c). Point
     * bo->virtual to that same memory instead of allocating a second buffer.
     */
    bo->virtual = (void *)(unsigned long)mmap_gtt.offset;
    if (!bo->virtual)
    {
        if (DEBUG) printk(KERN_DEBUG "[AROS libdrm] MMAP_GTT returned NULL address\n");
        return -1;
    }

    if (DEBUG) printk(KERN_DEBUG "[AROS libdrm] map_gtt: handle=%u -> virtual=%p (size=%lu)\n",
        bo->handle, bo->virtual, bo->size);

    bo_gem->mapped = 1;
    return 0;
}

int drm_intel_gem_bo_unmap_gtt(drm_intel_bo *bo)
{
    return drm_intel_bo_unmap(bo);
}

void drm_intel_gem_bo_clear_relocs(drm_intel_bo *bo, int start)
{
    drm_intel_bo_gem *bo_gem = (drm_intel_bo_gem *)bo;
    int i;

    if (!bo_gem || start < 0 || start > bo_gem->reloc_count)
        return;

    /* Release the references this batch held on the removed relocation
     * targets. Sync exec has already rendered, so it is safe to drop them. */
    for (i = start; i < bo_gem->reloc_count; i++)
    {
        if (bo_gem->reloc_targets[i] && bo_gem->reloc_targets[i] != bo)
        {
            if (DEBUG) printk(KERN_DEBUG "[AROS libdrm] clear_relocs: release target handle=%u\n",
                bo_gem->reloc_targets[i]->handle);
            drm_intel_bo_unreference(bo_gem->reloc_targets[i]);
            bo_gem->reloc_targets[i] = NULL;
        }
    }

    bo_gem->reloc_count = start;
}

int drm_intel_bo_busy(drm_intel_bo *bo)
{
    struct drm_i915_gem_busy busy;

    memset(&busy, 0, sizeof(busy));
    busy.handle = bo->handle;

    if (drmIoctl(((drm_intel_bufmgr_gem *)bo->bufmgr)->fd,
                 DRM_IOCTL_I915_GEM_BUSY, &busy))
        return 0;

    return busy.busy;
}

int drm_intel_bo_madvise(drm_intel_bo *bo, int madv)
{
    return 0;
}

int drm_intel_bo_set_tiling(drm_intel_bo *bo, uint32_t *tiling_mode,
    uint32_t stride)
{
    drm_intel_bo_gem *bo_gem = (drm_intel_bo_gem *)bo;
    struct drm_i915_gem_set_tiling set_tiling;
    int ret;

    memset(&set_tiling, 0, sizeof(set_tiling));
    set_tiling.handle = bo->handle;
    set_tiling.tiling_mode = *tiling_mode;
    set_tiling.stride = stride;

    ret = drmIoctl(((drm_intel_bufmgr_gem *)bo->bufmgr)->fd,
                   DRM_IOCTL_I915_GEM_SET_TILING, &set_tiling);

    *tiling_mode = set_tiling.tiling_mode;
    if (!ret)
        bo_gem->tiling_mode = set_tiling.tiling_mode;

    return ret;
}

int drm_intel_bo_get_tiling(drm_intel_bo *bo, uint32_t *tiling_mode,
    uint32_t *swizzle_mode)
{
    drm_intel_bo_gem *bo_gem = (drm_intel_bo_gem *)bo;
    struct drm_i915_gem_get_tiling get_tiling;

    memset(&get_tiling, 0, sizeof(get_tiling));
    get_tiling.handle = bo->handle;

    int ret = drmIoctl(((drm_intel_bufmgr_gem *)bo->bufmgr)->fd,
                       DRM_IOCTL_I915_GEM_GET_TILING, &get_tiling);
    if (ret)
        return ret;

    *tiling_mode = get_tiling.tiling_mode;
    *swizzle_mode = get_tiling.swizzle_mode;

    return 0;
}

int drm_intel_bo_flink(drm_intel_bo *bo, uint32_t *name)
{
    struct drm_gem_flink flink;

    memset(&flink, 0, sizeof(flink));
    flink.handle = bo->handle;

    int ret = drmIoctl(((drm_intel_bufmgr_gem *)bo->bufmgr)->fd,
                       DRM_IOCTL_GEM_FLINK, &flink);
    if (!ret)
        *name = flink.name;

    return ret;
}

int drm_intel_bo_pin(drm_intel_bo *bo, uint32_t alignment)
{
    return 0;
}

int drm_intel_bo_unpin(drm_intel_bo *bo)
{
    return 0;
}

int drm_intel_bo_disable_reuse(drm_intel_bo *bo)
{
    return 0;
}

int drm_intel_bo_is_reusable(drm_intel_bo *bo)
{
    return 0;
}

int drm_intel_bo_references(drm_intel_bo *bo, drm_intel_bo *target_bo)
{
    return 0;
}

int drm_intel_gem_bo_get_reloc_count(drm_intel_bo *bo)
{
    drm_intel_bo_gem *bo_gem = (drm_intel_bo_gem *)bo;

    return bo_gem ? bo_gem->reloc_count : 0;
}

void drm_intel_gem_bo_start_gtt_access(drm_intel_bo *bo, int write_enable)
{
}

drm_intel_bo *drm_intel_bo_alloc_for_render(drm_intel_bufmgr *bufmgr,
    const char *name, unsigned long size, unsigned int alignment)
{
    return drm_intel_bo_alloc(bufmgr, name, size, alignment);
}

drm_intel_bo *drm_intel_bo_alloc_tiled(drm_intel_bufmgr *bufmgr,
    const char *name, int x, int y, int cpp,
    uint32_t *tiling_mode, unsigned long *pitch,
    unsigned long flags)
{
    drm_intel_bo *bo;

    *pitch = ((x * cpp) + 63) & ~63;
    bo = drm_intel_bo_alloc(bufmgr, name, *pitch * y, 4096);

    if (bo && *tiling_mode != I915_TILING_NONE)
        drm_intel_bo_set_tiling(bo, tiling_mode, *pitch);

    return bo;
}

drm_intel_bo *drm_intel_bo_gem_create_from_name(drm_intel_bufmgr *bufmgr,
    const char *name, unsigned int handle)
{
    return NULL; /* FIXME: implement import from name */
}

int drm_intel_bo_use_48b_address_range(drm_intel_bo *bo, uint32_t enable)
{
    return 0;
}

int drm_intel_bo_set_softpin_offset(drm_intel_bo *bo, uint64_t offset)
{
    return 0;
}

int drm_intel_bufmgr_gem_can_disable_implicit_sync(drm_intel_bufmgr *bufmgr)
{
    return 0;
}

void drm_intel_gem_bo_disable_implicit_sync(drm_intel_bo *bo)
{
}

void drm_intel_gem_bo_enable_implicit_sync(drm_intel_bo *bo)
{
}

void drm_intel_bufmgr_gem_enable_reuse(drm_intel_bufmgr *bufmgr)
{
}

void drm_intel_bufmgr_gem_enable_fenced_relocs(drm_intel_bufmgr *bufmgr)
{
}

void drm_intel_bufmgr_gem_set_vma_cache_size(drm_intel_bufmgr *bufmgr, int limit)
{
}
