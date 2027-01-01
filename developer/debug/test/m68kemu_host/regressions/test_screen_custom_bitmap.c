/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    Screens opened on a BitMap of the program's own: the actual OpenScreen,
    OpenScreenTagList, CloseScreen and GetBitMapAttr thunks, the planar
    mirror and the wait hook of rom/m68kemu, extracted by
    run_screen_custom_bitmap.py, over a
    recording native screen with a chunky framebuffer and a program heap that
    records every block.
*/
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include <stddef.h>

typedef uint8_t UBYTE;
typedef uint16_t UWORD;
typedef int16_t WORD;
typedef uint32_t ULONG;
typedef int32_t LONG;
typedef uintptr_t IPTR;
typedef int BOOL;
typedef void *APTR;
typedef char *STRPTR;
typedef const char *CONST_STRPTR;
#define TRUE 1
#define FALSE 0

/* AmigaOS ABI values (utility/tagitem.h, intuition/screens.h, intuition.h) */
#define TAG_DONE   (0UL)
#define TAG_IGNORE (1UL)
#define TAG_MORE   (2UL)
#define TAG_USER   (1UL << 31)
#define SA_Dummy           (TAG_USER + 32)
#define SA_Left            (SA_Dummy + 1)
#define SA_Top             (SA_Dummy + 2)
#define SA_Width           (SA_Dummy + 3)
#define SA_Height          (SA_Dummy + 4)
#define SA_Depth           (SA_Dummy + 5)
#define SA_DetailPen       (SA_Dummy + 6)
#define SA_BlockPen        (SA_Dummy + 7)
#define SA_Title           (SA_Dummy + 8)
#define SA_Colors          (SA_Dummy + 9)
#define SA_ErrorCode       (SA_Dummy + 10)
#define SA_Font            (SA_Dummy + 11)
#define SA_SysFont         (SA_Dummy + 12)
#define SA_Type            (SA_Dummy + 13)
#define SA_BitMap          (SA_Dummy + 14)
#define SA_PubName         (SA_Dummy + 15)
#define SA_PubSig          (SA_Dummy + 16)
#define SA_PubTask         (SA_Dummy + 17)
#define SA_DisplayID       (SA_Dummy + 18)
#define SA_Overscan        (SA_Dummy + 20)
#define SA_ShowTitle       (SA_Dummy + 22)
#define SA_Behind          (SA_Dummy + 23)
#define SA_Quiet           (SA_Dummy + 24)
#define SA_AutoScroll      (SA_Dummy + 25)
#define SA_Pens            (SA_Dummy + 26)
#define SA_FullPalette     (SA_Dummy + 27)
#define SA_ColorMapEntries (SA_Dummy + 28)
#define SA_Draggable       (SA_Dummy + 30)
#define SA_Exclusive       (SA_Dummy + 31)
#define SA_SharePens       (SA_Dummy + 32)
#define SA_Interleaved     (SA_Dummy + 34)
#define SA_Colors32        (SA_Dummy + 35)
#define SA_LikeWorkbench   (SA_Dummy + 39)
#define SA_BackFill        (SA_Dummy + 33)
#define LAYERS_BACKFILL    ((struct Hook *)0)
#define LAYERS_NOBACKFILL  ((struct Hook *)1)
#define CUSTOMSCREEN 0x000F
#define CUSTOMBITMAP (1 << 6)
#define WFLG_REPORTMOUSE (1L << 9)
#define WFLG_RMBTRAP     (1L << 16)
#define FS_NORMAL 0
#define FPF_ROMFONT 0x01
#define FPF_DESIGNED 0x40
#define INVALID_ID ((ULONG)~0)
#define BMA_HEIGHT 0
#define BMA_DEPTH 4
#define BMA_WIDTH 8
#define BMA_FLAGS 12
#define BMF_DISPLAYABLE (1L << 1)
#define BMF_INTERLEAVED (1L << 2)
#define BMF_STANDARD    (1L << 3)
#define M68KEMU_HANDLE_BASE 0x7F000000UL
#define MEMF_ANY 0
#define AROS_ATOMIC_OR(a, b) ((a) |= (b))
#define AROS_ATOMIC_AND(a, b) ((a) &= (b))
#include "constants.inc"
#ifndef M68K_NS_CUSTOMBITMAP
#define M68K_NS_CUSTOMBITMAP 28
#endif
#ifndef M68K_SHADOW_SCREEN
#define M68K_SHADOW_SCREEN 5
#endif

struct TagItem { IPTR ti_Tag; IPTR ti_Data; };
struct ColorSpec { WORD ColorIndex; UWORD Red, Green, Blue; };
struct TextAttr { STRPTR ta_Name; UWORD ta_YSize; UBYTE ta_Style, ta_Flags; };
struct BitMap { int unused; };
struct Hook;
struct ColorMap;
struct ViewPort { struct ColorMap *ColorMap; };
struct RastPort { struct BitMap *BitMap; };
struct Screen { WORD LeftEdge, TopEdge, Width, Height; UWORD Flags; STRPTR Title;
                struct ViewPort ViewPort; struct RastPort RastPort; };
struct Window { ULONG Flags; };
struct M68KStructLayout { UWORD shadow_type; };
struct Cpu { ULONG d[8], a[8]; };
#define THUNK_A(n) (((struct Cpu *)cpu)->a[n])
#define THUNK_D(n) (((struct Cpu *)cpu)->d[n])

#define MAX_SHADOWS 64
struct M68KEmuContext {
    UBYTE *mem; ULONG mem_size; BOOL trace_calls;
    ULONG plane_base, plane_size, plane_bpr, plane_rows, plane_depth; APTR plane_screen;
    APTR cbm_screen; ULONG cbm_planes[8]; ULONG cbm_bpr, cbm_depth, cbm_width, cbm_height; ULONG cbm_copy;
    UWORD num_shadows;
    struct { ULONG m68k_addr; void *native_ptr; UWORD type; } shadow_map[MAX_SHADOWS];
};

static int failures;
#define CHECK(c) do { if (!(c)) { failures++; fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)

