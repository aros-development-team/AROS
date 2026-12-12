/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    OpenScreen and OpenScreenTagList of a 68k program: which mode, size,
    depth and font go to the native OpenScreenTags. Stub the default public
    screen, the display database and the font calls to record the bridge's
    requests and fallbacks.
*/
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef uint32_t ULONG;
typedef int32_t LONG;
typedef uint16_t UWORD;
typedef int16_t WORD;
typedef uint8_t UBYTE;
typedef uintptr_t IPTR;
typedef void *APTR;
typedef char *STRPTR;
typedef const char *CONST_STRPTR;
typedef short BOOL;
typedef APTR DisplayInfoHandle;
#define FALSE 0
#define TRUE 1

#include "m68k_offsets.inc"
#ifndef M68K_SHADOW_SCREEN
#define M68K_SHADOW_SCREEN 5
#endif

#define TAG_DONE    0u
#define TAG_IGNORE  1u
#define TAG_MORE    2u
#define TAG_SKIP    3u
#define SA_Left          0x80000021u
#define SA_Top           0x80000022u
#define SA_Width         0x80000023u
#define SA_Height        0x80000024u
#define SA_Depth         0x80000025u
#define SA_DetailPen     0x80000026u
#define SA_BlockPen      0x80000027u
#define SA_Title         0x80000028u
#define SA_Colors        0x80000029u
#define SA_ErrorCode     0x8000002Au
#define SA_Font          0x8000002Bu
#define SA_SysFont       0x8000002Cu
#define SA_Type          0x8000002Du
#define SA_BitMap        0x8000002Eu
#define SA_PubName       0x8000002Fu
#define SA_PubSig        0x80000030u
#define SA_PubTask       0x80000031u
#define SA_DisplayID     0x80000032u
#define SA_DClip         0x80000033u
#define SA_Overscan      0x80000034u
#define SA_ShowTitle     0x80000036u
#define SA_Behind        0x80000037u
#define SA_Quiet         0x80000038u
#define SA_AutoScroll    0x80000039u
#define SA_Pens          0x8000003Au
#define SA_FullPalette   0x8000003Bu
#define SA_ColorMapEntries 0x8000003Cu
#define SA_Draggable     0x8000003Eu
#define SA_Exclusive     0x8000003Fu
#define SA_SharePens     0x80000040u
#define SA_Colors32      0x80000043u
#define SA_Interleaved   0x80000042u
#define SA_LikeWorkbench 0x80000047u
#define SA_BackFill      0x80000041u
#define LAYERS_BACKFILL   ((struct Hook *)0)
#define LAYERS_NOBACKFILL ((struct Hook *)1)
#define BIDTAG_NominalWidth  0x80000004u
#define BIDTAG_NominalHeight 0x80000005u
#define BIDTAG_DesiredWidth  0x80000006u
#define BIDTAG_DesiredHeight 0x80000007u
#define BIDTAG_Depth         0x80000008u
#define BIDTAG_SourceID      0x8000000Au
#define DTAG_DISP 0x80000000u
#define DTAG_DIMS 0x80001000u
#define INVALID_ID ~0
#define CUSTOMSCREEN 0x000F
#define CUSTOMBITMAP 0x0040
#define BMA_DEPTH 4
#define FS_NORMAL 0
#define FSF_BOLD 0x02
#define FSF_TAGGED 0x80
#define FPF_ROMFONT 0x01
#define FPF_DESIGNED 0x40
#define MEMF_ANY 0

