/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    Record the native tag lists and screen clears from the selected 68k
    window and screen vectors. The CPU and native calls are doubles.
    Extract the Window setup and IDCMP port handling along with the open thunks.
*/
#define _POSIX_C_SOURCE 200809L
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef uint8_t UBYTE;
typedef uint16_t UWORD;
typedef int16_t WORD;
typedef uint32_t ULONG;
typedef int32_t LONG;
typedef uintptr_t IPTR;
typedef ULONG Tag;
typedef int BOOL;
typedef void *APTR;
typedef char *STRPTR;
typedef const char *CONST_STRPTR;
#define TRUE 1
#define FALSE 0

#include "backfill_constants.inc"

struct TagItem { Tag ti_Tag; IPTR ti_Data; };
struct BitMap;
struct Gadget;
struct Hook;
struct Image;
struct NewWindow;
struct NewScreen;
struct Task { int dummy; };
struct ViewPort { int dummy; };
struct RastPort { struct BitMap *BitMap; };
struct TextFont { struct { struct { STRPTR ln_Name; } mn_Node; } tf_Message; };
struct TextAttr { STRPTR ta_Name; UWORD ta_YSize; UBYTE ta_Style, ta_Flags; };
struct ColorSpec { WORD ColorIndex; UWORD Red, Green, Blue; };
struct Screen {
    WORD LeftEdge, TopEdge, Width, Height;
    UWORD Flags;
    CONST_STRPTR Title;
    struct ViewPort ViewPort;
    struct RastPort RastPort;
    WORD WBorLeft, WBorTop, WBorRight, WBorBottom, BarHeight;
    struct TextAttr *Font;
};
struct MsgPort { UBYTE mp_Flags, mp_SigBit; };
struct Layer { struct { WORD MinX, MinY, MaxX, MaxY; } bounds; };
struct Window {
    WORD LeftEdge, TopEdge, Width, Height, MouseY, MouseX;
    WORD MinWidth, MinHeight, ReqCount, GZZMouseX, GZZMouseY, GZZWidth, GZZHeight;
    UWORD MaxWidth, MaxHeight;
    ULONG Flags, IDCMPFlags, MoreFlags;
    int8_t BorderLeft, BorderTop, BorderRight, BorderBottom;
    int8_t PtrHeight, PtrWidth, XOffset, YOffset;
    UBYTE DetailPen, BlockPen, *Title;
    struct Screen *WScreen;
    struct RastPort *RPort;
    struct Layer *WLayer;
    struct MsgPort *UserPort;
};
struct M68KEmuContext {
    UBYTE *mem;
    ULONG mem_size;
    BOOL low_guard, trace_calls;
    APTR *handles;
    ULONG num_handles;
    UWORD num_shadows;
    struct { ULONG m68k_addr; APTR native_ptr; UWORD type; UBYTE program_window; } shadow_map[M68KEMU_MAX_SHADOWS];
    BOOL shadow_full_logged;
    char program_name[1];
    struct { APTR win; WORD dw, dh; } grown[M68KEMU_MAX_GROWN];
    ULONG plane_base, plane_size, plane_bpr, plane_rows, plane_depth;
    struct Screen *plane_screen;
    ULONG cbm_bpr, cbm_depth;
};

enum { GUEST_TAGS = 0x400, GUEST_TITLE = 0x600, GUEST_SUBTITLE = 0x640,
       GUEST_HOOK = 0x680, GUEST_NEW = 0x700, HEAP_START = 0x1000 };
static UBYTE memory[512 * 1024];
static struct M68KEmuContext ctx = { .mem = memory, .mem_size = sizeof(memory) };
static ULONG regs_a[2], regs_d[1], heap_next;
#define THUNK_A(n) (regs_a[n])
#define THUNK_D(n) (regs_d[n])

static struct Screen screen;
static struct Window window;
static struct MsgPort input_port = { .mp_SigBit = 21 };
static struct Task task;
static struct {
    unsigned opens, backfill_count, clears;
    IPTR backfill[2], title, next;
    BOOL super_bitmap;
    struct RastPort *cleared_port;
    ULONG clear_pen;
} seen;

static void m68k_low_write_trap(struct M68KEmuContext *c, ULONG addr, const char *api) { abort(); }
#include "backfill_access.inc"

