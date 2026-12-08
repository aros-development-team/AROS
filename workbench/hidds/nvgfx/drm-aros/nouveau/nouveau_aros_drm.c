/*
    Copyright 2026, The AROS Development Team. All rights reserved.
*/

#include <linux/kernel.h>

#include "nouveau_drv.h"
#include "nouveau_bo.h"
#include "nouveau_gem.h"
#include "nouveau_connector.h"

#include <drm/drm_edid.h>

/*
 * The hidd holds the CPU mapping of a buffer object directly: there is no
 * page fault to re-establish it after the object moves. So a move marks
 * the mapping stale and tells the holder, and the next map request makes
 * a fresh one.
 */

/*
 * A buffer whose user keeps the CPU cache coherent itself, for exactly
 * the ranges it exchanges with the engine. The driver's per-access
 * maintenance walks the whole object (megabytes for a staging buffer),
 * which is the wrong tool for that.
 */
int drm_gem_nouveau_selfsync(struct drm_device *dev, struct drm_file *f, uint32_t handle)
{
    struct drm_gem_object *gem_object;
    struct nouveau_bo *nvbo;

    if (!f)
        return -EINVAL;
    gem_object = drm_gem_object_lookup(f, handle);
    if (!gem_object)
        return -ENOENT;
    nvbo = nouveau_gem_object(gem_object);
    nvbo->force_coherent = true;
    drm_gem_object_put(gem_object);
    return 0;
}

/*
 * More than one client can map the same object: with GL scan-out the
 * display's bitmap is opened by the GL library under a GEM name, and both
 * the display and the library then hold the same CPU address. Each client
 * that maps an object is recorded with its own notification, so that a
 * move tells all of them, and one client's unmap or handle close neither
 * silences the others nor takes the mapping away from under them.
 */
struct nouveau_cpu_mapper {
    struct list_head head;
    struct drm_file *file;
    void (*unmapped)(void *data);
    void *data;
};

static DEFINE_SPINLOCK(nouveau_mapper_lock);

void *drm_gem_nouveau_mmap(struct drm_device *dev, struct drm_file *f, uint32_t handle, VOID (*unmapped)(APTR), APTR data)
{
    static bool announced;
    struct drm_gem_object *gem_object;
    struct nouveau_cpu_mapper *m, *fresh;
    struct nouveau_bo *nvbo;
    void *addr = NULL;

    if (!f)
        return NULL;

    gem_object = drm_gem_object_lookup(f, handle);
    if (!gem_object)
        return NULL;

    if (!announced)
    {
        announced = true;
        pr_info("[nouveau] CPU mappings: tracked per client, pages of moved mapped buffers held back\n");
    }

    nvbo = nouveau_gem_object(gem_object);
    if (nvbo)
    {
        if (!nvbo->kmap.virtual || nvbo->was_gpu_unmapped)
        {
            int ret;

            if (nvbo->kmap.virtual)
                ttm_bo_kunmap(&nvbo->kmap);
            ret = nouveau_bo_map(nvbo);
            if (ret || !nvbo->kmap.virtual)
                pr_err("[nouveau] CPU map of a %lu KB buffer (domain %x) failed: %d\n",
                       (unsigned long)(nvbo->bo.base.size >> 10),
                       (unsigned)nvbo->bo.resource->mem_type, ret);
            nvbo->was_gpu_unmapped = false;
        }

        /* record this client, or update its notification */
        fresh = kzalloc(sizeof(*fresh), GFP_KERNEL);
        spin_lock(&nouveau_mapper_lock);
        list_for_each_entry(m, &nvbo->cpu_mappers, head)
            if (m->file == f)
                break;
        if (&m->head == &nvbo->cpu_mappers)
        {
            m = fresh;
            fresh = NULL;
            if (m)
            {
                m->file = f;
                list_add_tail(&m->head, &nvbo->cpu_mappers);
            }
        }
        if (m)
        {
            m->unmapped = unmapped;
            m->data = data;
        }
        spin_unlock(&nouveau_mapper_lock);
        kfree(fresh);

        addr = nvbo->kmap.virtual;
    }

    drm_gem_object_put(gem_object);
    return addr;
}