/* program memory */
#define MEM_SIZE 0x200000
#define HEAP_BASE 0x10000
#define PROGRAM_BASE 0x100000
static UBYTE *m68k_to_host(struct M68KEmuContext *ctx, ULONG a) { return a && a < ctx->mem_size ? ctx->mem + a : NULL; }
static ULONG host_to_m68k(struct M68KEmuContext *ctx, void *p) { return p ? (ULONG)((UBYTE *)p - ctx->mem) : 0; }
static BOOL m68k_in_mem(struct M68KEmuContext *ctx, ULONG a, ULONG len) { return a && a < ctx->mem_size && len <= ctx->mem_size - a; }
static UWORD m68k_read16(struct M68KEmuContext *ctx, ULONG a) { return (UWORD)(ctx->mem[a] << 8 | ctx->mem[a + 1]); }
static ULONG m68k_read32(struct M68KEmuContext *ctx, ULONG a) { return (ULONG)m68k_read16(ctx, a) << 16 | m68k_read16(ctx, a + 2); }
static void m68k_write16(struct M68KEmuContext *ctx, ULONG a, UWORD v) { ctx->mem[a] = v >> 8; ctx->mem[a + 1] = (UBYTE)v; }
static void m68k_write32(struct M68KEmuContext *ctx, ULONG a, ULONG v) { m68k_write16(ctx, a, v >> 16); m68k_write16(ctx, a + 2, (UWORD)v); }

/* the program heap: a bump allocator that records each block */
static struct { ULONG addr, size; int live; } blocks[128];
static int nblocks, bad_frees;
static ULONG heap_top = HEAP_BASE;
static ULONG M68KEmu_HeapAlloc(struct M68KEmuContext *ctx, ULONG size, ULONG req)
{
    ULONG a = heap_top;
    if (nblocks == 128 || size > PROGRAM_BASE - a) return 0;
    heap_top = (a + size + 15) & ~15u;
    memset(ctx->mem + a, 0xA5, size);
    blocks[nblocks].addr = a; blocks[nblocks].size = size; blocks[nblocks++].live = 1;
    return a;
}
static void M68KEmu_HeapFree(struct M68KEmuContext *ctx, ULONG a, ULONG size)
{
    for (int i = 0; i < nblocks; i++)
        if (blocks[i].addr == a && blocks[i].live && blocks[i].size == size)
        {
            blocks[i].live = 0;
            return;
        }
    bad_frees++;
}
static int live_blocks(void)
{
    int n = 0;
    for (int i = 0; i < nblocks; i++) n += blocks[i].live;
    return n;
}

/* the native side: screens with a chunky framebuffer */
struct FixScreen { struct Screen s; struct BitMap bm; UBYTE *fb; int open; };
static struct FixScreen screens[32];
static int nscreens, native_bitmap_tag, refuse_close;
static WORD native_width, native_height;
static long pushes, pushed_pixels;
static struct FixScreen *fix_of(struct RastPort *rp)
{
    for (int i = 0; i < nscreens; i++)
        if (&screens[i].s.RastPort == rp) return &screens[i];
    return NULL;
}
static void scan_native_tags(const struct TagItem *t)
{
    for (; t && t->ti_Tag != TAG_DONE; t++)
        if (t->ti_Tag == SA_BitMap) native_bitmap_tag++;
}
static struct Screen *OpenScreenTags(void *ns, ...)
{
    va_list ap;
    IPTR tag;
    WORD w = 640, h = 480;
    struct FixScreen *f;

    if (nscreens == 32) return NULL;
    va_start(ap, ns);
    while ((tag = va_arg(ap, IPTR)) != TAG_DONE)
    {
        IPTR data = va_arg(ap, IPTR);
        if (tag == SA_Width) w = (WORD)data;
        else if (tag == SA_Height) h = (WORD)data;
        else if (tag == SA_BitMap) native_bitmap_tag++;
        else if (tag == TAG_MORE) { scan_native_tags((const struct TagItem *)data); break; }
    }
    va_end(ap);
    if (w <= 0) w = 640;
    if (h <= 0) h = 480;
    if (native_width) w = native_width;
    if (native_height) h = native_height;
    f = &screens[nscreens++];
    memset(f, 0, sizeof(*f));
    f->s.Width = w; f->s.Height = h;
    f->s.Flags = CUSTOMSCREEN;
    f->s.RastPort.BitMap = &f->bm;
    f->fb = calloc((size_t)w * h, 1);
    memset(f->fb, 0x5A, (size_t)w * h);     /* what the framebuffer held before */
    f->open = 1;
    return &f->s;
}
/* refuse_close: as when windows or visitors are left on the screen */
static BOOL CloseScreen(struct Screen *s)
{
    if (refuse_close) return FALSE;
    ((struct FixScreen *)s)->open = 0;
    return TRUE;
}
static struct Screen *LockPubScreen(void *name) { return NULL; }
static void UnlockPubScreen(void *name, struct Screen *s) {}
static ULONG GetVPModeID(struct ViewPort *vp) { return INVALID_ID; }
/* a native screen's bitmap: the size of the native screen, 8 planes */
static ULONG GetBitMapAttr(struct BitMap *bm, ULONG a)
{
    for (int i = 0; i < nscreens; i++)
        if (bm == &screens[i].bm)
            return a == BMA_WIDTH ? (ULONG)screens[i].s.Width :
                   a == BMA_HEIGHT ? (ULONG)screens[i].s.Height : 8;
    return 8;
}
static void SetRast(struct RastPort *rp, UBYTE pen)
{
    struct FixScreen *f = fix_of(rp);
    memset(f->fb, pen, (size_t)f->s.Width * f->s.Height);
}
static void WriteChunkyPixels(struct RastPort *rp, ULONG xs, ULONG ys, ULONG xe, ULONG ye, UBYTE *array, LONG bpr)
{
    struct FixScreen *f = fix_of(rp);
    for (ULONG y = ys; y <= ye; y++)
        for (ULONG x = xs; x <= xe; x++)
        {
            if (x >= (ULONG)f->s.Width || y >= (ULONG)f->s.Height) { failures++; continue; }
            f->fb[y * f->s.Width + x] = array[(y - ys) * bpr + (x - xs)];
        }
    pushes++;
    pushed_pixels += (long)(xe - xs + 1) * (ye - ys + 1);
}
static UBYTE fb_at(ULONG ms, struct M68KEmuContext *ctx, int x, int y);