static APTR AllocVec(size_t bytes, ULONG flags) { return calloc(1, bytes); }
/* Preserve the native call boundary for the window thunk's trace path. */
static void (*volatile FreeVec)(void *) = free;
static void bug(const char *format, ...) { abort(); }
#define m68k_log(...) abort()
#define CloseWindow(w) abort()
/* No program-owned ports or public screen copies in this fixture. */
#define m68k_port_twin(c, addr, own) ((void)(own), abort(), (struct MsgPort *)NULL)
#define m68k_port_twin_pin(c, port) ((void)(port))
#define shadow_create_by_name(c, name, ptr) 0
static struct Gadget *gadgets_from_m68k(struct M68KEmuContext *c, ULONG addr, LONG limit) { return NULL; }
static struct Image *image_from_m68k(struct M68KEmuContext *c, ULONG addr, int depth) { return NULL; }
static IPTR M68KEmu_GuestValue(struct M68KEmuContext *c, ULONG v, IPTR translated) { return translated; }
static void classic_grow(struct M68KEmuContext *c, struct TagItem *tags) {}
static void grow_note(struct M68KEmuContext *c, struct Window *w) {}
static struct Task *FindTask(const char *name) { return &task; }
static struct Screen *LockPubScreen(const char *name) { return NULL; }
static void UnlockPubScreen(const char *name, struct Screen *s) {}
static ULONG GetVPModeID(struct ViewPort *vp) { return INVALID_ID; }
static ULONG GetBitMapAttr(struct BitMap *bm, ULONG attr) { return 8; }
static BOOL CloseScreen(struct Screen *s) { return TRUE; }
static void m68k_screen_extras(struct M68KEmuContext *c, ULONG addr, struct Screen *s) {}
static void rp_state_out(struct M68KEmuContext *c, ULONG mrp, struct RastPort *rp, BOOL font) {}
static void note_screen_in_bases(struct M68KEmuContext *c, ULONG addr, BOOL opened) {}
/* screens on the program's own BitMap are not under test here */
static BOOL screen_bitmap_in(const struct M68KEmuContext *c, ULONG ms, struct Screen *s,
                             ULONG mbm, WORD req_w, WORD req_h) { return FALSE; }
/* the font a program asks for is not under test here */
static BOOL textattr_in(const struct M68KEmuContext *c, ULONG m68k_ta, struct TextAttr *ta) { return FALSE; }
static struct TextFont *OpenFont(struct TextAttr *ta) { return NULL; }
static struct TextFont *OpenDiskFont(struct TextAttr *ta) { return NULL; }
static void CloseFont(struct TextFont *tf) {}
/* The fixture has no default public screen. */
struct screen_req;
static ULONG screen_mode_pick(const struct screen_req *r, ULONG mode, ULONG depth,
                              WORD width, WORD height, WORD *w, WORD *h)
{
    return INVALID_ID;
}

static ULONG M68KEmu_HeapAlloc(struct M68KEmuContext *c, ULONG size, ULONG flags)
{
    ULONG addr = heap_next;
    ULONG aligned = (size + 3) & ~3UL;
    if (!m68k_in_mem(c, addr, aligned))
        return 0;
    if (flags & MEMF_CLEAR)
        memset(c->mem + addr, 0, size);
    heap_next += aligned;
    return addr;
}

static void M68KEmu_HeapFree(struct M68KEmuContext *c, ULONG addr, ULONG size)
{
    memset(c->mem + addr, 0xdd, size);
}

static struct TagItem *next_native_tag(struct TagItem **state)
{
    while (*state)
    {
        struct TagItem *item = (*state)++;
        switch (item->ti_Tag)
        {
        case TAG_DONE: *state = NULL; break;
        case TAG_MORE: *state = (struct TagItem *)item->ti_Data; break;
        case TAG_SKIP: *state += item->ti_Data; break;
        case TAG_IGNORE: break;
        default: return item;
        }
    }
    return NULL;
}

static struct TagItem *FindTagItem(Tag tag, struct TagItem *tags)
{
    struct TagItem *item;
    while ((item = next_native_tag(&tags)))
        if (item->ti_Tag == tag)
            return item;
    return NULL;
}

static void record_tags(struct TagItem *tags, Tag backfill, Tag title, Tag next)
{
    struct TagItem *item;
    seen.opens++;
    while ((item = next_native_tag(&tags)))
    {
        if (item->ti_Tag == backfill)
        {
            if (seen.backfill_count < sizeof(seen.backfill) / sizeof(seen.backfill[0]))
                seen.backfill[seen.backfill_count] = item->ti_Data;
            seen.backfill_count++;
        }
        if (item->ti_Tag == title) seen.title = item->ti_Data;
        if (item->ti_Tag == next) seen.next = item->ti_Data;
        if (item->ti_Tag == WA_SuperBitMap) seen.super_bitmap = TRUE;
    }
}

