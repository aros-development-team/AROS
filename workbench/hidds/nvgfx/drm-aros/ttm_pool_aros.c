/*
    Copyright 2026, The AROS Development Team. All rights reserved.
*/

#include <aros/debug.h>

#include <linux/kernel.h>
#include <linux/slab.h>
#include <linux/spinlock.h>
#include <linux/mm.h>
#include <linux/dma-mapping.h>

#include <drm/ttm/ttm_pool.h>
#include <drm/ttm/ttm_tt.h>
#include <drm/ttm/ttm_bo.h>

#include <proto/exec.h>

/*
 * The page pool of this port hands every ttm_tt one contiguous block of
 * pages. That is what makes ttm_bo_kmap() of a system-memory object a
 * plain address here: there is no MMU to stitch scattered pages together
 * with, so they are never scattered in the first place. The DMA address of
 * each page is filled in at the same time.
 */

/*
 * A CPU mapping here is a plain pointer into the object's pages: when TTM
 * moves the object out of these pages (into VRAM) and frees them, nothing
 * makes a pointer taken earlier follow it, and a write through it lands in
 * whatever the memory was given to next. So the pages of an object that is
 * mapped when it leaves them are not given back then: they are filled with
 * a pattern and kept until the object itself is destroyed, when any write
 * made after the move is reported.
 */
#define KEPT_FILL   0xA5

struct kept_block {
    struct kept_block *next;
    struct ttm_tt *tt;          /* the pages' ttm_tt until it is freed, then NULL */
    void *owner;                /* the object they belonged to */
    UBYTE *base;
    size_t size;
};

static struct kept_block *kept_list;
/* the list and the byte count are used from several CPUs at once */
static DEFINE_SPINLOCK(kept_lock);
static size_t kept_bytes, kept_reported;

/* called by the driver when a mapped object is about to leave tt's pages */
void ttm_pool_keep_mapped(struct ttm_tt *tt, void *owner)
{
    struct kept_block *k, *e;

    if (!tt || !tt->num_pages || !tt->pages[0])
        return;
    if (!(k = kzalloc(sizeof(*k), GFP_KERNEL)))
        return;
    k->tt = tt;
    k->owner = owner;
    k->base = page_address(tt->pages[0]);
    k->size = (size_t)tt->num_pages << PAGE_SHIFT;

    spin_lock(&kept_lock);
    for (e = kept_list; e; e = e->next)
        if (e->tt == tt && e->base == k->base)
            break;
    if (!e) {
        k->next = kept_list;
        kept_list = k;
        k = NULL;
    }
    spin_unlock(&kept_lock);
    kfree(k);
}

/* the object is gone: check and free the pages it left behind */
void ttm_pool_release_kept(void *owner)
{
    struct kept_block *list = NULL, **pp, *k;

    spin_lock(&kept_lock);
    pp = &kept_list;
    while ((k = *pp)) {
        if (k->owner == owner) {
            *pp = k->next;
            k->next = list;
            list = k;
        } else
            pp = &k->next;
    }
    spin_unlock(&kept_lock);

    while ((k = list)) {
        list = k->next;
        if (!k->tt) {
            size_t i, changed = 0, first = 0;

            for (i = 0; i < k->size; i++)
                if (k->base[i] != KEPT_FILL) {
                    if (!changed++)
                        first = i;
                }
            if (changed)
                pr_err("[nouveau] buffer %p (%lu KB) was written %lu times after it left system memory: first at +0x%lx = %02x\n",
                       owner, (unsigned long)(k->size >> 10), (unsigned long)changed,
                       (unsigned long)first, k->base[first]);
            spin_lock(&kept_lock);
            kept_bytes -= k->size;
            spin_unlock(&kept_lock);
            vfree(k->base);
        }
        /* else its pages are still in use (a ghost object): freed normally */
        kfree(k);
    }
}

/* true when the pages were kept rather than freed */
static bool ttm_pool_free_kept(struct ttm_tt *tt)
{
    struct kept_block *k;
    UBYTE *base = page_address(tt->pages[0]);
    size_t total;

    spin_lock(&kept_lock);
    for (k = kept_list; k; k = k->next)
        if (k->tt == tt && k->base == base)
            break;
    if (k) {
        k->tt = NULL;
        kept_bytes += k->size;
    }
    total = kept_bytes;
    spin_unlock(&kept_lock);

    if (!k)
        return false;
    memset(k->base, KEPT_FILL, k->size);
    if (total >= kept_reported + (64UL << 20)) {
        kept_reported = total;
        pr_info("[nouveau] %lu MB of moved buffers' pages held back\n", (unsigned long)(total >> 20));
    }
    return true;
}

void ttm_pool_init(struct ttm_pool *pool, struct device *dev, int nid, bool use_dma_alloc, bool use_dma32)
{
    memset(pool, 0, sizeof(*pool));
    pool->dev = dev;
    pool->nid = nid;
    pool->use_dma_alloc = use_dma_alloc;
    pool->use_dma32 = use_dma32;
}

void ttm_pool_fini(struct ttm_pool *pool)
{
}

int ttm_pool_alloc(struct ttm_pool *pool, struct ttm_tt *tt, struct ttm_operation_ctx *ctx)
{
    struct page *base;
    unsigned int i;

    if (WARN_ON(!tt->num_pages))
        return -EINVAL;
    if (WARN_ON(tt->pages[0]))
        return -EINVAL;

    /* one block for the whole object; page pointers index into it */
    base = (struct page *)vzalloc((unsigned long)tt->num_pages << PAGE_SHIFT);
    if (!base)
        return -ENOMEM;

    for (i = 0; i < tt->num_pages; i++) {
        tt->pages[i] = nth_page(base, i);
        if (tt->dma_address)
            tt->dma_address[i] = compat_dma_map(pool->dev, page_address(tt->pages[i]), PAGE_SIZE, DMA_BIDIRECTIONAL);
    }
    return 0;
}

void ttm_pool_free(struct ttm_pool *pool, struct ttm_tt *tt)
{
    unsigned int i;

    if (!tt->num_pages || !tt->pages[0])
        return;

    if (tt->dma_address)
        for (i = 0; i < tt->num_pages; i++)
            compat_dma_sync(pool->dev, page_address(tt->pages[i]), PAGE_SIZE, DMA_BIDIRECTIONAL, false);

    if (!ttm_pool_free_kept(tt))
        vfree(page_address(tt->pages[0]));
    for (i = 0; i < tt->num_pages; i++)
        tt->pages[i] = NULL;
}

int ttm_pool_debugfs(struct ttm_pool *pool, struct seq_file *m)
{
    return 0;
}

void ttm_pool_drop_backed_up(struct ttm_tt *tt)
{
}

long ttm_pool_backup(struct ttm_pool *pool, struct ttm_tt *ttm, const struct ttm_backup_flags *flags)
{
    return -EINVAL;
}

int ttm_pool_restore_and_alloc(struct ttm_pool *pool, struct ttm_tt *tt, const struct ttm_operation_ctx *ctx)
{
    return ttm_pool_alloc(pool, tt, (struct ttm_operation_ctx *)ctx);
}

int ttm_pool_mgr_init(unsigned long num_pages)
{
    return 0;
}

void ttm_pool_mgr_fini(void)
{
}
