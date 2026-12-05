/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.
    Author: Michele Dipace (@kaffeine1)

    Host regression for area patterns on 68k RastPorts.
*/
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef uint8_t UBYTE;
typedef int8_t BYTE;
typedef uint16_t UWORD;
typedef int16_t WORD;
typedef uint32_t ULONG;
typedef int32_t LONG;
typedef uintptr_t IPTR;
typedef void *APTR;
typedef UBYTE *PLANEPTR;
typedef int BOOL;

#define TRUE 1
#define FALSE 0
#define MEMF_CLEAR (1UL << 16)

#include "constants.inc"

struct BitMap { UBYTE Depth; };
struct AreaInfo { int unused; };
struct TmpRas { int unused; };

struct RastPort
{
    struct Layer *Layer;
    struct BitMap *BitMap;
    const UWORD *AreaPtrn;
    struct TmpRas *TmpRas;
    struct AreaInfo *AreaInfo;
    UBYTE Mask;
    BYTE AOlPen, AreaPtSz, linpatcnt;
    UWORD Flags, LinePtrn;
    WORD cp_x, cp_y, PenWidth, PenHeight;
    struct TextFont *Font;
    UBYTE AlgoStyle;
    WORD TxSpacing;
};

#ifndef M68KEMU_RP_SEEN_SIZE
#define M68KEMU_RP_SEEN_SIZE 42
#define M68KEMU_RP_SEEN_MAX 16
#endif

struct M68KEmuContext
{
    UBYTE *mem;
    ULONG mem_size;
    IPTR *handles;
    UWORD num_handles, num_shadows;
    struct
    {
        ULONG m68k_addr;
        void *native_ptr;
        UWORD type;
    } shadow_map[M68KEMU_MAX_SHADOWS];
    UWORD num_own_rps;
    struct { ULONG mrp; APTR rp; UBYTE seen[M68KEMU_RP_SEEN_SIZE]; } rp_seen[M68KEMU_RP_SEEN_MAX];
    UBYTE rp_seen_next;
};

struct FakeCPU { ULONG a[8], d[8]; };
#define THUNK_A(n) (((struct FakeCPU *)cpu)->a[n])
#define THUNK_D(n) (((struct FakeCPU *)cpu)->d[n])
#define THUNK_PTR(n) m68k_to_host_or_shadow(ctx, THUNK_A(n))

static void *AllocVec(ULONG size, ULONG flags)
{
    (void)flags;
    return calloc(1, size);
}

static void FreeVec(void *p) { free(p); }
static void InitRastPort(struct RastPort *rp) { memset(rp, 0, sizeof(*rp)); }

static void SetABPenDrMd(struct RastPort *rp, ULONG apen, ULONG bpen, ULONG mode)
{
    (void)rp;
    (void)apen;
    (void)bpen;
    (void)mode;
}

static void SetFont(struct RastPort *rp, struct TextFont *tf) { rp->Font = tf; }

static struct BitMap *m68k_bitmap_in(struct M68KEmuContext *ctx, ULONG addr,
                                    struct BitMap *scratch)
{
    (void)ctx;
    scratch->Depth = 4;
    return addr ? scratch : NULL;
}

static ULONG shadow_register(struct M68KEmuContext *ctx, ULONG addr, void *native, UWORD type)
{
    UWORD i = ctx->num_shadows++;
    ctx->shadow_map[i].m68k_addr = addr;
    ctx->shadow_map[i].native_ptr = native;
    ctx->shadow_map[i].type = type;
    return addr;
}

enum FillCall { NO_CALL, RECT_FILL, BLT_PATTERN, AREA_END, FLOOD };

static struct
{
    enum FillCall call;
    struct RastPort *rp;
    const UWORD *pattern;
    BYTE size;
    PLANEPTR mask;
    WORD x0, y0, x1, y1, stride;
    ULONG mode;
} seen;

static void record_fill(enum FillCall call, struct RastPort *rp)
{
    seen.call = call;
    seen.rp = rp;
    seen.pattern = rp ? rp->AreaPtrn : NULL;
    seen.size = rp ? rp->AreaPtSz : 0;
}

static void RectFill(struct RastPort *rp, WORD x0, WORD y0, WORD x1, WORD y1)
{
    record_fill(RECT_FILL, rp);
    seen.x0 = x0;
    seen.y0 = y0;
    seen.x1 = x1;
    seen.y1 = y1;
}

static void BltPattern(struct RastPort *rp, PLANEPTR mask, WORD x0, WORD y0,
                       WORD x1, WORD y1, WORD stride)
{
    record_fill(BLT_PATTERN, rp);
    seen.mask = mask;
    seen.x0 = x0;
    seen.y0 = y0;
    seen.x1 = x1;
    seen.y1 = y1;
    seen.stride = stride;
}

static LONG AreaEnd(struct RastPort *rp)
{
    record_fill(AREA_END, rp);
    return -1;
}

