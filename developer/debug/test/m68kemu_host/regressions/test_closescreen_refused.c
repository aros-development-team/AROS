/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    Host regression for thunk_intuition_CloseScreen() when native CloseScreen()
    refuses the close (windows still open or public screen visitors active):
      - Refused close returns FALSE (0) in D0 and leaves the Screen shadow,
        planar backing buffer (plane_base / plane_screen), and IntuitionBase /
        GfxBase screen notes intact.
      - A subsequent accepted CloseScreen() reaches native with the same Screen
        pointer, frees plane_base, clears plane_screen and base notes, destroys
        the shadow, and returns TRUE (non-zero) in D0.
      - Closing a second screen that is not plane_screen leaves the first
        screen's planes and base notes intact.
      - A call after the screen was already closed (or with ms == 0) does not
        call native CloseScreen() and returns FALSE.
*/
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

typedef uint8_t   UBYTE;
typedef uint16_t  UWORD;
typedef uint32_t  ULONG;
typedef int32_t   LONG;
typedef uintptr_t IPTR;
typedef void     *APTR;
typedef int       BOOL;

#define TRUE  1
#define FALSE 0

#include "constants.inc"

struct ColorMap;

struct Screen {
    int id;
    int open_windows;
    int visitors;
    struct { struct ColorMap *ColorMap; } ViewPort;
};

struct M68KStructLayout {
    const char *name;
};

struct M68KEmuContext {
    UBYTE *mem;
    ULONG mem_size;
    BOOL  trace_calls;
    ULONG plane_base;
    ULONG plane_size;
    ULONG plane_bpr;
    ULONG plane_rows;
    ULONG plane_depth;
    APTR  plane_screen;
    APTR  cbm_screen;
    struct {
        ULONG addr;
        APTR  native;
    } shadows[8];
    unsigned num_shadows;
    ULONG intuition_base;
    ULONG gfx_base;
};

struct FakeCpu {
    ULONG d[8];
    ULONG a[8];
};

#define THUNK_A(n) (((struct FakeCpu *)cpu)->a[(n)])
#define bug(...) ((void)0)

static unsigned g_checks = 0;
static unsigned g_failures = 0;
static unsigned g_close_calls = 0;
static struct Screen *g_last_closed_scr = NULL;
static unsigned g_heap_frees = 0;
static ULONG g_last_freed_addr = 0;
static ULONG g_last_freed_size = 0;
static unsigned g_shadow_destroys = 0;
static ULONG g_last_destroyed_addr = 0;
static ULONG g_next_alloc = 0x5000;
static struct M68KStructLayout g_screen_layout = { "Screen" };

static void check(int ok, const char *what)
{
    g_checks++;
    if (!ok)
    {
        fprintf(stderr, "FAIL: %s\n", what);
        g_failures++;
    }
}

static ULONG m68k_read32(struct M68KEmuContext *ctx, ULONG a)
{
    return ((ULONG)ctx->mem[a] << 24) | ((ULONG)ctx->mem[a + 1] << 16) |
           ((ULONG)ctx->mem[a + 2] << 8) | (ULONG)ctx->mem[a + 3];
}

static void m68k_write32(struct M68KEmuContext *ctx, ULONG a, ULONG v)
{
    ctx->mem[a]     = (UBYTE)(v >> 24);
    ctx->mem[a + 1] = (UBYTE)(v >> 16);
    ctx->mem[a + 2] = (UBYTE)(v >> 8);
    ctx->mem[a + 3] = (UBYTE)v;
}

static ULONG M68KEmu_HeapAlloc(struct M68KEmuContext *ctx, ULONG size, ULONG flags)
{
    ULONG a = g_next_alloc;
    (void)ctx;
    (void)flags;
    g_next_alloc += (size + 15U) & ~15U;
    return a;
}

static void M68KEmu_HeapFree(struct M68KEmuContext *ctx, ULONG addr, ULONG size)
{
    (void)ctx;
    g_heap_frees++;
    g_last_freed_addr = addr;
    g_last_freed_size = size;
}

static ULONG M68KEmu_FindLibBase(struct M68KEmuContext *ctx, const char *name)
{
    if (!strcmp(name, "intuition.library"))
        return ctx->intuition_base;
    if (!strcmp(name, "graphics.library"))
        return ctx->gfx_base;
    return 0;
}

static const struct M68KStructLayout *shadow_find_layout(const char *name)
{
    return !strcmp(name, "Screen") ? &g_screen_layout : NULL;
}