/* shadows, tags, Exec */
static ULONG shadow_register(struct M68KEmuContext *ctx, ULONG m, void *native, UWORD type)
{
    if (ctx->num_shadows == MAX_SHADOWS) return 0;
    ctx->shadow_map[ctx->num_shadows].m68k_addr = m;
    ctx->shadow_map[ctx->num_shadows].native_ptr = native;
    ctx->shadow_map[ctx->num_shadows++].type = type;
    return m;
}
static void *shadow_lookup(struct M68KEmuContext *ctx, ULONG m)
{
    for (UWORD i = 0; i < ctx->num_shadows; i++)
        if (ctx->shadow_map[i].m68k_addr == m) return ctx->shadow_map[i].native_ptr;
    return NULL;
}
static const struct M68KStructLayout screen_layout;
static const struct M68KStructLayout *shadow_find_layout(const char *name) { return &screen_layout; }
static void shadow_destroy(struct M68KEmuContext *ctx, const struct M68KStructLayout *l, ULONG ms)
{
    UWORD o = 0;
    for (UWORD i = 0; i < ctx->num_shadows; i++)
        if (ctx->shadow_map[i].m68k_addr < ms || ctx->shadow_map[i].m68k_addr >= ms + M68K_SIZEOF_SCREEN)
            ctx->shadow_map[o++] = ctx->shadow_map[i];
    ctx->num_shadows = o;
}
static void m68k_screen_extras(struct M68KEmuContext *ctx, ULONG ms, struct Screen *s) {}
static void note_screen_in_bases(struct M68KEmuContext *ctx, ULONG ms, BOOL opened) {}
static void pens_forget(struct M68KEmuContext *ctx, struct ColorMap *cm) {}
static void rp_state_out(struct M68KEmuContext *ctx, ULONG mrp, struct RastPort *rp, BOOL font) {}
static ULONG m68k_next_tag(struct M68KEmuContext *ctx, ULONG *state)
{
    for (;;)
    {
        ULONG ti = *state, tag;
        if (!ti) return 0;
        tag = m68k_read32(ctx, ti);
        if (tag == TAG_DONE) { *state = 0; return 0; }
        if (tag == TAG_IGNORE) { *state = ti + 8; continue; }
        if (tag == TAG_MORE) { *state = m68k_read32(ctx, ti + 4); continue; }
        *state = ti + 8;
        return ti;
    }
}
static void *AllocVec(ULONG size, ULONG flags) { return calloc(1, size); }
static void FreeVec(void *p) { free(p); }
static void *FindTask(void *name) { static int me; return &me; }
static size_t fix_strnlen(const char *s, size_t n) { size_t i = 0; while (i < n && s[i]) i++; return i; }
#undef strnlen
#define strnlen fix_strnlen
static char trace_log[16384];
static void bug(const char *fmt, ...)
{
    size_t used = 0;
    va_list ap;

    while (used < sizeof(trace_log) - 1 && trace_log[used])
        used++;
    va_start(ap, fmt);
    vsnprintf(trace_log + used, sizeof(trace_log) - used, fmt, ap);
    va_end(ap);
}

void m68k_screen_bitmap_flush(struct M68KEmuContext *ctx);
static void m68k_console_refresh(const struct M68KEmuContext *ctx) { (void)ctx; }
struct BitMap *m68k_bitmap_in(struct M68KEmuContext *ctx, ULONG mb, struct BitMap *scratch);
/* what m68k_bitmap_in() needs besides the screens; GetBitMapAttr passes no
   scratch BitMap, so planes in program memory are never converted here */
struct M68KBitMapView { ULONG bpr, rows, depth; ULONG planes[8]; };
static BOOL bitmap_view(struct M68KEmuContext *ctx, ULONG mbm, struct M68KBitMapView *v) { return FALSE; }
static void bitmap_native(struct M68KEmuContext *ctx, struct M68KBitMapView *v, struct BitMap *nb) {}
static void *m68k_bptr_in(struct M68KEmuContext *ctx, ULONG b) { return NULL; }

/* the font and the display mode a program asks for are not under test here */
struct TextFont { struct { struct { STRPTR ln_Name; } mn_Node; } tf_Message; };
static BOOL textattr_in(struct M68KEmuContext *ctx, ULONG m68k_ta, struct TextAttr *ta) { return FALSE; }
static struct TextFont *OpenFont(struct TextAttr *ta) { return NULL; }
static struct TextFont *OpenDiskFont(struct TextAttr *ta) { return NULL; }
static void CloseFont(struct TextFont *tf) {}
struct screen_req;
static ULONG screen_mode_pick(const struct screen_req *r, ULONG wbmode, ULONG depth,
                              WORD wbw, WORD wbh, WORD *w, WORD *h) { return INVALID_ID; }

#include "screen.inc"

