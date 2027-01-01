/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    Host regression for GadTools/Intuition menu strip ownership and lifecycle:
    - FreeMenus() of a strip still attached to one or more windows calls
      ClearMenuStrip() on every attached window and clears ctx->menustrips[]
      before calling native FreeMenus(m), preventing dangling window strips
      and CloseWindow()/ClearMenuStrip()/SetMenuStrip() double-free crashes.
    - ctx->menustrips[] tracks strip ownership explicitly (owned=TRUE for
      menus_from_m68k() copies, owned=FALSE for GadTools-owned strips) so
      CloseWindow(), ClearMenuStrip(), and SetMenuStrip()/ResetMenuStrip()
      never infer ownership from ctx->gtmenus[].
    - Covers IBrowse/MUI 3.8 FreeMenus-before-CloseWindow, shared strips
      across two windows, SetMenuStrip twice, ResetMenuStrip, native
      SetMenuStrip failure, manual strip reuse across windows, and
      menustrips[] capacity limits.
*/
#define _POSIX_C_SOURCE 200809L
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef uint8_t  UBYTE;
typedef int8_t   BYTE;
typedef uint16_t UWORD;
typedef int16_t  WORD;
typedef uint32_t ULONG;
typedef int32_t  LONG;
typedef uintptr_t IPTR;
typedef int BOOL;
typedef void *APTR;
typedef const char *CONST_STRPTR;
typedef char *STRPTR;

#define TRUE  1
#define FALSE 0
#define MEMF_CLEAR (1UL << 16)
#define ITEMTEXT   0x0002u
#define MENUNULL   0xFFFFu

struct IntuiText {
    UBYTE FrontPen, BackPen, DrawMode;
    WORD LeftEdge, TopEdge;
    APTR ITextFont;
    CONST_STRPTR IText;
    struct IntuiText *NextText;
};

struct Image {
    WORD LeftEdge, TopEdge, Width, Height, Depth;
    APTR ImageData;
    UBYTE PlanePick, PlaneOnOff;
    struct Image *NextImage;
};

struct MenuItem {
    struct MenuItem *NextItem;
    WORD LeftEdge, TopEdge, Width, Height;
    UWORD Flags;
    LONG MutualExclude;
    APTR ItemFill;
    APTR SelectFill;
    BYTE Command;
    struct MenuItem *SubItem;
    UWORD NextSelect;
};

struct Menu {
    struct Menu *NextMenu;
    WORD LeftEdge, TopEdge, Width, Height;
    UWORD Flags;
    CONST_STRPTR MenuName;
    struct MenuItem *FirstItem;
};

struct Screen {
    int id;
};

struct DrawInfo {
    struct Image *dri_CheckMark;
};

struct Window {
    int id;
    WORD MouseX, MouseY;
    struct Screen *WScreen;
    struct Menu *MenuStrip;
    APTR UserPort;
    ULONG IDCMPFlags;
    struct Image *CheckMark;
    BOOL closed;
    unsigned clear_count;
    unsigned set_count;
};

struct IntuiMessage {
    struct { struct MsgPort *mn_ReplyPort; } ExecMessage;
    ULONG Class, Seconds, Micros;
    UWORD Code;
    WORD MouseX, MouseY;
    APTR IAddress;
    struct Window *IDCMPWindow;
};

struct M68KStructLayout {
    const char *name;
    UWORD shadow_type;
};

#include "constants.inc"

struct M68KEmuContext {
    UBYTE *mem;
    ULONG mem_size;
    ULONG heap_next;
    struct {
        ULONG m68k_addr;
        void *native_ptr;
        UWORD type;
    } shadow_map[64];
    UWORD num_shadows;
    BOOL trace_calls, trace_after_msg;
    ULONG num_gadmap;
    struct M68KMenuEntry menumap[M68KEMU_MAX_MENUITEMS];
    ULONG num_menumap;
    struct {
        APTR window;
        APTR strip;
        BOOL owned;
    } menustrips[M68KEMU_MAX_MENUSTRIPS];
    ULONG menustrip_windows[M68KEMU_MAX_MENUSTRIPS];
    struct { ULONG m68k; APTR native; } gtmenus[M68KEMU_MAX_GTMENUS];
    struct IntuiMessage *publishing;
};

struct FakeCpu {
    ULONG d[8];
    ULONG a[8];
};

#define THUNK_A(n) (((struct FakeCpu *)cpu)->a[n])
#define THUNK_D(n) (((struct FakeCpu *)cpu)->d[n])

static inline UWORD m68k_read16(struct M68KEmuContext *ctx, ULONG addr)
{
    if (addr >= ctx->mem_size || ctx->mem_size - addr < 2) return 0;
    return ((UWORD)ctx->mem[addr] << 8) | ctx->mem[addr + 1];
}

static inline ULONG m68k_read32(struct M68KEmuContext *ctx, ULONG addr)
{
    if (addr >= ctx->mem_size || ctx->mem_size - addr < 4) return 0;
    return ((ULONG)ctx->mem[addr] << 24) | ((ULONG)ctx->mem[addr + 1] << 16) |
           ((ULONG)ctx->mem[addr + 2] << 8) | ctx->mem[addr + 3];
}

static inline void m68k_write16(struct M68KEmuContext *ctx, ULONG addr, UWORD val)
{
    if (addr >= ctx->mem_size || ctx->mem_size - addr < 2) return;
    ctx->mem[addr] = (UBYTE)(val >> 8);
    ctx->mem[addr + 1] = (UBYTE)val;
}

static inline void m68k_write32(struct M68KEmuContext *ctx, ULONG addr, ULONG val)
{
    if (addr >= ctx->mem_size || ctx->mem_size - addr < 4) return;
    ctx->mem[addr] = (UBYTE)(val >> 24);
    ctx->mem[addr + 1] = (UBYTE)(val >> 16);
    ctx->mem[addr + 2] = (UBYTE)(val >> 8);
    ctx->mem[addr + 3] = (UBYTE)val;
}

static void *m68k_to_host(struct M68KEmuContext *ctx, ULONG a)
{
    return (a && a < ctx->mem_size) ? (ctx->mem + a) : NULL;
}

/* TLSF-like tracked allocator: separates AllocMem (manual menus) from
   GadTools pool allocations, catching wrong-owner FreeMem(), size mismatches,
   double-free, and freeing a GadTools strip while still attached to a Window. */
enum { ALLOC_MANUAL = 1, ALLOC_GADTOOLS = 2 };
#define MAX_ALLOCS 512
static struct {
    void *ptr;
    ULONG size;
    int owner;
    BOOL piece;
    BOOL live;
    unsigned frees;
} g_allocs[MAX_ALLOCS];
static int g_num_allocs;
static unsigned g_tlsf_faults;
static unsigned g_freed_while_attached;
static unsigned g_native_freemenus;
static unsigned g_heap_frees;
static unsigned g_item_frees;
static BOOL g_setmenustrip_fail;

#define MAX_WINS 40
static struct Window g_wins[MAX_WINS];
static int g_num_wins;

static void allocs_reset(void)
{
    for (int i = 0; i < g_num_allocs; i++)
        free(g_allocs[i].ptr);
    memset(g_allocs, 0, sizeof(g_allocs));
    g_num_allocs = 0;
    g_tlsf_faults = 0;
    g_freed_while_attached = 0;
    g_native_freemenus = 0;
    g_heap_frees = 0;
    g_item_frees = 0;
    g_setmenustrip_fail = FALSE;
    memset(g_wins, 0, sizeof(g_wins));
    g_num_wins = 0;
}

static void *tracked_alloc(ULONG size, int owner)
{
    void *p = calloc(1, size ? size : 1);
    int i = g_num_allocs++;
    g_allocs[i].ptr = p;
    g_allocs[i].size = size;
    g_allocs[i].owner = owner;
    g_allocs[i].live = TRUE;
    g_allocs[i].frees = 0;
    return p;
}

static int tracked_find(void *p)
{
    for (int i = 0; i < g_num_allocs; i++)
        if (g_allocs[i].ptr == p)
            return i;
    return -1;
}

static APTR AllocMem(ULONG size, ULONG flags)
{
    (void)flags;
    return tracked_alloc(size, ALLOC_MANUAL);
}