/* This fixture has no device requests bound to the input port. */
static BOOL m68k_devices_detach_port(const struct M68KEmuContext *c, const struct MsgPort *port)
{
    return port == &input_port;
}

/* Ordinary Intuition-owned port. Nonzero changes keep the existing port. */
static BOOL ModifyIDCMP(struct Window *w, ULONG flags)
{
    if (!w->IDCMPFlags && flags && !w->UserPort)
        w->UserPort = &input_port;
    if (!flags)
        w->UserPort = NULL;
    w->IDCMPFlags = flags;
    return TRUE;
}

static struct Window *OpenWindowTagList(struct NewWindow *nw, struct TagItem *tags)
{
    struct TagItem *mask = FindTagItem(WA_IDCMP, tags);
    record_tags(tags, WA_BackFill, WA_Title, WA_ScreenTitle);
    window = (struct Window){ .WScreen = &screen, .MinWidth = 320, .XOffset = -3,
                              .MoreFlags = 0x12345678 };
    ModifyIDCMP(&window, (mask) ? mask->ti_Data : 0);
    return &window;
}

static struct Screen *OpenScreenTagList(struct NewScreen *ns, struct TagItem *tags)
{
    record_tags(tags, SA_BackFill, SA_Title, SA_PubTask);
    return &screen;
}

/* Model the native varargs wrapper with typed tag/data pairs on the host. */
static struct Screen *open_screen_tags(struct NewScreen *ns, const IPTR *pairs)
{
    struct TagItem tags[16];
    for (unsigned i = 0; i < sizeof(tags) / sizeof(tags[0]); i++)
    {
        tags[i] = (struct TagItem){ (Tag)pairs[2 * i], pairs[2 * i + 1] };
        if (tags[i].ti_Tag == TAG_DONE || tags[i].ti_Tag == TAG_MORE)
            return OpenScreenTagList(ns, tags);
    }
    abort();
}
#define OpenScreenTags(ns, ...) open_screen_tags((ns), (const IPTR[]){__VA_ARGS__})

static void SetRast(struct RastPort *rp, ULONG pen)
{
    seen.clears++;
    seen.cleared_port = rp;
    seen.clear_pen = pen;
}

static BOOL idcmp_release_window(const struct M68KEmuContext *c, ULONG mw, const struct Window *w,
                                 const struct MsgPort *port, BOOL closing)
{
    (void)mw; (void)w; (void)closing;
    return !port || m68k_devices_detach_port(c, port);
}

#include "backfill_thunks.inc"

struct Scenario {
    const char *label;
    unsigned input_count, expected_count;
    ULONG guest_value[2];
};
static const struct Scenario cases[] = {
    { "default sentinel", 1, 1, { 0, 0 } },
    { "no-backfill sentinel", 1, 1, { 1, 0 } },
    { "guest hook", 1, 1, { GUEST_HOOK, 0 } },
    { "tag absent", 0, 0, { 0, 0 } },
    { "no-backfill last", 2, 2, { 0, 1 } },
    { "default last", 2, 2, { 1, 0 } },
    { "guest hook last", 2, 2, { 1, GUEST_HOOK } },
    { "no-backfill after guest hook", 2, 2, { GUEST_HOOK, 1 } },
};

static unsigned checks, failures;

static void check(BOOL good, const char *call, const char *scenario, const char *what)
{
    checks++;
    if (!good)
    {
        failures++;
        fprintf(stderr, "%s (%s): %s\n", call, scenario, what);
    }
}

static void put_tag(ULONG *addr, Tag tag, ULONG value)
{
    m68k_write32(&ctx, *addr, tag);
    m68k_write32(&ctx, *addr + 4, value);
    *addr += 8;
}

static void fixture_tags(const struct Scenario *s, BOOL for_screen)
{
    ULONG addr = GUEST_TAGS;
    put_tag(&addr, for_screen ? SA_Title : WA_Title, GUEST_TITLE);
    for (unsigned i = 0; i < s->input_count; i++)
        put_tag(&addr, for_screen ? SA_BackFill : WA_BackFill, s->guest_value[i]);
    put_tag(&addr, for_screen ? SA_PubTask : WA_ScreenTitle, GUEST_SUBTITLE);
    if (!for_screen)
        put_tag(&addr, WA_SuperBitMap, GUEST_HOOK);
    put_tag(&addr, TAG_DONE, 0);
}