/* ---- the program's side ---- */
static ULONG program_top = PROGRAM_BASE;
static ULONG program_alloc(ULONG size, ULONG gap)
{
    ULONG a = program_top + gap;
    program_top = (a + size + 15) & ~15u;
    return a;
}
/* a BitMap of separate plane allocations, deliberately apart and in no order */
static ULONG make_bitmap(struct M68KEmuContext *ctx, ULONG bpr, ULONG rows, ULONG depth)
{
    ULONG bm = program_alloc(40, 0), planes[8] = { 0 };
    for (ULONG i = depth; i-- > 0;)
        planes[i] = program_alloc(bpr * rows, 0x100 + 0x30 * i);
    memset(ctx->mem + bm, 0, 40);
    m68k_write16(ctx, bm, (UWORD)bpr);
    m68k_write16(ctx, bm + 2, (UWORD)rows);
    ctx->mem[bm + 4] = 0x01;
    ctx->mem[bm + 5] = (UBYTE)depth;
    for (ULONG i = 0; i < depth; i++)
        m68k_write32(ctx, bm + 8 + 4 * i, planes[i]);
    return bm;
}
static ULONG plane_of(struct M68KEmuContext *ctx, ULONG bm, int p) { return m68k_read32(ctx, bm + 8 + 4 * p); }
static void put_pixel(struct M68KEmuContext *ctx, ULONG bm, int x, int y, UBYTE pen)
{
    ULONG bpr = m68k_read16(ctx, bm), depth = ctx->mem[bm + 5];
    for (ULONG p = 0; p < depth; p++)
    {
        UBYTE *b = ctx->mem + plane_of(ctx, bm, p) + y * bpr + (x >> 3);
        if (pen & (1 << p)) *b |= 0x80 >> (x & 7); else *b &= ~(0x80 >> (x & 7));
    }
}
static UBYTE get_pixel(struct M68KEmuContext *ctx, ULONG bm, int x, int y)
{
    ULONG bpr = m68k_read16(ctx, bm), depth = ctx->mem[bm + 5];
    UBYTE pen = 0;
    for (ULONG p = 0; p < depth; p++)
        if (ctx->mem[plane_of(ctx, bm, p) + y * bpr + (x >> 3)] & (0x80 >> (x & 7)))
            pen |= 1 << p;
    return pen;
}
static void paint(struct M68KEmuContext *ctx, ULONG bm, int w, int h, int seed)
{
    UBYTE mask = (UBYTE)((1 << ctx->mem[bm + 5]) - 1);
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++)
            put_pixel(ctx, bm, x, y, (UBYTE)((x * 7 + y * 3 + seed) & mask));
}
static struct FixScreen *fix_for(struct M68KEmuContext *ctx, ULONG ms)
{
    return (struct FixScreen *)shadow_lookup(ctx, ms);
}
static UBYTE fb_at(ULONG ms, struct M68KEmuContext *ctx, int x, int y)
{
    struct FixScreen *f = fix_for(ctx, ms);
    return f->fb[y * f->s.Width + x];
}
/* how many pixels of w x h differ between the screen and the BitMap */
static int mismatches(struct M68KEmuContext *ctx, ULONG ms, ULONG bm, int w, int h)
{
    int bad = 0;
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++)
            bad += fb_at(ms, ctx, x, y) != get_pixel(ctx, bm, x, y);
    return bad;
}
static ULONG tags(struct M68KEmuContext *ctx, const ULONG *items, int n)
{
    ULONG t = program_alloc(4 * n, 0);
    for (int i = 0; i < n; i++) m68k_write32(ctx, t + 4 * i, items[i]);
    return t;
}
static ULONG newscreen(struct M68KEmuContext *ctx, int w, int h, int d, UWORD type, ULONG bm)
{
    ULONG ns = program_alloc(32, 0);
    memset(ctx->mem + ns, 0, 32);
    m68k_write16(ctx, ns + M68K_NS_WIDTH, (UWORD)w);
    m68k_write16(ctx, ns + M68K_NS_HEIGHT, (UWORD)h);
    m68k_write16(ctx, ns + M68K_NS_DEPTH, (UWORD)d);
    ctx->mem[ns + M68K_NS_BLOCKPEN] = 1;
    m68k_write16(ctx, ns + M68K_NS_TYPE, type);
    m68k_write32(ctx, ns + M68K_NS_CUSTOMBITMAP, bm);
    return ns;
}
static ULONG open_tags(struct M68KEmuContext *ctx, ULONG ns, ULONG t)
{
    struct Cpu cpu = { { 0 }, { 0 } };
    cpu.a[0] = ns; cpu.a[1] = t;
    return (ULONG)thunk_intuition_OpenScreenTagList(ctx, &cpu);
}
static ULONG open_ns(struct M68KEmuContext *ctx, ULONG ns)
{
    struct Cpu cpu = { { 0 }, { 0 } };
    cpu.a[0] = ns;
    return (ULONG)thunk_intuition_OpenScreen(ctx, &cpu);
}
static void close_screen(struct M68KEmuContext *ctx, ULONG ms)
{
    struct Cpu cpu = { { 0 }, { 0 } };
    cpu.a[0] = ms;
    thunk_intuition_CloseScreen(ctx, &cpu);
}
static BOOL on_bitmap(struct M68KEmuContext *ctx, ULONG ms, ULONG bm)
{
    return !memcmp(ctx->mem + ms + M68K_SCR_BITMAP, ctx->mem + bm, 40) &&
           m68k_read32(ctx, ms + M68K_SCR_RASTPORT + 4) == ms + M68K_SCR_BITMAP;
}
/* the planes are fresh ones of the screen's own, as for any other screen */
static BOOL fresh_planes(struct M68KEmuContext *ctx, ULONG ms, ULONG bm, int w, int h, int d)
{
    ULONG bpr = ((w + 15) / 16) * 2;
    return !(m68k_read16(ctx, ms + M68K_SCR_FLAGS) & CUSTOMBITMAP) &&
           m68k_read16(ctx, ms + M68K_SCR_BITMAP) == bpr &&
           m68k_read16(ctx, ms + M68K_SCR_BITMAP + 2) == (UWORD)h &&
           ctx->mem[ms + M68K_SCR_BITMAP + 5] == d &&
           m68k_read32(ctx, ms + M68K_SCR_BITMAP + 8) == ctx->plane_base &&
           ctx->plane_base >= HEAP_BASE && ctx->plane_base < PROGRAM_BASE &&
           ctx->plane_screen == fix_for(ctx, ms) &&
           m68k_read32(ctx, ms + M68K_SCR_BITMAP + 8) != plane_of(ctx, bm, 0);
}
/* a CPU word write, as the memory write path of the CPU does it */
static void cpu_write16(struct M68KEmuContext *ctx, ULONG a, UWORD v)
{
    m68k_write16(ctx, a, v);
    if (ctx->plane_base) m68k_planar_touch(ctx, a, 2);
}
static void wait_point(struct M68KEmuContext *ctx) { m68k_window_flags_in(ctx); }
static ULONG bitmap_attr(struct M68KEmuContext *ctx, ULONG mb, ULONG attr)
{
    struct Cpu cpu = { { 0 }, { 0 } };
    cpu.a[0] = mb; cpu.d[1] = attr;
    return (ULONG)thunk_gfx_GetBitMapAttr_m(ctx, &cpu);
}