static void FreeMem(APTR p, ULONG size)
{
    int i;
    if (!p)
        return;
    i = tracked_find(p);
    if (i < 0 || !g_allocs[i].live || g_allocs[i].owner != ALLOC_MANUAL || g_allocs[i].size != size)
    {
        /* Exact model of TLSF ud2 on wrong-owner / already-freed / wrong-size FreeMem */
        g_tlsf_faults++;
        return;
    }
    g_allocs[i].live = FALSE;
    g_allocs[i].frees++;
}

static APTR m68k_gfx_own(struct M68KEmuContext *ctx, ULONG size)
{
    (void)ctx;
    return tracked_alloc(size, ALLOC_MANUAL);
}

static void m68k_gfx_disown(struct M68KEmuContext *ctx, APTR ptr)
{
    (void)ctx;
    FreeMem(ptr, sizeof(struct MenuFont));
}

static int live_manual_allocs(void)
{
    int n = 0;
    for (int i = 0; i < g_num_allocs; i++)
        if (g_allocs[i].owner == ALLOC_MANUAL && g_allocs[i].live)
            n++;
    return n;
}

static int live_gt_allocs(void)
{
    int n = 0;
    for (int i = 0; i < g_num_allocs; i++)
        if (g_allocs[i].owner == ALLOC_GADTOOLS && g_allocs[i].live)
            n++;
    return n;
}

static void translate_intuitext(struct M68KEmuContext *ctx, ULONG m, struct IntuiText *it, int max)
{
    (void)ctx; (void)m; (void)max;
    it->IText = "Item";
    it->NextText = NULL;
}

static void free_intuitext_chain(struct IntuiText *it)
{
    /* Only frees chained ->NextText nodes, not the head */
    (void)it;
}

static struct Image *image_from_m68k(struct M68KEmuContext *ctx, ULONG m, int max)
{
    (void)ctx; (void)m; (void)max;
    return (struct Image *)tracked_alloc(sizeof(struct Image), ALLOC_MANUAL);
}

static void image_free(struct Image *im)
{
    if (im)
        FreeMem(im, sizeof(struct Image));
}

static void *shadow_lookup(struct M68KEmuContext *ctx, ULONG addr)
{
    for (UWORD i = 0; i < ctx->num_shadows; i++)
        if (ctx->shadow_map[i].m68k_addr == addr)
            return ctx->shadow_map[i].native_ptr;
    return NULL;
}

static const struct M68KStructLayout g_win_layout = { "Window", M68K_SHADOW_WINDOW };
static const struct M68KStructLayout *shadow_find_layout(const char *name)
{
    static const struct M68KStructLayout port = { "MsgPort", 193 };
    if (!strcmp(name, port.name)) return &port;
    static const struct M68KStructLayout message = { .name = "IntuiMessage" };
    if (strcmp(name, message.name) == 0) return &message;
    return strcmp(name, "Window") == 0 ? &g_win_layout : NULL;
}

static void shadow_destroy(struct M68KEmuContext *ctx, const struct M68KStructLayout *l, ULONG addr)
{
    (void)l;
    for (UWORD i = 0; i < ctx->num_shadows; i++)
        if (ctx->shadow_map[i].m68k_addr == addr)
        {
            ctx->shadow_map[i] = ctx->shadow_map[--ctx->num_shadows];
            return;
        }
}

static void grow_forget(struct M68KEmuContext *ctx, struct Window *w) { (void)ctx; (void)w; }
/* the window's classic requesters are not under test */
static void requesters_close_window(struct M68KEmuContext *ctx, ULONG mw) { (void)ctx; (void)mw; }
static struct DrawInfo *GetScreenDrawInfo(struct Screen *s) { (void)s; return NULL; }
static void FreeScreenDrawInfo(struct Screen *s, struct DrawInfo *d) { (void)s; (void)d; }

static BOOL SetMenuStrip(struct Window *w, struct Menu *m)
{
    if (g_setmenustrip_fail)
        return FALSE;
    w->MenuStrip = m;
    w->set_count++;
    return TRUE;
}

static void ClearMenuStrip(struct Window *w)
{
    w->MenuStrip = NULL;
    w->clear_count++;
}

static BOOL busy_port;
static unsigned port_checks, close_warnings, idcmp_warnings;
static BOOL m68k_devices_detach_port(struct M68KEmuContext *ctx, const struct MsgPort *port)
{
    (void)ctx;
    if (port)
        port_checks++;
    return !busy_port;
}
static void m68k_log(struct M68KEmuContext *ctx, const char *format, ...)
{
    (void)ctx;
    if (strstr(format, "CloseWindow"))
        close_warnings++;
    if (strstr(format, "ModifyIDCMP"))
        idcmp_warnings++;
}

static void window_userport_in(struct M68KEmuContext *ctx, ULONG mw, struct Window *w)
{
    w->UserPort = shadow_lookup(ctx, m68k_read32(ctx, mw + M68K_WIN_USERPORT));
}
static void window_userport_sync(struct M68KEmuContext *ctx, ULONG mw, const struct Window *w)
{
    if (!w->UserPort)
        m68k_write32(ctx, mw + M68K_WIN_USERPORT, 0);
}
static BOOL ModifyIDCMP(struct Window *w, ULONG flags)
{
    w->IDCMPFlags = flags;
    if (!flags)
        w->UserPort = NULL;
    return TRUE;
}

static void CloseWindow(struct Window *w)
{
    if (w->MenuStrip != NULL)
        g_freed_while_attached++;
    w->closed = TRUE;
}

static void gt_free_items(struct MenuItem *it)
{
    while (it)
    {
        struct MenuItem *nx = it->NextItem;
        gt_free_items(it->SubItem);
        if (it->ItemFill)
        {
            int idx = tracked_find(it->ItemFill);
            if (idx < 0 || !g_allocs[idx].live || g_allocs[idx].owner != ALLOC_GADTOOLS)
                g_tlsf_faults++;
            else { g_allocs[idx].live = FALSE; g_allocs[idx].frees++; }
        }
        int idx = tracked_find(it);
        if (idx < 0 || !g_allocs[idx].live || g_allocs[idx].owner != ALLOC_GADTOOLS)
            g_tlsf_faults++;
        else { g_allocs[idx].live = FALSE; g_allocs[idx].frees++; }
        it = nx;
    }
}

/* Native GadTools FreeMenus(): checks that NO open window still has m attached,
   then marks all GadTools blocks as freed (leaving memory intact for TLSF checks
   so any subsequent wrong FreeMem() triggers g_tlsf_faults deterministically). */
static void FreeMenus(struct Menu *m)
{
    g_native_freemenus++;
    for (int i = 0; i < g_num_wins; i++)
        if (!g_wins[i].closed && g_wins[i].MenuStrip == m)
            g_freed_while_attached++;
    /* Native CreateMenusA uses one allocation per call, regardless of later links. */
    int block = tracked_find(m);
    if (block >= 0 && g_allocs[block].piece)
    {
        if (!g_allocs[block].live) g_tlsf_faults++;
        g_allocs[block].live = FALSE;
        g_allocs[block].frees++;
        return;
    }
    while (m)
    {
        struct Menu *nx = m->NextMenu;
        gt_free_items(m->FirstItem);
        int idx = tracked_find(m);
        if (idx < 0 || !g_allocs[idx].live || g_allocs[idx].owner != ALLOC_GADTOOLS)
            g_tlsf_faults++;
        else { g_allocs[idx].live = FALSE; g_allocs[idx].frees++; }
        m = nx;
    }
}

static void M68KEmu_HeapFree(struct M68KEmuContext *ctx, ULONG a, ULONG s)
{
    (void)ctx; (void)a; (void)s;
    if (s == MenuItem_Size + sizeof(ULONG)) g_item_frees++;
    g_heap_frees++;
}

static ULONG M68KEmu_HeapAlloc(struct M68KEmuContext *ctx, ULONG size, ULONG flags)
{
    ULONG addr = ctx->heap_next;
    (void)flags;
    if (size > ctx->mem_size - addr) return 0;
    ctx->heap_next += size;
    return addr;
}

static APTR AllocVec(ULONG size, ULONG flags)
{
    (void)flags;
    return calloc(1, size);
}

