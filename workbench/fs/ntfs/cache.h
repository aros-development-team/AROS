/*
    Copyright (C) 2010, The AROS Development Team. All rights reserved.

    Disk cache.
*/

#ifndef CACHE_H
#define CACHE_H

#include <exec/types.h>
#include <exec/lists.h>

struct FSData;

struct BlockRange
{
    struct MinNode node1;    /* links into hash table */
    struct MinNode node2;    /* links into free and dirty lists */
    ULONG use_count;    /* number of users of this block */
    UWORD state;
    UQUAD num;    /* volume-relative start block number */
    UBYTE *data;    /* actual block data */
};

struct Cache
{
    struct FSData *volume;
    ULONG block_count;    /* number of blocks allocated */
    ULONG block_size;    /* size of a disk block */
    ULONG hash_size;    /* size of hash table */
    struct BlockRange **blocks;    /* array of pointers to all blocks */
    struct MinList *hash_table;    /* hash table of all valid cache blocks */
    struct MinList dirty_list;    /* the dirty list */
    struct MinList free_list;    /* the free list */
};

/* Block states */

#define BS_EMPTY 0
#define BS_VALID 1
#define BS_DIRTY 2

/* Prototypes */

APTR Cache_CreateCache(struct FSData *volume, ULONG hash_size, ULONG block_count);
VOID Cache_DestroyCache(APTR cache);
APTR Cache_GetBlock(APTR cache, UQUAD blockNum, UBYTE **data);
VOID Cache_FreeBlock(APTR cache, APTR block);
VOID Cache_MarkBlockDirty(APTR cache, APTR block);
BOOL Cache_Flush(APTR cache);
void Cache_RefreshSectors(APTR, UQUAD, ULONG, const UBYTE *);
LONG Cache_Overwrite(APTR cache, UQUAD sector, ULONG offset, UBYTE *src, ULONG bytes,
                     ULONG *written);

#endif