struct Hook;
struct TagItem { ULONG ti_Tag; IPTR ti_Data; };
struct TextAttr { STRPTR ta_Name; UWORD ta_YSize; UBYTE ta_Style; UBYTE ta_Flags; };
struct TextFont {
    struct { struct { STRPTR ln_Name; } mn_Node; } tf_Message;
    UWORD ysize;
};
struct ColorSpec { WORD ColorIndex; UWORD Red, Green, Blue; };
struct BitMap { int planes; };
struct ViewPort { int modes; };
struct RastPort { struct BitMap *BitMap; };
struct Screen {
    WORD LeftEdge, TopEdge, Width, Height;
    UWORD Flags;
    UBYTE *Title;
    struct ViewPort ViewPort;
    struct RastPort RastPort;
};
struct NewScreen;
struct Rectangle { WORD MinX, MinY, MaxX, MaxY; };
struct DisplayInfo { UWORD NotAvailable; ULONG PropertyFlags; };
struct DimensionInfo { UWORD MaxDepth; struct Rectangle Nominal; };
struct Task { int id; };
struct M68KEmuContext {
    UBYTE *mem;
    ULONG mem_size;
    int trace_calls;
    ULONG plane_base, plane_size, plane_bpr, plane_rows, plane_depth;
    APTR plane_screen;
    ULONG cbm_bpr, cbm_depth;
};
struct Registers { ULONG a[2]; };

#define THUNK_A(n) (((struct Registers *)cpu)->a[n])

static int fx_failures;
#define CHECK(expr) do { if (!(expr)) { fprintf(stderr, "line %d: %s\n", __LINE__, #expr); fx_failures++; } } while (0)

/* the display database: the Workbench runs in the first mode */
#define FX_WB_ID 0x00100001u
static const struct FxMode { ULONG id; WORD w, h; UWORD maxdepth, notavail; } fx_modes[] = {
    { FX_WB_ID,    1920, 1080, 24, 0 },
    { 0x00100002u, 1024,  768, 24, 0 },
    { 0x00100003u,  640,  480,  8, 0 },
    { 0x00100004u,  800,  600, 24, 1 },
    { 0x00200001u,  800,  600, 24, 0 },     /* a second display */
    { 0x00200002u, 2560, 1440, 24, 0 },
};
#define FX_NMODES (sizeof(fx_modes) / sizeof(fx_modes[0]))

/* what the native side saw */
static struct FxSeen {
    unsigned opens;                 /* OpenScreenTags calls */
    BOOL has_id;
    ULONG id;
    IPTR width, height, depth;
    char font_name[64];
    UWORD font_ysize;
    UBYTE font_style;
    unsigned find_display_calls, bestmode_calls;
    unsigned font_opens, disk_font_opens, font_closes, screens_noted;
    unsigned close_order, open_order, order;
} fx_seen;
static BOOL fx_no_wb, fx_open_ok;
static struct Screen fx_wb = { 0, 0, 1920, 1080, 0, NULL, { 0 }, { NULL } };
static struct Screen fx_screen = { 0, 0, 1920, 1080, 0, NULL, { 0 }, { NULL } };
#define FX_LONG_FONT_STEM "abcdefghijklmnopqrstuvwxyz12345"
static struct TextFont fx_helvetica = { { { "helvetica.font" } }, 13 };
static struct TextFont fx_courier = { { { "courier.font" } }, 15 };
static struct TextFont fx_long_font = { { { FX_LONG_FONT_STEM } }, 15 };
static UBYTE fx_memory[0x10000];
#define FX_HEAP   0x8000u       /* M68KEmu_HeapAlloc() hands out from here */
static ULONG fx_heap_next = FX_HEAP;
static struct M68KEmuContext fx_ctx = { fx_memory, sizeof(fx_memory), 0, 0, 0, 0, 0, 0, NULL, 0, 0 };

static void bug(const char *fmt, ...) { (void)fmt; }
static APTR AllocVec(ULONG size, ULONG flags) { (void)flags; return malloc(size); }
static void FreeVec(APTR p) { free(p); }
static struct Task fx_task;
static struct Task *FindTask(const char *name) { (void)name; return &fx_task; }

static struct Screen *LockPubScreen(CONST_STRPTR name) { (void)name; return fx_no_wb ? NULL : &fx_wb; }
static void UnlockPubScreen(CONST_STRPTR name, struct Screen *s) { (void)name; (void)s; }
static ULONG GetVPModeID(struct ViewPort *vp) { (void)vp; return FX_WB_ID; }
static ULONG GetBitMapAttr(struct BitMap *bm, ULONG attr) { (void)bm; return attr == BMA_DEPTH ? 24 : 0; }

