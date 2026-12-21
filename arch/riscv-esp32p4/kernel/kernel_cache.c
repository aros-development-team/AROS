/*
    Copyright (c) 2026, The AROS Development Team. All rights reserved.

    Desc: Cache maintenance for Exec and secondary-hart startup.
*/

#include <inttypes.h>

#include "hardware.h"
#include "kernel_intern.h"

/*
 * components/esp_rom/esp32p4/ld/esp32p4.rom.ld, and the same addresses in
 * esp32p4.rom.eco5.ld. Prototypes from
 * components/esp_rom/esp32p4/include/esp32p4/rom/cache.h.
 */
typedef int (*rom_cache_range_t)(uint32_t map, uint32_t addr, uint32_t size);

/* cache.h: BIT(0) and BIT(1) are the two L1 instruction caches, BIT(4) the
   L1 data cache, BIT(5) the shared L2. */
#define P4_CACHE_MAP_L1_ICACHE_0    (1UL << 0)
#define P4_CACHE_MAP_L1_ICACHE_1    (1UL << 1)
#define P4_CACHE_MAP_L1_DCACHE      (1UL << 4)
#define P4_CACHE_MAP_L2             (1UL << 5)

#define P4_CACHE_MAP_ICACHES (P4_CACHE_MAP_L1_ICACHE_0 | P4_CACHE_MAP_L1_ICACHE_1)

/* Limit interrupt masking to one chunk even for whole-cache requests. */
#define P4_CACHE_SYNC_CHUNK (64UL * 1024)

/*
 * Limit the operation to the contiguous usable memory starting at addr.
 * Internal SRAM is served by L1D. PSRAM uses L1D and the shared L2.
 */
static inline __attribute__((always_inline)) uint32_t
p4_data_cache_range(void *addr, unsigned long *len)
{
    unsigned long start = (unsigned long)addr;
    unsigned long end;
    uint32_t map = P4_CACHE_MAP_L1_DCACHE;

    if (!*len)
        return 0;

    if (start >= P4_SRAM_BASE && start < P4_HEAP_LOW_END)
        end = P4_HEAP_LOW_END;
    else if (start >= P4_HEAP_HIGH_BASE && start < P4_SRAM_END)
        end = P4_SRAM_END - p4_l2_cache_size();
    else if (start >= P4_PSRAM_BASE && start < P4_PSRAM_END)
    {
        unsigned long size = __esp32p4_psram_size;

        if (size > P4_PSRAM_END - P4_PSRAM_BASE)
            size = P4_PSRAM_END - P4_PSRAM_BASE;
        end = P4_PSRAM_BASE + size;
        map |= P4_CACHE_MAP_L2;
    }
    else
        end = start;

    if (start >= end)
        *len = 0;
    else if (*len > end - start)
        *len = end - start;
    return *len ? map : 0;
}

/* The device must own every cache line that a post-DMA invalidate drops.
 * L1D uses 64-byte lines. Reserve whole 128-byte lines for PSRAM so the
 * contract works with either supported L2 line size.
 */
static inline __attribute__((always_inline)) uint32_t
p4_dma_write_range(void *addr, unsigned long *len)
{
    uint32_t map = p4_data_cache_range(addr, len);
    unsigned long mask = (map & P4_CACHE_MAP_L2) ? 127 : 63;

    if ((unsigned long)addr & mask)
        *len = 0;
    else
        *len &= ~mask;
    return *len ? map : 0;
}

/* Serialize the shared ROM cache maintenance unit between harts. */
P4_SRAMDATA static volatile ULONG cache_lock;

/*
 * ESP-IDF v6.0.1's P4 cache_ll uses the ROM address functions for both
 * L1D and L2 on PSRAM. Espressif's later P4 writeback patch performs two
 * completed hardware syncs to avoid lost writebacks. Each ROM call here
 * aligns the range and waits for completion. Call only with cache_lock held.
 */
static inline __attribute__((always_inline)) BOOL
p4_cache_writeback(uint32_t map, uint32_t addr, uint32_t size)
{
    rom_cache_range_t writeback = (rom_cache_range_t)P4_ROM_CACHE_WRITEBACK_ADDR;

    return writeback(map, addr, size) == 0 &&
           writeback(map, addr, size) == 0;
}

/*
 * Split only at cache-line boundaries. The ROM can round the first and
 * last addresses outwards, so keep those rounded lines in one chunk.
 */
static inline __attribute__((always_inline)) BOOL
p4_cache_sync_range(uint32_t writeback_map, uint32_t invalidate_map,
                    unsigned long start, unsigned long len)
{
    rom_cache_range_t inv = (rom_cache_range_t)P4_ROM_CACHE_INVALIDATE_ADDR;

    p4_fence_rw();
    while (len)
    {
        unsigned long bytes = len;
        if (len > P4_CACHE_SYNC_CHUNK - (start & 127))
            bytes = P4_CACHE_SYNC_CHUNK - (start & 127);

        unsigned long state = krnP4LockTake(&cache_lock);
        BOOL success = !writeback_map ||
            p4_cache_writeback(writeback_map, (uint32_t)start, (uint32_t)bytes);

        if (success && invalidate_map)
            success = inv(invalidate_map, (uint32_t)start, (uint32_t)bytes) == 0;
        krnP4LockRelease(&cache_lock, state);

        if (!success)
            return FALSE;
        start += bytes;
        len -= bytes;
    }
    return TRUE;
}

