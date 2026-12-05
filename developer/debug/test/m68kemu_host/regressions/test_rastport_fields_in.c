/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.
    Author: Michele Dipace (@kaffeine1)

    Host regression for the RastPort fields a 68k program writes itself
    (the graphics/gfxmacros.h macros and direct field writes).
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
typedef int BOOL;

#define TRUE 1
#define FALSE 0
#define MEMF_CLEAR (1UL << 16)

#include "constants.inc"

#ifndef M68KEMU_RP_SEEN_SIZE
#define M68KEMU_RP_SEEN_SIZE 42
#define M68KEMU_RP_SEEN_MAX 16
#endif

/* graphics/rastport.h, and AROS's private pen-less flag */
#define FRST_DOT    0x0001
#define AREAOUTLINE 0x0008
#define RPF_NO_PENS 0x4000
#define RPF_REMAP   0x2000
#define JAM1 0
#define JAM2 1

struct BitMap { UBYTE Depth; };
struct Layer { int unused; };
struct TextFont { int unused; };

struct RastPort
{
    struct Layer *Layer;
    struct BitMap *BitMap;
    UBYTE Mask;
    BYTE FgPen, BgPen, AOlPen, DrawMode, AreaPtSz, linpatcnt, dummy;
    UWORD Flags, LinePtrn;
    WORD cp_x, cp_y, PenWidth, PenHeight;
    struct TextFont *Font;
    UBYTE AlgoStyle, TxFlags;
    UWORD TxHeight, TxWidth, TxBaseline;
    WORD TxSpacing;
};

