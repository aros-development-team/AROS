/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    UpdateBitMap resolves HIDD and screen BitMaps, refreshes mirrored screen
    planes, and ignores non-HIDD planar BitMaps and NULL.
*/
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef uint8_t UBYTE;
typedef uint16_t UWORD;
typedef uint32_t ULONG;
typedef int32_t LONG;
typedef uintptr_t IPTR;
typedef int BOOL;
typedef void *APTR;
typedef UBYTE *PLANEPTR;

#define TRUE 1
#define FALSE 0

#include "constants.inc"

struct BitMap {
    UWORD BytesPerRow;
    UWORD Rows;
    UBYTE Flags;
    UBYTE Depth;
    UWORD pad;
    PLANEPTR Planes[8];
};
struct RastPort { struct BitMap *BitMap; };
struct Screen { struct RastPort RastPort; };
struct M68KStructLayout { UBYTE shadow_type; };

struct M68KEmuContext {
    UBYTE *mem;
    ULONG mem_size;
    ULONG plane_base;
    IPTR *handles;
    ULONG num_handles;
    struct {
        ULONG m68k_addr;
        void *native_ptr;
        UBYTE type;
    } shadow_map[M68KEMU_MAX_SHADOWS];
    UWORD num_shadows;
};

struct Regs { ULONG d[8], a[8]; };
#define THUNK_D(n) (((const struct Regs *)cpu)->d[n])
#define THUNK_A(n) (((const struct Regs *)cpu)->a[n])
#define THUNK_PTR(n) m68k_to_host_or_shadow(ctx, THUNK_A(n))

static const struct M68KStructLayout screen_layout = { 5 };
static const struct M68KStructLayout *shadow_find_layout(const char *name)
{
    return strcmp(name, "Screen") == 0 ? &screen_layout : NULL;
}

static inline void *m68k_to_host_or_shadow(struct M68KEmuContext *ctx, ULONG addr);

static void *m68k_bptr_in(struct M68KEmuContext *ctx, ULONG addr)
{
    return m68k_to_host_or_shadow(ctx, addr);
}

static unsigned update_calls, refresh_calls;
static const void *seen_bm;
static UWORD seen_x, seen_y, seen_w, seen_h;
static LONG ref_x, ref_y, ref_w, ref_h;

static void UpdateBitMap(struct BitMap *bm, UWORD x, UWORD y, UWORD w, UWORD h)
{
    ++update_calls;
    seen_bm = bm;
    seen_x = x; seen_y = y; seen_w = w; seen_h = h;
}

static void planar_refresh(struct M68KEmuContext *ctx, LONG x, LONG y, LONG w, LONG h)
{
    (void)ctx;
    ++refresh_calls;
    ref_x = x; ref_y = y; ref_w = w; ref_h = h;
}

#include "thunk.inc"

static void put16(UBYTE *mem, ULONG addr, UWORD v)
{
    mem[addr] = (UBYTE)(v >> 8);
    mem[addr + 1] = (UBYTE)v;
}

static void put32(UBYTE *mem, ULONG addr, ULONG v)
{
    mem[addr] = (UBYTE)(v >> 24);
    mem[addr + 1] = (UBYTE)(v >> 16);
    mem[addr + 2] = (UBYTE)(v >> 8);
    mem[addr + 3] = (UBYTE)v;
}

static unsigned checks, failures;
static void check(BOOL ok, const char *msg)
{
    ++checks;
    if (!ok) {
        ++failures;
        fprintf(stderr, "FAIL: %s\n", msg);
    }
}