static void FreeVec(APTR ptr) { free(ptr); }

static APTR m68k_to_host_or_shadow(struct M68KEmuContext *ctx, ULONG addr)
{
    APTR shadow = shadow_lookup(ctx, addr);
    return (shadow) ? shadow : m68k_to_host(ctx, addr);
}

/* The fixture supplies flat lists of pointer tags. */
static struct TagItem *m68k_to_native_taglist(struct M68KEmuContext *ctx, ULONG addr)
{
    if (!addr) return NULL;
    ULONG n = 0;
    while (m68k_read32(ctx, addr + n * TagItem_Size) != TAG_DONE) n++;
    struct TagItem *tags = AllocVec((n + 1) * sizeof(*tags), MEMF_CLEAR);
    if (!tags) return NULL;
    for (ULONG i = 0; i < n; i++, addr += TagItem_Size)
    {
        tags[i].ti_Tag = m68k_read32(ctx, addr);
        tags[i].ti_Data = (IPTR)m68k_to_host(ctx, m68k_read32(ctx, addr + TagItem_ti_Data));
    }
    tags[n].ti_Tag = TAG_DONE;
    return tags;
}

static struct TagItem *FindTagItem(Tag tag, struct TagItem *tags)
{
    for (; tags && tags->ti_Tag != TAG_DONE; tags++)
        if (tags->ti_Tag == tag) return tags;
    return NULL;
}

/* Single entries have the same return convention as native CreateMenusA. */
static struct Menu *CreateMenusA(struct NewMenu *nm, struct TagItem *tags)
{
    APTR block;
    (void)tags;
    if (nm->nm_Type == NM_END) return NULL;
    BOOL with_item = nm[1].nm_Type != NM_END;
    if (with_item && (nm->nm_Type != NM_TITLE || nm[1].nm_Type != NM_ITEM ||
                      nm[2].nm_Type != NM_END))
        return NULL;
    if (nm->nm_Type == NM_TITLE)
    {
        ULONG size = sizeof(struct Menu) + (with_item ? sizeof(struct MenuItem) : 0);
        struct Menu *m = tracked_alloc(size, ALLOC_GADTOOLS);
        m->MenuName = nm->nm_Label;
        m->Flags = MENUENABLED;
        if (with_item)
        {
            m->FirstItem = (struct MenuItem *)(m + 1);
            m->FirstItem->Flags = ITEMTEXT | ITEMENABLED;
        }
        block = m;
    }
    else
    {
        BOOL image = nm->nm_Type == IM_ITEM || nm->nm_Type == IM_SUB;
        if (!image && nm->nm_Type != NM_ITEM && nm->nm_Type != NM_SUB) return NULL;
        struct MenuItem *it = tracked_alloc(sizeof(*it) + sizeof(struct IntuiText),
                                            ALLOC_GADTOOLS);
        it->Flags = (image) ? ITEMENABLED : ITEMTEXT | ITEMENABLED;
        it->ItemFill = (image) ? (APTR)nm->nm_Label : (APTR)(it + 1);
        block = it;
    }
    g_allocs[tracked_find(block)].piece = TRUE;
    return block;
}

static struct Menu *g_layout_menu;
static int g_font_block;
static struct MenuItem *g_stop_layout;
static unsigned g_item_layouts;

static BOOL LayoutMenuItemsA(struct MenuItem *it, APTR vi, struct TagItem *tags)
{
    struct TagItem *font = FindTagItem(GTMN_TextAttr, tags);
    struct TagItem *menu = FindTagItem(GTMN_Menu, tags);
    WORD y = 0;
    if (!it || !vi) return FALSE;
    g_item_layouts++;
    g_font_block = (font) ? tracked_find((APTR)font->ti_Data) : -1;
    g_layout_menu = (menu) ? (struct Menu *)menu->ti_Data : NULL;
    for (; it; it = it->NextItem)
    {
        if (it == g_stop_layout || !(it->Flags & ITEMTEXT)) return FALSE;
        struct IntuiText *text = it->ItemFill;
        if (text) text->ITextFont = (font) ? (APTR)font->ti_Data : NULL;
        it->TopEdge = y;
        it->Height = 12;
        it->Width = 71;
        y += it->Height;
        if (it->SubItem && !LayoutMenuItemsA(it->SubItem, vi, tags)) return FALSE;
    }
    return TRUE;
}

static BOOL LayoutMenusA(struct Menu *m, APTR vi, struct TagItem *tags)
{
    WORD x = 0;
    if (!m || !vi) return FALSE;
    for (; m; m = m->NextMenu)
    {
        if (!m->MenuName) return FALSE;
        if (m->FirstItem && !LayoutMenuItemsA(m->FirstItem, vi, tags)) return FALSE;
        m->LeftEdge = x;
        m->Width = 40;
        x += m->Width;
    }
    return TRUE;
}

/* The shadow engine copies Code. The real message thunk drives menu writeback. */
static ULONG shadow_create(struct M68KEmuContext *ctx, const struct M68KStructLayout *layout,
                           APTR native)
{
    struct IntuiMessage *msg = native;
    ULONG addr = M68KEmu_HeapAlloc(ctx, IntuiMessage_Size, 0);
    if (!addr || !layout) return 0;
    m68k_write16(ctx, addr + IntuiMessage_Code, msg->Code);
    return addr;
}

static ULONG imsg_reply_port(struct M68KEmuContext *ctx, struct MsgPort *port)
{
    (void)ctx; (void)port;
    return 0;
}

static void requester_end_on_gadgetup(struct M68KEmuContext *ctx, struct IntuiMessage *msg)
{
    (void)ctx; (void)msg;
}

static ULONG gadget_m68k(struct M68KEmuContext *ctx, APTR gadget)
{
    (void)ctx; (void)gadget;
    return 0;
}

static void gadget_strinfo_sync(struct M68KEmuContext *ctx) { (void)ctx; }
static void gadgets_sync_back(struct M68KEmuContext *ctx) { (void)ctx; }
static void bug(const char *format, ...) { (void)format; }

static BOOL idcmp_release_window(struct M68KEmuContext *ctx, ULONG mw, struct Window *w, const struct MsgPort *port, BOOL closing)
{
    ULONG mp = m68k_read32(ctx, mw + M68K_WIN_USERPORT);
    if (!mp) w->UserPort = NULL;
    if (mp && port && !m68k_devices_detach_port(ctx, port)) return FALSE;
    if (closing && mp && port) shadow_destroy(ctx, shadow_find_layout("MsgPort"), mp);
    return TRUE;
}

/* No device requests in the menu fixture. */
static BOOL m68k_console_close_window(const struct M68KEmuContext *ctx, const void *window)
{
    (void)ctx;
    (void)window;
    return TRUE;
}
#include "production.inc"

static int g_checks = 0;
static int g_fails = 0;

#define CHECK(cond, msg) do { \
    g_checks++; \
    if (!(cond)) { \
        fprintf(stderr, "FAIL line %d: %s\n", __LINE__, (msg)); \
        g_fails++; \
    } \
} while (0)

static UBYTE g_arena[65536];
static struct Screen g_screen = { 1 };

static void init_ctx(struct M68KEmuContext *ctx)
{
    memset(ctx, 0, sizeof(*ctx));
    memset(g_arena, 0, sizeof(g_arena));
    ctx->mem = g_arena;
    ctx->mem_size = sizeof(g_arena);
    ctx->heap_next = 0x1000;
}

static ULONG make_window(struct M68KEmuContext *ctx, struct Window **out_win)
{
    int idx = g_num_wins++;
    struct Window *w = &g_wins[idx];
    ULONG mw = ctx->heap_next;
    ctx->heap_next += 0x100;
    memset(w, 0, sizeof(*w));
    w->id = idx + 1;
    w->WScreen = &g_screen;
    ctx->shadow_map[ctx->num_shadows].m68k_addr = mw;
    ctx->shadow_map[ctx->num_shadows].native_ptr = w;
    ctx->shadow_map[ctx->num_shadows].type = g_win_layout.shadow_type;
    ctx->num_shadows++;
    if (out_win)
        *out_win = w;
    return mw;
}