static void shadow_add(struct M68KEmuContext *ctx, ULONG addr, APTR native)
{
    ctx->shadows[ctx->num_shadows].addr = addr;
    ctx->shadows[ctx->num_shadows].native = native;
    ctx->num_shadows++;
}

static APTR shadow_lookup(struct M68KEmuContext *ctx, ULONG addr)
{
    for (unsigned i = 0; i < ctx->num_shadows; i++)
        if (ctx->shadows[i].addr == addr)
            return ctx->shadows[i].native;
    return NULL;
}

static void shadow_destroy(struct M68KEmuContext *ctx, const struct M68KStructLayout *layout, ULONG addr)
{
    check(layout == &g_screen_layout, "shadow_destroy receives Screen layout");
    g_shadow_destroys++;
    g_last_destroyed_addr = addr;
    for (unsigned i = 0; i < ctx->num_shadows; i++)
        if (ctx->shadows[i].addr == addr)
        {
            ctx->shadows[i] = ctx->shadows[--ctx->num_shadows];
            return;
        }
}

static BOOL CloseScreen(struct Screen *scr)
{
    g_close_calls++;
    g_last_closed_scr = scr;
    if (!scr)
        return TRUE;
    if (scr->open_windows > 0 || scr->visitors > 0)
        return FALSE;
    return TRUE;
}

/* the pen records of the exit release are not under test here */
static void pens_forget(struct M68KEmuContext *ctx, const struct ColorMap *cm)
{
    (void)ctx;
    (void)cm;
}

/* screens on the program's own BitMap are not under test here */
static void screen_bitmap_drop(struct M68KEmuContext *ctx)
{
    ctx->cbm_screen = NULL;
}

#include "closescreen.inc"

static void reset_env(struct M68KEmuContext *ctx, UBYTE *mem, ULONG mem_size)
{
    memset(ctx, 0, sizeof(*ctx));
    memset(mem, 0, mem_size);
    ctx->mem = mem;
    ctx->mem_size = mem_size;
    ctx->intuition_base = 0x1000;
    ctx->gfx_base = 0x1400;
    g_close_calls = 0;
    g_last_closed_scr = NULL;
    g_heap_frees = 0;
    g_last_freed_addr = 0;
    g_last_freed_size = 0;
    g_shadow_destroys = 0;
    g_last_destroyed_addr = 0;
    g_next_alloc = 0x5000;
}