struct M68KEmuContext
{
    UBYTE *mem;
    ULONG mem_size;
    BOOL low_guard;
    UWORD num_shadows;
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

static void m68k_low_write_trap(struct M68KEmuContext *ctx, ULONG addr, const char *who)
{
    (void)ctx;
    fprintf(stderr, "unexpected low write at 0x%lx by %s\n", (unsigned long)addr, who);
    abort();
}

static void *AllocVec(ULONG size, ULONG flags)
{
    (void)flags;
    return calloc(1, size);
}

static void FreeVec(void *p) { free(p); }

static void *shadow_lookup(struct M68KEmuContext *ctx, ULONG addr)
{
    for (UWORD i = 0; i < ctx->num_shadows; i++)
        if (ctx->shadow_map[i].m68k_addr == addr)
            return ctx->shadow_map[i].native_ptr;
    return NULL;
}

static ULONG shadow_register(struct M68KEmuContext *ctx, ULONG addr, void *native, UWORD type)
{
    UWORD i = ctx->num_shadows++;
    ctx->shadow_map[i].m68k_addr = addr;
    ctx->shadow_map[i].native_ptr = native;
    ctx->shadow_map[i].type = type;
    return addr;
}

static ULONG shadow_create_by_name(struct M68KEmuContext *ctx, const char *name, void *native)
{
    (void)ctx;
    (void)name;
    (void)native;
    return 0;
}

static struct BitMap own_bitmap = { 4 };

static struct BitMap *m68k_bitmap_in(struct M68KEmuContext *ctx, ULONG addr, struct BitMap *scratch)
{
    (void)ctx;
    (void)scratch;
    return addr ? &own_bitmap : NULL;
}

/* The native calls, as rom/graphics does them */
static void SetFont(struct RastPort *rp, struct TextFont *tf) { rp->Font = tf; }

static void InitRastPort(struct RastPort *rp)
{
    memset(rp, 0, sizeof(*rp));
    rp->Mask = 0xFF;
    rp->FgPen = -1;
    rp->AOlPen = -1;
    rp->DrawMode = JAM2;
    rp->LinePtrn = 0xFFFF;
}

static void SetABPenDrMd(struct RastPort *rp, ULONG apen, ULONG bpen, ULONG mode)
{
    rp->FgPen = (BYTE)apen;
    rp->BgPen = (BYTE)bpen;
    rp->DrawMode = (BYTE)mode;
    rp->linpatcnt = 15;
    rp->Flags &= ~RPF_NO_PENS;
}

static ULONG SetOutlinePen(struct RastPort *rp, ULONG pen)
{
    ULONG old = (UBYTE)rp->AOlPen;
    rp->AOlPen = (BYTE)pen;
    rp->Flags |= AREAOUTLINE;
    return old;
}

static ULONG SetWriteMask(struct RastPort *rp, ULONG mask)
{
    rp->Mask = (UBYTE)mask;
    return (ULONG)-1;
}

/* What Draw() saw on entry */
static struct RastPort drawn;
static unsigned draws;

static void Draw(struct RastPort *rp, LONG x, LONG y)
{
    drawn = *rp;
    draws++;
    rp->linpatcnt = (BYTE)(((LONG)rp->linpatcnt - (x - rp->cp_x)) & 15);
    rp->Flags &= ~FRST_DOT;
    rp->cp_x = (WORD)x;
    rp->cp_y = (WORD)y;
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

enum { MEM_SIZE = 0x4000, WIN_RP = 0x1000, OWN_RP = 0x1100, COPY_RP = 0x1200 };

static UWORD get16(const UBYTE *p, ULONG o) { return (UWORD)((p[o] << 8) | p[o + 1]); }

static void put16(UBYTE *p, ULONG o, UWORD v)
{
    p[o] = (UBYTE)(v >> 8);
    p[o + 1] = (UBYTE)v;
}

/* graphics/gfxmacros.h on the 68k copy, with independent offsets */
static void set_open(UBYTE *rp, UBYTE pen) { rp[27] = pen; put16(rp, 32, get16(rp, 32) | AREAOUTLINE); }
static void bndryoff(UBYTE *rp) { put16(rp, 32, get16(rp, 32) & ~AREAOUTLINE); }
static void set_wrmsk(UBYTE *rp, UBYTE mask) { rp[24] = mask; }

static void set_drpt(UBYTE *rp, UWORD pattern)
{
    put16(rp, 34, pattern);
    put16(rp, 32, get16(rp, 32) | FRST_DOT | 0x10);
    rp[30] = 15;
}

static void draw(struct M68KEmuContext *ctx, ULONG rp, WORD x, WORD y)
{
    struct FakeCPU cpu = { .a = { 0, rp }, .d = { (ULONG)(LONG)x, (ULONG)(LONG)y } };
    CALL_DRAW(ctx, &cpu);
}

static void native_call(struct M68KEmuContext *ctx, IPTR (*thunk)(struct M68KEmuContext *, void *),
                        ULONG rp, ULONG value)
{
    struct FakeCPU cpu = { .a = { rp }, .d = { value } };
    thunk(ctx, &cpu);
}

/* A program's other fields, written straight into its RastPort */
static void write_fields(UBYTE *rp)
{
    rp[25] = 4;                 /* FgPen */
    rp[26] = 2;                 /* BgPen */
    rp[28] = JAM1;              /* DrawMode */
    put16(rp, 36, 10);          /* cp_x */
    put16(rp, 38, 20);          /* cp_y */
    put16(rp, 48, 2);           /* PenWidth */
    put16(rp, 50, 3);           /* PenHeight */
    rp[56] = 2;                 /* AlgoStyle FSF_BOLD */
    put16(rp, 64, 1);           /* TxSpacing */
}

static void check_fields(const char *kind)
{
    char text[160];
#define CHECK(cond, what) \
    do { snprintf(text, sizeof(text), "%s: %s", kind, what); check(cond, text); } while (0)
    CHECK(drawn.AOlPen == 5 && (drawn.Flags & AREAOUTLINE), "SetOPen gives the outline pen and AREAOUTLINE");
    CHECK(drawn.LinePtrn == 0xF0F0 && (drawn.Flags & FRST_DOT) && drawn.linpatcnt == 15,
          "SetDrPt gives the pattern, FRST_DOT and the counter");
    CHECK(drawn.Mask == 0x03, "SetWrMsk gives the write mask");
    CHECK(drawn.FgPen == 4 && drawn.BgPen == 2 && drawn.DrawMode == JAM1, "pens and DrawMode reach the call");
    CHECK(drawn.cp_x == 10 && drawn.cp_y == 20, "the pen position reaches the call");
    CHECK(drawn.PenWidth == 2 && drawn.PenHeight == 3, "PenWidth and PenHeight reach the call");
    CHECK(drawn.AlgoStyle == 2 && drawn.TxSpacing == 1, "AlgoStyle and TxSpacing reach the call");
#undef CHECK
}

int main(void)
{
    static struct M68KEmuContext ctx;
    struct RastPort win = {
        .Mask = 0xFF, .FgPen = 1, .AOlPen = -1, .DrawMode = JAM2, .LinePtrn = 0xFFFF,
        .Flags = RPF_REMAP, .PenWidth = 1, .PenHeight = 1,
    };
    struct RastPort *own;
    UBYTE *g;

    ctx.mem = calloc(1, MEM_SIZE);
    if (!ctx.mem)
        return 2;
    ctx.mem_size = MEM_SIZE;

    /* A window's RastPort: shadowed as setup_window_shadow() does it */
    g = ctx.mem + WIN_RP;
    shadow_register(&ctx, WIN_RP, &win, 3);
    rp_state_out(&ctx, WIN_RP, &win, FALSE);
    check(g[24] == 0xFF && get16(g, 34) == 0xFFFF && get16(g, 48) == 1,
          "window: the 68k copy shows the native Mask, LinePtrn and PenWidth");

    draw(&ctx, WIN_RP, 0, 0);
    check(draws == 1 && drawn.Mask == 0xFF && drawn.LinePtrn == 0xFFFF && drawn.FgPen == 1 &&
          drawn.AOlPen == -1 && drawn.PenWidth == 1 && drawn.Flags == RPF_REMAP,
          "window: unchanged 68k bytes leave the native RastPort as it was");

    set_open(g, 5);
    set_drpt(g, 0xF0F0);
    set_wrmsk(g, 0x03);
    write_fields(g);
    draw(&ctx, WIN_RP, 30, 40);
    check_fields("window");
    check(drawn.Flags & RPF_REMAP, "window: AROS's private Flags bits stay");
    check(g[24] == 0x03 && (get16(g, 32) & FRST_DOT) == 0 && g[30] == (UBYTE)((15 - 20) & 15),
          "window: after Draw the 68k copy shows the mask, FRST_DOT and the counter");

    /* Native calls change fields the 68k copy does not follow at once */
    native_call(&ctx, CALL_SETWRITEMASK, WIN_RP, 0x01);
    native_call(&ctx, CALL_SETOUTLINEPEN, WIN_RP, 7);
    win.PenWidth = 9;           /* native code, behind the program's back */
    win.Flags |= RPF_NO_PENS;
    draw(&ctx, WIN_RP, 31, 40);
    check(drawn.Mask == 0x01, "window: a stale 68k Mask does not undo SetWriteMask()");
    check(drawn.AOlPen == 7, "window: a stale 68k AOlPen does not undo SetOutlinePen()");
    check(drawn.PenWidth == 9, "window: a stale 68k PenWidth does not undo a native change");
    check(drawn.linpatcnt == (BYTE)((15 - 20) & 15) && !(drawn.Flags & FRST_DOT),
          "window: the line pattern goes on from the last Draw()");
    check(drawn.Flags & RPF_NO_PENS, "window: unchanged pens leave AROS's pen-less mode");
    check(g[24] == 0x01 && g[27] == 7, "window: the 68k copy catches up after Draw()");

    bndryoff(g);
    g[25] = 6;
    draw(&ctx, WIN_RP, 32, 40);
    check(!(drawn.Flags & AREAOUTLINE) && drawn.AOlPen == 7, "window: BNDRYOFF clears AREAOUTLINE only");
    check(drawn.FgPen == 6 && !(drawn.Flags & RPF_NO_PENS) && drawn.linpatcnt == (BYTE)((15 - 21) & 15),
          "window: a pen write uses the setter and keeps the line pattern counter");

    /* The program's own RastPort, after InitRastPort() (manual thunk) */
    g = ctx.mem + OWN_RP;
    g[7] = 0x40;                /* BitMap */
    g[24] = 0xFF;
    g[25] = 0xFF;
    g[27] = 0xFF;
    g[28] = JAM2;
    put16(g, 34, 0xFFFF);
    put16(g, 48, 1);
    put16(g, 50, 1);
    set_open(g, 5);
    set_drpt(g, 0xF0F0);
    set_wrmsk(g, 0x03);
    write_fields(g);
    draw(&ctx, OWN_RP, 30, 40);
    own = (struct RastPort *)shadow_lookup(&ctx, OWN_RP);
    check(own && drawn.BitMap == &own_bitmap, "own: the native twin draws into the program's BitMap");
    check_fields("own");

    native_call(&ctx, CALL_SETWRITEMASK, OWN_RP, 0x01);
    draw(&ctx, OWN_RP, 31, 40);
    check(drawn.Mask == 0x01, "own: a stale 68k Mask does not undo SetWriteMask()");
    check(drawn.linpatcnt == (BYTE)((15 - 20) & 15) && !(drawn.Flags & FRST_DOT),
          "own: the line pattern goes on from the last Draw()");

    /* A copy of the window's RastPort with the program's own pattern */
    memcpy(ctx.mem + COPY_RP, ctx.mem + WIN_RP, 100);
    ctx.mem[COPY_RP + 7] = 0x40;
    set_drpt(ctx.mem + COPY_RP, 0x3333);
    draw(&ctx, COPY_RP, 50, 40);
    check(drawn.LinePtrn == 0x3333 && drawn.FgPen == 6 && drawn.Mask == 0x01 && (drawn.Flags & FRST_DOT),
          "copy: a new twin takes every field of the program's copy");

    for (UWORD i = 0; i < ctx.num_shadows; i++)
        if (ctx.shadow_map[i].type == SHADOW_OWNRP)
            free(ctx.shadow_map[i].native_ptr);
    free(ctx.mem);
    printf("RastPort fields in: %u checks failed\n", failures);
    return failures ? 1 : 0;
}
