/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.
    Author: Michele Dipace (@kaffeine1)

    BitMapScale reads the 68k BitScaleArgs and writes back the size.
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
struct BitMap { UBYTE *Planes[1]; };
struct M68KEmuContext { UBYTE *mem; ULONG mem_size, plane_base; BOOL low_guard; };
#include "args.inc"

#define THUNK_A(n) (*(ULONG *)cpu)
#define THUNK_PTR(n) (ctx->mem + THUNK_A(n))
enum { SRC = 0x1234, DST = 0x5678 };
static ULONG unknown, seen[2];
static struct BitMap *resolved[2];
static unsigned lookups, calls, refreshes, failures;
static const void *raw_args;
static BOOL fields_ok, refresh_ok;

static void m68k_low_write_trap(struct M68KEmuContext *ctx, ULONG addr, const char *why)
{
    (void)ctx; (void)addr; (void)why;
    abort();
}

static struct BitMap *m68k_bitmap_in(struct M68KEmuContext *ctx, ULONG addr, struct BitMap *scratch)
{
    unsigned index = lookups++;
    if (index >= 2)
        return NULL;
    seen[index] = addr;
    if (!scratch || addr == unknown || (addr != SRC && addr != DST))
        return NULL;
    scratch->Planes[0] = addr == DST ? ctx->mem + ctx->plane_base : NULL;
    return resolved[index] = scratch;
}

static void BitMapScale(struct BitScaleArgs *args)
{
    ++calls;
    /* Handed the program's own bytes, there is no native struct to read. */
    if (args == raw_args)
        return;
    const UWORD expected[] = { 0x0102, 0x0203, 0x0304, 0x0405, 0x0506, 0x0607,
                               0x0708, 0x0809, 0x090a, 0x0a0b, 0x0b0c, 0x0c0d };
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
    refresh_ok = x == 0x0708 && y == 0x0809 && w == 0x135b && h == 0x246a;
}

#include "thunk.inc"

static void check(BOOL condition, const char *message)
{
    if (!condition) {
        ++failures;
        fprintf(stderr, "FAIL: %s\n", message);
    }
}

int main(void)
{
    static const UBYTE input[48] = {
        1,2, 2,3, 3,4, 4,5, 5,6, 6,7, 7,8, 8,9, 9,10, 10,11, 11,12, 12,13,
        0,0,0x12,0x34, 0,0,0x56,0x78, 0x89,0xab,0xcd,0xef, 0x13,0x57,0x24,0x68,
        0x10,0x20,0x30,0x40, 0x50,0x60,0x70,0x80
    };
    static const UBYTE size[] = { 0x13, 0x5b, 0x24, 0x6a };
    union { struct BitScaleArgs align; UBYTE bytes[sizeof(struct BitScaleArgs) + 52]; } guest;
    ULONG a0 = sizeof(struct BitScaleArgs);
    UBYTE expected[sizeof(guest.bytes)];
    struct M68KEmuContext ctx = { guest.bytes, a0 + sizeof(input), 4, 0 };
    raw_args = guest.bytes + a0;
    memset(guest.bytes, 0xa5, sizeof(guest.bytes));
    memcpy(guest.bytes + a0, input, sizeof(input));
    memcpy(expected, guest.bytes, sizeof(expected));
    memcpy(expected + a0 + 16, size, sizeof(size));
    CALL_BITMAP_SCALE(&ctx, &a0);
    check(calls == 1 && fields_ok, "all native fields and both bitmap resolutions");
    check(memcmp(guest.bytes, expected, sizeof(expected)) == 0, "only the big-endian size changes");
    check(refreshes == 1 && refresh_ok, "refresh uses the scaled destination rectangle");

    for (unsigned i = 0; i < 3; ++i) {
        unknown = i == 0 ? SRC : i == 1 ? DST : 0;
        if (i == 2)
            --ctx.mem_size;
        memcpy(guest.bytes + a0, input, sizeof(input));
        memcpy(expected + a0, input, sizeof(input));
        calls = refreshes = lookups = 0;
        CALL_BITMAP_SCALE(&ctx, &a0);
        check(calls == 0 && refreshes == 0, "unknown bitmap or short block never reaches native");
        check(i != 2 || lookups == 0, "short block never resolves a bitmap");
        check(memcmp(guest.bytes, expected, sizeof(expected)) == 0, "refused call preserves guest bytes");
    }
    printf("BitMapScale: 12 checks, %u failed\n", failures);
    return failures ? EXIT_FAILURE : EXIT_SUCCESS;
}