/* Build a GadTools-owned native Menu strip (with ItemFill IntuiText) and
   register its guest mirror in ctx->gtmenus[] and ctx->menumap[], exactly
   like thunk_gadtools_CreateMenusA_t does. */
static ULONG make_gt_strip(struct M68KEmuContext *ctx, struct Menu **out_native)
{
    struct Menu *m = (struct Menu *)tracked_alloc(sizeof(struct Menu), ALLOC_GADTOOLS);
    struct MenuItem *it = (struct MenuItem *)tracked_alloc(sizeof(struct MenuItem), ALLOC_GADTOOLS);
    struct IntuiText *txt = (struct IntuiText *)tracked_alloc(sizeof(struct IntuiText), ALLOC_GADTOOLS);
    ULONG mm = ctx->heap_next;
    ULONG mi = mm + 0x40;
    ctx->heap_next += 0x100;

    txt->IText = "About";
    it->Flags = ITEMTEXT;
    it->ItemFill = txt;
    m->MenuName = "Project";
    m->FirstItem = it;

    menumap_add(ctx, mm, m, 1);
    menumap_add(ctx, mi, it, 0);
    ctx->menumap[ctx->num_menumap - 2].owner = mm;
    ctx->menumap[ctx->num_menumap - 1].owner = mm;
    m68k_write32(ctx, mm + M68K_MENU_FIRST, mi);
    for (int i = 0; i < M68KEMU_MAX_GTMENUS; i++)
        if (!ctx->gtmenus[i].m68k)
        {
            ctx->gtmenus[i].m68k = mm;
            ctx->gtmenus[i].native = m;
            break;
        }
    if (out_native)
        *out_native = m;
    return mm;
}

/* Build a manual 68k struct Menu + MenuItem + IntuiText in guest memory. */
static ULONG make_manual_strip(struct M68KEmuContext *ctx)
{
    ULONG mm = ctx->heap_next;
    ULONG mi = mm + 0x40;
    ULONG mt = mm + 0x80;
    ULONG mn = mm + 0xC0;
    ctx->heap_next += 0x100;

    memcpy(ctx->mem + mn, "File", 5);
    m68k_write32(ctx, mm + M68K_MENU_NAME, mn);
    m68k_write32(ctx, mm + M68K_MENU_FIRST, mi);
    m68k_write16(ctx, mi + M68K_MI_FLAGS, ITEMTEXT);
    m68k_write32(ctx, mi + M68K_MI_ITEMFILL, mt);
    return mm;
}

static IPTR call_set_menu(struct M68KEmuContext *ctx, ULONG mw, ULONG mm)
{
    struct FakeCpu cpu;
    memset(&cpu, 0, sizeof(cpu));
    cpu.a[0] = mw;
    cpu.a[1] = mm;
    return thunk_intuition_SetMenuStrip_t(ctx, &cpu);
}

static void call_clear_menu(struct M68KEmuContext *ctx, ULONG mw)
{
    struct FakeCpu cpu;
    memset(&cpu, 0, sizeof(cpu));
    cpu.a[0] = mw;
    thunk_intuition_ClearMenuStrip_t(ctx, &cpu);
}

static void call_close_window(struct M68KEmuContext *ctx, ULONG mw)
{
    struct FakeCpu cpu;
    memset(&cpu, 0, sizeof(cpu));
    cpu.a[0] = mw;
    thunk_intuition_CloseWindow(ctx, &cpu);
}

static void call_free_menus(struct M68KEmuContext *ctx, ULONG mm)
{
    struct FakeCpu cpu;
    memset(&cpu, 0, sizeof(cpu));
    cpu.a[0] = mm;
    thunk_gadtools_FreeMenus_t(ctx, &cpu);
}

/* 1. Exact IBrowse / MUI 3.8 close crash:
      CreateMenusA -> SetMenuStrip(w, gt) -> FreeMenus(gt) -> CloseWindow(w). */
static void test_ibrowse_freemenus_before_closewindow(void)
{
    struct M68KEmuContext ctx;
    struct Window *w;
    struct Menu *nm;
    ULONG mw, mm;

    allocs_reset();
    init_ctx(&ctx);
    mw = make_window(&ctx, &w);
    mm = make_gt_strip(&ctx, &nm);

    CHECK(call_set_menu(&ctx, mw, mm) == TRUE && w->MenuStrip == nm,
          "SetMenuStrip attaches GadTools strip");
    CHECK(m68k_read32(&ctx, mw + Window_MenuStrip) == mm, "Window copy holds the GadTools strip");
    CHECK(!call_set_menu(&ctx, mw, 0) && w->MenuStrip == nm &&
          m68k_read32(&ctx, mw + Window_MenuStrip) == mm, "null menu leaves both strips alone");
    ULONG mp = ctx.heap_next;
    ctx.heap_next += 34;
    w->UserPort = ctx.mem + mp;
    m68k_write32(&ctx, mw + M68K_WIN_USERPORT, mp);
    ctx.shadow_map[ctx.num_shadows].m68k_addr = mp;
    ctx.shadow_map[ctx.num_shadows].native_ptr = w->UserPort;
    ctx.shadow_map[ctx.num_shadows++].type = 4;
    busy_port = TRUE;
    struct FakeCpu cpu = { .a = { mw } };
    CHECK(!thunk_intuition_ModifyIDCMP_p(&ctx, &cpu) && w->UserPort && port_checks == 1 &&
          idcmp_warnings == 1, "disabling events logs once and keeps a busy reply port");
    call_close_window(&ctx, mw);
    CHECK(!w->closed && w->MenuStrip == nm && port_checks == 2 && close_warnings == 1 &&
          shadow_lookup(&ctx, mp) == w->UserPort, "busy UserPort preserves window and menu");
    busy_port = FALSE;
    call_free_menus(&ctx, mm);
    CHECK(g_freed_while_attached == 0,
          "FreeMenus detaches attached window via ClearMenuStrip before native FreeMenus");
    CHECK(w->MenuStrip == NULL && w->clear_count == 1,
          "window MenuStrip cleared once by FreeMenus");
    call_close_window(&ctx, mw);
    CHECK(port_checks == 3 && !shadow_lookup(&ctx, mp), "close retires the UserPort shadow");
    CHECK(w->closed && g_tlsf_faults == 0 && g_freed_while_attached == 0,
          "CloseWindow after FreeMenus causes zero TLSF faults and closes cleanly");
    CHECK(live_manual_allocs() == 0 && live_gt_allocs() == 0,
          "all native allocations released cleanly");
}

/* 2. FreeMenus(gt) while attached, followed by ClearMenuStrip(w) or SetMenuStrip(w, gt2). */
static void test_freemenus_then_clear_or_set(void)
{
    struct M68KEmuContext ctx;
    struct Window *w;
    struct Menu *nm1, *nm2;
    ULONG mw, mm1, mm2;

    allocs_reset();
    init_ctx(&ctx);
    mw = make_window(&ctx, &w);
    mm1 = make_gt_strip(&ctx, &nm1);
    mm2 = make_gt_strip(&ctx, &nm2);

    CHECK(call_set_menu(&ctx, mw, mm1) == TRUE, "attach mm1");
    call_free_menus(&ctx, mm1);
    call_clear_menu(&ctx, mw);
    CHECK(g_tlsf_faults == 0 && g_freed_while_attached == 0,
          "ClearMenuStrip after FreeMenus causes zero TLSF faults");

    CHECK(call_set_menu(&ctx, mw, mm2) == TRUE && w->MenuStrip == nm2,
          "attach mm2 after mm1 freed");
    call_free_menus(&ctx, mm2);
    CHECK(w->MenuStrip == NULL && g_freed_while_attached == 0,
          "FreeMenus detaches mm2 before native FreeMenus");
    call_close_window(&ctx, mw);
    CHECK(g_tlsf_faults == 0 && live_gt_allocs() == 0,
          "zero faults after FreeMenus + SetMenuStrip + FreeMenus + CloseWindow");
}

