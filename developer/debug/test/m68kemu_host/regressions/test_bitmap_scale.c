/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.
    Author: Michele Dipace (@kaffeine1)

    BitMapScale reads the 68k BitScaleArgs and writes back the size, and
    hands native no BitMap over the program's planes that native would
    read or write outside of.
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
struct BitMap { UWORD BytesPerRow, Rows; UBYTE Flags, Depth; UWORD pad; PLANEPTR Planes[8]; };
struct M68KEmuContext { UBYTE *mem; ULONG mem_size, plane_base; BOOL low_guard; };
struct M68KBitMapView { ULONG bpr, rows, depth; ULONG planes[8]; };
#include "args.inc"

#define THUNK_A(n) (*(ULONG *)cpu)
#define THUNK_PTR(n) (ctx->mem + THUNK_A(n))
enum { SRC = 0x1234, DST = 0x5678, MEM = 0x400, A0 = 0x40, PLANES = 0x200 };
static ULONG unknown, seen[2];
static struct BitMap *resolved[2];
static struct M68KBitMapView views[2];
static unsigned lookups, calls, refreshes, failures;
static BOOL fields_ok, refresh_ok;
static union { struct BitScaleArgs align; UBYTE bytes[MEM]; } guest;

static void bitmap_native(struct M68KEmuContext *ctx, struct M68KBitMapView *v, struct BitMap *nb);

static void m68k_low_write_trap(struct M68KEmuContext *ctx, ULONG addr, const char *why)
{
    (void)ctx; (void)addr; (void)why;
    abort();
}

/* planes in the program's memory, made native the way the library does */
static struct BitMap *m68k_bitmap_in(struct M68KEmuContext *ctx, ULONG addr, struct BitMap *scratch)
{
    unsigned index = lookups++;
    if (index >= 2)
        return NULL;
    seen[index] = addr;
    if (!scratch || addr == unknown || (addr != SRC && addr != DST))
        return NULL;
    bitmap_native(ctx, &views[addr == DST], scratch);
    return resolved[index] = scratch;
}

/* the native rounding, without its 16-bit overflow */
static UWORD ScalerDiv(UWORD factor, UWORD numerator, UWORD denominator)
{
    ULONG product = (ULONG)factor * numerator, res;

    if (!factor || !numerator || !denominator)
        return 0;
    res = product / denominator;
    if (!res)
        return 1;
    if (product % denominator >= ((ULONG)denominator + 1) >> 1)
        res++;
    return (UWORD)res;
}

static void BitMapScale(struct BitScaleArgs *args)
{
    ++calls;
    const UWORD expected[] = { 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12 };
    const UWORD actual[] = {
        args->bsa_SrcX, args->bsa_SrcY, args->bsa_SrcWidth, args->bsa_SrcHeight,
        args->bsa_XSrcFactor, args->bsa_YSrcFactor, args->bsa_DestX, args->bsa_DestY,
        args->bsa_DestWidth, args->bsa_DestHeight, args->bsa_XDestFactor, args->bsa_YDestFactor
    };
    fields_ok = memcmp(actual, expected, sizeof(expected)) == 0 && lookups == 2 &&
        seen[0] == SRC && seen[1] == DST && resolved[0] != resolved[1] &&
        args->bsa_SrcBitMap == resolved[0] && args->bsa_DestBitMap == resolved[1] &&
        args->bsa_Flags == 0x89abcdef && args->bsa_XDDA == 0x1357 && args->bsa_YDDA == 0x2468 &&
        args->bsa_Reserved1 == 0x10203040 && args->bsa_Reserved2 == 0x50607080;
    args->bsa_DestWidth = 0x135b;
    args->bsa_DestHeight = 0x246a;
}

static void planar_refresh(struct M68KEmuContext *ctx, LONG x, LONG y, LONG w, LONG h)
{
    (void)ctx;
    ++refreshes;
    refresh_ok = x == 7 && y == 8 && w == 0x135b && h == 0x246a;
}

#include "thunk.inc"

static void check(BOOL condition, const char *message)
{
    if (!condition) {
        ++failures;
        fprintf(stderr, "FAIL: %s\n", message);
    }
}

static void put16(ULONG addr, UWORD value)
{
    guest.bytes[addr] = (UBYTE)(value >> 8);
    guest.bytes[addr + 1] = (UBYTE)value;
}

static void put32(ULONG addr, ULONG value)
{
    put16(addr, (UWORD)(value >> 16));
    put16(addr + 2, (UWORD)value);
}

/* Source 16x8 at 0x100 and destination 16x16 at PLANES, two planes each.
   The block scales 3x4 at (1,2) by 11/5 and 12/6 to 7x8 at (7,8): the
   destination rows end exactly at Rows. */
