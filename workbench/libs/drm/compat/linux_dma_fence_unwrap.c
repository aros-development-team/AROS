/*
    Copyright 2026-2027, The AROS Development Team. All rights reserved.
*/

#include <linux/dma-fence-unwrap.h>
#include <linux/dma-fence-array.h>
#include <linux/dma-fence-chain.h>
#include <linux/slab.h>

int dma_fence_dedup_array(struct dma_fence **fences, int num_fences)
{
    int i, j, count = 0;

    for (i = 0; i < num_fences; ++i)
    {
        for (j = 0; j < count; ++j)
        {
            if (fences[j]->context == fences[i]->context)
                break;
        }
        if (j == count)
        {
            fences[count++] = fences[i];
        }
        else if (dma_fence_is_later(fences[i], fences[j]))
        {
            dma_fence_put(fences[j]);
            fences[j] = fences[i];
        }
        else
        {
            dma_fence_put(fences[i]);
        }
    }
    return count;
}
