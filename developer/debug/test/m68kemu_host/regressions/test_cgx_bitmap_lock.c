/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.
*/
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef uint8_t UBYTE;
typedef uint16_t UWORD;
typedef uint32_t ULONG;
typedef uintptr_t IPTR, BPTR;
typedef void *APTR;
typedef int BOOL;
#define TRUE 1
#define FALSE 0
#define bug(...) ((void)0)
#include "constants.inc"
#include "types.inc"

struct BitMap { int unused; };
struct Screen { struct { struct BitMap *BitMap; } RastPort; };
struct M68KStructLayout { UWORD shadow_type; };
struct M68KEmuContext
{
    UBYTE *mem;
    ULONG mem_size, num_handles;
    BPTR *handles;
    struct M68KFileHandle *files;
    UBYTE handle_lock[M68KEMU_MAX_HANDLES];
    BOOL low_guard;
    UWORD num_shadows;
    struct { ULONG m68k_addr; APTR native_ptr; UWORD type; } shadow_map[2];
};

enum { LOCK, UNLOCK, UNLOCK_TAGS };
enum {
    BITMAP = M68KEMU_HEAP_BASE, SCREEN = BITMAP + 0x40, TAGS = SCREEN + 0x100,
    MORE = TAGS + 0x40, CELLS = MORE + 0x40, PIXELS = CELLS + 0x100
};
#define UNKNOWN_TAG (TAG_USER + 0x01000000UL)
#define SENTINEL 0xf1e2d3c4UL

static UBYTE memory[PIXELS + 0x100];
static struct BitMap bitmap;
static struct Screen screen = {{ &bitmap }};
static struct M68KEmuContext ctx = {
    .mem = memory, .mem_size = sizeof(memory), .num_shadows = 2,
    .shadow_map = {{ BITMAP, &bitmap, 0 }, { SCREEN, &screen, SCREEN_SHADOW_TYPE }},
};
static const struct { ULONG tag, value; } results[] = {
    { LBMI_WIDTH, 0x0123 }, { LBMI_HEIGHT, 0x0234 }, { LBMI_DEPTH, 24 },
    { LBMI_PIXFMT, PIXFMT_RGB24 }, { LBMI_BYTESPERPIX, 3 }, { LBMI_BYTESPERROW, 0x0444 },
    { LBMI_BASEADDRESS, PIXELS },
};
#define RESULT_COUNT (sizeof(results) / sizeof(results[0]))

static IPTR external_pixels;
static IPTR *pixel_base;
static UBYTE native_handle;
static APTR seen_unlock;
static IPTR seen_unknown, seen_unlock_data;
static BOOL locked, wrote_program_cells;
static unsigned unlock_calls, failures;

static ULONG M68KEmu_GetA(void *cpu, int n)
{
    return ((ULONG *)cpu)[n];
}

static APTR AllocVec(size_t bytes, ULONG flags)
{
    return (flags & MEMF_CLEAR) ? calloc(1, bytes) : malloc(bytes);
}

static void FreeVec(APTR ptr)
{
    free(ptr);
}

static void m68k_low_write_trap(struct M68KEmuContext *context, ULONG addr, const char *why)
{
    (void)context;
    fprintf(stderr, "unexpected write guard at %08lx (%s)\n", (unsigned long)addr, why);
    abort();
}

static APTR shadow_lookup(struct M68KEmuContext *context, ULONG addr)
{
    for (UWORD i = 0; i < context->num_shadows; i++)
        if (context->shadow_map[i].m68k_addr == addr)
            return context->shadow_map[i].native_ptr;
    return NULL;
}

static const struct M68KStructLayout *shadow_find_layout(const char *name)
{
    static const struct M68KStructLayout layout = { SCREEN_SHADOW_TYPE };
    return (strcmp(name, "Screen") == 0) ? &layout : NULL;
}

static BOOL bitmap_view(struct M68KEmuContext *context, ULONG addr, struct M68KBitMapView *view)
{
    (void)context;
    (void)addr;
    (void)view;
    abort();
}

static void bitmap_native(struct M68KEmuContext *context, struct M68KBitMapView *view,
                          struct BitMap *native)
{
    (void)context;
    (void)view;
    (void)native;
    abort();
}

static IPTR M68KEmu_GuestValue(struct M68KEmuContext *context, ULONG addr, IPTR translated)
{
    (void)context;
    (void)addr;
    return translated;
}

static APTR LockBitMapTagList(APTR input, struct TagItem *tags)
{
    UBYTE before[RESULT_COUNT * 8];
    if (input != &bitmap)
        return NULL;
    memcpy(before, memory + CELLS, sizeof(before));
    locked = TRUE;
    for (struct TagItem *tag = tags; tag && tag->ti_Tag != TAG_DONE; tag++)
    {
        if (tag->ti_Tag == UNKNOWN_TAG)
            seen_unknown = tag->ti_Data;
        else if (tag->ti_Tag == LBMI_BASEADDRESS)
            memcpy((APTR)tag->ti_Data, &pixel_base, sizeof(pixel_base));
        else
            for (size_t i = 0; i < RESULT_COUNT; i++)
                if (tag->ti_Tag == results[i].tag)
                    memcpy((APTR)tag->ti_Data, &results[i].value, sizeof(results[i].value));
    }
    wrote_program_cells = memcmp(before, memory + CELLS, sizeof(before)) != 0;
    return &native_handle;
}

