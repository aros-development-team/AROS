/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    Raster allocation and release through the graphics thunk tables.
*/
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef uint8_t UBYTE;
typedef uint16_t UWORD;
typedef uint32_t ULONG;
typedef uintptr_t IPTR;
typedef int BOOL;
typedef void *APTR;
typedef UBYTE *PLANEPTR;
#include "constants.inc"

struct M68KEmuContext
{
    UBYTE *mem;
    ULONG mem_size, heap_start, heap_end;
    BOOL low_guard, trace_calls;
    ULONG num_gobjs;
    UWORD num_own_rps;
    UWORD num_port_twins;
    struct M68KHeapRegion rgn[2];
};

struct M68KThunkEntry
{
    ULONG lvo;
    IPTR (*thunk)(struct M68KEmuContext *, void *);
};

struct Cpu { ULONG a0, d[2]; };
static ULONG M68KEmu_GetA(void *cpu, int n)
{
    if (n != 0)
        abort();
    return ((struct Cpu *)cpu)->a0;
}

static ULONG M68KEmu_GetD(void *cpu, int n)
{
    return ((struct Cpu *)cpu)->d[n];
}

static void m68k_low_write_trap(struct M68KEmuContext *ctx, ULONG addr, const char *from)
{
    (void)ctx;
    (void)addr;
    (void)from;
    abort();
}

static void M68KEmu_GuestObjectsFreed(struct M68KEmuContext *ctx, ULONG start, ULONG end)
{
    (void)ctx;
    (void)start;
    (void)end;
    abort();
}

static void m68k_own_rps_freed(struct M68KEmuContext *ctx, ULONG start, ULONG end)
{
    (void)ctx;
    (void)start;
    (void)end;
}

static void m68k_port_twins_freed(struct M68KEmuContext *ctx, ULONG start, ULONG end)
{
    (void)ctx;
    (void)start;
    (void)end;
}

static void m68k_heap_track_add(struct M68KEmuContext *ctx, ULONG blk, ULONG addr, ULONG size)
{
    (void)ctx;
    (void)blk;
    (void)addr;
    (void)size;
}

static void m68k_heap_track_del(struct M68KEmuContext *ctx, ULONG blk)
{
    (void)ctx;
    (void)blk;
}

static void bug(const char *format, ...)
{
    (void)format;
    abort();
}

#include "accessors.inc"

#define M68KEmu_HeapAlloc heap_alloc
#define M68KEmu_HeapFree heap_free
#include "heap.inc"
#undef M68KEmu_HeapAlloc
#undef M68KEmu_HeapFree

static unsigned allocs, frees, native_allocs, native_frees, checks, failures;
static ULONG alloc_size, alloc_flags, free_plane, free_size;
static BOOL fail_alloc;
static UBYTE native_planes[8];

static ULONG M68KEmu_HeapAlloc(struct M68KEmuContext *ctx, ULONG size, ULONG flags)
{
    ++allocs;
    alloc_size = size;
    alloc_flags = flags;
    return fail_alloc ? 0 : heap_alloc(ctx, size, flags);
}

static void M68KEmu_HeapFree(struct M68KEmuContext *ctx, ULONG addr, ULONG size)
{
    ++frees;
    free_plane = addr;
    free_size = size;
    heap_free(ctx, addr, size);
}

static PLANEPTR AllocRaster(ULONG width, ULONG height)
{
    ++native_allocs;
    return RASSIZE(width, height) != 0 ? &native_planes[native_allocs] : NULL;
}

static void FreeRaster(PLANEPTR plane, UWORD width, UWORD height)
{
    (void)plane;
    (void)width;
    (void)height;
    ++native_frees;
}

static IPTR m68k_native_out(struct M68KEmuContext *ctx, APTR plane)
{
    (void)ctx;
    return plane ? M68KEMU_HANDLE_BASE + 4 * (IPTR)((PLANEPTR)plane - native_planes) : 0;
}

static APTR m68k_to_host_or_shadow(struct M68KEmuContext *ctx, ULONG addr)
{
    if (addr >= M68KEMU_HANDLE_BASE && addr < M68KEMU_HANDLE_BASE + 4 * sizeof(native_planes))
        return &native_planes[(addr - M68KEMU_HANDLE_BASE) / 4];
    return m68k_in_mem(ctx, addr, 1) ? ctx->mem + addr : NULL;
}

#include "raster.inc"

static IPTR call_raster(struct M68KEmuContext *ctx, ULONG lvo, ULONG plane, ULONG width, ULONG height)
{
    struct Cpu cpu = { plane, { width, height } };
    for (const struct M68KThunkEntry *entry = raster_manual; entry->lvo; ++entry)
        if (entry->lvo == lvo)
            return entry->thunk(ctx, &cpu);
    for (const struct M68KThunkEntry *entry = raster_gen; entry->lvo; ++entry)
        if (entry->lvo == lvo)
            return entry->thunk(ctx, &cpu);
    abort();
}

static void check(BOOL condition, const char *what)
{
    ++checks;
    if (!condition)
    {
        fprintf(stderr, "FAIL: %s\n", what);
        ++failures;
    }
}

/* These byte operations use the big-endian memory accessors and preserve
   the other byte of the word. Both ends are inside the even-sized plane. */
static UBYTE read_byte(struct M68KEmuContext *ctx, ULONG addr)
{
    UWORD word = m68k_read16(ctx, addr & ~(ULONG)1);
    return (UBYTE)((addr & 1) ? word : word >> 8);
}

