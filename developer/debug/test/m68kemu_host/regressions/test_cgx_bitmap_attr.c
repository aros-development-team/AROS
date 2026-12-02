/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.
    Author: Michele Dipace (@kaffeine1)

    CyberGraphX bitmap attributes at the 68k library boundary.
*/
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

typedef uint32_t ULONG;
typedef uint16_t UWORD;
typedef uintptr_t IPTR;
typedef void *APTR;
typedef int BOOL;
#include "constants.inc"

struct BitMap { int unused; };
struct Screen { struct { struct BitMap *BitMap; } RastPort; };
struct M68KBitMapView { int unused; };
struct M68KStructLayout { UWORD shadow_type; };

struct M68KEmuContext
{
    unsigned char *mem;
    ULONG mem_size, num_handles;
    IPTR *handles;
    UWORD num_shadows;
    struct { ULONG m68k_addr; void *native_ptr; UWORD type; } shadow_map[2];
};

struct M68KThunkEntry
{
    ULONG lvo;
    IPTR (*thunk)(struct M68KEmuContext *, void *);
};

struct Cpu { ULONG a0, d0; };
#define THUNK_A(n) (((struct Cpu *)cpu)->a0)
#define THUNK_D(n) (((struct Cpu *)cpu)->d0)
#define THUNK_PTR(n) m68k_to_host_or_shadow(ctx, THUNK_A(n))

static void *shadow_lookup(struct M68KEmuContext *ctx, ULONG addr)
{
    for (UWORD i = 0; i < ctx->num_shadows; ++i)
        if (ctx->shadow_map[i].m68k_addr == addr)
            return ctx->shadow_map[i].native_ptr;
    return NULL;
}
static const struct M68KStructLayout *shadow_find_layout(const char *name)
{
    (void)name;
    return NULL;
}
static IPTR m68k_bptr_in(struct M68KEmuContext *ctx, ULONG addr)
{
    (void)ctx; (void)addr;
    return 0;
}
static BOOL bitmap_view(struct M68KEmuContext *ctx, ULONG addr, struct M68KBitMapView *view)
{
    (void)ctx; (void)addr; (void)view;
    return 0;
}
static void bitmap_native(struct M68KEmuContext *ctx, struct M68KBitMapView *view, struct BitMap *bm)
{
    (void)ctx; (void)view; (void)bm;
    abort();
}

static struct BitMap *seen_bitmap;
static IPTR native_result;
static ULONG seen_attr;
static unsigned calls, failures;

static IPTR GetCyberMapAttr(struct BitMap *bm, IPTR attr)
{
    seen_bitmap = bm;
    seen_attr = attr;
    ++calls;
    return native_result;
}

#include "thunks.inc"

static void check_attr(struct M68KEmuContext *ctx, ULONG addr, ULONG attr,
                       struct BitMap *bitmap, IPTR native, IPTR expected)
{
    struct Cpu cpu = { addr, attr };
    native_result = native;
    seen_bitmap = NULL;
    calls = 0;
    IPTR result = tested_thunks[0].thunk(ctx, &cpu);
    if (result != expected || seen_bitmap != bitmap ||
        (bitmap ? calls != 1 || seen_attr != attr : calls != 0))
    {
        fprintf(stderr, "LVO -96 failed for bitmap %08lx, attribute %08lx\n",
                (unsigned long)addr, (unsigned long)attr);
        ++failures;
    }
}

int main(void)
{
    unsigned char mem[1024] = {0};
    struct BitMap registered = {0}, screen_bitmap = {0};
    struct Screen screen = {{&screen_bitmap}};
    struct M68KEmuContext ctx = {
        .mem = mem, .mem_size = sizeof(mem), .num_shadows = 2,
        .shadow_map = {{0x80, &registered, 53}, {0x100, &screen, 5}},
    };

    check_attr(&ctx, 0x80, CYBRMATTR_ISCYBERGFX, &registered, 1, UINT32_MAX);
    check_attr(&ctx, 0x80, CYBRMATTR_ISLINEARMEM, &registered, 2, UINT32_MAX);
    check_attr(&ctx, 0x80, CYBRMATTR_ISCYBERGFX, &registered, 0, 0);
    check_attr(&ctx, 0x80, CYBRMATTR_ISLINEARMEM, &registered, 0, 0);
    check_attr(&ctx, 0x100 + M68K_SCR_BITMAP, CYBRMATTR_WIDTH, &screen_bitmap, 640, 640);
    check_attr(&ctx, 0, CYBRMATTR_WIDTH, NULL, 640, 0);
    if (!failures)
        puts("CyberGraphX bitmap attributes: 6 cases passed");
    return failures ? EXIT_FAILURE : EXIT_SUCCESS;
}