static void check_size_defaults(struct M68KEmuContext *ctx)
{
    ULONG bm = make_bitmap(ctx, 48, 128, 4);
    const struct {
        ULONG dimensions[4];
        int count;
        ULONG w, h;
    } cases[] = {
        { { 0 }, 0, 320, 100 },
        { { SA_Width, 0, SA_Height, 0 }, 4, 320, 100 },
        { { SA_Width, (ULONG)(WORD)-1, SA_Height, (ULONG)(WORD)-1 }, 4, 320, 100 },
        { { SA_Width, 304 }, 2, 304, 100 },
        { { SA_Height, 80 }, 2, 320, 80 },
        { { SA_Width, 384, SA_Height, 128 }, 4, 384, 128 },
    };

    /* The native open can return different dimensions from its input tags. */
    native_width = 320;
    native_height = 100;
    paint(ctx, bm, 384, 128, 1);
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++)
    {
        ULONG t[] = { SA_BitMap, bm, TAG_DONE, 0, 0, 0, 0, 0 };
        int count = cases[i].count;
        for (int j = 0; j < count; j++)
            t[2 + j] = cases[i].dimensions[j];
        t[2 + count] = TAG_DONE;
        ULONG ms = open_tags(ctx, 0, tags(ctx, t, 4 + count));
        CHECK(ms && on_bitmap(ctx, ms, bm));
        if (!ms) continue;
        CHECK(ctx->cbm_width == cases[i].w && ctx->cbm_height == cases[i].h);
        CHECK(bitmap_attr(ctx, ms + M68K_SCR_BITMAP, BMA_WIDTH) == 384);
        CHECK(bitmap_attr(ctx, ms + M68K_SCR_BITMAP, BMA_HEIGHT) == 128);
        ULONG visible_w = cases[i].w < (ULONG)native_width ? cases[i].w : (ULONG)native_width;
        ULONG visible_h = cases[i].h < (ULONG)native_height ? cases[i].h : (ULONG)native_height;
        CHECK(mismatches(ctx, ms, bm, visible_w, visible_h) == 0);
        if (visible_w < (ULONG)native_width)
            CHECK(fb_at(ms, ctx, visible_w, 0) == 0);
        if (visible_h < (ULONG)native_height)
            CHECK(fb_at(ms, ctx, 0, visible_h) == 0);
        close_screen(ctx, ms);
    }

    ULONG ns = newscreen(ctx, -1, -1, 4, CUSTOMSCREEN | CUSTOMBITMAP, bm);
    ULONG ms = open_ns(ctx, ns);
    CHECK(ms && on_bitmap(ctx, ms, bm));
    if (ms)
    {
        CHECK(ctx->cbm_width == 320 && ctx->cbm_height == 100);
        CHECK(mismatches(ctx, ms, bm, 320, 100) == 0);
        close_screen(ctx, ms);
    }

    ULONG small = make_bitmap(ctx, 38, 100, 4);
    ULONG t[] = { SA_Depth, 4, SA_BitMap, small, TAG_DONE, 0 };
    ms = open_tags(ctx, 0, tags(ctx, t, 6));
    CHECK(ms && fresh_planes(ctx, ms, small, 640, 480, 4));
    if (ms) close_screen(ctx, ms);
    native_width = 0;
    native_height = 0;
}

static void check_truncated_newscreen(struct M68KEmuContext *ctx)
{
    ULONG bm = make_bitmap(ctx, 40, 100, 4);
    ULONG ns = newscreen(ctx, 320, 100, 4, CUSTOMSCREEN | CUSTOMBITMAP, bm);
    ULONG mem_size = ctx->mem_size;

    ctx->mem_size = ns + 32;
    ULONG ms = open_ns(ctx, ns);
    CHECK(ms && on_bitmap(ctx, ms, bm));
    if (ms) close_screen(ctx, ms);

    /* All the old fields fit. Keep a backing byte after the logical end
       so an unchecked read of ns_CustomBitMap would still see bm. */
    ctx->mem_size = ns + 31;
    ms = open_ns(ctx, ns);
    CHECK(ms && fresh_planes(ctx, ms, bm, 320, 100, 4));
    if (ms) close_screen(ctx, ms);
    ms = open_tags(ctx, ns, 0);
    CHECK(ms && fresh_planes(ctx, ms, bm, 320, 100, 4));
    if (ms) close_screen(ctx, ms);
    ctx->mem_size = mem_size;
}

