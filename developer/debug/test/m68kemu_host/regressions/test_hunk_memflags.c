/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    Copy DOS seglists into the real guest heap with a synthetic metadata
    table. The AROS seglistrelocs test exercises the HUNK_HEADER parsing.
*/
#include <dos/doshunks.h>
#include <dos/dostags.h>
#include <utility/tagitem.h>

#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef void *BPTR;
#define BADDR(seg) (seg)
#ifndef __WORDSIZE
#define __WORDSIZE (__SIZEOF_POINTER__ * 8)
#endif

#include "hunk_constants.inc"

#define CHIP_START 0x10400u
#define FAST_BYTES 0x2000u
#define CHIP_BYTES (M68KEMU_CHIP_END - CHIP_START)
#define SAVED_ENTRY 0x100u
#define SAVED_START 0x200u
#define HUNK_BYTES 8u

static UBYTE arena[M68KEMU_CHIP_END + FAST_BYTES];
static struct M68KEmuContext
{
    UBYTE *mem;
    ULONG mem_size, heap_start, heap_end;
    ULONG entry_point, seg_start;
    struct M68KHeapRegion rgn[2];
    BOOL low_guard, trace_calls;
    unsigned num_gobjs;
    unsigned num_own_rps, num_port_twins;
} ctx;

static union
{
    BPTR align;
    UBYTE bytes[AROS_SEG_HEADER + HUNK_BYTES];
} native[3];
static struct HunkRelocTable relocs;
static const struct HunkMemTable *memory;
static unsigned cases, checks, failures;
static const char *test_case;

static void check(BOOL condition, const char *label)
{
    ++checks;
    if (!condition)
    {
        ++failures;
        printf("FAIL [%s]: %s\n", test_case, label);
    }
}

static BPTR segment_link(unsigned index)
{
    if (index >= sizeof(native) / sizeof(native[0]))
        return NULL;
    return native[index].bytes + AROS_SEG_PREFIX;
}

static ULONG GetSegListInfo(BPTR seg, const struct TagItem *tags)
{
    ULONG count = 0;

    if (seg != segment_link(0))
        return 0;
    for (; tags->ti_Tag != TAG_DONE; ++tags)
    {
        if (tags->ti_Tag == GSLI_68KRELOCS)
        {
            *(struct HunkRelocTable **)tags->ti_Data = &relocs;
            ++count;
        }
        else if (tags->ti_Tag == GSLI_68KHUNKMEM && memory)
        {
            *(const struct HunkMemTable **)tags->ti_Data = memory;
            ++count;
        }
    }
    return count;
}

static APTR AllocVec(IPTR size, ULONG flags) { return calloc(1, size); }
static void FreeVec(APTR ptr) { free(ptr); }
static void CopyMem(const void *src, void *dst, size_t size) { memcpy(dst, src, size); }
static void bug(const char *fmt, ...) {}
static void m68k_low_write_trap(struct M68KEmuContext *context, ULONG addr, const char *who) { abort(); }
static void m68k_engine_invalidate(struct M68KEmuContext *context) {}
static void M68KEmu_GuestObjectsFreed(struct M68KEmuContext *context, ULONG start, ULONG end) {}
static void m68k_own_rps_freed(struct M68KEmuContext *context, ULONG start, ULONG end) {}
static void m68k_port_twins_freed(struct M68KEmuContext *context, ULONG start, ULONG end) {}
static void m68k_heap_track_add(struct M68KEmuContext *context, ULONG blk, ULONG addr, ULONG size) {}
static void m68k_heap_track_del(struct M68KEmuContext *context, ULONG blk) {}

#include "hunk_placement.inc"

static void init_region(unsigned index, ULONG start, ULONG bytes)
{
    ctx.rgn[index] = (struct M68KHeapRegion){start, start + bytes, start, bytes, 0};
    m68k_write32(&ctx, start + FB_NEXT, 0);
    m68k_write32(&ctx, start + FB_SIZE, bytes);
}

static BPTR reset(unsigned count, const struct HunkMemTable *table)
{
    unsigned i;

    memset(arena, 0xa5, sizeof(arena));
    ctx = (struct M68KEmuContext){.mem = arena, .mem_size = sizeof(arena),
        .heap_start = CHIP_START, .heap_end = sizeof(arena),
        .entry_point = SAVED_ENTRY, .seg_start = SAVED_START};
    init_region(RGN_CHIP, CHIP_START, CHIP_BYTES);
    init_region(RGN_FAST, M68KEMU_CHIP_END, FAST_BYTES);
    memset(native, 0, sizeof(native));
    for (i = 0; i < count; ++i)
    {
        BPTR link = segment_link(i);

        AROS_SEG_SIZE(link) = AROS_SEG_HEADER + HUNK_BYTES;
        AROS_SEG_NEXT(link) = i + 1 < count ? segment_link(i + 1) : NULL;
    }
    relocs = (struct HunkRelocTable){0};
    memory = table;
    return segment_link(0);
}

static ULONG copy_next(ULONG data)
{
    ULONG size, next;

    if (!M68KEmu_ImageHunk(&ctx, data, &size, &next))
        return 0;
    return next;
}

static BOOL in_chip(ULONG data)
{
    return data >= CHIP_START + 8 && data <= M68KEMU_CHIP_END - HUNK_BYTES;
}

static BOOL in_fast(ULONG data)
{
    return data >= M68KEMU_CHIP_END + 8 && data <= sizeof(arena) - HUNK_BYTES;
}

static void fill_region(ULONG bytes, ULONG flags)
{
    ULONG block = M68KEmu_HeapAlloc(&ctx, bytes - M68KEMU_HEAP_HDR, flags);
    check(block != 0, "the heap region was filled");
}

