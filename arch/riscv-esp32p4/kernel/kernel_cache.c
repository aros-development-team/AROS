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
#define P4_ROM_CACHE_INVALIDATE_ADDR    0x4FC003E4UL
#define P4_ROM_CACHE_WRITEBACK_ADDR     0x4FC003F4UL
typedef int (*rom_cache_range_t)(uint32_t map, uint32_t addr, uint32_t size);

/* cache.h: BIT(0) and BIT(1) are the two L1 instruction caches, BIT(4) the
   L1 data cache, BIT(5) the shared L2. */
#define P4_CACHE_MAP_L1_ICACHE_0    (1UL << 0)
#define P4_CACHE_MAP_L1_ICACHE_1    (1UL << 1)
#define P4_CACHE_MAP_L1_DCACHE      (1UL << 4)
#define P4_CACHE_MAP_L2             (1UL << 5)

#define P4_CACHE_MAP_ICACHES (P4_CACHE_MAP_L1_ICACHE_0 | P4_CACHE_MAP_L1_ICACHE_1)

/* Serialize the shared ROM cache maintenance unit between harts. */
P4_SRAMDATA static volatile ULONG cache_lock;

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
 * manipulates is safe. Two ROM calls and a fence cost a few dozen bytes of
 * .sramtext, so there is nothing to weigh against.
 */
P4_SRAMCODE void krnP4SyncCode(void *addr, unsigned long len)
{
    rom_cache_range_t wb = (rom_cache_range_t)P4_ROM_CACHE_WRITEBACK_ADDR;
    rom_cache_range_t inv = (rom_cache_range_t)P4_ROM_CACHE_INVALIDATE_ADDR;
    unsigned long state;

    if (!len)
        return;

    state = krnP4LockTake(&cache_lock);
    wb(P4_CACHE_MAP_L1_DCACHE | P4_CACHE_MAP_L2, (uint32_t)(unsigned long)addr,
       (uint32_t)len);
    inv(P4_CACHE_MAP_ICACHES, (uint32_t)(unsigned long)addr, (uint32_t)len);
    krnP4LockRelease(&cache_lock, state);

    asm volatile("fence.i" ::: "memory");
}

P4_SRAMCODE void krnP4CacheWritebackData(void *addr, unsigned long len)
{
    rom_cache_range_t wb = (rom_cache_range_t)P4_ROM_CACHE_WRITEBACK_ADDR;
    unsigned long state;

    if (!len)
        return;

    state = krnP4LockTake(&cache_lock);
    wb(P4_CACHE_MAP_L1_DCACHE | P4_CACHE_MAP_L2,
       (uint32_t)(unsigned long)addr, (uint32_t)len);
    krnP4LockRelease(&cache_lock, state);
    asm volatile("fence rw, rw" ::: "memory");
}