int main(void)
{
    struct M68KEmuContext ctx;
    memset(&ctx, 0, sizeof(ctx));
    ctx.mem = calloc(MEM_SIZE, 1);
    ctx.mem_size = MEM_SIZE;
    ctx.trace_calls = TRUE;

    /* 1. SA_BitMap: a 320x200 picture in eight separate planes */
    {
        ULONG bm = make_bitmap(&ctx, 40, 200, 8), ms, a;
        int before = live_blocks();
        paint(&ctx, bm, 320, 200, 0);
        ULONG t[] = { SA_Width, 320, SA_Height, 200, SA_Depth, 8, SA_BitMap, bm,
                      SA_DisplayID, 0x00021000, TAG_DONE, 0 };
        native_bitmap_tag = 0;
        ms = open_tags(&ctx, 0, tags(&ctx, t, 12));
        CHECK(ms != 0);
        if (!ms) return 1;
        CHECK(on_bitmap(&ctx, ms, bm));
        CHECK(m68k_read16(&ctx, ms + M68K_SCR_FLAGS) == (CUSTOMSCREEN | CUSTOMBITMAP));
        CHECK(native_bitmap_tag == 0);
        CHECK(mismatches(&ctx, ms, bm, 320, 200) == 0);
        CHECK(fb_at(ms, &ctx, 320, 0) == 0 && fb_at(ms, &ctx, 0, 200) == 0);
        CHECK(strstr(trace_log, "on the program's BitMap") != NULL);

        /* what Intuition drew on the screen where the planes did not change */
        struct FixScreen *f = fix_for(&ctx, ms);
        f->fb[2 * f->s.Width + 100] = 0xEE;

        /* a CPU write into plane 3 and a native one into plane 6 */
        pushes = pushed_pixels = 0;
        a = plane_of(&ctx, bm, 3) + 10 * 40 + 2 * 5;
        cpu_write16(&ctx, a, (UWORD)~m68k_read16(&ctx, a));
        a = plane_of(&ctx, bm, 6) + 150 * 40 + 2 * 12;
        ctx.mem[a] ^= 0xFF; ctx.mem[a + 1] ^= 0x0F;
        wait_point(&ctx);
        CHECK(f->fb[2 * f->s.Width + 100] == 0xEE);
        f->fb[2 * f->s.Width + 100] = get_pixel(&ctx, bm, 100, 2);
        CHECK(mismatches(&ctx, ms, bm, 320, 200) == 0);
        CHECK(pushes == 2 && pushed_pixels == 32);
        pushes = pushed_pixels = 0;
        wait_point(&ctx);
        CHECK(pushes == 0);

        /* closing leaves the planes the program's and stops following them */
        UBYTE keep = ctx.mem[plane_of(&ctx, bm, 7) + 199 * 40 + 39];
        bad_frees = 0;
        close_screen(&ctx, ms);
        CHECK(bad_frees == 0);
        CHECK(live_blocks() == before + 1);         /* the Screen, which the stub keeps */
        CHECK(ctx.mem[plane_of(&ctx, bm, 7) + 199 * 40 + 39] == keep);
        CHECK(get_pixel(&ctx, bm, 5, 5) == ((5 * 7 + 5 * 3) & 0xFF));
        ctx.mem[plane_of(&ctx, bm, 0)] ^= 0x80;
        pushes = 0;
        wait_point(&ctx);
        CHECK(pushes == 0);
    }

    /* 2. CUSTOMBITMAP in OpenScreen's NewScreen; a larger BitMap shows the
          size asked for from its top left corner */
    {
        ULONG bm = make_bitmap(&ctx, 48, 256, 5), ms;
        paint(&ctx, bm, 384, 256, 9);
        trace_log[0] = 0;
        ms = open_ns(&ctx, newscreen(&ctx, 320, 200, 5, CUSTOMSCREEN | CUSTOMBITMAP, bm));
        CHECK(ms != 0);
        if (!ms) return 1;
        CHECK(on_bitmap(&ctx, ms, bm));
        CHECK(m68k_read16(&ctx, ms + M68K_SCR_FLAGS) == (CUSTOMSCREEN | CUSTOMBITMAP));
        CHECK(mismatches(&ctx, ms, bm, 320, 200) == 0);
        CHECK(fb_at(ms, &ctx, 330, 10) == 0 && fb_at(ms, &ctx, 10, 210) == 0);
        CHECK(strstr(trace_log, "on the program's BitMap") != NULL);
        /* sc_BitMap answers as the program's BitMap, not as the native screen's */
        CHECK(bitmap_attr(&ctx, ms + M68K_SCR_BITMAP, BMA_WIDTH) == 384);
        CHECK(bitmap_attr(&ctx, ms + M68K_SCR_BITMAP, BMA_HEIGHT) == 256);
        CHECK(bitmap_attr(&ctx, ms + M68K_SCR_BITMAP, BMA_DEPTH) == 5);
        put_pixel(&ctx, bm, 319, 199, (UBYTE)(get_pixel(&ctx, bm, 319, 199) ^ 0x11));
        wait_point(&ctx);
        CHECK(mismatches(&ctx, ms, bm, 320, 200) == 0);
        close_screen(&ctx, ms);
    }

    /* 3. OpenScreenTagList: the NewScreen's CUSTOMBITMAP, and SA_BitMap over it */
    {
        ULONG bma = make_bitmap(&ctx, 40, 200, 4), bmb = make_bitmap(&ctx, 40, 200, 4), ms;
        paint(&ctx, bma, 320, 200, 1);
        paint(&ctx, bmb, 320, 200, 2);
        ULONG none[] = { SA_Depth, 4, TAG_DONE, 0 };
        ms = open_tags(&ctx, newscreen(&ctx, 320, 200, 4, CUSTOMSCREEN | CUSTOMBITMAP, bma), tags(&ctx, none, 4));
        CHECK(ms && on_bitmap(&ctx, ms, bma));
        CHECK(ms && mismatches(&ctx, ms, bma, 320, 200) == 0);
        if (ms) close_screen(&ctx, ms);
        ULONG over[] = { SA_BitMap, bmb, TAG_DONE, 0 };
        ms = open_tags(&ctx, newscreen(&ctx, 320, 200, 4, CUSTOMSCREEN | CUSTOMBITMAP, bma), tags(&ctx, over, 4));
        CHECK(ms && on_bitmap(&ctx, ms, bmb));
        CHECK(ms && mismatches(&ctx, ms, bmb, 320, 200) == 0);
        if (ms) close_screen(&ctx, ms);
    }

    /* 4. BitMaps that do not qualify open on fresh planes, as before */
    {
        ULONG holes = make_bitmap(&ctx, 40, 200, 4), small = make_bitmap(&ctx, 40, 100, 4);
        ULONG native = make_bitmap(&ctx, 40, 200, 4);
        static int native_object;
        m68k_write32(&ctx, holes + 8 + 4 * 2, 0);
        shadow_register(&ctx, native, &native_object, 9);
        ULONG cases[3] = { holes, small, native };
        for (int i = 0; i < 3; i++)
        {
            ULONG t[] = { SA_Width, 320, SA_Height, 200, SA_Depth, 4, SA_BitMap, cases[i], TAG_DONE, 0 };
            trace_log[0] = 0;
            ULONG ms = open_tags(&ctx, 0, tags(&ctx, t, 10));
            CHECK(ms != 0);
            if (!ms) continue;
            CHECK(fresh_planes(&ctx, ms, cases[i], 320, 200, 4));
            CHECK(strstr(trace_log, "on fresh planes") != NULL);
            close_screen(&ctx, ms);
            CHECK(ctx.plane_base == 0 && ctx.plane_screen == NULL);
        }
    }

    /* 5. a plain screen still mirrors CPU writes, also while a screen on a
          program BitMap is open */
    {
        ULONG bm = make_bitmap(&ctx, 40, 200, 8), own, plain, a;
        paint(&ctx, bm, 320, 200, 3);
        ULONG t[] = { SA_Width, 320, SA_Height, 200, SA_Depth, 8, SA_BitMap, bm, TAG_DONE, 0 };
        own = open_tags(&ctx, 0, tags(&ctx, t, 10));
        trace_log[0] = 0;
        plain = open_ns(&ctx, newscreen(&ctx, 320, 200, 4, CUSTOMSCREEN, 0));
        CHECK(own && plain);
        if (!own || !plain) return 1;
        CHECK(strstr(trace_log, "BitMap") == NULL && strstr(trace_log, "fresh planes") == NULL);
        /* the plain screen's sc_BitMap still answers as the native screen's */
        CHECK(bitmap_attr(&ctx, plain + M68K_SCR_BITMAP, BMA_WIDTH) == 640);
        CHECK(bitmap_attr(&ctx, own + M68K_SCR_BITMAP, BMA_WIDTH) == 320);
        CHECK(ctx.plane_screen == fix_for(&ctx, plain));
        a = ctx.plane_base + 2 * ctx.plane_size + 20 * 40 + 4;     /* plane 2, row 20, x 32 */
        cpu_write16(&ctx, a, 0x8001);
        CHECK(fb_at(plain, &ctx, 32, 20) == 4 && fb_at(plain, &ctx, 47, 20) == 4 && fb_at(plain, &ctx, 33, 20) == 0);
        put_pixel(&ctx, bm, 100, 100, 0x77);
        wait_point(&ctx);
        CHECK(fb_at(own, &ctx, 100, 100) == 0x77);
        CHECK(mismatches(&ctx, own, bm, 320, 200) == 0);
        close_screen(&ctx, plain);
        close_screen(&ctx, own);
    }

    /* 6. non-16-aligned width clamps to requested width, and opening a second
          custom-BitMap screen replaces the first copy without leaking */
    {
        ULONG bm1 = make_bitmap(&ctx, 38, 100, 4), bm2 = make_bitmap(&ctx, 40, 100, 4);
        ULONG ms1, ms2;
        int before = live_blocks();
        paint(&ctx, bm1, 304, 100, 5);
        paint(&ctx, bm2, 320, 100, 7);
        ULONG t1[] = { SA_Width, 300, SA_Height, 100, SA_Depth, 4, SA_BitMap, bm1, TAG_DONE, 0 };
        ULONG t2[] = { SA_Width, 320, SA_Height, 100, SA_Depth, 4, SA_BitMap, bm2, TAG_DONE, 0 };
        bad_frees = 0;
        ms1 = open_tags(&ctx, 0, tags(&ctx, t1, 10));
        CHECK(ms1 && on_bitmap(&ctx, ms1, bm1));
        if (!ms1) return 1;
        CHECK(mismatches(&ctx, ms1, bm1, 300, 100) == 0);
        CHECK(fb_at(ms1, &ctx, 300, 50) == 0 && fb_at(ms1, &ctx, 303, 50) == 0);
        put_pixel(&ctx, bm1, 299, 50, (UBYTE)(get_pixel(&ctx, bm1, 299, 50) ^ 0x0F));
        wait_point(&ctx);
        CHECK(mismatches(&ctx, ms1, bm1, 300, 100) == 0);
        CHECK(fb_at(ms1, &ctx, 300, 50) == 0);
        ms2 = open_tags(&ctx, 0, tags(&ctx, t2, 10));
        CHECK(ms2 && on_bitmap(&ctx, ms2, bm2));
        if (!ms2) return 1;
        /* only the newer screen is followed: the first one's sc_BitMap
           answers as the native screen's again */
        CHECK(bitmap_attr(&ctx, ms2 + M68K_SCR_BITMAP, BMA_WIDTH) == 320);
        CHECK(bitmap_attr(&ctx, ms1 + M68K_SCR_BITMAP, BMA_WIDTH) == 640);
        CHECK(bad_frees == 0);
        CHECK(mismatches(&ctx, ms2, bm2, 320, 100) == 0);
        close_screen(&ctx, ms1);
        CHECK(ctx.cbm_screen == fix_for(&ctx, ms2));
        close_screen(&ctx, ms2);
        CHECK(ctx.cbm_screen == NULL && ctx.cbm_copy == 0 && bad_frees == 0);
        CHECK(live_blocks() == before + 2);         /* only the two Screen blocks */
    }

    /* 7. Dimensions above 16384 fall back to fresh planes. */
    {
        ULONG bm_wide = make_bitmap(&ctx, 2050, 16, 1);
        ULONG bm_tall = make_bitmap(&ctx, 2, 16385, 1);
        ULONG ms;

        /* width > 16384 with a qualifying BitMap */
        trace_log[0] = 0;
        {
            ULONG t[] = { SA_Width, 16385, SA_Height, 16, SA_Depth, 1, SA_BitMap, bm_wide, TAG_DONE, 0 };
            ms = open_tags(&ctx, 0, tags(&ctx, t, 10));
        }
        CHECK(ms != 0);
        if (ms)
        {
            CHECK(ctx.cbm_screen == NULL && ctx.cbm_copy == 0);
            CHECK(fresh_planes(&ctx, ms, bm_wide, 16385, 16, 1));
            CHECK(strstr(trace_log, "on fresh planes") != NULL);
            close_screen(&ctx, ms);
            CHECK(ctx.plane_base == 0 && ctx.plane_screen == NULL);
        }

        /* height > 16384 with a qualifying BitMap */
        trace_log[0] = 0;
        {
            ULONG t[] = { SA_Width, 16, SA_Height, 16385, SA_Depth, 1, SA_BitMap, bm_tall, TAG_DONE, 0 };
            ms = open_tags(&ctx, 0, tags(&ctx, t, 10));
        }
        CHECK(ms != 0);
        if (ms)
        {
            CHECK(ctx.cbm_screen == NULL && ctx.cbm_copy == 0);
            CHECK(fresh_planes(&ctx, ms, bm_tall, 16, 16385, 1));
            CHECK(strstr(trace_log, "on fresh planes") != NULL);
            close_screen(&ctx, ms);
            CHECK(ctx.plane_base == 0 && ctx.plane_screen == NULL);
        }
    }

    /* 8. a CloseScreen() that native refuses keeps following the screen: the
          program goes on painting, and a later close that succeeds stops */
    {
        ULONG bm = make_bitmap(&ctx, 40, 100, 4), ms;
        int before = live_blocks();
        paint(&ctx, bm, 320, 100, 11);
        ULONG t[] = { SA_Width, 320, SA_Height, 100, SA_Depth, 4, SA_BitMap, bm, TAG_DONE, 0 };
        ms = open_tags(&ctx, 0, tags(&ctx, t, 10));
        CHECK(ms && on_bitmap(&ctx, ms, bm));
        if (!ms) return 1;
        bad_frees = 0;
        refuse_close = 1;
        close_screen(&ctx, ms);
        refuse_close = 0;
        CHECK(fix_for(&ctx, ms) != NULL && fix_for(&ctx, ms)->open);
        CHECK(ctx.cbm_screen == fix_for(&ctx, ms) && ctx.cbm_copy != 0);
        put_pixel(&ctx, bm, 7, 9, (UBYTE)(get_pixel(&ctx, bm, 7, 9) ^ 0x05));
        put_pixel(&ctx, bm, 300, 90, (UBYTE)(get_pixel(&ctx, bm, 300, 90) ^ 0x0A));
        wait_point(&ctx);
        CHECK(mismatches(&ctx, ms, bm, 320, 100) == 0);
        close_screen(&ctx, ms);
        CHECK(ctx.cbm_screen == NULL && ctx.cbm_copy == 0 && bad_frees == 0);
        CHECK(live_blocks() == before + 1);         /* the Screen, which the stub keeps */
    }

    /* 9. interleaved planes laid out by the program: one block, BytesPerRow
          spanning one row of every plane, each plane one plane row further,
          marked BMF_INTERLEAVED; GetBitMapAttr() gives one plane's width */
    {
        const ULONG depth = 4, row = 40, rows = 100;
        ULONG bm = program_alloc(40, 0), base = program_alloc(row * depth * rows, 0x40), ms;
        memset(ctx.mem + bm, 0, 40);
        m68k_write16(&ctx, bm, (UWORD)(row * depth));
        m68k_write16(&ctx, bm + 2, (UWORD)rows);
        ctx.mem[bm + 4] = BMF_DISPLAYABLE | BMF_INTERLEAVED | BMF_STANDARD;
        ctx.mem[bm + 5] = (UBYTE)depth;
        for (ULONG i = 0; i < depth; i++)
            m68k_write32(&ctx, bm + 8 + 4 * i, base + i * row);
        paint(&ctx, bm, 320, 100, 13);
        ULONG t[] = { SA_Width, 320, SA_Height, 100, SA_Depth, 4, SA_BitMap, bm, TAG_DONE, 0 };
        ms = open_tags(&ctx, 0, tags(&ctx, t, 10));
        CHECK(ms && on_bitmap(&ctx, ms, bm));
        if (!ms) return 1;
        CHECK(mismatches(&ctx, ms, bm, 320, 100) == 0);
        CHECK(bitmap_attr(&ctx, bm, BMA_WIDTH) == 320);
        CHECK(bitmap_attr(&ctx, ms + M68K_SCR_BITMAP, BMA_WIDTH) == 320);
        ULONG flags = BMF_DISPLAYABLE | BMF_INTERLEAVED | BMF_STANDARD;
        CHECK(bitmap_attr(&ctx, bm, BMA_FLAGS) == flags);
        CHECK(bitmap_attr(&ctx, ms + M68K_SCR_BITMAP, BMA_FLAGS) == flags);
        put_pixel(&ctx, bm, 319, 99, (UBYTE)(get_pixel(&ctx, bm, 319, 99) ^ 0x0A));
        wait_point(&ctx);
        CHECK(mismatches(&ctx, ms, bm, 320, 100) == 0);
        close_screen(&ctx, ms);

        /* Plane 1's first word would be read as plane 0's 21st word. */
        m68k_write16(&ctx, base, 0);
        m68k_write16(&ctx, base + row, 0xFFFF);
        t[1] = 336;
        pushes = 0;
        ms = open_tags(&ctx, 0, tags(&ctx, t, 10));
        CHECK(ms && fresh_planes(&ctx, ms, bm, 336, 100, 4));
        CHECK(ctx.cbm_screen == NULL && pushes == 0);
        if (ms) close_screen(&ctx, ms);

        /* A marked header must agree with the spacing of every plane. */
        m68k_write32(&ctx, bm + 8 + 4 * 2, base + 2 * row + 2);
        t[1] = 320;
        ms = open_tags(&ctx, 0, tags(&ctx, t, 10));
        CHECK(ms && fresh_planes(&ctx, ms, bm, 320, 100, 4));
        if (ms) close_screen(&ctx, ms);
    }

    check_size_defaults(&ctx);
    check_truncated_newscreen(&ctx);

    for (int i = 0; i < nscreens; i++)
        free(screens[i].fb);
    free(ctx.mem);
    if (failures)
        fprintf(stderr, "%d failures\n", failures);
    else
        printf("screen custom bitmap: all checks passed\n");
    return failures != 0;
}
