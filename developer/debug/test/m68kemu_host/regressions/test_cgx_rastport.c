/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.
    Author: Michele Dipace (@kaffeine1)

    CyberGraphX pixel calls using guest-owned, shadowed and handled RastPorts.
*/
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef uint32_t ULONG;
typedef int32_t LONG;
typedef uint16_t UWORD;
typedef int16_t WORD;
typedef uint8_t UBYTE;
typedef int8_t BYTE;
typedef uintptr_t IPTR;
typedef void *APTR;
typedef int BOOL;
#define TRUE 1
#define FALSE 0
#define MEMF_CLEAR (1UL << 16)
#include "constants.inc"

struct BitMap { int unused; };
struct TextFont { int unused; };
struct Layer { int unused; };
struct TagItem { ULONG tag; };
struct RastPort
{
    struct Layer *Layer;
    struct BitMap *BitMap;
    struct TextFont *Font;
    UBYTE fg, bg, mode, Mask;
    BYTE AOlPen, linpatcnt;
    UWORD Flags, LinePtrn;
    WORD cp_x, cp_y, PenWidth, PenHeight;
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
    ULONG mem_size, num_handles;
    IPTR *handles;
    UWORD num_shadows;
    struct { ULONG m68k_addr; void *native_ptr; UWORD type; } shadow_map[4];
    UWORD num_own_rps;
    struct { ULONG mrp; APTR rp; UBYTE seen[M68KEMU_RP_SEEN_SIZE]; } rp_seen[M68KEMU_RP_SEEN_MAX];
    UBYTE rp_seen_next;
};

struct M68KThunkEntry
{
    ULONG lvo;
    IPTR (*thunk)(struct M68KEmuContext *, void *);
};

struct Cpu { ULONG a[8], d[8]; };
#define THUNK_A(n) (((struct Cpu *)cpu)->a[n])
#define THUNK_D(n) (((struct Cpu *)cpu)->d[n])
#define THUNK_PTR(n) m68k_to_host_or_shadow(ctx, THUNK_A(n))

enum { BITMAP = 0x80, OWN_RP = 0x100, SHADOW_RP = 0x200, PIXELS = 0x300, PALETTE = 0x400 };
static struct BitMap bitmap;
static struct RastPort shadow_rp, handled_rp;
static void *seen_rp, *seen_buffer;
static ULONG seen_lvo, seen_colour, seen_second, seen_unused;
static const void *short_guest_palette;
static unsigned failures;

static void *shadow_lookup(struct M68KEmuContext *ctx, ULONG addr)
{
    for (UWORD i = 0; i < ctx->num_shadows; ++i)
        if (ctx->shadow_map[i].m68k_addr == addr)
            return ctx->shadow_map[i].native_ptr;
    return NULL;
}

static ULONG shadow_register(struct M68KEmuContext *ctx, ULONG addr, void *native, UWORD type)
{
    UWORD slot = ctx->num_shadows++;
    if (slot >= sizeof(ctx->shadow_map) / sizeof(ctx->shadow_map[0]))
        abort();
    ctx->shadow_map[slot].m68k_addr = addr;
    ctx->shadow_map[slot].native_ptr = native;
    ctx->shadow_map[slot].type = type;
    return addr;
}

static struct BitMap *m68k_bitmap_in(struct M68KEmuContext *ctx, ULONG addr, struct BitMap *scratch)
{
    (void)ctx; (void)scratch;
    return addr == BITMAP ? &bitmap : NULL;
}

static void *AllocVec(size_t bytes, ULONG flags) { (void)flags; return calloc(1, bytes); }
static void FreeVec(void *p) { free(p); }
static void InitRastPort(struct RastPort *rp) { memset(rp, 0, sizeof(*rp)); }
static void SetFont(struct RastPort *rp, struct TextFont *font) { rp->Font = font; }
static void SetABPenDrMd(struct RastPort *rp, UBYTE fg, UBYTE bg, UBYTE mode)
{
    rp->fg = fg;
    rp->bg = bg;
    rp->mode = mode;
}
static struct TagItem *m68k_to_native_taglist(struct M68KEmuContext *ctx, ULONG tags)
{
    (void)ctx; (void)tags;
    return NULL;
}

static ULONG record_call(ULONG lvo, void *rp, void *buffer)
{
    seen_lvo = lvo;
    seen_rp = rp;
    seen_buffer = buffer;
    return lvo;
}

static ULONG record_lut(void *rp, void *src, void *palette)
{
    seen_colour = 0;
    if (palette)
    {
        memcpy(&seen_colour, palette, sizeof(seen_colour));
        if (short_guest_palette && palette != short_guest_palette)
        {
            const ULONG *colours = palette;
            seen_second = colours[1];
            seen_unused = colours[2] | colours[255];
        }
    }
    return record_call(198, rp, src);
}

/* Consume the scalar arguments while recording the pointer passed to each
   native API. Keep these stubs independent of the selected thunk body. */
#define SCALARS(...) ((void)(ULONG[]){__VA_ARGS__})
#define ScalePixelArray(src,w,h,m,rp,x,y,dw,dh,f) \
    (SCALARS(w,h,m,x,y,dw,dh,f), record_call(90,rp,src))
#define ReadRGBPixel(rp,x,y) (SCALARS(x,y), record_call(108,rp,NULL))
#define WriteRGBPixel(rp,x,y,p) (SCALARS(x,y,p), record_call(114,rp,NULL))
#define ReadPixelArray(dst,x,y,m,rp,sx,sy,w,h,f) \
    (SCALARS(x,y,m,sx,sy,w,h,f), record_call(120,rp,dst))