static void chip_with_relocation(void)
{
    static const ULONG flags[] = {0, MEMF_CHIP};
    static const struct HunkMemTable table = {2, flags};
    ULONG offset = 0;
    struct HunkRelocGroup group = {0, 1, HUNKRELOC_ABS, 1, &offset};
    BPTR seg = reset(2, &table);
    ULONG entry, chip;
    ULONG address = (ULONG)(IPTR)AROS_SEG_DATA(segment_link(1)) + 4;
    UBYTE *word = AROS_SEG_DATA(seg);

    word[0] = (UBYTE)(address >> 24);
    word[1] = (UBYTE)(address >> 16);
    word[2] = (UBYTE)(address >> 8);
    word[3] = (UBYTE)address;
    relocs = (struct HunkRelocTable){1, &group};

    entry = M68KEmu_LoadHunks(&ctx, seg);
    chip = copy_next(entry);
    check(in_fast(entry), "the plain code hunk uses Fast RAM");
    check(in_chip(chip), "the full Chip payload fits below the DMA limit");
    check(chip && m68k_read32(&ctx, entry) == chip + 4, "the relocation points into the guest hunk");
    M68KEmu_FreeHunks(&ctx, entry);
    relocs = (struct HunkRelocTable){0};
    check(ctx.rgn[RGN_CHIP].avail == CHIP_BYTES && ctx.rgn[RGN_FAST].avail == FAST_BYTES,
          "releasing the copy gives back both regions");
}

static void fast(void)
{
    static const ULONG flags[] = {MEMF_FAST};
    static const struct HunkMemTable table = {1, flags};
    BPTR seg = reset(1, &table);
    ULONG entry = M68KEmu_LoadHunks(&ctx, seg);

    check(in_fast(entry), "the Fast hunk uses Fast RAM");
    M68KEmu_FreeHunks(&ctx, entry);
    fill_region(FAST_BYTES, MEMF_FAST);
    check(M68KEmu_LoadHunks(&ctx, seg) == 0, "a Fast requirement cannot spill into Chip RAM");
}

static void any(void)
{
    static const ULONG flags[] = {0};
    static const struct HunkMemTable table = {1, flags};
    BPTR seg = reset(1, &table);
    ULONG entry = M68KEmu_LoadHunks(&ctx, seg);

    check(in_fast(entry), "an unrestricted hunk prefers Fast RAM");
    M68KEmu_FreeHunks(&ctx, entry);
    fill_region(FAST_BYTES, MEMF_FAST);
    check(in_chip(M68KEmu_LoadHunks(&ctx, seg)), "an unrestricted hunk can use Chip RAM");
}

static void explicit_flags(void)
{
    /* The table carries the placement bits DOS retained from each word. */
    static const ULONG flags[] = {MEMF_FAST, MEMF_CHIP, 0};
    static const struct HunkMemTable table = {3, flags};
    BPTR seg = reset(3, &table);
    ULONG entry = M68KEmu_LoadHunks(&ctx, seg);
    ULONG chip = copy_next(entry), plain = copy_next(chip);

    check(in_fast(entry), "the explicit Fast hunk uses Fast RAM");
    check(in_chip(chip), "the explicit Chip hunk uses Chip RAM");
    check(in_fast(plain), "the following unrestricted hunk uses Fast RAM");
    check(plain && !m68k_read32(&ctx, plain - 4), "the guest link terminates the chain");
}

static void no_table(void)
{
    BPTR seg = reset(2, NULL);
    ULONG entry = M68KEmu_LoadHunks(&ctx, seg);

    check(in_fast(entry) && in_fast(copy_next(entry)), "both hunks use default placement");
}

static void count_mismatch(void)
{
    static const ULONG too_short[] = {MEMF_CHIP};
    static const ULONG too_long[] = {MEMF_CHIP, MEMF_CHIP, MEMF_CHIP};
    static const struct HunkMemTable shorter = {1, too_short}, longer = {3, too_long};
    BPTR seg = reset(2, &shorter);
    ULONG entry = M68KEmu_LoadHunks(&ctx, seg);

    check(in_fast(entry) && in_fast(copy_next(entry)), "the shorter table is ignored");
    seg = reset(2, &longer);
    entry = M68KEmu_LoadHunks(&ctx, seg);
    check(in_fast(entry) && in_fast(copy_next(entry)), "the longer table is ignored");
}

static void chip_full(void)
{
    static const ULONG flags[] = {0, MEMF_CHIP};
    static const struct HunkMemTable table = {2, flags};
    BPTR seg = reset(2, &table);

    fill_region(CHIP_BYTES, MEMF_CHIP);
    check(M68KEmu_LoadHunks(&ctx, seg) == 0, "a Chip requirement cannot spill into Fast RAM");
    check(ctx.rgn[RGN_CHIP].avail == 0 && ctx.rgn[RGN_FAST].avail == FAST_BYTES &&
          ctx.rgn[RGN_FAST].free == M68KEMU_CHIP_END, "rollback frees the first, Fast hunk");
    check(ctx.entry_point == SAVED_ENTRY && ctx.seg_start == SAVED_START,
          "failure preserves the old entry and segment start");
}

static void run(const char *name, void (*test)(void))
{
    ++cases;
    test_case = name;
    test();
}

int main(void)
{
    run("Chip and relocation", chip_with_relocation);
    run("Fast", fast);
    run("Any", any);
    run("Explicit flags", explicit_flags);
    run("No table", no_table);
    run("Count mismatch", count_mismatch);
    run("Chip full", chip_full);
    printf("m68kemu hunk memory requirements: %u cases, %u/%u checks passed\n",
           cases, checks - failures, checks);
    return failures ? 1 : 0;
}
