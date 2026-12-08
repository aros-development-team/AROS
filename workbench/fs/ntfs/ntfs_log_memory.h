/*
 * Copyright (C) 2026, The AROS Development Team. All rights reserved.
 * Distributed under the same terms as AROS itself.
 */
#ifndef NTFS_LOG_MEMORY_H
#define NTFS_LOG_MEMORY_H

/* The boot handler can run before the C runtime libraries are available. */
#ifdef __AROS__
#include <exec/memory.h>
#include <proto/exec.h>
#include <stdint.h>
#include <string.h>

static inline void *LogAlloc(size_t bytes)
{
    uint64_t *header;

    if (bytes > UINT32_MAX - sizeof(*header))
        return NULL;
    header = AllocVec(bytes + sizeof(*header), MEMF_ANY);
    if (!header)
        return NULL;
    *header = bytes;
    return header + 1;
}

static inline void LogFree(void *block)
{
    if (block)
        FreeVec((uint64_t *)block - 1);
}

static inline void *LogCalloc(size_t count, size_t bytes)
{
    void *block;

    if (bytes && count > SIZE_MAX / bytes)
        return NULL;
    block = LogAlloc(count * bytes);
    if (block)
        memset(block, 0, count * bytes);
    return block;
}

static inline void *LogRealloc(void *block, size_t bytes)
{
    void *next = LogAlloc(bytes);

    if (next && block) {
        size_t old = ((uint64_t *)block)[-1];

        memcpy(next, block, old < bytes ? old : bytes);
        LogFree(block);
    }
    return next;
}

#define malloc LogAlloc
#define calloc LogCalloc
#define realloc LogRealloc
#define free LogFree
#endif

#endif
