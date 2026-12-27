/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    AllocSpriteDataA resolves 68k BitMaps, parses SPRITEA_* tags as numbers,
    and byte-swaps old-format sprite data words.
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
#define MEMF_ANY 0
#define MEMF_CLEAR 1

#define TAG_DONE   0UL
#define TAG_IGNORE 1UL
#define TAG_MORE   2UL
#define TAG_SKIP   3UL

/* Constants referenced by m68k_to_native_taglist() on baseline master. */
#define WA_IDCMP             0x8000006AUL
#define WA_Flags             0x8000007FUL
#define SA_DisplayID         0x80000032UL
#define SA_Overscan          0x80000034UL
#define BIDTAG_SourceID      0x80000002UL
#define BIDTAG_MonitorID     0x80000000UL
#define BIDTAG_DIPFMustHave  0x80000004UL
#define BIDTAG_DIPFMustNotHave 0x80000005UL
#define ASLSM_InitialDisplayID 0x80080072UL
#define ASLSM_PropertyFlags  0x80080076UL
#define ASLSM_PropertyMask   0x80080077UL

#include "constants.inc"

struct TagItem { ULONG ti_Tag; IPTR ti_Data; };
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
struct ExtSprite { ULONG marker; };
struct M68KStructLayout { UBYTE shadow_type; };

struct M68KEmuContext {
    UBYTE *mem;
    ULONG mem_size;
    IPTR *handles;
    ULONG num_handles;
    struct {
        ULONG m68k_addr;
        void *native_ptr;
        UBYTE type;
    } shadow_map[M68KEMU_MAX_SHADOWS];
    UWORD num_shadows;
};

struct Regs { ULONG a[8]; };
#define THUNK_A(n) (((const struct Regs *)cpu)->a[n])

static unsigned allocs, frees;
static void *AllocVec(ULONG size, ULONG flags)
{
    void *p = (flags & MEMF_CLEAR) ? calloc(1, size ? size : 1) : malloc(size ? size : 1);
    if (p) ++allocs;
    return p;
}
static void FreeVec(void *p)
{
    if (p) { ++frees; free(p); }
}

static IPTR M68KEmu_GuestValue(struct M68KEmuContext *ctx, ULONG v, IPTR d)
{
    (void)ctx; (void)v;
    return d;
}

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

static ULONG next_out_handle = M68KEMU_HANDLE_BASE + 0x100;
static APTR last_native_out;
static ULONG m68k_native_out(struct M68KEmuContext *ctx, APTR ptr)
{
    (void)ctx;
    last_native_out = ptr;
    return ptr ? next_out_handle : 0;
}

static struct ExtSprite fake_sprite = { 0x53505254 };
static unsigned calls;
static const void *seen_bm_ptr;
static struct BitMap seen_bm_copy;
static UWORD seen_old_words[16];
static unsigned seen_old_count;
static struct TagItem seen_tags[16];
static unsigned seen_tag_count;
static BOOL expect_old_mode;
static unsigned expect_old_nwords;
static const UBYTE *guest_mem;
static ULONG guest_mem_size;

static struct ExtSprite *AllocSpriteDataA(struct BitMap *bitmap, struct TagItem *tagList)
{
    ++calls;
    seen_bm_ptr = bitmap;
    memset(&seen_bm_copy, 0, sizeof(seen_bm_copy));
    memset(seen_old_words, 0, sizeof(seen_old_words));
    seen_old_count = 0;
    seen_tag_count = 0;

    if (tagList) {
        for (unsigned i = 0; i < 15 && tagList[i].ti_Tag != TAG_DONE; ++i)
            seen_tags[seen_tag_count++] = tagList[i];
    }