static const struct FxMode *fx_mode(ULONG id)
{
    for (size_t i = 0; i < FX_NMODES; i++)
        if (fx_modes[i].id == id)
            return &fx_modes[i];
    return NULL;
}

static DisplayInfoHandle FindDisplayInfo(ULONG id)
{
    fx_seen.find_display_calls++;
    return (DisplayInfoHandle)fx_mode(id);
}

static ULONG GetDisplayInfoData(DisplayInfoHandle dh, UBYTE *buf, ULONG size, ULONG tag, ULONG id)
{
    const struct FxMode *m = dh ? (const struct FxMode *)dh : fx_mode(id);
    if (!m || m->id != id)
        return 0;
    memset(buf, 0, size);
    if (tag == DTAG_DISP && size >= sizeof(struct DisplayInfo))
        ((struct DisplayInfo *)buf)->NotAvailable = m->notavail;
    else if (tag == DTAG_DIMS && size >= sizeof(struct DimensionInfo))
    {
        struct DimensionInfo *d = (struct DimensionInfo *)buf;
        d->MaxDepth = m->maxdepth;
        d->Nominal.MaxX = m->w - 1;
        d->Nominal.MaxY = m->h - 1;
    }
    else
        return 0;
    return size;
}

/* Fixture model: pick the smallest area meeting size and depth on the
   source display first, then on the others. */
static ULONG BestModeIDA(struct TagItem *list)
{
    ULONG src = (ULONG)INVALID_ID, dw = 0, dh = 0, dd = 1, best = (ULONG)INVALID_ID;
    fx_seen.bestmode_calls++;
    for (struct TagItem *t = list; t->ti_Tag != TAG_DONE; t++)
        switch (t->ti_Tag)
        {
        case BIDTAG_SourceID: src = (ULONG)t->ti_Data; break;
        case BIDTAG_DesiredWidth: dw = (ULONG)t->ti_Data; break;
        case BIDTAG_DesiredHeight: dh = (ULONG)t->ti_Data; break;
        case BIDTAG_Depth: dd = (ULONG)t->ti_Data; break;
        }
    for (int pass = 0; pass < 2 && best == (ULONG)INVALID_ID; pass++)
    {
        long area = 0;
        for (size_t i = 0; i < FX_NMODES; i++)
        {
            const struct FxMode *m = &fx_modes[i];
            BOOL same = (m->id & 0xFFFF0000u) == (src & 0xFFFF0000u);
            if ((pass == 0) != same || m->notavail || (ULONG)m->w < dw || (ULONG)m->h < dh || m->maxdepth < dd)
                continue;
            if (best == (ULONG)INVALID_ID || (long)m->w * m->h < area)
            {
                best = m->id;
                area = (long)m->w * m->h;
            }
        }
    }
    return best;
}

static struct TextFont *fx_font_named(const struct TextAttr *ta, struct TextFont *font)
{
    return ta->ta_Name && !strcmp(ta->ta_Name, font->tf_Message.mn_Node.ln_Name) &&
        ta->ta_YSize == font->ysize ? font : NULL;
}
static struct TextFont *OpenFont(const struct TextAttr *ta)
{
    fx_seen.font_opens++;
    return fx_font_named(ta, &fx_helvetica);
}
static STRPTR FilePart(CONST_STRPTR path)
{
    CONST_STRPTR part = path;
    for (CONST_STRPTR p = path; *p; p++)
        if (*p == ':' || *p == '/')
            part = p + 1;
    return (STRPTR)part;
}
/* Diskfont can truncate the file part in the registered name. */
static struct TextFont *OpenDiskFont(struct TextAttr *ta)
{
    struct TextAttr loaded = *ta;
    fx_seen.disk_font_opens++;
    if (loaded.ta_Name)
    {
        loaded.ta_Name = FilePart(loaded.ta_Name);
        if (!strcmp(loaded.ta_Name, FX_LONG_FONT_STEM ".font") &&
            loaded.ta_YSize == fx_long_font.ysize)
            return &fx_long_font;
    }
    return fx_font_named(&loaded, &fx_courier);
}
static void CloseFont(struct TextFont *tf)
{
    CHECK(tf == &fx_helvetica || tf == &fx_courier || tf == &fx_long_font);
    fx_seen.font_closes++;
    fx_seen.close_order = ++fx_seen.order;
}

