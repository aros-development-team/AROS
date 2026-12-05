/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.
    Author: Michele Dipace (@kaffeine1)

    FontExtent output at the 68k graphics library boundary.
*/
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef uint8_t UBYTE;
typedef uint16_t UWORD;
typedef int16_t WORD;
typedef uint32_t ULONG;
typedef uintptr_t IPTR;
typedef uintptr_t BPTR;
typedef void *APTR;
typedef int BOOL;

struct TextFont { int unused; };
struct Rectangle { WORD MinX, MinY, MaxX, MaxY; };
struct TextExtent
{
    UWORD te_Width, te_Height;
    struct Rectangle te_Extent;
};
struct M68KEmuContext
{
    UBYTE *mem;
    ULONG mem_size, num_handles;
    BPTR *handles;
    BOOL low_guard;
    UWORD num_shadows;
    struct { ULONG m68k_addr; void *native_ptr; } shadow_map[1];
};
struct M68KThunkEntry
{
    ULONG lvo;
    IPTR (*thunk)(struct M68KEmuContext *, void *);
};
struct Cpu { ULONG a[2]; };
#define THUNK_A(n) (((struct Cpu *)cpu)->a[n])
#define THUNK_PTR(n) m68k_to_host_or_shadow(ctx, THUNK_A(n))

enum { MEM_SIZE = 0x501, BACKING_SIZE = MEM_SIZE + 1 };
static unsigned calls, checks, failures;
static struct TextFont *seen_font;

static void m68k_low_write_trap(struct M68KEmuContext *ctx, ULONG addr, const char *what)
{
    (void)ctx;
    (void)addr;
    (void)what;
    abort();
}

static void FontExtent(struct TextFont *font, struct TextExtent *extent)
{
    const struct TextExtent result = { 0x0123, 0x2345, { -0x1234, -0x2345, 0x3456, 0x4567 } };

    ++calls;
    seen_font = font;
    /* Record any call on the base without dereferencing an invalid font or NULL output. */
    if (extent)
        memcpy(extent, &result, sizeof(result));
}

#include "font_extent.inc"

static void call_extent(struct M68KEmuContext *ctx, ULONG font, ULONG extent)
{
    struct Cpu cpu = { { font, extent } };
    const struct M68KThunkEntry *const tables[] = { manual_extents, generated_extents };

    calls = 0;
    seen_font = NULL;
    for (unsigned i = 0; i < sizeof(tables) / sizeof(tables[0]); ++i)
        for (const struct M68KThunkEntry *entry = tables[i]; entry->lvo; ++entry)
            if (entry->lvo == 762 && entry->thunk)
            {
                entry->thunk(ctx, &cpu);
                return;
            }
    abort();
}

static void check(BOOL condition, const char *description)
{
    ++checks;
    if (!condition)
    {
        ++failures;
        fprintf(stderr, "FAIL: %s\n", description);
    }
}

static void check_refused(struct M68KEmuContext *ctx, ULONG font, ULONG extent, const char *description)
{
    UBYTE before[BACKING_SIZE];
    memset(before, 0xa5, sizeof(before));
    memcpy(ctx->mem, before, sizeof(before));
    call_extent(ctx, font, extent);
    check(calls == 0, description);
    check(memcmp(ctx->mem, before, sizeof(before)) == 0, "refused call leaves memory intact");
}

int main(void)
{
    /* The backing bytes include one byte beyond guest memory so the base's
       native write for the truncated case can be recorded safely. */
    union { struct TextExtent alignment; UBYTE bytes[BACKING_SIZE]; } memory;
    enum { FONT = 0x100, PLAIN_FONT = 0x180, EXTENT = 0x420 };
    struct TextFont native = {0};
    struct M68KEmuContext ctx = {
        .mem = memory.bytes, .mem_size = MEM_SIZE, .low_guard = 1, .num_shadows = 1,
        .shadow_map = {{ FONT, &native }},
    };

    memset(memory.bytes, 0xa5, sizeof(memory.bytes));
    call_extent(&ctx, FONT, EXTENT);
    check(calls == 1, "valid extent makes one native call");
    check(seen_font == &native, "native FontExtent receives the registered font");
    check(m68k_read16(&ctx, EXTENT + 0) == 0x0123, "width at offset 0");
    check(m68k_read16(&ctx, EXTENT + 2) == 0x2345, "height at offset 2");
    check(m68k_read16(&ctx, EXTENT + 4) == (UWORD)-0x1234, "MinX at offset 4");
    check(m68k_read16(&ctx, EXTENT + 6) == (UWORD)-0x2345, "MinY at offset 6");
    check(m68k_read16(&ctx, EXTENT + 8) == 0x3456, "MaxX at offset 8");
    check(m68k_read16(&ctx, EXTENT + 10) == 0x4567, "MaxY at offset 10");
    check(memory.bytes[EXTENT - 1] == 0xa5, "byte before extent is intact");
    check(memory.bytes[EXTENT + 12] == 0xa5, "byte after extent is intact");

    check_refused(&ctx, FONT, 0, "NULL output makes no native call");
    check_refused(&ctx, FONT, MEM_SIZE - 11, "truncated output makes no native call");
    check_refused(&ctx, PLAIN_FONT, EXTENT, "plain guest font address makes no native call");

    printf("FontExtent: %u/%u checks passed\n", checks - failures, checks);
    return failures ? EXIT_FAILURE : EXIT_SUCCESS;
}