#define WritePixelArray(src,x,y,m,rp,dx,dy,w,h,f) \
    (SCALARS(x,y,m,dx,dy,w,h,f), record_call(126,rp,src))
#define MovePixelArray(x,y,rp,dx,dy,w,h) (SCALARS(x,y,dx,dy,w,h), record_call(132,rp,NULL))
#define InvertPixelArray(rp,x,y,w,h) (SCALARS(x,y,w,h), record_call(144,rp,NULL))
#define FillPixelArray(rp,x,y,w,h,p) (SCALARS(x,y,w,h,p), record_call(150,rp,NULL))
#define ExtractColor(rp,bm,c,x,y,w,h) (SCALARS(c,x,y,w,h), record_call(186,rp,bm))
#define WriteLUTPixelArray(src,x,y,m,rp,t,dx,dy,w,h,f) \
    (SCALARS(x,y,m,dx,dy,w,h,f), record_lut(rp,src,t))
#define WritePixelArrayAlpha(src,x,y,m,rp,dx,dy,w,h,a) \
    (SCALARS(x,y,m,dx,dy,w,h,a), record_call(216,rp,src))
#define BltTemplateAlpha(src,x,m,rp,dx,dy,w,h) \
    (SCALARS(x,m,dx,dy,w,h), (void)record_call(222,rp,src))
#define ProcessPixelArray(rp,x,y,w,h,op,v,t) \
    (SCALARS(x,y,w,h,op,v), (void)record_call(228,rp,t))

#include "thunks.inc"

static void check(int condition, ULONG lvo, const char *description)
{
    if (!condition)
    {
        fprintf(stderr, "LVO -%lu: %s\n", (unsigned long)lvo, description);
        ++failures;
    }
}

static void call_pixel(struct M68KEmuContext *ctx, const struct M68KThunkEntry *entry,
                       ULONG port, struct RastPort *native)
{
    ULONG lvo = entry->lvo;
    struct Cpu cpu = {.a = {PIXELS, port, PALETTE}, .d = {1, 2, 9, 3, 4, 5, 6, 0}};
    void *buffer = NULL;

    if (lvo == 186)
    {
        cpu.a[0] = port;
        cpu.a[1] = BITMAP;
        buffer = &bitmap;
    }
    else if (lvo == 90 || lvo == 120 || lvo == 126 || lvo == 198 || lvo == 216 || lvo == 222)
        buffer = ctx->mem + PIXELS;

    seen_lvo = 0;
    IPTR result = entry->thunk(ctx, &cpu);
    if (port == OWN_RP)
    {
        native = shadow_lookup(ctx, OWN_RP);
        check(native && native->BitMap == &bitmap && native->fg == 9, lvo,
              "guest RastPort must create a native twin and copy its fields");
    }
    if (!port)
    {
        check(seen_lvo == 0 && result == 0, lvo, "null RastPort must skip the native call");
        return;
    }
    check(seen_lvo == lvo && seen_rp == native, lvo, "native call must receive the resolved RastPort");
    check(seen_buffer == buffer, lvo, "wrong native buffer");
    check(result == (lvo >= 222 ? 0 : lvo), lvo, "wrong return value");
    if (lvo == 198)
    {
        check(seen_colour == 0x00123456, lvo, "XRGB8 colour must be in native byte order");
        const UBYTE short_table[] = {0, 0x12, 0x34, 0x56, 0, 0x9a, 0xbc, 0xde, 0xff};
        cpu.a[2] = ctx->mem_size - sizeof(short_table);
        memcpy(ctx->mem + cpu.a[2], short_table, sizeof(short_table));
        short_guest_palette = ctx->mem + cpu.a[2];
        seen_lvo = 0;
        seen_second = seen_unused = (ULONG)-1;
        check(entry->thunk(ctx, &cpu) == lvo && seen_lvo == lvo && seen_rp == native, lvo,
              "short palette with two complete entries reaches native drawing");
        check(seen_colour == 0x00123456 && seen_second == 0x009abcde && seen_unused == 0, lvo,
              "short palette converts complete entries and zeroes the rest");
        short_guest_palette = NULL;
    }
}

int main(void)
{
    UBYTE mem[4096] = {0};
    IPTR handles[] = {(IPTR)&handled_rp};
    struct M68KEmuContext ctx = {
        .mem = mem, .mem_size = sizeof(mem), .handles = handles, .num_handles = 1,
    };

    shadow_register(&ctx, SHADOW_RP, &shadow_rp, 1);
    shadow_register(&ctx, BITMAP, &bitmap, 2);
    mem[OWN_RP + 7] = BITMAP;
    mem[OWN_RP + 25] = 9;
    mem[PALETTE + 1] = 0x12;
    mem[PALETTE + 2] = 0x34;
    mem[PALETTE + 3] = 0x56;
    for (unsigned i = 0; i < sizeof(tested_thunks) / sizeof(tested_thunks[0]); ++i)
    {
        const struct M68KThunkEntry *entry = &tested_thunks[i];
        call_pixel(&ctx, entry, OWN_RP, NULL);
        void *own = shadow_lookup(&ctx, OWN_RP);
        if (own)
        {
            free(own);
            --ctx.num_shadows;
            --ctx.num_own_rps;
        }
        call_pixel(&ctx, entry, SHADOW_RP, &shadow_rp);
        call_pixel(&ctx, entry, M68KEMU_HANDLE_BASE, &handled_rp);
        call_pixel(&ctx, entry, 0, NULL);
    }

    if (!failures)
        puts("CyberGraphX RastPorts: all 13 pixel vectors passed");
    return failures ? EXIT_FAILURE : EXIT_SUCCESS;
}