/* 3. GadTools strip shared by TWO windows. */
static void test_shared_gt_strip_two_windows(void)
{
    struct M68KEmuContext ctx;
    struct Window *w1, *w2;
    struct Menu *nm;
    ULONG mw1, mw2, mm;

    /* 3a: FreeMenus(gt) while attached to BOTH w1 and w2 */
    allocs_reset();
    init_ctx(&ctx);
    mw1 = make_window(&ctx, &w1);
    mw2 = make_window(&ctx, &w2);
    mm = make_gt_strip(&ctx, &nm);

    CHECK(call_set_menu(&ctx, mw1, mm) == TRUE && w1->MenuStrip == nm, "attach shared gt to w1");
    CHECK(call_set_menu(&ctx, mw2, mm) == TRUE && w2->MenuStrip == nm, "attach shared gt to w2");
    /* Seed the copies so a missing SetMenuStrip write cannot hide a missing clear. */
    m68k_write32(&ctx, mw1 + Window_MenuStrip, mm);
    m68k_write32(&ctx, mw2 + Window_MenuStrip, mm);
    call_free_menus(&ctx, mm);
    CHECK(!m68k_read32(&ctx, mw1 + Window_MenuStrip) && !m68k_read32(&ctx, mw2 + Window_MenuStrip),
          "FreeMenus clears both Window copies");
    CHECK(g_freed_while_attached == 0 && w1->MenuStrip == NULL && w2->MenuStrip == NULL,
          "FreeMenus detaches BOTH windows sharing a GadTools strip before native FreeMenus");
    call_close_window(&ctx, mw1);
    call_close_window(&ctx, mw2);
    CHECK(g_tlsf_faults == 0 && live_gt_allocs() == 0,
          "closing both windows after FreeMenus causes zero TLSF faults");

    /* 3b: CloseWindow(w1) -> FreeMenus(gt) -> CloseWindow(w2) */
    allocs_reset();
    init_ctx(&ctx);
    mw1 = make_window(&ctx, &w1);
    mw2 = make_window(&ctx, &w2);
    mm = make_gt_strip(&ctx, &nm);

    CHECK(call_set_menu(&ctx, mw1, mm) == TRUE && call_set_menu(&ctx, mw2, mm) == TRUE,
          "attach shared gt to w1 and w2 (3b)");
    call_close_window(&ctx, mw1);
    CHECK(w1->closed && w2->MenuStrip == nm && live_gt_allocs() == 3 && g_tlsf_faults == 0,
          "CloseWindow(w1) detaches w1 without freeing GadTools strip still on w2");
    call_free_menus(&ctx, mm);
    CHECK(g_freed_while_attached == 0 && w2->MenuStrip == NULL && live_gt_allocs() == 0,
          "FreeMenus detaches remaining w2 before native FreeMenus");
    call_close_window(&ctx, mw2);
    CHECK(w2->closed && g_tlsf_faults == 0, "CloseWindow(w2) clean");
}

/* 4. SetMenuStrip twice, ResetMenuStrip cycle, manual <-> GadTools switches,
      normal CloseWindow-before-FreeMenus, shared manual strip, failure path. */
static void test_other_call_orders_and_manual_ownership(void)
{
    struct M68KEmuContext ctx;
    struct Window *w1, *w2;
    struct Menu *nm1, *nm2;
    ULONG mw1, mw2, gt1, gt2, raw1, raw2;

    allocs_reset();
    init_ctx(&ctx);
    mw1 = make_window(&ctx, &w1);
    mw2 = make_window(&ctx, &w2);
    gt1 = make_gt_strip(&ctx, &nm1);
    gt2 = make_gt_strip(&ctx, &nm2);
    raw1 = make_manual_strip(&ctx);
    raw2 = make_manual_strip(&ctx);

    /* SetMenuStrip twice with same GadTools strip, then swap to gt2 */
    CHECK(call_set_menu(&ctx, mw1, gt1) == TRUE, "SetMenuStrip(w1, gt1) #1");
    CHECK(call_set_menu(&ctx, mw1, gt1) == TRUE && w1->MenuStrip == nm1,
          "SetMenuStrip(w1, gt1) #2 keeps GadTools strip alive");
    CHECK(call_set_menu(&ctx, mw1, gt2) == TRUE && w1->MenuStrip == nm2,
          "SetMenuStrip(w1, gt2) replaces gt1 without freeing gt1");
    CHECK(g_tlsf_faults == 0 && live_gt_allocs() == 6,
          "both GadTools strips still live after double SetMenuStrip");

    /* ClearMenuStrip + ResetMenuStrip (same thunk) + FreeMenus + CloseWindow */
    m68k_write32(&ctx, mw1 + Window_MenuStrip, gt2);
    call_clear_menu(&ctx, mw1);
    CHECK(!m68k_read32(&ctx, mw1 + Window_MenuStrip), "ClearMenuStrip clears the Window copy");
    CHECK(w1->MenuStrip == NULL && live_gt_allocs() == 6, "ClearMenuStrip does not free gt2");
    m68k_write32(&ctx, mw1 + Window_MenuStrip, 0);
    CHECK(call_set_menu(&ctx, mw1, gt2) == TRUE && w1->MenuStrip == nm2, "ResetMenuStrip(w1, gt2)");
    CHECK(m68k_read32(&ctx, mw1 + Window_MenuStrip) == gt2, "ResetMenuStrip restores the strip");
    /* Switch from GadTools strip to manual strip, then to second manual strip */
    CHECK(call_set_menu(&ctx, mw1, raw1) == TRUE && w1->MenuStrip != NULL && live_manual_allocs() == 3,
          "switch from gt2 to manual raw1 allocates 3 native blocks");
    {
        struct FakeCpu cpu = { .d = { FULLMENUNUM(0, 0, NOSUB) } };
        cpu.a[0] = m68k_read32(&ctx, mw1 + Window_MenuStrip);
        CHECK(cpu.a[0] == raw1, "SetMenuStrip stores the program's strip address");
        CHECK(thunk_intuition_ItemAddress_t(&ctx, &cpu) ==
              m68k_read32(&ctx, raw1 + M68K_MENU_FIRST),
              "ItemAddress finds the first item using the Window copy");
    }
    CHECK(call_set_menu(&ctx, mw1, raw2) == TRUE && live_manual_allocs() == 3,
          "switch from manual raw1 to manual raw2 frees raw1 cleanly");
    CHECK(m68k_read32(&ctx, mw1 + Window_MenuStrip) == raw2, "second strip replaces the first");
    /* Attach raw1 to w2 as well (two windows sharing same manual guest strip) */
    CHECK(call_set_menu(&ctx, mw2, raw1) == TRUE && live_manual_allocs() == 6,
          "shared manual strip on w2 allocates independent native copy");
    /* Switch w1 back to gt1: frees raw2 copy */
    CHECK(call_set_menu(&ctx, mw1, gt1) == TRUE && live_manual_allocs() == 3,
          "switch from manual raw2 to gt1 frees raw2 copy");

    /* Normal order: CloseWindow(w1) -> FreeMenus(gt1) */
    call_close_window(&ctx, mw1);
    CHECK(w1->closed && w1->MenuStrip == NULL && live_gt_allocs() == 6 && g_tlsf_faults == 0,
          "normal CloseWindow(w1) detaches gt1 without freeing it");
    call_free_menus(&ctx, gt1);
    call_free_menus(&ctx, gt2);
    CHECK(live_gt_allocs() == 0 && g_tlsf_faults == 0 && g_freed_while_attached == 0,
          "FreeMenus frees both GadTools strips cleanly");

    /* CloseWindow(w2) frees its manual copy */
    call_close_window(&ctx, mw2);
    CHECK(live_manual_allocs() == 0 && g_tlsf_faults == 0,
          "CloseWindow(w2) frees its manual strip copy");

    /* Native SetMenuStrip failure: manual copy must NOT leak, slot must NOT stick */
    mw1 = make_window(&ctx, &w1);
    g_setmenustrip_fail = TRUE;
    CHECK(call_set_menu(&ctx, mw1, raw1) == FALSE && live_manual_allocs() == 0,
          "failed SetMenuStrip frees owned manual copy with zero leak");
    g_setmenustrip_fail = FALSE;
    call_close_window(&ctx, mw1);
    CHECK(g_tlsf_faults == 0 && g_freed_while_attached == 0, "clean close after failed SetMenuStrip");
}

