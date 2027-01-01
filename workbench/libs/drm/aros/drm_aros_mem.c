/*
    Copyright (C) 2010-2027, The AROS Development Team. All rights reserved.
*/

#include <aros/debug.h>
#include <proto/exec.h>
#include <exec/memory.h>

#include <drm-compat/drm_compat_mem.h>

/*
 * The allocator behind kmalloc() and friends. A block carries its total
 * size in front, so that it can be freed and its size asked for. The header
 * is 16 bytes on every target: it keeps the alignment kmalloc callers expect.
 */
#define DRM_ALLOC_HEADER    16

APTR drm_aros_alloc(ULONG size)
{
    IPTR total = (IPTR)size + DRM_ALLOC_HEADER;
    IPTR *memory = AllocMem(total, MEMF_PUBLIC | MEMF_CLEAR);

    if (memory == NULL)
        return NULL;

    memory[0] = total;
    return (APTR)((UBYTE *)memory + DRM_ALLOC_HEADER);
}

VOID drm_aros_free(APTR memory)
{
    if (memory != NULL)
    {
        IPTR *real = (IPTR *)((UBYTE *)memory - DRM_ALLOC_HEADER);

        FreeMem(real, real[0]);
    }
}

IPTR drm_aros_alloc_size(CONST_APTR memory)
{
    if (memory != NULL)
    {
        IPTR *real = (IPTR *)((UBYTE *)memory - DRM_ALLOC_HEADER);
        return real[0] - DRM_ALLOC_HEADER;
    }
    return 0;
}