static void check_backfill(const char *call, const struct Scenario *s)
{
    BOOL match = seen.backfill_count == s->expected_count;
    for (unsigned i = 0; match && i < s->expected_count; i++)
    {
        /* A guest hook reaches native as the default backfill. */
        IPTR expected = (IPTR)(s->guest_value[i] == 1 ? LAYERS_NOBACKFILL : LAYERS_BACKFILL);
        match = seen.backfill[i] == expected;
    }
    check(match, call, s->label, "exact native backfill tag count and values");
}

/* The bridge clears every new screen once, whatever its backfill. */
static void check_clear(const char *call, const char *scenario)
{
    check(seen.clears == 1 && seen.cleared_port == &screen.RastPort && seen.clear_pen == 0,
          call, scenario, "bridge clear count, destination and pen");
}

static void reset_fixture(void)
{
    memset(&seen, 0, sizeof(seen));
    heap_next = HEAP_START;
    ctx.num_shadows = 0;
}

static ULONG open_window(ULONG nw)
{
    reset_fixture();
    regs_a[0] = nw;
    regs_a[1] = GUEST_TAGS;
    return CALL_OpenWindowTagList(&ctx, NULL);
}

static void test_window(const struct Scenario *s, ULONG nw)
{
    const char *call = nw ? "OpenWindowTagList with NewWindow" : "OpenWindowTagList";
    fixture_tags(s, FALSE);
    ULONG result = open_window(nw);
    check(result && seen.opens == 1, call, s->label, "native window opened once");
    check(ctx.num_shadows && ctx.shadow_map[0].program_window, call, s->label, "direct open marks the window");
    check_backfill(call, s);
    check(seen.title == (IPTR)(memory + GUEST_TITLE), call, s->label, "title before backfill converted");
    check(seen.next == (IPTR)(memory + GUEST_SUBTITLE), call, s->label, "screen title after backfill converted");
    check(!seen.super_bitmap, call, s->label, "guest super bitmap omitted");
}

static void test_window_marker(void)
{
    const char *call = "OpenWindow";
    reset_fixture();
    shadow_register(&ctx, GUEST_TAGS, &screen, M68K_SHADOW_SCREEN);
    regs_a[0] = GUEST_NEW;
    m68k_write32(&ctx, GUEST_NEW + M68K_NW_IDCMPFLAGS, 0);
    ULONG mw = CALL_OpenWindow(&ctx, NULL);
    check(mw && seen.opens == 1 && ctx.num_shadows == 2 && !ctx.shadow_map[0].program_window &&
          ctx.shadow_map[1].m68k_addr == mw && ctx.shadow_map[1].program_window,
          call, "plain open", "only the direct window is marked");
    shadow_remove(&ctx, GUEST_TAGS);
    check(ctx.num_shadows == 1 && ctx.shadow_map[0].m68k_addr == mw &&
          ctx.shadow_map[0].program_window, call, "move", "mark follows the window");

    /* Removing the last slot leaves its bytes in place. Reuse both
       the program address and the native Window for a class open. */
    shadow_remove(&ctx, mw);
    heap_next = mw;
    ULONG other = m68k_window_shadow(&ctx, &window);
    check(other == mw && ctx.num_shadows == 1 && !ctx.shadow_map[0].program_window,
          call, "reuse", "a native open does not inherit the mark");
}

static ULONG open_idcmp(ULONG mask, UBYTE fill)
{
    ULONG addr = GUEST_TAGS;
    put_tag(&addr, WA_IDCMP, mask);
    put_tag(&addr, TAG_DONE, 0);
    memset(memory + HEAP_START, fill, M68K_SIZEOF_WINDOW_SHADOW);
    return open_window(0);
}

static BOOL change_mask(ULONG mw, ULONG mask)
{
    regs_a[0] = mw;
    regs_d[0] = mask;
    return CALL_ModifyIDCMP(&ctx, NULL) && window.IDCMPFlags == mask &&
           m68k_read32(&ctx, mw + M68K_WIN_IDCMPFLAGS) == mask;
}

static BOOL port_matches(ULONG mw, ULONG mp, const struct MsgPort *port, UBYTE bit)
{
    return port && window.UserPort == port && port->mp_SigBit == bit &&
           m68k_in_mem(&ctx, mp, M68K_SIZEOF_MSGPORT) && shadow_lookup(&ctx, mp) == port &&
           m68k_read32(&ctx, mw + M68K_WIN_USERPORT) == mp && memory[mp + MsgPort_mp_SigBit] == bit;
}