/* 5. Capacity boundary: filling all M68KEMU_MAX_MENUSTRIPS slots and attempting one more. */
static void test_menustrips_capacity(void)
{
    struct M68KEmuContext ctx;
    ULONG mw[M68KEMU_MAX_MENUSTRIPS + 1];
    struct Window *w[M68KEMU_MAX_MENUSTRIPS + 1];
    ULONG raw;

    allocs_reset();
    init_ctx(&ctx);
    raw = make_manual_strip(&ctx);
    for (int i = 0; i < M68KEMU_MAX_MENUSTRIPS; i++)
    {
        mw[i] = make_window(&ctx, &w[i]);
        CHECK(call_set_menu(&ctx, mw[i], raw) == TRUE, "fill menustrips slot");
    }
    mw[M68KEMU_MAX_MENUSTRIPS] = make_window(&ctx, &w[M68KEMU_MAX_MENUSTRIPS]);
    CHECK(call_set_menu(&ctx, mw[M68KEMU_MAX_MENUSTRIPS], raw) == FALSE &&
          w[M68KEMU_MAX_MENUSTRIPS]->MenuStrip == NULL,
          "SetMenuStrip refuses cleanly when menustrips[] is full (no untracked strip)");
    for (int i = 0; i <= M68KEMU_MAX_MENUSTRIPS; i++)
        call_close_window(&ctx, mw[i]);
    CHECK(live_manual_allocs() == 0 && g_tlsf_faults == 0 && g_freed_while_attached == 0,
          "all capacity-test manual strips freed cleanly with zero leaks");
}

enum { TITLE_WITH_ITEM = -1 };

static ULONG create_piece(struct M68KEmuContext *ctx, int type)
{
    ULONG entries = (type == TITLE_WITH_ITEM) ? 3 : 2;
    ULONG nm = M68KEmu_HeapAlloc(ctx, entries * NewMenu_Size + 2, 0);
    ULONG label = nm + entries * NewMenu_Size;
    struct FakeCpu cpu = { .a = { nm } };
    if (!nm) return 0;
    if (type == TITLE_WITH_ITEM)
    {
        type = NM_TITLE;
        ctx->mem[nm + NewMenu_Size] = NM_ITEM;
        m68k_write32(ctx, nm + NewMenu_Size + NewMenu_nm_Label, label);
    }
    ctx->mem[nm] = type;
    ctx->mem[nm + (entries - 1) * NewMenu_Size] = NM_END;
    ctx->mem[label] = 'A';
    m68k_write32(ctx, nm + NewMenu_nm_Label, label);
    m68k_write32(ctx, nm + NewMenu_nm_UserData, nm);
    ULONG piece = thunk_gadtools_CreateMenusA_t(ctx, &cpu);
    cpu.a[0] = piece;
    cpu.a[1] = label;
    if (type == NM_TITLE)
        return (thunk_gadtools_LayoutMenusA_t(ctx, &cpu)) ? piece : 0;
    if (type == IM_ITEM || type == IM_SUB)
    {
        unsigned before = g_item_layouts;
        BOOL ok = thunk_gadtools_LayoutMenuItemsA_t(ctx, &cpu);
        call_free_menus(ctx, piece);
        CHECK(piece && !ok && g_item_layouts == before && !g_item_frees,
              "an image-only handle keeps menu-sized release and never enters item layout");
        return 0;
    }
    CHECK(piece && thunk_gadtools_LayoutMenuItemsA_t(ctx, &cpu) == TRUE &&
          m68k_read16(ctx, piece + M68K_MI_WIDTH) == 71 &&
          m68k_read32(ctx, piece + MenuItem_Size) == nm,
          "item or sub-item alone has item layout and UserData");
    return piece;
}

enum { TITLES = 4, ITEMS = 25 };
static const int counts[TITLES] = { 6, 6, 6, 7 };

static BOOL strip_in_order(struct M68KEmuContext *ctx, struct Menu *m,
                           const ULONG *titles, const ULONG *items)
{
    int k = 0;
    for (int i = 0; i < TITLES; i++)
    {
        if (!m || menu_m68k_of(ctx, m) != titles[i]) return FALSE;
        struct MenuItem *it = m->FirstItem;
        for (int j = 0; j < counts[i]; j++)
        {
            if (!it || menu_m68k_of(ctx, it) != items[k++]) return FALSE;
            it = it->NextItem;
        }
        if (it) return FALSE;
        m = m->NextMenu;
    }
    return !m && k == ITEMS;
}

static void check_pick(struct M68KEmuContext *ctx, ULONG mw, struct Window *w, ULONG expected)
{
    struct Menu *m = w->MenuStrip;
    struct IntuiMessage pick = { .Class = IDCMP_MENUPICK, .Code = FULLMENUNUM(2, 1, NOSUB),
                                 .IDCMPWindow = w };
    struct FakeCpu cpu = { .a = { m68k_read32(ctx, mw + Window_MenuStrip) } };
    if (m && m->NextMenu) m = m->NextMenu->NextMenu;
    else m = NULL;
    struct MenuItem *it = (m && m->FirstItem) ? m->FirstItem->NextItem : NULL;
    if (it)
    {
        it->Flags |= CHECKED;
        it->NextSelect = FULLMENUNUM(3, 0, NOSUB);
    }
    ULONG msg = imsg_to_m68k(ctx, &pick);
    cpu.d[0] = m68k_read16(ctx, msg + IntuiMessage_Code);
    ULONG found = thunk_intuition_ItemAddress_t(ctx, &cpu);
    CHECK(msg && cpu.d[0] == pick.Code && found == expected && it &&
          menu_m68k_of(ctx, it) == found,
          "third menu, second item resolves to the same program item on both sides");
    CHECK((m68k_read16(ctx, expected + M68K_MI_FLAGS) & CHECKED) &&
          m68k_read16(ctx, expected + M68K_MI_NEXTSELECT) == FULLMENUNUM(3, 0, NOSUB),
          "MENUPICK writes CHECKED and NextSelect to the selected item");
}

static BOOL no_menus(const struct M68KEmuContext *ctx)
{
    for (int i = 0; i < M68KEMU_MAX_GTMENUS; i++)
        if (ctx->gtmenus[i].m68k || ctx->gtmenus[i].native) return FALSE;
    for (int i = 0; i < M68KEMU_MAX_MENUSTRIPS; i++)
        if (ctx->menustrips[i].window || ctx->menustrips[i].strip) return FALSE;
    return !ctx->num_menumap && !live_gt_allocs() && !g_tlsf_faults && !g_freed_while_attached;
}

static BOOL positioned(struct M68KEmuContext *ctx, const ULONG *titles, const ULONG *items)
{
    struct Menu *m = gt_native_of(ctx, titles[0]);
    WORD x = -1;
    int k = 0;
    for (int i = 0; i < TITLES; i++)
    {
        if (!m || m->LeftEdge <= x ||
            m68k_read16(ctx, titles[i] + M68K_MENU_LEFT) != m->LeftEdge) return FALSE;
        x = m->LeftEdge;
        struct MenuItem *it = m->FirstItem;
        WORD y = -1;
        for (int j = 0; j < counts[i]; j++)
        {
            if (!it || it->TopEdge <= y ||
                m68k_read16(ctx, items[k++] + M68K_MI_TOP) != it->TopEdge) return FALSE;
            y = it->TopEdge;
            it = it->NextItem;
        }
        m = m->NextMenu;
    }
    return TRUE;
}