static void write_byte(struct M68KEmuContext *ctx, ULONG addr, UBYTE value)
{
    ULONG aligned = addr & ~(ULONG)1;
    UWORD word = m68k_read16(ctx, aligned);

    if (addr & 1)
        word = (word & 0xFF00) | value;
    else
        word = (word & 0xFF) | ((UWORD)value << 8);
    m68k_write16(ctx, aligned, word);
}

static BOOL check_plane(struct M68KEmuContext *ctx, ULONG plane, ULONG size)
{
    BOOL valid = m68k_in_mem(ctx, plane, size) && !(plane & 1);
    ULONG last = plane + size - 1;

    check(valid, "allocation returns an even guest address with room for the plane");
    check(valid && read_byte(ctx, plane) == 0xA5 && read_byte(ctx, last) == 0xA5,
          "allocation leaves the plane bytes untouched");
    if (valid)
    {
        write_byte(ctx, plane, 0x36);
        write_byte(ctx, last, 0xC9);
    }
    check(valid && read_byte(ctx, plane) == 0x36, "first byte is writable");
    check(valid && read_byte(ctx, last) == 0xC9, "last byte is writable");
    return valid;
}

static void check_release(struct M68KEmuContext *ctx, ULONG plane, ULONG width, ULONG height, ULONG size)
{
    unsigned before = frees;
    ULONG available = M68KEmu_HeapAvail(ctx, MEMF_CHIP);

    call_raster(ctx, 498, plane, width, height);
    check(frees == before + 1 && free_plane == plane && free_size == size &&
          M68KEmu_HeapAvail(ctx, MEMF_CHIP) >= available + size,
          "FreeRaster returns the recorded plane and byte count to the guest heap");
}

static void check_ignored(struct M68KEmuContext *ctx, ULONG plane, const char *what)
{
    ULONG available = M68KEmu_HeapAvail(ctx, MEMF_CHIP);

    call_raster(ctx, 498, plane, 320, 200);
    check(native_frees == 0 && M68KEmu_HeapAvail(ctx, MEMF_CHIP) == available, what);
}

int main(void)
{
    static UBYTE memory[M68KEMU_CHIP_END];
    struct M68KEmuContext state = {
        .mem = memory, .mem_size = sizeof(memory),
        .heap_start = M68KEMU_HEAP_BASE, .heap_end = sizeof(memory),
    };
    struct M68KEmuContext *ctx = &state;
    const ULONG size1 = 8000, size2 = 126;

    memset(memory, 0xA5, sizeof(memory));
#include "chip-init.inc"
    ULONG original = M68KEmu_HeapAvail(ctx, MEMF_CHIP);
    ULONG first = (ULONG)call_raster(ctx, 492, 0, 320, 200);
    check(allocs == 1 && alloc_size == size1 && alloc_flags == MEMF_CHIP,
          "320 x 200 requests 8000 bytes of uncleared chip memory");
    BOOL first_valid = check_plane(ctx, first, size1);

    ULONG second = (ULONG)call_raster(ctx, 492, 0, 321, 3);
    check(allocs == 2 && alloc_size == size2 && alloc_flags == MEMF_CHIP,
          "321 x 3 rounds each row to 42 bytes in chip memory");
    BOOL second_valid = check_plane(ctx, second, size2);
    check(first_valid && second_valid && (first + size1 <= second || second + size2 <= first),
          "the two planes do not overlap");

    unsigned before = allocs;
    check(!call_raster(ctx, 492, 0, 0, 200) && allocs == before, "zero width allocates nothing");
    check(!call_raster(ctx, 492, 0, 320, 0) && allocs == before, "zero height allocates nothing");
    fail_alloc = 1;
    check(!call_raster(ctx, 492, 0, 320, 200) && allocs == before + 1,
          "guest heap allocation failure returns zero");
    fail_alloc = 0;

    before = frees;
    check_ignored(ctx, 0, "null plane leaves the heap alone");
    check(frees == before, "a null plane is not passed to the guest heap");
    check_ignored(ctx, M68KEMU_HANDLE_BASE + 4, "a handle from before leaves the heap alone");
    check_ignored(ctx, ctx->heap_start - 2, "address outside the heap leaves it alone");

    /* AllocRaster() is AllocMem() of chip memory: the two free calls take
       each other's blocks */
    ULONG other = M68KEmu_HeapAlloc(ctx, size1, MEMF_CHIP);
    ULONG third = (ULONG)call_raster(ctx, 492, 0, 320, 200);
    ULONG available = M68KEmu_HeapAvail(ctx, MEMF_CHIP);
    call_raster(ctx, 498, other, 320, 200);
    check(other && native_frees == 0 && M68KEmu_HeapAvail(ctx, MEMF_CHIP) >= available + size1,
          "FreeRaster releases a plane the program allocated as chip memory");
    available = M68KEmu_HeapAvail(ctx, MEMF_CHIP);
    if (third && third < M68KEMU_HANDLE_BASE)
        M68KEmu_HeapFree(ctx, third, size1);
    check(third && third < M68KEMU_HANDLE_BASE && M68KEmu_HeapAvail(ctx, MEMF_CHIP) >= available + size1,
          "a plane from AllocRaster can be released as chip memory");

    check_release(ctx, first, 320, 200, size1);
    check_release(ctx, second, 321, 3, size2);
    check_ignored(ctx, first, "a second release of the same plane leaves the heap alone");
    check(M68KEmu_HeapAvail(ctx, MEMF_CHIP) == original, "chip heap recovers its original capacity");
    check(native_allocs == 0, "native AllocRaster is never called");
    check(native_frees == 0, "native FreeRaster is never called");

    printf("AllocRaster: %u checks, %u failures\n", checks, failures);
    return failures ? EXIT_FAILURE : EXIT_SUCCESS;
}
