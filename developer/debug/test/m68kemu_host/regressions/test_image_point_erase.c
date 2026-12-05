/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.
    Author: Michele Dipace (@kaffeine1)

    PointInImage and EraseImage take a native Image, never program memory.
*/
#include <stdint.h>
#include <stdio.h>

typedef uint32_t ULONG;
typedef int32_t LONG;
typedef int16_t WORD;
typedef uintptr_t IPTR;
typedef void *APTR;
typedef int BOOL;
enum { FALSE, TRUE, IMAGE = 0x100, RASTPORT = 0x200, UNKNOWN = 0x300, OBJECT = 0x400 };
#define INSIDE 0xfffe0007u
#define OUTSIDE 0x00080009u
static struct Image { unsigned char bytes[20]; } image_marker, object_marker;
static struct RastPort { int marker; } rp_marker;
static struct M68KEmuContext { struct Image raw_image; } context;
struct Registers { ULONG a[2], d[2]; };
struct M68KThunkEntry { ULONG lvo; IPTR (*thunk)(struct M68KEmuContext *, void *); };
static struct Calls {
    ULONG image_addr, rp_addr, point;
    struct Image *image;
    struct RastPort *rp;
    WORD left, top;
    unsigned conversions, calls, frees;
} seen;
static int failures;
#define CHECK(expr) do { if (!(expr)) { fprintf(stderr, "line %d: %s\n", __LINE__, #expr); failures++; } } while (0)

static struct Image *image_from_m68k(struct M68KEmuContext *ctx, ULONG addr, int depth)
{
    (void)ctx;
    CHECK(depth == 64);
    seen.conversions++;
    seen.image_addr = addr;
    return addr == IMAGE ? &image_marker : NULL;
}

/* an image object the program holds has a native Image behind it */
static void *shadow_lookup(struct M68KEmuContext *ctx, ULONG addr)
{
    (void)ctx;
    return addr == OBJECT ? &object_marker : NULL;
}

static void image_free(struct Image *image)
{
    CHECK(image == &image_marker && seen.calls == 1);
    seen.frees++;
}

static struct RastPort *resolve_rp(struct M68KEmuContext *ctx, ULONG addr)
{
    (void)ctx;
    seen.rp_addr = addr;
    return addr == RASTPORT ? &rp_marker : NULL;
}

static BOOL PointInImage(ULONG point, struct Image *image)
{
    seen.calls++;
    seen.point = point;
    seen.image = image;
    return !image || (image != &context.raw_image && point == INSIDE);
}

static void EraseImage(struct RastPort *rp, struct Image *image, WORD left, WORD top)
{
    seen.calls++;
    seen.rp = rp;
    seen.image = image;
    seen.left = left;
    seen.top = top;
}

#define THUNK_A(n) (((struct Registers *)cpu)->a[n])
#define THUNK_D(n) (((struct Registers *)cpu)->d[n])
#define THUNK_PTR(n) (THUNK_A(n) ? &ctx->raw_image : NULL)
#include "image_thunks.inc"

static void dispatch(ULONG lvo, struct Registers *regs)
{
    const struct M68KThunkEntry *tables[] = { manual_thunks, gen_thunks };
    seen = (struct Calls){0};
    for (size_t table = 0; table < sizeof(tables) / sizeof(tables[0]); table++)
        for (const struct M68KThunkEntry *entry = tables[table]; entry->lvo; entry++)
            if (entry->lvo == lvo && entry->thunk) {
                regs->d[0] = (ULONG)entry->thunk(&context, regs);
                return;
            }
    CHECK(0);
}

int main(void)
{
    const struct { ULONG image, point, result; unsigned calls; } points[] = {
        { IMAGE, INSIDE, TRUE, 1 }, { IMAGE, OUTSIDE, FALSE, 1 },
        { UNKNOWN, INSIDE, FALSE, 0 }, { 0, INSIDE, TRUE, 0 }, { OBJECT, INSIDE, TRUE, 1 },
    };
    for (size_t i = 0; i < sizeof(points) / sizeof(points[0]); i++) {
        struct Registers regs = { { points[i].image }, { points[i].point } };
        unsigned converts = points[i].image == IMAGE || points[i].image == UNKNOWN;
        dispatch(624, &regs);
        CHECK(regs.d[0] == points[i].result && seen.conversions == converts);
        CHECK(seen.calls == points[i].calls && seen.frees == (points[i].image == IMAGE));
        if (points[i].calls)
            CHECK(seen.image == (points[i].image == IMAGE ? &image_marker : &object_marker) &&
                  seen.point == points[i].point);
    }

    const ULONG erase[][2] = { { RASTPORT, IMAGE }, { UNKNOWN, IMAGE }, { RASTPORT, UNKNOWN },
                               { RASTPORT, OBJECT }, { RASTPORT, 0 } };
    for (size_t i = 0; i < sizeof(erase) / sizeof(erase[0]); i++) {
        struct Registers regs = { { erase[i][0], erase[i][1] }, { 0x1fff9u, 0x20008u } };
        unsigned converts = erase[i][0] == RASTPORT && (erase[i][1] == IMAGE || erase[i][1] == UNKNOWN);
        unsigned calls = erase[i][0] == RASTPORT && (erase[i][1] == IMAGE || erase[i][1] == OBJECT);
        dispatch(630, &regs);
        CHECK(seen.rp_addr == erase[i][0] && seen.conversions == converts);
        CHECK(seen.calls == calls && seen.frees == (calls && erase[i][1] == IMAGE));
        if (calls)
            CHECK(seen.rp == &rp_marker && seen.left == -7 && seen.top == 8 &&
                  seen.image == (erase[i][1] == IMAGE ? &image_marker : &object_marker));
    }
    printf("PointInImage and EraseImage: %d checks failed\n", failures);
    return failures ? 1 : 0;
}