    if (bitmap) {
        if (expect_old_mode) {
            seen_old_count = expect_old_nwords;
            for (unsigned i = 0; i < expect_old_nwords && i < 16; ++i)
                memcpy(&seen_old_words[i], (const UBYTE *)bitmap + i * sizeof(UWORD), sizeof(UWORD));
        } else if ((const UBYTE *)bitmap < guest_mem ||
                   (const UBYTE *)bitmap >= guest_mem + guest_mem_size) {
            seen_bm_copy = *bitmap;
        }
    }
    return &fake_sprite;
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

static BOOL find_tag(ULONG tag, IPTR *out)
{
    for (unsigned i = 0; i < seen_tag_count; ++i) {
        if (seen_tags[i].ti_Tag == tag) {
            if (out) *out = seen_tags[i].ti_Data;
            return TRUE;
        }
    }
    return FALSE;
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
    static UBYTE mem[0x12000];
    IPTR handles[4] = { 0 };
    struct M68KEmuContext ctx;
    struct BitMap native_bm, screen_bm;
    struct Screen native_scr;
    struct Regs regs;

    memset(mem, 0, sizeof(mem));
    memset(&ctx, 0, sizeof(ctx));
    ctx.mem = mem;
    ctx.mem_size = sizeof(mem);
    guest_mem = mem;
    guest_mem_size = sizeof(mem);
    ctx.handles = handles;
    ctx.num_handles = 4;

    memset(&native_bm, 0, sizeof(native_bm));
    native_bm.BytesPerRow = 4;
    native_bm.Rows = 16;
    native_bm.Depth = 2;
    native_bm.pad = 0x6148;

    memset(&screen_bm, 0, sizeof(screen_bm));
    screen_bm.BytesPerRow = 8;
    screen_bm.Rows = 32;
    screen_bm.Depth = 4;
    screen_bm.pad = 0x6148;
    native_scr.RastPort.BitMap = &screen_bm;

    /* Shadow a native BitMap at 0x2000 and a Screen at 0x3000. */
    ctx.shadow_map[0].m68k_addr = 0x2000;
    ctx.shadow_map[0].native_ptr = &native_bm;
    ctx.shadow_map[0].type = 2;
    ctx.shadow_map[1].m68k_addr = 0x3000;
    ctx.shadow_map[1].native_ptr = &native_scr;
    ctx.shadow_map[1].type = 5;
    ctx.num_shadows = 2;

    /* 1. 68k planar BitMap at 0x4000 with planes at 0x4100 and 0x4200,
          plus a chained tag list containing negative replication and a
          heap-range integer value (0x10800 >= M68KEMU_HEAP_BASE). */
    const ULONG gbm = 0x4000;
    put16(mem, gbm + 0, 2);       /* BytesPerRow = 2 (16 px) */
    put16(mem, gbm + 2, 6);       /* Rows = 6 */
    mem[gbm + 4] = 0;             /* Flags */
    mem[gbm + 5] = 2;             /* Depth = 2 */
    put32(mem, gbm + 8, 0x4100);  /* Planes[0] */
    put32(mem, gbm + 12, 0x4200); /* Planes[1] */

    const ULONG t1 = 0x5000, t2 = 0x5100;
    put32(mem, t1 + 0, SPRITEA_Width);        put32(mem, t1 + 4, 32);
    put32(mem, t1 + 8, SPRITEA_XReplication); put32(mem, t1 + 12, (ULONG)-1);
    put32(mem, t1 + 16, TAG_IGNORE);          put32(mem, t1 + 20, 0x10800);
    put32(mem, t1 + 24, TAG_MORE);            put32(mem, t1 + 28, t2);
    put32(mem, t2 + 0, SPRITEA_YReplication); put32(mem, t2 + 4, 1);
    put32(mem, t2 + 8, SPRITEA_OutputHeight); put32(mem, t2 + 12, 0x10800);
    put32(mem, t2 + 16, SPRITEA_OldDataFormat); put32(mem, t2 + 20, 0);
    put32(mem, t2 + 24, TAG_DONE);            put32(mem, t2 + 28, 0);

    memset(&regs, 0, sizeof(regs));
    regs.a[2] = gbm;
    regs.a[1] = t1;
    calls = 0;
    expect_old_mode = FALSE;
    IPTR r = CALL_ALLOC_SPRITE_DATA(&ctx, &regs);
    check(r == next_out_handle && last_native_out == &fake_sprite,
          "68k BitMap returns handle to native ExtSprite");
    check(calls == 1 && seen_bm_ptr != NULL && seen_bm_ptr != mem + gbm,
          "68k BitMap is converted to a native scratch BitMap, not raw 68k bytes");
    check(seen_bm_copy.BytesPerRow == 2 && seen_bm_copy.Rows == 6 &&
          seen_bm_copy.Depth == 2 && seen_bm_copy.Planes[0] == mem + 0x4100 &&
          seen_bm_copy.Planes[1] == mem + 0x4200,
          "scratch BitMap carries host-order dimensions and host plane pointers");
    IPTR v = 0;
    check(find_tag(SPRITEA_Width, &v) && v == 32, "SPRITEA_Width preserved");
    check(find_tag(SPRITEA_XReplication, &v) && (LONG)v == -1 && v == (IPTR)(LONG)-1,
          "SPRITEA_XReplication sign-extended as negative LONG");
    check(find_tag(SPRITEA_YReplication, &v) && (LONG)v == 1, "SPRITEA_YReplication preserved");
    check(find_tag(SPRITEA_OutputHeight, &v) && v == 0x10800,
          "heap-range SPRITEA_OutputHeight stays numeric, not rewritten to host pointer");
    check(find_tag(SPRITEA_OldDataFormat, &v) && v == FALSE,
          "SPRITEA_OldDataFormat FALSE is forwarded with its value");

    /* 2. Shadowed native BitMap and embedded Screen->BitMap. */
    calls = 0;
    regs.a[2] = 0x2000;
    regs.a[1] = 0;
    CALL_ALLOC_SPRITE_DATA(&ctx, &regs);
    check(calls == 1 && seen_bm_ptr == &native_bm && seen_tag_count == 0,
          "shadowed native BitMap resolves directly with NULL tagList");

    calls = 0;
    regs.a[2] = 0x3000 + M68K_SCR_BITMAP;
    regs.a[1] = 0;
    CALL_ALLOC_SPRITE_DATA(&ctx, &regs);
    check(calls == 1 && seen_bm_ptr == &screen_bm,
          "screen embedded sc_BitMap resolves to scr->RastPort.BitMap");

    /* 3. SPRITEA_OldDataFormat TRUE: 2 header words + 2*3 row words, big-endian in program memory. */
    const ULONG old_addr = 0x6000;
    static const UWORD old_expected[8] = {
        0x1122, 0x3344, 0x8001, 0x0FF0, 0xA55A, 0x5AA5, 0x0001, 0x8000
    };
    for (unsigned i = 0; i < 8; ++i)
        put16(mem, old_addr + i * 2, old_expected[i]);
    const ULONG t3 = 0x5200;
    put32(mem, t3 + 0, SPRITEA_OldDataFormat); put32(mem, t3 + 4, 0x10800); /* truthy heap value */
    put32(mem, t3 + 8, SPRITEA_OutputHeight);  put32(mem, t3 + 12, 3);
    put32(mem, t3 + 16, TAG_DONE);             put32(mem, t3 + 20, 0);

    calls = 0;
    expect_old_mode = TRUE;
    expect_old_nwords = 8;
    regs.a[2] = old_addr;
    regs.a[1] = t3;
    r = CALL_ALLOC_SPRITE_DATA(&ctx, &regs);
    check(r == next_out_handle && calls == 1 && seen_bm_ptr != mem + old_addr,
          "old sprite data uses a host-endian temporary buffer");
    check(seen_old_count == 8 && memcmp(seen_old_words, old_expected, sizeof(old_expected)) == 0,
          "all old-format sprite header and plane words are byte-swapped to host order");
    check(find_tag(SPRITEA_OldDataFormat, &v) && v == TRUE,
          "SPRITEA_OldDataFormat truthy tag forwarded as TRUE");

    /* 3b. SPRITEA_OldDataFormat TRUE with no SPRITEA_OutputHeight (height == 0) and
           SPRITEA_XReplication 1: native height2 is 1, so 2 + 2*1 = 4 words must be copied. */
    const ULONG old_zero_addr = 0x6200;
    static const UWORD old_zero_expected[4] = { 0x2211, 0x4433, 0xABCD, 0x1234 };
    for (unsigned i = 0; i < 4; ++i)
        put16(mem, old_zero_addr + i * 2, old_zero_expected[i]);
    const ULONG t4 = 0x5300;
    put32(mem, t4 + 0, SPRITEA_OldDataFormat); put32(mem, t4 + 4, 1);
    put32(mem, t4 + 8, SPRITEA_XReplication);  put32(mem, t4 + 12, 1);
    put32(mem, t4 + 16, TAG_DONE);             put32(mem, t4 + 20, 0);

    calls = 0;
    expect_old_mode = TRUE;
    expect_old_nwords = 4;
    regs.a[2] = old_zero_addr;
    regs.a[1] = t4;
    r = CALL_ALLOC_SPRITE_DATA(&ctx, &regs);
    check(r == next_out_handle && calls == 1 && seen_bm_ptr != mem + old_zero_addr,
          "old sprite data with no output height and XReplication 1 uses host temporary buffer");
    check(seen_old_count == 4 && memcmp(seen_old_words, old_zero_expected, sizeof(old_zero_expected)) == 0,
          "old sprite data with height 0 copies 2 + 2*1 words in host order");
    check(find_tag(SPRITEA_XReplication, &v) && (LONG)v == 1,
          "SPRITEA_XReplication 1 forwarded alongside OldDataFormat");

    /* 4. Bounds and refusal cases: NULL bitmap, out-of-range bitmap, truncated old data,
          truncated tagList. None may reach native AllocSpriteDataA(). */
    expect_old_mode = FALSE;
    calls = 0;
    regs.a[2] = 0; regs.a[1] = 0;
    check(CALL_ALLOC_SPRITE_DATA(&ctx, &regs) == 0 && calls == 0, "NULL bitmap makes no native call");

    calls = 0;
    regs.a[2] = ctx.mem_size - 20; regs.a[1] = 0;
    check(CALL_ALLOC_SPRITE_DATA(&ctx, &regs) == 0 && calls == 0, "truncated 68k BitMap refused");

    calls = 0;
    expect_old_mode = FALSE;
    regs.a[2] = ctx.mem_size - 10; regs.a[1] = t3; /* needs 16 bytes for 2 + 2*3 words */
    check(CALL_ALLOC_SPRITE_DATA(&ctx, &regs) == 0 && calls == 0, "truncated old sprite data refused");

    calls = 0;
    regs.a[2] = ctx.mem_size - 4; regs.a[1] = t4; /* needs 8 bytes for 2 + 2*1 words when height == 0 */
    check(CALL_ALLOC_SPRITE_DATA(&ctx, &regs) == 0 && calls == 0, "truncated height-0 old sprite data refused");

    calls = 0;
    regs.a[2] = gbm; regs.a[1] = ctx.mem_size - 4;
    check(CALL_ALLOC_SPRITE_DATA(&ctx, &regs) == 0 && calls == 0, "truncated tagList refused");

    /* 5. 68k BitMap plane and dimension validation (prevent unchecked native BitMapScale reads). */
    const ULONG bad_bm = 0x4400;
    /* 5a. Plane pointer 0. */
    put16(mem, bad_bm + 0, 2); put16(mem, bad_bm + 2, 6);
    mem[bad_bm + 4] = 0; mem[bad_bm + 5] = 2;
    put32(mem, bad_bm + 8, 0x4100); put32(mem, bad_bm + 12, 0);
    calls = 0; regs.a[2] = bad_bm; regs.a[1] = 0;
    check(CALL_ALLOC_SPRITE_DATA(&ctx, &regs) == 0 && calls == 0,
          "68k BitMap with NULL plane refused");

    /* 5b. Plane pointer -1 (0xFFFFFFFF). */
    put32(mem, bad_bm + 12, 0xFFFFFFFFUL);
    calls = 0; regs.a[2] = bad_bm; regs.a[1] = 0;
    check(CALL_ALLOC_SPRITE_DATA(&ctx, &regs) == 0 && calls == 0,
          "68k BitMap with -1 plane refused");

    /* 5c. Plane extending past end of program memory (needs 2 * 6 = 12 bytes, only 8 left). */
    put32(mem, bad_bm + 12, ctx.mem_size - 8);
    calls = 0; regs.a[2] = bad_bm; regs.a[1] = 0;
    check(CALL_ALLOC_SPRITE_DATA(&ctx, &regs) == 0 && calls == 0,
          "68k BitMap with plane running past memory end refused");

    /* 5d. Plane ending at exact memory end succeeds. */
    put32(mem, bad_bm + 12, ctx.mem_size - 12);
    calls = 0; regs.a[2] = bad_bm; regs.a[1] = 0;
    check(CALL_ALLOC_SPRITE_DATA(&ctx, &regs) == next_out_handle && calls == 1,
          "68k BitMap with plane ending at exact memory end accepted");

    /* 5e. Zero BytesPerRow, Rows, or Depth refused. */
    put16(mem, bad_bm + 0, 0);
    calls = 0; regs.a[2] = bad_bm; regs.a[1] = 0;
    check(CALL_ALLOC_SPRITE_DATA(&ctx, &regs) == 0 && calls == 0,
          "68k BitMap with zero BytesPerRow refused");
    put16(mem, bad_bm + 0, 2); put16(mem, bad_bm + 2, 0);
    calls = 0; regs.a[2] = bad_bm; regs.a[1] = 0;
    check(CALL_ALLOC_SPRITE_DATA(&ctx, &regs) == 0 && calls == 0,
          "68k BitMap with zero Rows refused");
    put16(mem, bad_bm + 2, 6); mem[bad_bm + 5] = 0;
    calls = 0; regs.a[2] = bad_bm; regs.a[1] = 0;
    check(CALL_ALLOC_SPRITE_DATA(&ctx, &regs) == 0 && calls == 0,
          "68k BitMap with zero Depth refused");

    /* 6. Tag list hardening: SPRITEA_Attached forwarded with its value,
          cyclic TAG_MORE refused, out-of-range X/Y replication refused,
          and OldDataFormat with height > 0xFFFF refused. */
    const ULONG t5 = 0x5400;
    put32(mem, t5 + 0, SPRITEA_Attached); put32(mem, t5 + 4, 0);
    put32(mem, t5 + 8, TAG_DONE);         put32(mem, t5 + 12, 0);
    calls = 0; regs.a[2] = gbm; regs.a[1] = t5;
    check(CALL_ALLOC_SPRITE_DATA(&ctx, &regs) == next_out_handle && calls == 1 &&
          find_tag(SPRITEA_Attached, &v) && v == 0,
          "SPRITEA_Attached FALSE is forwarded with its value");

    put32(mem, t5 + 4, 1);
    calls = 0; regs.a[2] = gbm; regs.a[1] = t5;
    check(CALL_ALLOC_SPRITE_DATA(&ctx, &regs) == next_out_handle && calls == 1 &&
          find_tag(SPRITEA_Attached, &v) && v == 1,
          "SPRITEA_Attached TRUE is forwarded to native");

    /* A repeated SPRITEA_Attached: native fails if any item is non-zero. */
    put32(mem, t5 + 0, SPRITEA_Attached); put32(mem, t5 + 4, 1);
    put32(mem, t5 + 8, SPRITEA_Attached); put32(mem, t5 + 12, 0);
    put32(mem, t5 + 16, TAG_DONE);        put32(mem, t5 + 20, 0);
    calls = 0; regs.a[2] = gbm; regs.a[1] = t5;
    check(CALL_ALLOC_SPRITE_DATA(&ctx, &regs) == next_out_handle && calls == 1 &&
          find_tag(SPRITEA_Attached, &v) && v == 1,
          "SPRITEA_Attached TRUE then FALSE is forwarded as non-zero");

    const ULONG t_cyc = 0x5500;
    put32(mem, t_cyc + 0, SPRITEA_Width); put32(mem, t_cyc + 4, 16);
    put32(mem, t_cyc + 8, TAG_MORE);      put32(mem, t_cyc + 12, t_cyc);
    calls = 0; regs.a[2] = gbm; regs.a[1] = t_cyc;
    check(CALL_ALLOC_SPRITE_DATA(&ctx, &regs) == 0 && calls == 0,
          "cyclic TAG_MORE tag list terminates and is refused");

    const ULONG t_rep = 0x5600;
    put32(mem, t_rep + 0, SPRITEA_XReplication); put32(mem, t_rep + 4, (ULONG)-5);
    put32(mem, t_rep + 8, TAG_DONE);             put32(mem, t_rep + 12, 0);
    calls = 0; regs.a[2] = gbm; regs.a[1] = t_rep;
    check(CALL_ALLOC_SPRITE_DATA(&ctx, &regs) == 0 && calls == 0,
          "out-of-range negative SPRITEA_XReplication refused");

    put32(mem, t_rep + 0, SPRITEA_YReplication); put32(mem, t_rep + 4, 3);
    calls = 0; regs.a[2] = gbm; regs.a[1] = t_rep;
    check(CALL_ALLOC_SPRITE_DATA(&ctx, &regs) == 0 && calls == 0,
          "out-of-range positive SPRITEA_YReplication refused");

    const ULONG t_big = 0x5700;
    put32(mem, t_big + 0, SPRITEA_OldDataFormat); put32(mem, t_big + 4, 1);
    put32(mem, t_big + 8, SPRITEA_OutputHeight);  put32(mem, t_big + 12, 0x10000);
    put32(mem, t_big + 16, TAG_DONE);             put32(mem, t_big + 20, 0);
    calls = 0; regs.a[2] = old_addr; regs.a[1] = t_big;
    check(CALL_ALLOC_SPRITE_DATA(&ctx, &regs) == 0 && calls == 0,
          "OldDataFormat with height > 0xFFFF refused");

    check(allocs == frees, "no host memory leaked across calls");

    printf("AllocSpriteDataA: %u checks, %u failed\n", checks, failures);
    return failures ? EXIT_FAILURE : EXIT_SUCCESS;
}
