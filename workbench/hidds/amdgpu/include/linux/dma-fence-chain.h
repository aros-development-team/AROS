/*
    Copyright 2009-2026, The AROS Development Team. All rights reserved.
*/

#ifndef _LINUX_DMA_FENCE_CHAIN_H_
#define _LINUX_DMA_FENCE_CHAIN_H_

#include <linux/dma-fence.h>
#include <linux/slab.h>
#include <linux/spinlock.h>
#include <linux/workqueue.h>

struct dma_fence_chain
{
    struct dma_fence    base;
    struct dma_fence   *prev;
    u64                 prev_seqno;
    struct dma_fence   *fence;
    struct dma_fence_cb cb;
    struct work_struct  work;
    spinlock_t          lock;
};

static inline struct dma_fence_chain *to_dma_fence_chain(struct dma_fence *fence)
{
    if (!fence || fence->ops != &dma_fence_chain_ops)
        return NULL;
    return container_of(fence, struct dma_fence_chain, base);
}

static inline struct dma_fence *dma_fence_chain_contained(struct dma_fence *fence)
{
    struct dma_fence_chain *chain = to_dma_fence_chain(fence);

    return chain ? chain->fence : fence;
}

static inline struct dma_fence_chain *dma_fence_chain_alloc(void)
{
    return kzalloc(sizeof(struct dma_fence_chain), GFP_KERNEL);
}

static inline void dma_fence_chain_free(struct dma_fence_chain *chain)
{
    kfree(chain);
}

struct dma_fence *dma_fence_chain_walk(struct dma_fence *fence);
int dma_fence_chain_find_seqno(struct dma_fence **pfence, uint64_t seqno);
void dma_fence_chain_init(struct dma_fence_chain *chain, struct dma_fence *prev,
    struct dma_fence *fence, uint64_t seqno);

#define dma_fence_chain_for_each(iter, head) \
    for (iter = dma_fence_get(head); iter; iter = dma_fence_chain_walk(iter))

#endif /* _LINUX_DMA_FENCE_CHAIN_H_ */