static void test_idcmp_restore(void)
{
    const ULONG narrow = IDCMP_MOUSEMOVE | IDCMP_INACTIVEWINDOW;
    const ULONG mask = narrow | IDCMP_MENUPICK | IDCMP_RAWKEY;
    ULONG mw = open_idcmp(mask, 0);
    ULONG saved = m68k_read32(&ctx, mw + M68K_WIN_IDCMPFLAGS);
    ULONG mp = m68k_read32(&ctx, mw + M68K_WIN_USERPORT);
    struct MsgPort *port = window.UserPort;
    UBYTE bit = (port) ? port->mp_SigBit : 0;

    check(mw && saved == mask && saved == window.IDCMPFlags,
          "OpenWindowTagList", "input enabled", "initial IDCMPFlags");
    BOOL kept = port_matches(mw, mp, port, bit) && change_mask(mw, narrow) &&
                port_matches(mw, mp, port, bit);
    BOOL restored = change_mask(mw, saved);
    check(kept && restored && window.IDCMPFlags == mask && port_matches(mw, mp, port, bit),
          "ModifyIDCMP", "save, narrow, restore", "original mask, port and signal bit");
}

static void test_idcmp_zero(void)
{
    ULONG mw = open_idcmp(0, 0xa5);
    BOOL disabled = mw && !window.IDCMPFlags && !window.UserPort &&
                    !m68k_read32(&ctx, mw + M68K_WIN_IDCMPFLAGS) &&
                    !m68k_read32(&ctx, mw + M68K_WIN_USERPORT);
    ULONG initial = m68k_read32(&ctx, mw + Window_UserData);
    check(m68k_read16(&ctx, mw + Window_MinWidth) == window.MinWidth &&
          memory[mw + Window_XOffset] == (UBYTE)window.XOffset &&
          m68k_read32(&ctx, mw + Window_MoreFlags) == window.MoreFlags,
          "OpenWindowTagList", "reused memory", "native limit, pointer offset and MoreFlags");
    m68k_write32(&ctx, mw + Window_UserData, GUEST_TITLE);
    BOOL enabled = change_mask(mw, IDCMP_RAWKEY);
    ULONG mp = m68k_read32(&ctx, mw + M68K_WIN_USERPORT);
    BOOL attached = port_matches(mw, mp, &input_port, input_port.mp_SigBit);
    BOOL removed = change_mask(mw, 0);
    check(disabled && enabled && attached && removed && !window.UserPort &&
          !shadow_lookup(&ctx, mp) && !m68k_read32(&ctx, mw + M68K_WIN_USERPORT),
          "ModifyIDCMP", "open with zero", "input port created on enable and removed on disable");
    check(!initial && m68k_read32(&ctx, mw + Window_UserData) == GUEST_TITLE,
          "ModifyIDCMP", "reused memory", "UserData starts clear and keeps the program's value");
}

static void test_screen(const struct Scenario *s)
{
    const char *call = "OpenScreenTagList";
    reset_fixture();
    fixture_tags(s, TRUE);
    regs_a[0] = 0;
    regs_a[1] = GUEST_TAGS;
    IPTR result = CALL_OpenScreenTagList(&ctx, NULL);
    check(result && seen.opens == 1, call, s->label, "native screen opened once");
    check_backfill(call, s);
    check(seen.title == (IPTR)(memory + GUEST_TITLE), call, s->label, "title before backfill converted");
    check(seen.next == (IPTR)&task, call, s->label, "public task after backfill converted");
    check_clear(call, s->label);
}

static void test_plain_screen(void)
{
    const char *call = "OpenScreen";
    const char *scenario = "no tag list";
    reset_fixture();
    regs_a[0] = GUEST_NEW;
    regs_a[1] = 0;
    IPTR result = CALL_OpenScreen(&ctx, NULL);
    check(result && seen.opens == 1, call, scenario, "native screen opened once");
    check(seen.backfill_count == 0, call, scenario, "no native backfill tag");
    check_clear(call, scenario);
}

int main(void)
{
    memcpy(memory + GUEST_TITLE, "title", sizeof("title"));
    memcpy(memory + GUEST_SUBTITLE, "screen title", sizeof("screen title"));
    m68k_write32(&ctx, GUEST_HOOK + 8, 0x800); /* h_Entry in guest memory */
    for (unsigned i = 0; i < sizeof(cases) / sizeof(cases[0]); i++)
    {
        test_window(&cases[i], 0);
        test_window(&cases[i], GUEST_NEW);
        test_screen(&cases[i]);
    }
    test_plain_screen();
    test_window_marker();
    test_idcmp_restore();
    test_idcmp_zero();
    printf("%u checks, %u failures\n", checks, failures);
    return failures ? EXIT_FAILURE : EXIT_SUCCESS;
}