/* OpenScreenTags is varargs; every value goes through IPTR here */
static struct Screen *fx_open_screen_tags(const void *ns, const IPTR *tags)
{
    CHECK(ns == NULL);
    fx_seen.opens++;
    fx_seen.open_order = ++fx_seen.order;
    for (; tags[0] != TAG_DONE && tags[0] != TAG_MORE; tags += 2)
        switch ((ULONG)tags[0])
        {
        case SA_DisplayID: fx_seen.has_id = TRUE; fx_seen.id = (ULONG)tags[1]; break;
        case SA_Width: fx_seen.width = tags[1]; break;
        case SA_Height: fx_seen.height = tags[1]; break;
        case SA_Depth: fx_seen.depth = tags[1]; break;
        case SA_Font:
        {
            const struct TextAttr *ta = (const struct TextAttr *)tags[1];
            CHECK(ta && ta->ta_Name);
            if (ta && ta->ta_Name)
            {
                snprintf(fx_seen.font_name, sizeof(fx_seen.font_name), "%s", ta->ta_Name);
                fx_seen.font_ysize = ta->ta_YSize;
                fx_seen.font_style = ta->ta_Style;
            }
            break;
        }
        }
    return fx_open_ok ? &fx_screen : NULL;
}
#define OpenScreenTags(ns, ...) fx_open_screen_tags((ns), (const IPTR[]){ __VA_ARGS__ })

/* reached only after a screen opened */
static void SetRast(struct RastPort *rp, ULONG pen) { (void)rp; (void)pen; CHECK(fx_open_ok); }
static void CloseScreen(struct Screen *s) { (void)s; CHECK(0); }
static ULONG M68KEmu_HeapAlloc(struct M68KEmuContext *ctx, ULONG size, ULONG req)
{
    ULONG a = fx_heap_next;
    (void)req;
    CHECK(fx_open_ok);
    if (size > ctx->mem_size - fx_heap_next)
        return 0;
    fx_heap_next += (size + 3) & ~3u;
    return a;
}
static ULONG shadow_register(struct M68KEmuContext *ctx, ULONG a, void *p, UWORD type) { (void)ctx; (void)a; (void)p; (void)type; CHECK(fx_open_ok); return 0; }
static void m68k_screen_extras(struct M68KEmuContext *ctx, ULONG ms, struct Screen *s) { (void)ctx; (void)ms; (void)s; CHECK(fx_open_ok); }
static void note_screen_in_bases(struct M68KEmuContext *ctx, ULONG ms, BOOL opened) { (void)ctx; (void)ms; CHECK(fx_open_ok && opened); fx_seen.screens_noted++; }
static void rp_state_out(struct M68KEmuContext *ctx, ULONG mrp, struct RastPort *rp, BOOL font) { (void)ctx; (void)mrp; (void)rp; (void)font; CHECK(fx_open_ok); }
static void m68k_write16(struct M68KEmuContext *ctx, ULONG a, UWORD v)
{
    CHECK(fx_open_ok);
    ctx->mem[a] = (UBYTE)(v >> 8); ctx->mem[a + 1] = (UBYTE)v;
}
static void m68k_write32(struct M68KEmuContext *ctx, ULONG a, ULONG v)
{
    ctx->mem[a] = (UBYTE)(v >> 24); ctx->mem[a + 1] = (UBYTE)(v >> 16);
    ctx->mem[a + 2] = (UBYTE)(v >> 8); ctx->mem[a + 3] = (UBYTE)v;
}