static void reset(void)
{
    static const struct M68KBitMapView src = { 2, 8, 2, { 0x100, 0x110 } };
    static const struct M68KBitMapView dst = { 2, 16, 2, { PLANES, PLANES + 0x20 } };

    memset(guest.bytes, 0xa5, sizeof(guest.bytes));
    for (unsigned i = 0; i < 12; ++i)
        put16(A0 + 2 * i, (UWORD)(i + 1));
    put32(A0 + 24, SRC);
    put32(A0 + 28, DST);
    put32(A0 + 32, 0x89abcdef);
    put32(A0 + 36, 0x13572468);
    put32(A0 + 40, 0x10203040);
    put32(A0 + 44, 0x50607080);
    views[0] = src;
    views[1] = dst;
    unknown = 0;
    calls = refreshes = lookups = 0;
    fields_ok = refresh_ok = FALSE;
}

/* Run the thunk; a call that reaches native changes only the size. */
static void run(struct M68KEmuContext *ctx, ULONG a0, BOOL reaches, const char *message)
{
    UBYTE expected[sizeof(guest.bytes)];

    memcpy(expected, guest.bytes, sizeof(expected));
    if (reaches) {
        static const UBYTE size[] = { 0x13, 0x5b, 0x24, 0x6a };
        memcpy(expected + a0 + 16, size, sizeof(size));
    }
    CALL_BITMAP_SCALE(ctx, &a0);
    check(calls == (reaches ? 1u : 0u), message);
    check(reaches || refreshes == 0, message);
    check(memcmp(guest.bytes, expected, sizeof(expected)) == 0, message);
}

int main(void)
{
    struct M68KEmuContext ctx = { guest.bytes, MEM, PLANES, 0 };
    unsigned checks = 0;

    reset();
    run(&ctx, A0, TRUE, "a fitting call reaches native and writes the big-endian size");
    check(fields_ok, "all native fields and both bitmap resolutions");
    check(refreshes == 1 && refresh_ok, "refresh uses the scaled destination rectangle");
    checks += 5;

    for (unsigned i = 0; i < 3; ++i) {
        reset();
        unknown = i == 0 ? SRC : DST;
        run(&ctx, i == 2 ? MEM - 47 : A0, FALSE, "unknown bitmap or short block never reaches native");
        check(i != 2 || lookups == 0, "short block never resolves a bitmap");
        checks += 4;
    }

    reset();
    views[1].rows = 15;
    run(&ctx, A0, FALSE, "destination too short for the scaled height");
    reset();
    views[1].bpr = 1;
    run(&ctx, A0, FALSE, "destination too narrow for the scaled width");
    reset();
    views[0].rows = 5;
    run(&ctx, A0, FALSE, "source rectangle past the source rows");
    reset();
    put16(A0, 14);
    run(&ctx, A0, FALSE, "source rectangle past the source width");
    reset();
    views[1].planes[1] = 0;
    run(&ctx, A0, FALSE, "a plane of 0");
    reset();
    views[0].planes[0] = 0xFFFFFFFF;
    run(&ctx, A0, FALSE, "a plane of 0xFFFFFFFF");
    reset();
    views[1].planes[1] = MEM - 31;
    run(&ctx, A0, FALSE, "a plane running past the end of program memory");
    reset();
    views[0].planes[1] = MEM;
    run(&ctx, A0, FALSE, "a plane past the end of program memory");
    checks += 8 * 3;

    reset();
    put32(A0 + 28, SRC);
    run(&ctx, A0, FALSE, "one BitMap as source and destination is refused as native does");
    check(lookups == 0, "one BitMap as source and destination resolves nothing");
    checks += 4;

    /* every limit met exactly: 13+3 and 9+7 columns of 16, 4+4 and 8+8
       rows, the last destination plane ending at the end of memory */
    reset();
    put16(A0, 13);
    put16(A0 + 2, 4);
    put16(A0 + 12, 9);
    views[1].planes[1] = MEM - 32;
    run(&ctx, A0, TRUE, "a rectangle ending exactly at the bitmap edges reaches native");
    reset();
    views[0].depth = 1;
    views[1].planes[1] = 0;
    run(&ctx, A0, TRUE, "planes past the smaller depth are not looked at");
    reset();
    put16(A0 + 8, 0);
    views[1].rows = 1;
    run(&ctx, A0, TRUE, "an empty scaled size touches no plane and reaches native");
    checks += 3 * 3;

    printf("BitMapScale: %u checks, %u failed\n", checks, failures);
    return failures ? EXIT_FAILURE : EXIT_SUCCESS;
}
