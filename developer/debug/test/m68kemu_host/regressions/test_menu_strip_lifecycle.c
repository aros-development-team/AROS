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
    struct Screen *WScreen;
    struct Menu *MenuStrip;
    APTR UserPort;
    struct Image *CheckMark;
    BOOL closed;
    unsigned clear_count;
    unsigned set_count;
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
    struct M68KMenuEntry menumap[M68KEMU_MAX_MENUITEMS];
    ULONG num_menumap;
    struct {
        APTR window;
        APTR strip;
#if HAS_MENUSTRIP_OWNED
        BOOL owned;
#endif
    } menustrips[M68KEMU_MAX_MENUSTRIPS];
    ULONG menustrip_windows[M68KEMU_MAX_MENUSTRIPS];
    struct { ULONG m68k; APTR native; } gtmenus[M68KEMU_MAX_GTMENUS];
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

static const struct M68KStructLayout g_win_layout = { "Window", 7 };
static const struct M68KStructLayout *shadow_find_layout(const char *name)
{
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
    call_free_menus(&ctx, mm);
    CHECK(g_freed_while_attached == 0,
          "FreeMenus detaches attached window via ClearMenuStrip before native FreeMenus");
    CHECK(w->MenuStrip == NULL && w->clear_count == 1,
          "window MenuStrip cleared once by FreeMenus");
    call_close_window(&ctx, mw);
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
    return piece;
}

static BOOL no_menus(const struct M68KEmuContext *ctx)
{
    for (int i = 0; i < M68KEMU_MAX_GTMENUS; i++)
        if (ctx->gtmenus[i].m68k || ctx->gtmenus[i].native) return FALSE;
    for (int i = 0; i < M68KEMU_MAX_MENUSTRIPS; i++)
        if (ctx->menustrips[i].window || ctx->menustrips[i].strip) return FALSE;
    return !ctx->num_menumap && !live_gt_allocs() && !g_tlsf_faults && !g_freed_while_attached;
}

static void test_free_linked_item(void)
{
    struct M68KEmuContext ctx;
    struct Window *w;
    allocs_reset();
    init_ctx(&ctx);
    ULONG mw = make_window(&ctx, &w);
    ULONG mm = create_piece(&ctx, NM_TITLE);
    struct Menu *owner;
    ULONG strip = make_gt_strip(&ctx, &owner);
    struct Menu *title = gt_native_of(&ctx, mm);
    /* Seed the native link until SetMenuStrip follows the program's links. */
    if (title) title->FirstItem = owner->FirstItem;
    BOOL attached = call_set_menu(&ctx, mw, mm);
    call_free_menus(&ctx, strip);
    CHECK(attached && !w->MenuStrip && !m68k_read32(&ctx, mw + Window_MenuStrip) &&
          ctx.num_menumap == 1 && g_item_frees == 1,
          "freeing an allocation detaches a window that reaches only its item");
    if (title) title->FirstItem = NULL;
    call_free_menus(&ctx, mm);
    CHECK(no_menus(&ctx) && g_item_frees == 1, "detached pieces remain separately freeable");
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
    test_free_linked_item();
    printf("menu_strip_lifecycle: %d checks, %d failures\n", g_checks, g_fails);
    return g_fails ? 1 : 0;
}