static void test_refused_then_accepted(void)
{
    static UBYTE mem[32768];
    struct M68KEmuContext ctx;
    struct Screen scr = { 1, 1, 0, { NULL } }; /* 1 open window blocks CloseScreen */
    struct FakeCpu cpu;
    ULONG ms = 0x2000;
    ULONG plane_base = 0x3000;
    ULONG plane_size = 8000;
    ULONG plane_depth = 4;

    reset_env(&ctx, mem, sizeof(mem));
    shadow_add(&ctx, ms, &scr);
    ctx.plane_base = plane_base;
    ctx.plane_size = plane_size;
    ctx.plane_bpr = 40;
    ctx.plane_rows = 200;
    ctx.plane_depth = plane_depth;
    ctx.plane_screen = &scr;
    note_screen_in_bases(&ctx, ms, TRUE);

    ULONG view = m68k_read32(&ctx, ctx.gfx_base + M68K_GB_ACTIVIEW);
    check(view != 0 && m68k_read32(&ctx, view) == ms + M68K_SCR_VIEWPORT,
          "setup: ActiView points at screen ViewPort");

    /* Attempt 1: refused because a window is still open on the screen. */
    memset(&cpu, 0, sizeof(cpu));
    cpu.a[0] = ms;
    IPTR r1 = thunk_intuition_CloseScreen(&ctx, &cpu);
    check(r1 == FALSE, "refused close (open window) returns FALSE in D0");
    check(g_close_calls == 1 && g_last_closed_scr == &scr,
          "refused close called native CloseScreen with scr");
    check(shadow_lookup(&ctx, ms) == &scr && g_shadow_destroys == 0,
          "refused close preserves Screen shadow");
    check(ctx.plane_screen == &scr && ctx.plane_base == plane_base && g_heap_frees == 0,
          "refused close preserves plane_base and plane_screen without freeing");
    check(m68k_read32(&ctx, ctx.intuition_base + M68K_IB_ACTIVESCREEN) == ms &&
          m68k_read32(&ctx, ctx.intuition_base + M68K_IB_FIRSTSCREEN) == ms &&
          m68k_read32(&ctx, view) == ms + M68K_SCR_VIEWPORT,
          "refused close preserves IntuitionBase and GfxBase screen notes");

    /* Attempt 2: window closed, but a public-screen visitor still blocks close. */
    scr.open_windows = 0;
    scr.visitors = 1;
    IPTR r2 = thunk_intuition_CloseScreen(&ctx, &cpu);
    check(r2 == FALSE, "second refused close (visitor) returns FALSE in D0");
    check(g_close_calls == 2 && g_last_closed_scr == &scr,
          "second refused close still reaches native with the same Screen");
    check(shadow_lookup(&ctx, ms) == &scr && ctx.plane_screen == &scr &&
          ctx.plane_base == plane_base && g_heap_frees == 0 && g_shadow_destroys == 0,
          "second refused close still preserves shadow, planes, and heap");

    /* Attempt 3: visitor leaves -> native CloseScreen accepts and returns TRUE. */
    scr.visitors = 0;
    IPTR r3 = thunk_intuition_CloseScreen(&ctx, &cpu);
    check(r3 == TRUE, "accepted close returns TRUE in D0");
    check(g_close_calls == 3 && g_last_closed_scr == &scr,
          "accepted close reaches native with the same Screen");
    check(g_heap_frees == 1 && g_last_freed_addr == plane_base &&
          g_last_freed_size == plane_size * plane_depth,
          "accepted close frees plane_base with exact size");
    check(ctx.plane_base == 0 && ctx.plane_screen == NULL,
          "accepted close clears plane_base and plane_screen");
    check(m68k_read32(&ctx, ctx.intuition_base + M68K_IB_ACTIVESCREEN) == 0 &&
          m68k_read32(&ctx, ctx.intuition_base + M68K_IB_FIRSTSCREEN) == 0 &&
          m68k_read32(&ctx, view) == 0,
          "accepted close clears IntuitionBase and GfxBase screen notes");
    check(shadow_lookup(&ctx, ms) == NULL && g_shadow_destroys == 1 &&
          g_last_destroyed_addr == ms,
          "accepted close destroys the Screen shadow");

    /* Attempt 4: already closed (and NULL) -> no native call, returns FALSE. */
    IPTR r4 = thunk_intuition_CloseScreen(&ctx, &cpu);
    cpu.a[0] = 0;
    IPTR r5 = thunk_intuition_CloseScreen(&ctx, &cpu);
    check(r4 == FALSE && r5 == FALSE && g_close_calls == 3,
          "already-closed or NULL CloseScreen does not call native again and returns FALSE");
}

static void test_second_screen_leaves_plane_screen_intact(void)
{
    static UBYTE mem[32768];
    struct M68KEmuContext ctx;
    struct Screen scr1 = { 1, 0, 0, { NULL } };
    struct Screen scr2 = { 2, 0, 0, { NULL } };
    struct FakeCpu cpu;
    ULONG ms1 = 0x2000, ms2 = 0x2400;
    ULONG plane_base = 0x3000;

    reset_env(&ctx, mem, sizeof(mem));
    shadow_add(&ctx, ms1, &scr1);
    shadow_add(&ctx, ms2, &scr2);
    ctx.plane_base = plane_base;
    ctx.plane_size = 4000;
    ctx.plane_depth = 2;
    ctx.plane_screen = &scr1;
    note_screen_in_bases(&ctx, ms1, TRUE);
    ULONG view = m68k_read32(&ctx, ctx.gfx_base + M68K_GB_ACTIVIEW);

    memset(&cpu, 0, sizeof(cpu));
    cpu.a[0] = ms2;
    IPTR r = thunk_intuition_CloseScreen(&ctx, &cpu);
    check(r == TRUE && g_close_calls == 1 && g_last_closed_scr == &scr2,
          "closing second screen returns TRUE and reaches native with scr2");
    check(shadow_lookup(&ctx, ms2) == NULL && shadow_lookup(&ctx, ms1) == &scr1,
          "only second screen shadow destroyed");
    check(ctx.plane_screen == &scr1 && ctx.plane_base == plane_base && g_heap_frees == 0,
          "first screen plane_base and plane_screen untouched");
    check(m68k_read32(&ctx, ctx.intuition_base + M68K_IB_ACTIVESCREEN) == ms1 &&
          m68k_read32(&ctx, view) == ms1 + M68K_SCR_VIEWPORT,
          "first screen base notes untouched");
}

int main(void)
{
    test_refused_then_accepted();
    test_second_screen_leaves_plane_screen_intact();
    printf("closescreen_refused: %u checks, %u failed\n", g_checks, g_failures);
    return g_failures ? 1 : 0;
}