int main(void)
{
    static UBYTE mem[0x8000];
    IPTR handles[4] = { 0 };
    struct M68KEmuContext ctx;
    struct BitMap hidd_bm, planar_native_bm, screen_bm;
    struct Screen native_scr;
    struct Regs regs;

    memset(mem, 0, sizeof(mem));
    memset(&ctx, 0, sizeof(ctx));
    ctx.mem = mem;
    ctx.mem_size = sizeof(mem);
    ctx.plane_base = 0x5000;
    ctx.handles = handles;
    ctx.num_handles = 4;

    memset(&hidd_bm, 0, sizeof(hidd_bm));
    hidd_bm.pad = HIDD_BM_PAD_MAGIC;

    memset(&planar_native_bm, 0, sizeof(planar_native_bm));
    planar_native_bm.pad = 0;

    memset(&screen_bm, 0, sizeof(screen_bm));
    screen_bm.pad = HIDD_BM_PAD_MAGIC;
    native_scr.RastPort.BitMap = &screen_bm;

    handles[0] = (IPTR)&hidd_bm;

    ctx.shadow_map[0].m68k_addr = 0x1000;
    ctx.shadow_map[0].native_ptr = &hidd_bm;
    ctx.shadow_map[0].type = 2;
    ctx.shadow_map[1].m68k_addr = 0x1400;
    ctx.shadow_map[1].native_ptr = &planar_native_bm;
    ctx.shadow_map[1].type = 2;
    ctx.shadow_map[2].m68k_addr = 0x2000;
    ctx.shadow_map[2].native_ptr = &native_scr;
    ctx.shadow_map[2].type = 5;
    ctx.num_shadows = 3;

    /* 1. Shadowed HIDD BitMap forwards to native UpdateBitMap(). */
    memset(&regs, 0, sizeof(regs));
    regs.a[0] = 0x1000; regs.d[0] = 12; regs.d[1] = 34; regs.d[2] = 56; regs.d[3] = 78;
    update_calls = refresh_calls = 0;
    CALL_UPDATE_BITMAP(&ctx, &regs);
    check(update_calls == 1 && refresh_calls == 0 && seen_bm == &hidd_bm &&
          seen_x == 12 && seen_y == 34 && seen_w == 56 && seen_h == 78,
          "shadowed HIDD BitMap reaches native UpdateBitMap with exact rectangle");

    /* 2. Native HIDD handle forwards to native UpdateBitMap(). */
    regs.a[0] = M68KEMU_HANDLE_BASE; regs.d[0] = 3; regs.d[1] = 4; regs.d[2] = 5; regs.d[3] = 6;
    update_calls = refresh_calls = 0;
    CALL_UPDATE_BITMAP(&ctx, &regs);
    check(update_calls == 1 && refresh_calls == 0 && seen_bm == &hidd_bm &&
          seen_x == 3 && seen_y == 4 && seen_w == 5 && seen_h == 6,
          "native HIDD handle reaches native UpdateBitMap");

    /* 3. Screen's embedded sc_BitMap resolves to scr->RastPort.BitMap. */
    regs.a[0] = 0x2000 + M68K_SCR_BITMAP; regs.d[0] = 1; regs.d[1] = 2; regs.d[2] = 30; regs.d[3] = 40;
    update_calls = refresh_calls = 0;
    CALL_UPDATE_BITMAP(&ctx, &regs);
    check(update_calls == 1 && refresh_calls == 0 && seen_bm == &screen_bm &&
          seen_x == 1 && seen_y == 2 && seen_w == 30 && seen_h == 40,
          "screen sc_BitMap resolves to scr->RastPort.BitMap");

    /* 4. Shadowed classic planar BitMap (pad != HIDD_BM_PAD_MAGIC) must not reach native. */
    regs.a[0] = 0x1400;
    update_calls = refresh_calls = 0;
    CALL_UPDATE_BITMAP(&ctx, &regs);
    check(update_calls == 0 && refresh_calls == 0,
          "non-HIDD native planar BitMap does not call native UpdateBitMap");

    /* 5. 68k planar BitMap backed by ctx->plane_base refreshes mirrored screen planes. */
    const ULONG mirror_bm = 0x3000;
    put16(mem, mirror_bm + 0, 40);
    put16(mem, mirror_bm + 2, 200);
    mem[mirror_bm + 5] = 2;
    put32(mem, mirror_bm + 8, ctx.plane_base);
    put32(mem, mirror_bm + 12, ctx.plane_base + 0x1000);
    regs.a[0] = mirror_bm; regs.d[0] = 5; regs.d[1] = 6; regs.d[2] = 70; regs.d[3] = 80;
    update_calls = refresh_calls = 0;
    CALL_UPDATE_BITMAP(&ctx, &regs);
    check(update_calls == 0 && refresh_calls == 1 &&
          ref_x == 5 && ref_y == 6 && ref_w == 70 && ref_h == 80,
          "screen planar mirror BitMap calls planar_refresh and never native UpdateBitMap");

    /* 6. Ordinary 68k planar BitMap makes no native call. */
    const ULONG guest_bm = 0x3400;
    put16(mem, guest_bm + 0, 8);
    put16(mem, guest_bm + 2, 16);
    mem[guest_bm + 5] = 1;
    put32(mem, guest_bm + 8, 0x3800);
    regs.a[0] = guest_bm;
    update_calls = refresh_calls = 0;
    CALL_UPDATE_BITMAP(&ctx, &regs);
    check(update_calls == 0 && refresh_calls == 0,
          "ordinary 68k planar BitMap never reaches native UpdateBitMap");

    /* 7. NULL and truncated 68k BitMap make no native call. */
    regs.a[0] = 0;
    update_calls = refresh_calls = 0;
    CALL_UPDATE_BITMAP(&ctx, &regs);
    check(update_calls == 0 && refresh_calls == 0, "NULL BitMap makes no native call");

    regs.a[0] = ctx.mem_size - 16;
    update_calls = refresh_calls = 0;
    CALL_UPDATE_BITMAP(&ctx, &regs);
    check(update_calls == 0 && refresh_calls == 0, "truncated 68k BitMap makes no native call");

    printf("UpdateBitMap: %u checks, %u failed\n", checks, failures);
    return failures ? EXIT_FAILURE : EXIT_SUCCESS;
}