/* screens on the program's own BitMap are not under test here */
static BOOL screen_bitmap_in(struct M68KEmuContext *ctx, ULONG ms, struct Screen *scr,
                             ULONG mbm, WORD req_w, WORD req_h) { return FALSE; }

#include "openscreen_thunks.inc"

/* program memory */
#define FX_NS     0x1000u
#define FX_NS_SIZE 32u
#define FX_TAGS   0x2000u
#define FX_TA     0x3000u
#define FX_NAME   0x3100u
#define FX_ERR    0x3200u

static void fx_put16(ULONG a, UWORD v) { fx_memory[a] = (UBYTE)(v >> 8); fx_memory[a + 1] = (UBYTE)v; }
static void fx_put32(ULONG a, ULONG v) { m68k_write32(&fx_ctx, a, v); }

static void fx_textattr(const char *name, UWORD ysize, UBYTE style)
{
    snprintf((char *)fx_memory + FX_NAME, FX_ERR - FX_NAME, "%s", name);
    fx_put32(FX_TA, FX_NAME);
    fx_put16(FX_TA + 4, ysize);
    fx_memory[FX_TA + 6] = style;
    fx_memory[FX_TA + 7] = 0;
}

static void fx_newscreen(WORD w, WORD h, WORD d, ULONG font)
{
    memset(fx_memory + FX_NS, 0, FX_NS_SIZE);
    fx_put16(FX_NS + 4, (UWORD)w);
    fx_put16(FX_NS + 6, (UWORD)h);
    fx_put16(FX_NS + 8, (UWORD)d);
    fx_memory[FX_NS + 11] = 1;
    fx_put16(FX_NS + 14, CUSTOMSCREEN);
    fx_put32(FX_NS + 16, font);
}

/* a 68k tag list from pairs, ended by TAG_DONE */
static void fx_tags(const ULONG *pairs, size_t n)
{
    for (size_t i = 0; i < n; i++)
        fx_put32(FX_TAGS + 4 * i, pairs[i]);
    fx_put32(FX_TAGS + 4 * n, TAG_DONE);
    fx_put32(FX_TAGS + 4 * n + 4, 0);
}

static void fx_call(ULONG ns, BOOL taglist)
{
    struct Registers regs = { { ns, taglist ? FX_TAGS : 0 } };
    memset(&fx_seen, 0, sizeof(fx_seen));
    fx_heap_next = FX_HEAP;
    IPTR result = taglist ? thunk_intuition_OpenScreenTagList(&fx_ctx, &regs)
                          : thunk_intuition_OpenScreen(&fx_ctx, &regs);
    CHECK((result != 0) == (fx_open_ok != 0) && fx_seen.opens == 1);
    CHECK(fx_seen.font_opens + fx_seen.disk_font_opens >= fx_seen.font_closes);
}

/* the request as it reached the native side */
static int fx_expect(int line, BOOL has_id, ULONG id, IPTR w, IPTR h, IPTR d)
{
    if (fx_seen.has_id == has_id && (!has_id || fx_seen.id == id) &&
        fx_seen.width == w && fx_seen.height == h && fx_seen.depth == d)
        return 1;
    fprintf(stderr, "line %d: got id %d/%08lx %lux%lux%lu, wanted %d/%08lx %lux%lux%lu\n", line,
            fx_seen.has_id, (unsigned long)fx_seen.id, (unsigned long)fx_seen.width,
            (unsigned long)fx_seen.height, (unsigned long)fx_seen.depth, has_id, (unsigned long)id,
            (unsigned long)w, (unsigned long)h, (unsigned long)d);
    fx_failures++;
    return 0;
}
#define EXPECT(...) fx_expect(__LINE__, __VA_ARGS__)

static BOOL fx_topaz(void)
{
    return !strcmp(fx_seen.font_name, "topaz.font") && fx_seen.font_ysize == 8 && fx_seen.font_closes == 0;
}