static void test_separate_pieces(void)
{
    struct M68KEmuContext ctx;
    struct Window *w;
    ULONG titles[TITLES], items[ITEMS];
    int k = 0;
    allocs_reset();
    init_ctx(&ctx);
    ULONG mw = make_window(&ctx, &w);
    for (int i = 0; i < TITLES; i++)
    {
        titles[i] = create_piece(&ctx, NM_TITLE);
        if (i) m68k_write32(&ctx, titles[i - 1] + M68K_MENU_NEXT, titles[i]);
        ULONG link = titles[i] + M68K_MENU_FIRST;
        for (int j = 0; j < counts[i]; j++)
        {
            items[k] = create_piece(&ctx, NM_ITEM);
            m68k_write32(&ctx, link, items[k]);
            link = items[k++] + M68K_MI_NEXT;
        }
    }
    ULONG second = make_window(&ctx, NULL);
    ULONG third = make_window(&ctx, NULL);
    call_clear_menu(&ctx, mw);
    call_clear_menu(&ctx, second);
    call_clear_menu(&ctx, third);
    struct FakeCpu cpu = { .a = { titles[0], mw } };
    CHECK(thunk_gadtools_LayoutMenusA_t(&ctx, &cpu) && positioned(&ctx, titles, items),
          "combined layout advances native and program title X and row Y before Set");
    CHECK(call_set_menu(&ctx, mw, titles[0]) && strip_in_order(&ctx, w->MenuStrip, titles, items),
          "separately built titles and items attach in program order");
    CHECK(call_set_menu(&ctx, second, titles[0]) && call_set_menu(&ctx, third, titles[0]) &&
          positioned(&ctx, titles, items), "sharing preserves the combined layout");
    check_pick(&ctx, mw, w, items[counts[0] + counts[1] + 1]);
    call_clear_menu(&ctx, mw);
    call_clear_menu(&ctx, second);
    call_clear_menu(&ctx, third);
    m68k_write32(&ctx, titles[0] + M68K_MENU_NEXT, 0);
    m68k_write16(&ctx, titles[1] + M68K_MENU_LEFT, 123);
    struct Menu *first = gt_native_of(&ctx, titles[0]);
    CHECK(thunk_gadtools_LayoutMenusA_t(&ctx, &cpu) && first && !first->NextMenu &&
          m68k_read16(&ctx, titles[1] + M68K_MENU_LEFT) == 123,
          "layout after Clear excludes a removed title from native traversal and writeback");
    for (int i = 0; i < TITLES; i++) call_free_menus(&ctx, titles[i]);
    for (int i = 0; i < ITEMS; i++) call_free_menus(&ctx, items[i]);
    CHECK(no_menus(&ctx) && !w->MenuStrip && !m68k_read32(&ctx, mw + Window_MenuStrip) &&
          g_item_frees == ITEMS && g_heap_frees == ITEMS + TITLES &&
          g_native_freemenus == ITEMS + TITLES,
          "ClearMenuStrip and per-piece frees release every mirror at the correct size");
}

static void test_free_linked_item(void)
{
    struct M68KEmuContext ctx;
    struct Window *w;
    allocs_reset();
    init_ctx(&ctx);
    ULONG mw = make_window(&ctx, &w);
    ULONG mm = create_piece(&ctx, NM_TITLE);
    ULONG mi = create_piece(&ctx, NM_ITEM);
    ULONG sub = create_piece(&ctx, NM_SUB);
    m68k_write32(&ctx, mm + M68K_MENU_FIRST, mi);
    m68k_write32(&ctx, mi + M68K_MI_SUBITEM, sub);
    struct MenuItem *it = gt_native_of(&ctx, mi);
    CHECK(call_set_menu(&ctx, mw, mm) && it && w->MenuStrip->FirstItem == it &&
          it->SubItem && menu_m68k_of(&ctx, it->SubItem) == sub,
          "a separate sub-item joins its parent");
    call_clear_menu(&ctx, mw);
    m68k_write32(&ctx, mi + M68K_MI_SUBITEM, 0);
    ULONG manual = make_manual_strip(&ctx);
    m68k_write32(&ctx, mi + M68K_MI_NEXT, m68k_read32(&ctx, manual + M68K_MENU_FIRST));
    CHECK(call_set_menu(&ctx, mw, mm) && it && w->MenuStrip->FirstItem == it &&
          !it->SubItem && !it->NextItem,
          "reset keeps the parent and drops removed and hand-built links");
    m68k_write32(&ctx, mm + M68K_MENU_FIRST, 0);
    call_free_menus(&ctx, mi);
    struct Menu *title = gt_native_of(&ctx, mm);
    CHECK(!w->MenuStrip && !m68k_read32(&ctx, mw + Window_MenuStrip) &&
          title && !title->FirstItem && ctx.num_menumap == 2 && g_item_frees == 1,
          "freeing an attached item detaches the native strip despite a later program edit");
    call_free_menus(&ctx, sub);
    call_free_menus(&ctx, mm);
    CHECK(no_menus(&ctx) && g_item_frees == 2, "detached pieces remain separately freeable");
}

static ULONG layout_tags(struct M68KEmuContext *ctx, ULONG menu)
{
    ULONG tags = M68KEmu_HeapAlloc(ctx, 3 * TagItem_Size, 0);
    ULONG attr = M68KEmu_HeapAlloc(ctx, TextAttr_Size, 0);
    ULONG name = M68KEmu_HeapAlloc(ctx, sizeof("topaz.font"), 0);
    memcpy(ctx->mem + name, "topaz.font", sizeof("topaz.font"));
    m68k_write32(ctx, attr + M68K_TA_NAME, name);
    m68k_write16(ctx, attr + M68K_TA_YSIZE, 9);
    m68k_write32(ctx, tags, GTMN_TextAttr);
    m68k_write32(ctx, tags + TagItem_ti_Data, attr);
    m68k_write32(ctx, tags + TagItem_Size, (menu) ? GTMN_Menu : TAG_DONE);
    m68k_write32(ctx, tags + TagItem_Size + TagItem_ti_Data, menu);
    m68k_write32(ctx, tags + 2 * TagItem_Size, TAG_DONE);
    return tags;
}

static BOOL retained_font(struct MenuItem *it, int block)
{
    if (block < 0 || !g_allocs[block].live || !it || !it->ItemFill) return FALSE;
    struct IntuiText *text = it->ItemFill;
    struct TextAttr *attr = text->ITextFont;
    return attr && attr == g_allocs[block].ptr && attr->ta_YSize == 9;
}

static void test_tagged_items(void)
{
    struct M68KEmuContext ctx;
    allocs_reset();
    init_ctx(&ctx);
    ULONG mm = create_piece(&ctx, NM_TITLE);
    ULONG mi = create_piece(&ctx, NM_ITEM);
    ULONG next = create_piece(&ctx, NM_ITEM);
    ULONG sub = create_piece(&ctx, NM_SUB);
    m68k_write32(&ctx, mm + M68K_MENU_FIRST, mi);
    m68k_write32(&ctx, mi + M68K_MI_NEXT, next);
    m68k_write32(&ctx, mi + M68K_MI_SUBITEM, sub);
    m68k_write16(&ctx, sub + M68K_MI_WIDTH, 0);
    struct FakeCpu cpu = { .a = { mi, mm } };
    struct MenuItem *it = gt_native_of(&ctx, mi);
    struct MenuItem *other = gt_native_of(&ctx, next);
    CHECK(thunk_gadtools_LayoutMenuItemsA_t(&ctx, &cpu) && it && it->NextItem == other &&
          other && other->TopEdge > it->TopEdge &&
          m68k_read16(&ctx, next + M68K_MI_TOP) == other->TopEdge && it->SubItem &&
          m68k_read16(&ctx, sub + M68K_MI_WIDTH) == it->SubItem->Width,
          "item layout writes the sibling and sub-item geometry back");
    cpu.a[2] = layout_tags(&ctx, mm);
    CHECK(thunk_gadtools_LayoutMenuItemsA_t(&ctx, &cpu) && g_layout_menu &&
          g_layout_menu == gt_native_of(&ctx, mm) && g_layout_menu->FirstItem == it,
          "GTMN_Menu receives the linked title twin");
    int block = g_font_block;
    ULONG tags = cpu.a[2];
    ULONG attr = m68k_read32(&ctx, tags + TagItem_ti_Data);
    m68k_write32(&ctx, tags + TagItem_ti_Data, 0);
    m68k_write32(&ctx, tags + TagItem_Size, GTMN_TextAttr);
    m68k_write32(&ctx, tags + TagItem_Size + TagItem_ti_Data, attr);
    g_stop_layout = other;
    BOOL ok = thunk_gadtools_LayoutMenuItemsA_t(&ctx, &cpu);
    g_stop_layout = NULL;
    struct IntuiText *text = (it) ? it->ItemFill : NULL;
    CHECK(!ok && text && !text->ITextFont && retained_font(other, block),
          "partial relayout uses the first null font and preserves the untouched sibling's font");
    call_free_menus(&ctx, mm);
    call_free_menus(&ctx, mi);
    call_free_menus(&ctx, sub);
    BOOL retained = retained_font(other, block);
    call_free_menus(&ctx, next);
    CHECK(retained && !g_allocs[block].live && no_menus(&ctx) && !live_manual_allocs(),
          "a separately freed sibling keeps the layout font until its own release");
}