static BOOL Flood(struct RastPort *rp, ULONG mode, WORD x, WORD y)
{
    record_fill(FLOOD, rp);
    seen.mode = mode;
    seen.x0 = x;
    seen.y0 = y;
    return TRUE;
}

#include "thunks.inc"

static unsigned checks, failures;

static void check(BOOL condition, const char *description)
{
    checks++;
    if (!condition)
    {
        fprintf(stderr, "FAIL: %s\n", description);
        failures++;
    }
}

static void store_long(UBYTE *dst, ULONG value)
{
    dst[0] = (UBYTE)(value >> 24);
    dst[1] = (UBYTE)(value >> 16);
    dst[2] = (UBYTE)(value >> 8);
    dst[3] = (UBYTE)value;
}

/* Model the classic SetAfPt macro with independent layout constants. */
static void set_pattern(UBYTE *guest_rp, ULONG addr, BYTE size)
{
    store_long(guest_rp + 8, addr);
    guest_rp[29] = (UBYTE)size;
}

int main(void)
{
    enum { MEM_SIZE = 65536, WINDOW_RP = 0x1000, OWN_RP = 0x1100,
           AREA_INFO = 0x1200, TMP_RAS = 0x1300, PATTERN = 0x2000, MASK = 0x2100 };
    static const UWORD native_pattern[] = { 0x1234, 0x5678, 0x9abc, 0xdef0 };
    static const UBYTE guest_pattern[] = { 0x55, 0x55, 0xaa, 0xaa };
    static struct M68KEmuContext ctx;
    struct BitMap bitmap = { .Depth = 4 };
    struct RastPort window = { .BitMap = &bitmap, .AreaPtrn = native_pattern, .AreaPtSz = 2 };
    struct AreaInfo area_info;
    struct TmpRas tmp_ras;
    struct FakeCPU cpu = { .a = { 0, WINDOW_RP }, .d = { 0xffff, 0xfffe, 14, 1, 0 } };

    ctx.mem = calloc(1, MEM_SIZE);
    if (!ctx.mem)
        return 2;
    ctx.mem_size = MEM_SIZE;
    UBYTE *guest_rp = ctx.mem + WINDOW_RP;
    const UWORD *guest_words = (const UWORD *)(ctx.mem + PATTERN);
    shadow_register(&ctx, WINDOW_RP, &window, 224);
    shadow_register(&ctx, AREA_INFO, &area_info, 40);
    shadow_register(&ctx, TMP_RAS, &tmp_ras, 41);
    store_long(guest_rp + M68K_RP_AREAINFO, AREA_INFO);
    store_long(guest_rp + M68K_RP_TMPRAS, TMP_RAS);
    memcpy(ctx.mem + PATTERN, guest_pattern, sizeof(guest_pattern));
    set_pattern(guest_rp, PATTERN, 1);

    CALL_RECTFILL(&ctx, &cpu);
    check(seen.call == RECT_FILL && seen.rp == &window &&
          seen.pattern == guest_words && seen.size == 1, "RectFill forwards the guest pattern");
    check(seen.pattern == guest_words &&
          memcmp(seen.pattern, guest_pattern, sizeof(guest_pattern)) == 0,
          "RectFill sees the original big-endian pattern bytes");
    check(window.AreaPtrn == native_pattern && window.AreaPtSz == 2, "RectFill restores the native pattern");
    CALL_RECTFILL(&ctx, &cpu);
    check(seen.pattern == guest_words && seen.size == 1, "RectFill reapplies the guest pattern");

    CALL_BLTPATTERN(&ctx, &cpu);
    check(seen.call == BLT_PATTERN && seen.rp == &window &&
          seen.mask == NULL && seen.pattern == guest_words && seen.size == 1,
          "BltPattern forwards the guest pattern with no mask");
    check(seen.x0 == -1 && seen.y0 == -2 && seen.x1 == 14 && seen.y1 == 1,
          "BltPattern passes signed coordinates");
    check(window.AreaPtrn == native_pattern && window.AreaPtSz == 2, "BltPattern restores the native pattern");

    cpu.a[0] = MEM_SIZE - 14; /* Four rows, two bytes per row, four-byte stride. */
    cpu.d[4] = 4;
    CALL_BLTPATTERN(&ctx, &cpu);
    check(seen.call == BLT_PATTERN && seen.mask == ctx.mem + MEM_SIZE - 14 &&
          seen.stride == 4 && seen.pattern == guest_words, "BltPattern accepts a padded mask ending at the arena limit");
    const struct { ULONG addr, stride; const char *description; } bad_masks[] = {
        { MASK + 1, 2, "BltPattern rejects an odd mask address" },
        { MEM_SIZE - 12, 4, "BltPattern rejects an incomplete final mask row" },
        { MASK, 0xfffe, "BltPattern rejects a negative mask stride" },
        { MASK, 3, "BltPattern rejects an odd stride for multiple mask rows" },
    };
    for (size_t i = 0; i < sizeof(bad_masks) / sizeof(bad_masks[0]); i++)
    {
        seen.call = NO_CALL;
        cpu.a[0] = bad_masks[i].addr;
        cpu.d[4] = bad_masks[i].stride;
        CALL_BLTPATTERN(&ctx, &cpu);
        check(seen.call == NO_CALL, bad_masks[i].description);
    }
    check(window.AreaPtrn == native_pattern && window.AreaPtSz == 2, "mask refusal preserves the native pattern");

    check(CALL_AREAEND(&ctx, &cpu) == (IPTR)(ULONG)-1, "AreaEnd forwards the native result");
    check(seen.call == AREA_END && seen.pattern == guest_words && seen.size == 1 &&
          window.AreaInfo == &area_info && window.TmpRas == &tmp_ras, "AreaEnd forwards the pattern and area resources");
    check(window.AreaPtrn == native_pattern && window.AreaPtSz == 2, "AreaEnd restores the native pattern");

    cpu.d[2] = 1;
    check(CALL_FLOOD(&ctx, &cpu) == TRUE, "Flood forwards the native result");
    check(seen.call == FLOOD && seen.pattern == guest_words && seen.size == 1 &&
          seen.mode == 1 && seen.x0 == -1 && seen.y0 == -2, "Flood forwards the pattern, mode and coordinates");
    check(window.AreaPtrn == native_pattern && window.AreaPtSz == 2, "Flood restores the native pattern");

    store_long(ctx.mem + OWN_RP + 4, 0x1400);
    set_pattern(ctx.mem + OWN_RP, PATTERN, 1);
    cpu.a[1] = OWN_RP;
    CALL_RECTFILL(&ctx, &cpu);
    check(seen.call == RECT_FILL && seen.rp && seen.rp != &window &&
          seen.pattern == guest_words && seen.size == 1, "RectFill also uses the pattern on a program-owned RastPort");
    check(seen.rp && !seen.rp->AreaPtrn && seen.rp->AreaPtSz == 0, "program-owned native twin retains no guest pattern");

    cpu.a[1] = WINDOW_RP;
    set_pattern(guest_rp, MEM_SIZE - 2, 0);
    CALL_RECTFILL(&ctx, &cpu);
    check(seen.pattern == (const UWORD *)(ctx.mem + MEM_SIZE - 2) && seen.size == 0,
          "a one-row pattern fits at the arena limit");
    set_pattern(guest_rp, MEM_SIZE - 32, -2);
    CALL_RECTFILL(&ctx, &cpu);
    check(seen.pattern == (const UWORD *)(ctx.mem + MEM_SIZE - 32) && seen.size == -2,
          "a four-row, four-plane pattern fits at the arena limit");

    const struct { ULONG addr; BYTE size; const char *description; } no_patterns[] = {
        { 0, 0, "a cleared guest pattern suppresses the native pattern" },
        { PATTERN + 1, 1, "an odd pattern address is ignored" },
        { MEM_SIZE - 2, 1, "a truncated mono pattern is ignored" },
        { MEM_SIZE - 30, -2, "a truncated multicolor pattern is ignored" },
        { MEM_SIZE, 0, "an address past the arena is ignored" },
        { M68KEMU_HANDLE_BASE, 0, "a handle is not a pattern address" },
        { PATTERN, 15, "a height exceeding signed WORD is ignored" },
        { PATTERN, -128, "the most negative size is ignored" },
    };
    for (size_t i = 0; i < sizeof(no_patterns) / sizeof(no_patterns[0]); i++)
    {
        set_pattern(guest_rp, no_patterns[i].addr, no_patterns[i].size);
        CALL_RECTFILL(&ctx, &cpu);
        check(seen.call == RECT_FILL && !seen.pattern && seen.size == 0, no_patterns[i].description);
        check(window.AreaPtrn == native_pattern && window.AreaPtSz == 2,
              "an absent or invalid guest pattern leaves the native fields intact");
    }
    bitmap.Depth = 0;
    set_pattern(guest_rp, PATTERN, -1);
    CALL_RECTFILL(&ctx, &cpu);
    check(!seen.pattern && seen.size == 0, "a multicolor pattern needs a nonzero bitmap depth");

    cpu.a[1] = 0;
    seen.call = NO_CALL;
    CALL_RECTFILL(&ctx, &cpu);
    check(seen.call == NO_CALL, "RectFill ignores a missing RastPort");
    for (UWORD i = 0; i < ctx.num_shadows; i++)
        if (ctx.shadow_map[i].type == SHADOW_OWNRP)
            free(ctx.shadow_map[i].native_ptr);
    free(ctx.mem);
    printf("RastPort area pattern: %u checks, %u failed\n", checks, failures);
    return failures ? 1 : 0;
}