/* forget client f; the mapping goes when no client is left */
void drm_nouveau_drop_mapper(struct nouveau_bo *nvbo, struct drm_file *f)
{
    struct nouveau_cpu_mapper *m, *tmp, *gone = NULL;
    bool last;

    spin_lock(&nouveau_mapper_lock);
    list_for_each_entry_safe(m, tmp, &nvbo->cpu_mappers, head)
        if (m->file == f)
        {
            list_del(&m->head);
            gone = m;
            break;
        }
    last = list_empty(&nvbo->cpu_mappers);
    spin_unlock(&nouveau_mapper_lock);

    kfree(gone);
    if (gone && last && nvbo->kmap.virtual)
    {
        nouveau_bo_unmap(nvbo);
        nvbo->was_gpu_unmapped = false;
    }
}

/* the object is being destroyed */
void drm_nouveau_forget_mappers(struct nouveau_bo *nvbo)
{
    struct nouveau_cpu_mapper *m, *tmp;
    LIST_HEAD(list);

    spin_lock(&nouveau_mapper_lock);
    list_splice_init(&nvbo->cpu_mappers, &list);
    spin_unlock(&nouveau_mapper_lock);
    list_for_each_entry_safe(m, tmp, &list, head)
        kfree(m);
}

void drm_gem_nouveau_munmap(struct drm_device *dev, struct drm_file *f, uint32_t handle)
{
    struct drm_gem_object *gem_object;
    struct nouveau_bo *nvbo;

    if (!f)
        return;

    gem_object = drm_gem_object_lookup(f, handle);
    if (!gem_object)
        return;

    nvbo = nouveau_gem_object(gem_object);
    if (nvbo)
        drm_nouveau_drop_mapper(nvbo, f);

    drm_gem_object_put(gem_object);
}

/* the object moves: every client's mapping is stale now */
void drm_nouveau_check_userspace_mapped(struct ttm_buffer_object *bo)
{
    struct nouveau_bo *nvbo = nouveau_bo(bo);
    struct nouveau_cpu_mapper *m;

    if (nvbo->kmap.virtual && !nvbo->was_gpu_unmapped)
    {
        nvbo->was_gpu_unmapped = true;
        spin_lock(&nouveau_mapper_lock);
        list_for_each_entry(m, &nvbo->cpu_mappers, head)
            if (m->unmapped)
                m->unmapped(m->data);
        spin_unlock(&nouveau_mapper_lock);
    }
}

/* The chip's own name ("GB207") as nvkm identified it. */
BOOL drm_nouveau_get_chip_name(struct drm_device *dev, char *name, int namelen)
{
    struct nouveau_drm *drm;
    struct nvkm_device *device;

    if (!dev || !name || (namelen < 2))
        return FALSE;

    drm = nouveau_drm(dev);
    device = nvxx_device(drm);
    if (!device || !device->chip || !device->chip->name)
        return FALSE;

    strncpy(name, device->chip->name, namelen - 1);
    name[namelen - 1] = '\0';
    return TRUE;
}

/*
    The name the monitor gives for itself, from the descriptor block in its
    EDID. Not every display fills that block in, so this can succeed in
    reaching the connector and still have no name to report.
*/
BOOL drm_nouveau_get_monitor_name(struct drm_device *dev, uint32_t connector_id, char *name, int namelen)
{
    struct drm_connector *connector;
    struct drm_connector_list_iter conn_iter;
    BOOL found = FALSE;

    if (!dev || !name || (namelen < 2))
        return FALSE;

    name[0] = '\0';

    drm_connector_list_iter_begin(dev, &conn_iter);
    drm_for_each_connector_iter(connector, &conn_iter)
    {
        struct nouveau_connector *nv_connector;

        if (connector->base.id != connector_id)
            continue;

        nv_connector = nouveau_connector(connector);
        if (nv_connector->edid)
            drm_edid_get_monitor_name(nv_connector->edid, name, namelen);

        found = (name[0] != '\0');
        break;
    }
    drm_connector_list_iter_end(&conn_iter);

    return found;
}