static void test_strip_font(void)
{
    struct M68KEmuContext ctx;
    struct Menu *m;
    allocs_reset();
    init_ctx(&ctx);
    ULONG mm = make_gt_strip(&ctx, &m);
    struct FakeCpu cpu = { .a = { mm, mm, layout_tags(&ctx, 0) } };
    BOOL ok = thunk_gadtools_LayoutMenusA_t(&ctx, &cpu);
    int block = g_font_block;
    BOOL retained = ok && retained_font(m->FirstItem, block);
    call_free_menus(&ctx, mm);
    CHECK(retained && !g_allocs[block].live && no_menus(&ctx) && !live_manual_allocs(),
          "a complete strip owns its native layout font through FreeMenus");
}

static void test_pending_toggle(void)
{
    struct M68KEmuContext ctx;
    struct Window *w;
    struct Menu *m;
    allocs_reset();
    init_ctx(&ctx);
    ULONG mw = make_window(&ctx, &w);
    ULONG mm = make_gt_strip(&ctx, &m);
    ULONG mi = m68k_read32(&ctx, mm + M68K_MENU_FIRST);
    struct MenuItem *it = m->FirstItem;
    m->Flags = MENUENABLED;
    m68k_write16(&ctx, mm + M68K_MENU_FLAGS, m->Flags);
    it->Flags |= CHECKIT | MENUTOGGLE | ITEMENABLED;
    m68k_write16(&ctx, mi + M68K_MI_FLAGS, it->Flags);
    struct FakeCpu cpu = { .a = { mm, mw } };
    BOOL set = thunk_gadtools_LayoutMenusA_t(&ctx, &cpu) && call_set_menu(&ctx, mw, mm);
    struct IntuiMessage pick = { .Class = IDCMP_MENUPICK, .Code = FULLMENUNUM(0, 0, NOSUB),
                                 .IDCMPWindow = w };
    it->Flags ^= CHECKED;
    call_clear_menu(&ctx, mw);
    CHECK(set && call_set_menu(&ctx, mw, mm) && imsg_to_m68k(&ctx, &pick) &&
          (it->Flags & CHECKED) && (m68k_read16(&ctx, mi + M68K_MI_FLAGS) & CHECKED),
          "Clear and Reset before reading MENUPICK preserve the pending toggle");
    call_free_menus(&ctx, mm);
}

static void test_failed_walk(void)
{
    struct M68KEmuContext ctx;
    struct Window *w1, *w2;
    allocs_reset();
    init_ctx(&ctx);
    ULONG mw1 = make_window(&ctx, &w1);
    ULONG mw2 = make_window(&ctx, &w2);
    create_piece(&ctx, IM_ITEM);
    create_piece(&ctx, IM_SUB);
    ULONG a = create_piece(&ctx, NM_TITLE);
    ULONG b = create_piece(&ctx, NM_TITLE);
    ULONG i = create_piece(&ctx, NM_ITEM);
    ULONG j = create_piece(&ctx, NM_ITEM);
    ULONG k = create_piece(&ctx, NM_ITEM);
    m68k_write32(&ctx, a + M68K_MENU_FIRST, i);
    m68k_write32(&ctx, i + M68K_MI_NEXT, j);
    m68k_write32(&ctx, b + M68K_MENU_FIRST, k);
    struct Menu *left = gt_native_of(&ctx, a), *right = gt_native_of(&ctx, b);
    struct FakeCpu cpu = { .a = { a, mw2, layout_tags(&ctx, b) } };
    CHECK(thunk_gadtools_LayoutMenusA_t(&ctx, &cpu) && right && !right->FirstItem,
          "an extraneous GTMN_Menu cannot relink another strip");
    m68k_write32(&ctx, b + M68K_MENU_FIRST, i);
    cpu.a[0] = 0;
    CHECK(!thunk_gadtools_LayoutMenuItemsA_t(&ctx, &cpu) && right && !right->FirstItem,
          "a null item cannot publish the tagged title's pending links");
    m68k_write32(&ctx, b + M68K_MENU_FIRST, k);
    cpu.a[0] = b;
    cpu.a[2] = 0;
    BOOL ready = call_set_menu(&ctx, mw1, a) && thunk_gadtools_LayoutMenusA_t(&ctx, &cpu);
    struct MenuItem *first = gt_native_of(&ctx, i), *last = gt_native_of(&ctx, k);
    m68k_write32(&ctx, k + M68K_MI_NEXT, i);
    m68k_write32(&ctx, i + M68K_MI_NEXT, 0);
    BOOL attached = call_set_menu(&ctx, mw2, b);
    CHECK(ready && first && last && !last->NextItem && first->NextItem == gt_native_of(&ctx, j) &&
          attached && w1->MenuStrip == left &&
          w2->MenuStrip == right && left->FirstItem == first && right->FirstItem == last,
          "reaching an attached item discards the entire walk and uses both original chains");
    call_clear_menu(&ctx, mw1);
    call_clear_menu(&ctx, mw2);
    g_setmenustrip_fail = TRUE;
    CHECK(!call_set_menu(&ctx, mw2, b) && first && last && !last->NextItem &&
          first->NextItem == gt_native_of(&ctx, j),
          "native Set failure restores the old links on both strips");
    g_setmenustrip_fail = FALSE;
    call_free_menus(&ctx, a);
    call_free_menus(&ctx, b);
    call_free_menus(&ctx, i);
    call_free_menus(&ctx, j);
    call_free_menus(&ctx, k);
}

static void test_create_mirror_failure(void)
{
    struct M68KEmuContext ctx;
    struct Menu existing = { 0 };

    for (int heap = 0; heap <= 1; heap++)
    {
        ULONG i;
        allocs_reset();
        init_ctx(&ctx);
        /* Leave room for the title, then fail on its first item. */
        if (heap)
            ctx.mem_size = ctx.heap_next + 3 * NewMenu_Size + 2 + MenuItem_Size + sizeof(ULONG);
        else
            for (i = 0; i < M68KEMU_MAX_MENUITEMS - 1; i++)
                menumap_add(&ctx, i + 1, &existing, 1);

        ULONG start = ctx.num_menumap;
        ULONG result = create_piece(&ctx, TITLE_WITH_ITEM);
        CHECK(!result, heap ? "CreateMenusA fails when the item exceeds the heap"
                            : "CreateMenusA fails when the title fills the node map");
        CHECK(g_native_freemenus == 1 && g_num_allocs == 1 && g_allocs[0].piece &&
              g_allocs[0].frees == 1 && !live_gt_allocs() && !g_tlsf_faults,
              "FreeMenus releases the native result exactly once");
        CHECK(g_heap_frees == 1 && !g_item_frees, "only the title mirror was freed");
        for (i = 0; i < start; i++)
            if (ctx.menumap[i].native != &existing || ctx.menumap[i].m68k != i + 1) break;
        CHECK(ctx.num_menumap == start && i == start, "rollback preserves only earlier map entries");
        for (i = 0; i < M68KEMU_MAX_GTMENUS; i++)
            if (ctx.gtmenus[i].m68k || ctx.gtmenus[i].native) break;
        CHECK(i == M68KEMU_MAX_GTMENUS, "failed CreateMenusA leaves no registered result");
    }
}

int main(void)
{
    test_ibrowse_freemenus_before_closewindow();
    test_freemenus_then_clear_or_set();
    test_shared_gt_strip_two_windows();
    test_other_call_orders_and_manual_ownership();
    test_create_mirror_failure();
    test_menustrips_capacity();
    test_separate_pieces();
    test_free_linked_item();
    test_tagged_items();
    test_strip_font();
    test_pending_toggle();
    test_failed_walk();
    printf("menu_strip_lifecycle: %d checks, %d failures\n", g_checks, g_fails);
    return g_fails ? 1 : 0;
}