static void UnLockBitMap(APTR handle)
{
    seen_unlock = handle;
    unlock_calls++;
    if (handle == &native_handle)
        locked = FALSE;
}

static void UnLockBitMapTagList(APTR handle, const struct TagItem *tags)
{
    if (tags && tags->ti_Tag == UBMI_REALLYUNLOCK)
        seen_unlock_data = tags->ti_Data;
    UnLockBitMap(handle);
}

#include "thunks.inc"

static IPTR invoke(unsigned slot, ULONG a0, ULONG a1)
{
    ULONG registers[] = { a0, a1 };
    return tested_thunks[slot].thunk(&ctx, registers);
}

static void check(BOOL condition, const char *description)
{
    if (!condition)
    {
        fprintf(stderr, "%s\n", description);
        failures++;
    }
}

static void put_tag(ULONG addr, ULONG tag, ULONG value)
{
    m68k_write32(&ctx, addr, tag);
    m68k_write32(&ctx, addr + 4, value);
}

static void put_result_tags(void)
{
    ULONG tag = TAGS;
    for (size_t i = 0; i < RESULT_COUNT; i++, tag += 8)
    {
        ULONG addr = CELLS + i * 8;
        if (i == 3)
        {
            put_tag(tag, TAG_MORE, MORE);
            tag = MORE;
        }
        put_tag(tag, results[i].tag, addr);
        m68k_write32(&ctx, addr, SENTINEL);
        m68k_write32(&ctx, addr + 4, SENTINEL);
    }
    put_tag(tag, TAG_SKIP, 1);
    put_tag(tag + 8, LBMI_WIDTH, 0);
    put_tag(tag + 16, UNKNOWN_TAG, PIXELS);
    put_tag(tag + 24, TAG_DONE, 0);
}

static void check_mapped_results(void)
{
    put_result_tags();
    pixel_base = (IPTR *)(memory + PIXELS);
    ULONG handle = (ULONG)invoke(LOCK, BITMAP, TAGS);
    for (size_t i = 0; i < RESULT_COUNT; i++)
    {
        ULONG addr = CELLS + i * 8;
        check(handle && !wrote_program_cells && m68k_read32(&ctx, addr) == results[i].value &&
              m68k_read32(&ctx, addr + 4) == SENTINEL,
              "LBMI result must be one big-endian long written after native lock");
    }
    check(seen_unknown == (IPTR)(memory + PIXELS) && !wrote_program_cells,
          "unknown tag must keep its normal translation alongside isolated LBMI cells");
    invoke(UNLOCK, handle, 0);
}

static void check_embedded_unlock(unsigned slot)
{
    seen_unlock = NULL;
    seen_unlock_data = 0;
    put_tag(TAGS, UBMI_REALLYUNLOCK, TRUE);
    put_tag(TAGS + 8, TAG_DONE, 0);
    ULONG handle = (ULONG)invoke(LOCK, SCREEN + M68K_SCR_BITMAP, 0);
    invoke(slot, handle, (slot == UNLOCK_TAGS) ? TAGS : 0);
    check(handle >= M68KEMU_HANDLE_BASE && seen_unlock == &native_handle && !locked &&
          (slot != UNLOCK_TAGS || seen_unlock_data == TRUE),
          "unlock must receive the native handle of the embedded screen bitmap lock");
}

static void check_failed_lock(IPTR *base, const char *description)
{
    put_result_tags();
    pixel_base = base;
    seen_unlock = NULL;
    unsigned before = unlock_calls;
    ULONG handles_before = ctx.num_handles;
    ULONG handle = (ULONG)invoke(LOCK, BITMAP, TAGS);
    BOOL intact = TRUE;
    for (size_t i = 0; i < RESULT_COUNT * 2; i++)
        intact = intact && m68k_read32(&ctx, CELLS + i * 4) == SENTINEL;
    check(!handle && !locked && seen_unlock == &native_handle && unlock_calls == before + 1 &&
          ctx.num_handles == handles_before && intact, description);
}

int main(void)
{
    static BPTR full_table[M68KEMU_MAX_HANDLES];

    check_mapped_results();
    check_embedded_unlock(UNLOCK);
    check_embedded_unlock(UNLOCK_TAGS);
    check_failed_lock(&external_pixels, "external pixel address must unwind the native lock");

    free(ctx.handles);
    ctx.handles = full_table;
    ctx.num_handles = M68KEMU_MAX_HANDLES;
    for (ULONG i = 0; i < ctx.num_handles; i++)
        full_table[i] = (BPTR)&memory[i];
    check_failed_lock((IPTR *)(memory + PIXELS), "a full handle table must unwind the native lock");
    return (failures) ? EXIT_FAILURE : EXIT_SUCCESS;
}