int main(void)
{
    const ULONG std = 0xFFFFFFFFu;      /* STDSCREENWIDTH / STDSCREENHEIGHT */

    /* a size the display has a mode of: that mode, at that size, in the
       depth the display shows */
    {
        const ULONG t[] = { SA_Width, 1024, SA_Height, 768, SA_Depth, 8 };
        fx_tags(t, 6);
        fx_call(0, TRUE);
        EXPECT(TRUE, 0x00100002u, 1024, 768, 24);
        CHECK(fx_seen.bestmode_calls == 1 && fx_topaz());
    }
    fx_newscreen(1024, 768, 8, 0);
    fx_call(FX_NS, FALSE);
    EXPECT(TRUE, 0x00100002u, 1024, 768, 24);

    /* a classic size no mode has: the Workbench mode and size */
    fx_newscreen(640, 256, 4, 0);
    fx_call(FX_NS, FALSE);
    EXPECT(TRUE, FX_WB_ID, 1920, 1080, 24);
    CHECK(fx_topaz());

    /* the mode of that size cannot show the depth the screen needs */
    {
        const ULONG t[] = { SA_Width, 640, SA_Height, 480, SA_Depth, 4 };
        fx_tags(t, 6);
        fx_call(0, TRUE);
        EXPECT(TRUE, FX_WB_ID, 1920, 1080, 24);
    }
    {
        const ULONG t[] = { SA_DisplayID, 0x00100003u, SA_Width, std, SA_Height, std };
        fx_tags(t, 6);
        fx_call(0, TRUE);
        EXPECT(TRUE, FX_WB_ID, 1920, 1080, 24);
        CHECK(fx_seen.bestmode_calls == 0);
    }

    /* The named mode supplies the size even when both axes were omitted. */
    {
        const ULONG t[] = { SA_DisplayID, 0x00100002u, SA_Depth, 8 };
        fx_tags(t, 4);
        fx_call(0, TRUE);
        EXPECT(TRUE, 0x00100002u, 1024, 768, 24);
        CHECK(fx_seen.bestmode_calls == 0);
    }
    {
        const ULONG t[] = { SA_DisplayID, 0x00200001u, SA_Width, 640, SA_Height, 512, SA_Depth, 8 };
        fx_tags(t, 8);
        fx_call(0, TRUE);
        EXPECT(TRUE, 0x00200001u, 800, 600, 24);
    }

    /* the Workbench's own mode keeps the Workbench's size, which can be
       larger than the mode's */
    fx_wb.Width = 2048;
    fx_wb.Height = 1536;
    {
        const ULONG t[] = { SA_DisplayID, FX_WB_ID, SA_Width, std, SA_Height, std };
        fx_tags(t, 6);
        fx_call(0, TRUE);
        EXPECT(TRUE, FX_WB_ID, 2048, 1536, 24);
    }
    fx_wb.Width = 1920;
    fx_wb.Height = 1080;

    /* a classic PAL id, and a mode that is not available: not used */
    {
        const ULONG t[] = { SA_DisplayID, 0x00029000u, SA_Width, 640, SA_Height, 256, SA_Depth, 4 };
        fx_tags(t, 8);
        fx_call(0, TRUE);
        EXPECT(TRUE, FX_WB_ID, 1920, 1080, 24);
    }
    {
        const ULONG t[] = { SA_DisplayID, 0x00100004u, SA_Width, 800, SA_Height, 600, SA_Depth, 8 };
        fx_tags(t, 8);
        fx_call(0, TRUE);
        EXPECT(TRUE, FX_WB_ID, 1920, 1080, 24);
    }
    /* an id that is not available, with a size another mode has exactly */
    {
        const ULONG t[] = { SA_DisplayID, 0x00100004u, SA_Width, 1024, SA_Height, 768, SA_Depth, 8 };
        fx_tags(t, 8);
        fx_call(0, TRUE);
        EXPECT(TRUE, 0x00100002u, 1024, 768, 24);
        CHECK(fx_seen.bestmode_calls == 1);
    }

    /* a size only another display has: not by size alone */
    {
        const ULONG t[] = { SA_Width, 2560, SA_Height, 1440, SA_Depth, 8 };
        fx_tags(t, 6);
        fx_call(0, TRUE);
        EXPECT(TRUE, FX_WB_ID, 1920, 1080, 24);
        CHECK(fx_seen.bestmode_calls == 1);
    }

    /* the Workbench's own size, no size at all, a standard size: no search */
    {
        const ULONG t[] = { SA_Width, 1920, SA_Height, 1080, SA_Depth, 8 };
        fx_tags(t, 6);
        fx_call(0, TRUE);
        EXPECT(TRUE, FX_WB_ID, 1920, 1080, 24);
        CHECK(fx_seen.bestmode_calls == 0);
    }
    {
        const ULONG t[] = { SA_Depth, 8 };
        fx_tags(t, 2);
        fx_call(0, TRUE);
        EXPECT(TRUE, FX_WB_ID, 1920, 1080, 24);
        CHECK(fx_seen.bestmode_calls == 0);
    }
    fx_newscreen(-1, -1, 2, 0);
    fx_call(FX_NS, FALSE);
    EXPECT(TRUE, FX_WB_ID, 1920, 1080, 24);
    CHECK(fx_seen.bestmode_calls == 0);

    /* a plain OpenScreen names no display ID: at the Workbench's size and
       at the standard size no mode is looked up at all (the runner fills
       uninitialised locals with a pattern, so an unset request field
       would show here) */
    fx_newscreen(1920, 1080, 8, 0);
    fx_call(FX_NS, FALSE);
    EXPECT(TRUE, FX_WB_ID, 1920, 1080, 24);
    CHECK(fx_seen.find_display_calls == 0 && fx_seen.bestmode_calls == 0);
    fx_newscreen(-1, -1, 2, 0);
    fx_call(FX_NS, FALSE);
    CHECK(fx_seen.find_display_calls == 0 && fx_seen.bestmode_calls == 0);

    /* Without a default public screen, the bridge omits SA_DisplayID. */
    fx_no_wb = TRUE;
    {
        const ULONG t[] = { SA_DisplayID, 0x00100002u, SA_Width, 1024, SA_Height, 768, SA_Depth, 8 };
        fx_tags(t, 8);
        fx_call(0, TRUE);
        EXPECT(FALSE, 0, 1024, 768, 8);
        CHECK(fx_seen.find_display_calls == 0 && fx_seen.bestmode_calls == 0);
    }
    fx_no_wb = FALSE;

    /* SA_Font that opens: passed on without its tags, closed after */
    fx_textattr("helvetica.font", 13, FSF_TAGGED | FSF_BOLD);
    {
        const ULONG t[] = { SA_Font, FX_TA, SA_Depth, 8 };
        fx_tags(t, 4);
        fx_call(0, TRUE);
        CHECK(!strcmp(fx_seen.font_name, "helvetica.font") && fx_seen.font_ysize == 13);
        CHECK(fx_seen.font_style == FSF_BOLD);
        CHECK(fx_seen.font_closes == 1 && fx_seen.close_order > fx_seen.open_order);
    }
    /* the NewScreen's Font, found on disk */
    fx_textattr("courier.font", 15, 0);
    fx_newscreen(640, 256, 4, FX_TA);
    fx_call(FX_NS, FALSE);
    CHECK(!strcmp(fx_seen.font_name, "courier.font") && fx_seen.font_ysize == 15);
    CHECK(fx_seen.disk_font_opens == 1 && fx_seen.font_closes == 1);
    EXPECT(TRUE, FX_WB_ID, 1920, 1080, 24);
    /* The Font field fits in either span. Only the complete NewScreen counts. */
    {
        const ULONG last = fx_ctx.mem_size - FX_NS_SIZE;
        memcpy(fx_memory + last, fx_memory + FX_NS, FX_NS_SIZE);
        fx_call(last, FALSE);
        CHECK(!strcmp(fx_seen.font_name, "courier.font"));

        memcpy(fx_memory + last + 1, fx_memory + FX_NS, FX_NS_SIZE - 1);
        fx_call(last + 1, FALSE);
        CHECK(fx_topaz() && fx_seen.font_opens == 0 && fx_seen.disk_font_opens == 0);

        fx_tags(NULL, 0);
        fx_call(last + 1, TRUE);
        CHECK(fx_topaz() && fx_seen.font_opens == 0 && fx_seen.disk_font_opens == 0);

        const ULONG t[] = { SA_Font, FX_TA };
        fx_tags(t, 2);
        fx_call(last + 1, TRUE);
        CHECK(!strcmp(fx_seen.font_name, "courier.font") && fx_seen.disk_font_opens == 1);
    }
    /* a font that is nowhere: topaz 8 */
    fx_textattr("missing.font", 11, 0);
    {
        const ULONG t[] = { SA_Font, FX_TA };
        fx_tags(t, 2);
        fx_call(0, TRUE);
        CHECK(fx_topaz());
    }
    /* a TextAttr outside program memory: topaz 8, nothing opened */
    {
        const ULONG t[] = { SA_Font, 0xFFFFFF00u };
        fx_tags(t, 2);
        fx_call(0, TRUE);
        CHECK(fx_topaz() && fx_seen.font_opens == 0 && fx_seen.disk_font_opens == 0);
    }
    /* no font asked for: topaz 8, nothing opened */
    fx_newscreen(640, 256, 4, 0);
    fx_call(FX_NS, FALSE);
    CHECK(fx_topaz() && fx_seen.font_opens == 0);
    /* a font the program ships, named with its path: found on disk, and
       asked of Intuition by the name it has in memory */
    fx_textattr("PROGDIR:Fonts/courier.font", 15, 0);
    {
        const ULONG t[] = { SA_Font, FX_TA };
        fx_tags(t, 2);
        fx_call(0, TRUE);
        CHECK(!strcmp(fx_seen.font_name, "courier.font") && fx_seen.font_ysize == 15);
        CHECK(fx_seen.disk_font_opens == 1 && fx_seen.font_closes == 1);
    }
    /* The file part is longer than the name under which the font is registered. */
    fx_textattr("PROGDIR:Fonts/" FX_LONG_FONT_STEM ".font", 15, 0);
    {
        const ULONG t[] = { SA_Font, FX_TA };
        fx_tags(t, 2);
        fx_call(0, TRUE);
        CHECK(!strcmp(fx_seen.font_name, FX_LONG_FONT_STEM) && fx_seen.font_ysize == 15);
        CHECK(fx_seen.disk_font_opens == 1 && fx_seen.font_closes == 1);
        CHECK(fx_seen.close_order > fx_seen.open_order);
    }
    /* a TextAttr in program memory whose name is not: topaz 8, nothing opened */
    fx_textattr("helvetica.font", 13, 0);
    fx_put32(FX_TA, 0x00FFFF00u);
    {
        const ULONG t[] = { SA_Font, FX_TA };
        fx_tags(t, 2);
        fx_call(0, TRUE);
        CHECK(fx_topaz() && fx_seen.font_opens == 0 && fx_seen.disk_font_opens == 0);
    }
    /* a screen that opens: the program gets its Screen, and the font is
       closed after the native open */
    fx_open_ok = TRUE;
    fx_textattr("helvetica.font", 13, 0);
    {
        const ULONG t[] = { SA_Font, FX_TA, SA_Width, 320, SA_Height, 200, SA_Depth, 2 };
        fx_tags(t, 8);
        fx_call(0, TRUE);
        CHECK(!strcmp(fx_seen.font_name, "helvetica.font") && fx_seen.font_ysize == 13);
        CHECK(fx_seen.font_closes == 1 && fx_seen.close_order > fx_seen.open_order);
        CHECK(fx_seen.screens_noted == 1);
    }
    fx_open_ok = FALSE;

    printf("OpenScreen request: %u checks failed\n", (unsigned)fx_failures);
    return fx_failures ? 1 : 0;
}
