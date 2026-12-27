/*
    Copyright 2026, The AROS Development Team. All rights reserved.
*/

#include <linux/dma-fence-chain.h>

/* guards every chain's prev pointer */
static DEFINE_SPINLOCK(chain_prev_lock);

static struct dma_fence *chain_get_prev(struct dma_fence_chain *chain)
{
    struct dma_fence *prev;

    spin_lock(&chain_prev_lock);
    prev = dma_fence_get(chain->prev);
    spin_unlock(&chain_prev_lock);
    return prev;
}

/*
 * Takes over the reference to fence and returns a reference to the node
 * before it. Nodes whose own fence has signalled are unlinked on the way.
 */
struct dma_fence *dma_fence_chain_walk(struct dma_fence *fence)
{
    struct dma_fence_chain *chain = to_dma_fence_chain(fence);
    struct dma_fence *prev = NULL;

    if (!chain)
    {
        dma_fence_put(fence);
        return NULL;
    }

    while ((prev = chain_get_prev(chain)) != NULL)
    {
        struct dma_fence_chain *prev_chain = to_dma_fence_chain(prev);
        struct dma_fence *replacement = NULL;
        bool unlinked = false;

        if (prev_chain)
        {
            if (!dma_fence_is_signaled(prev_chain->fence))
                break;
            replacement = chain_get_prev(prev_chain);
        }
        else if (!dma_fence_is_signaled(prev))
            break;

        spin_lock(&chain_prev_lock);
        if (chain->prev == prev)
        {
            chain->prev = replacement;
            unlinked = true;
        }
        spin_unlock(&chain_prev_lock);

        if (unlinked)
            dma_fence_put(prev);
        else
            dma_fence_put(replacement);
        dma_fence_put(prev);
    }

    dma_fence_put(fence);
    return prev;
}

int dma_fence_chain_find_seqno(struct dma_fence **pfence, uint64_t seqno)
{
    struct dma_fence_chain *chain;

    if (!seqno)
        return 0;

    chain = to_dma_fence_chain(*pfence);
    if (!chain || chain->base.seqno < seqno)
        return -EINVAL;

    dma_fence_chain_for_each(*pfence, &chain->base)
    {
        struct dma_fence_chain *node = to_dma_fence_chain(*pfence);

        if (!node || (*pfence)->context != chain->base.context ||
            node->prev_seqno < seqno)
            break;
    }
    dma_fence_put(&chain->base);

    return 0;
}

static const char *chain_get_driver_name(struct dma_fence *fence)
{
    return "dma_fence_chain";
}

static const char *chain_get_timeline_name(struct dma_fence *fence)
{
    return "unbound";
}

static void chain_cb(struct dma_fence *f, struct dma_fence_cb *cb)
{
    struct dma_fence_chain *chain = container_of(cb, struct dma_fence_chain, cb);

    schedule_work(&chain->work);
}

/* waits on the first fence of the chain that has not signalled */
static bool chain_arm(struct dma_fence_chain *chain)
{
    struct dma_fence *iter;

    dma_fence_chain_for_each(iter, &chain->base)
    {
        struct dma_fence *f = dma_fence_chain_contained(iter);

        dma_fence_get(f);
        if (!dma_fence_add_callback(f, &chain->cb, chain_cb))
        {
            dma_fence_put(f);
            dma_fence_put(iter);
            return true;
        }
        dma_fence_put(f);
    }
    return false;
}

static void chain_work(struct work_struct *work)
{
    struct dma_fence_chain *chain = container_of(work, struct dma_fence_chain, work);

    if (chain_arm(chain))
        return;

    dma_fence_signal(&chain->base);
    dma_fence_put(&chain->base);
}

static bool chain_enable_signaling(struct dma_fence *fence)
{
    struct dma_fence_chain *chain = to_dma_fence_chain(fence);

    dma_fence_get(&chain->base);
    if (chain_arm(chain))
        return true;

    dma_fence_put(&chain->base);
    return false;
}

static bool chain_signaled(struct dma_fence *fence)
{
    struct dma_fence *iter;

    dma_fence_chain_for_each(iter, fence)
    {
        if (!dma_fence_is_signaled(dma_fence_chain_contained(iter)))
        {
            dma_fence_put(iter);
            return false;
        }
    }
    return true;
}

static void chain_release(struct dma_fence *fence)
{
    struct dma_fence_chain *chain = to_dma_fence_chain(fence);
    struct dma_fence *prev = chain->prev;

    chain->prev = NULL;
    while (prev)
    {
        struct dma_fence_chain *prev_chain = to_dma_fence_chain(prev);
        struct dma_fence *next = NULL;

        if (prev_chain)
        {
            spin_lock(&chain_prev_lock);
            if (kref_read(&prev->refcount) == 1)
            {
                next = prev_chain->prev;
                prev_chain->prev = NULL;
            }
            spin_unlock(&chain_prev_lock);
        }
        dma_fence_put(prev);
        prev = next;
    }

    dma_fence_put(chain->fence);
    dma_fence_free(fence);
}

const struct dma_fence_ops dma_fence_chain_ops =
{
    .use_64bit_seqno = true,
    .get_driver_name = chain_get_driver_name,
    .get_timeline_name = chain_get_timeline_name,
    .enable_signaling = chain_enable_signaling,
    .signaled = chain_signaled,
    .release = chain_release,
};

/* Takes over the references to prev and fence */
void dma_fence_chain_init(struct dma_fence_chain *chain, struct dma_fence *prev,
    struct dma_fence *fence, uint64_t seqno)
{
    struct dma_fence_chain *prev_chain = to_dma_fence_chain(prev);
    u64 context;

    spin_lock_init(&chain->lock);
    chain->prev = prev;
    chain->fence = fence;
    chain->prev_seqno = 0;
    INIT_WORK(&chain->work, chain_work);

    if (prev_chain && seqno > prev->seqno)
    {
        context = prev->context;
        chain->prev_seqno = prev->seqno;
    }
    else
    {
        context = dma_fence_context_alloc(1);
        if (prev_chain && prev->seqno > seqno)
            seqno = prev->seqno;
    }

    dma_fence_init64(&chain->base, &dma_fence_chain_ops, &chain->lock, context, seqno);
}