/*
 * Make an address range coherent for instruction fetch after it has been
 * written through the data path.
 *
 * Write back before invalidating, and in that order: the bytes have to be
 * in memory before the instruction side is told to fetch them again. The
 * ROM routines take a map of cache levels and do the address arithmetic
 * themselves, so a range that is not line aligned is handled for us.
 *
 * Only the two L1 instruction caches are invalidated. This used to
 * invalidate the L1 data cache and the L2 as well, on the reasoning that
 * the fetch should "go out again". That discards the dirty lines the range
 * shares with its neighbours: a range starting or ending inside a cache
 * line takes the rest of the line with it, and what the other hart wrote
 * to that rest between the write-back and the invalidate is lost. A heap
 * block header next to a freshly loaded hunk is such a neighbour, and
 * SMP-Migrate (developer/debug/test/smp, phase 4) shows the loss: a clear
 * of eight bytes in a line while the other hart writes to the line's other
 * half lost over a hundred writes per million clears, and the heap's free
 * list was corrupted in the load test. After the write-back the L1 data
 * cache and the L2 hold nothing that is newer than memory for this range,
 * and the instruction caches refill from the L2 (or memory) with the new
 * bytes, so nothing else needs to be dropped.
 *
 * P4_SRAMCODE although the cache is enabled throughout. ESP-IDF places its
 * own equivalents (cache_hal, esp_cache_msync) in internal RAM in every
 * build that is not a pure-RAM application, which is the only available
 * evidence on whether running this out of the window whose cache it
 * manipulates is safe.
 */
P4_SRAMCODE BOOL krnP4SyncCode(void *addr, unsigned long len)
{
    unsigned long start = (unsigned long)addr;
    unsigned long available = len;
    uint32_t map = p4_data_cache_range(addr, &available);
    /* The high SRAM bank is not executable. PSRAM is. */
    uint32_t invalidate_map = start < P4_HEAP_HIGH_BASE ?
        P4_CACHE_MAP_ICACHES : 0;

    if (!map || len != available)
        return FALSE;

    BOOL success = p4_cache_sync_range(map, invalidate_map, start, len);
    p4_fence_i();
    return success;
}

P4_SRAMCODE BOOL krnP4CacheClearData(void *addr, unsigned long len)
{
    unsigned long available = len;
    uint32_t map = p4_data_cache_range(addr, &available);

    if (!map || len != available)
        return FALSE;

    BOOL success = p4_cache_sync_range(map, 0, (unsigned long)addr, len);
    p4_fence_rw();
    return success;
}

P4_SRAMCODE BOOL krnP4CacheClearAll(void)
{
    unsigned long low = P4_HEAP_LOW_END - P4_SRAM_BASE;
    unsigned long high = P4_HEAP_HIGH_SPAN - p4_l2_cache_size();
    unsigned long external = P4_PSRAM_END - P4_PSRAM_BASE;
    BOOL success = krnP4SyncCode((void *)P4_SRAM_BASE, low);

    p4_data_cache_range((void *)P4_PSRAM_BASE, &external);
    if (high && !krnP4SyncCode((void *)P4_HEAP_HIGH_BASE, high))
        success = FALSE;
    if (external && !krnP4SyncCode((void *)P4_PSRAM_BASE, external))
        success = FALSE;
    return success;
}

P4_SRAMCODE unsigned long krnP4CacheWritebackData(void *addr, unsigned long len)
{
    uint32_t map = p4_data_cache_range(addr, &len);

    if (!map)
        return 0;

    BOOL success = p4_cache_sync_range(map, 0, (unsigned long)addr, len);
    p4_fence_rw();
    return success ? len : 0;
}

enum P4DataCacheOperation
{
    P4_CACHE_PREPARE_DMA_WRITE,
    P4_CACHE_CLEAN_INVALIDATE,
    P4_CACHE_INVALIDATE
};

/* Only DMA preparation can return a shorter range to its caller. */
static inline __attribute__((always_inline)) unsigned long
p4_cache_invalidate_data(void *addr, unsigned long len, enum P4DataCacheOperation op)
{
    unsigned long requested = len;
    uint32_t map = p4_dma_write_range(addr, &len);

    if (!map || (op != P4_CACHE_PREPARE_DMA_WRITE && len != requested))
        return 0;

    BOOL success = p4_cache_sync_range(op == P4_CACHE_INVALIDATE ? 0 : map,
                                       map, (unsigned long)addr, len);
    p4_fence_rw();
    return success ? len : 0;
}

/* Preserve the bytes of exclusively owned lines before the device writes. */
P4_SRAMCODE unsigned long krnP4CacheSyncData(void *addr, unsigned long len)
{
    return p4_cache_invalidate_data(addr, len, P4_CACHE_PREPARE_DMA_WRITE);
}

P4_SRAMCODE unsigned long krnP4CacheCleanInvalidateData(void *addr, unsigned long len)
{
    return p4_cache_invalidate_data(addr, len, P4_CACHE_CLEAN_INVALIDATE);
}

/* A device has written these lines. A writeback could overwrite its data. */
P4_SRAMCODE unsigned long krnP4CacheInvalidateData(void *addr, unsigned long len)
{
    return p4_cache_invalidate_data(addr, len, P4_CACHE_INVALIDATE);
}
