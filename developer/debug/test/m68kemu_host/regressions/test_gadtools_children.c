/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.
*/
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
typedef void *APTR;
typedef UBYTE *STRPTR;
typedef int BOOL;
#define TRUE 1
#define FALSE 0

#include "children_layout.inc"

struct M68KEmuContext
{
    UBYTE *mem;
    ULONG mem_size, num_gadmap;
    BOOL low_guard, trace_calls;
    GADMAP_DECL
};

enum { WINDOW = 0x400, ROOT = 0x500, SLIDER = 0x540, VIEW = 0x580, A = 0x600, B = 0x640 };
static UBYTE memory[2048];
static struct M68KEmuContext ctx = { .mem = memory, .mem_size = sizeof(memory) };
static struct Window { struct Gadget *FirstGadget; } window;
static ULONG a[3], d[6];
#define THUNK_A(i) a[i]
#define THUNK_D(i) d[i]

static void check(BOOL ok, const char *what)
{
    if (!ok)
    {
        fprintf(stderr, "FAIL: %s\n", what);
        exit(EXIT_FAILURE);
    }
}

static APTR shadow_lookup(const struct M68KEmuContext *c, ULONG addr)
{
    return addr == WINDOW ? &window : NULL;
}

static struct Requester *requester_of_call(const struct M68KEmuContext *c, ULONG addr)
{
    return NULL;
}

#define AllocMem(size, flags) calloc(1, (size))
#define FreeMem(p, size) free(p)
#define bug(...) abort()
#define m68k_low_write_trap(...) abort()
#define image_from_m68k(...) (abort(), NULL)
#define border_from_m68k(...) (abort(), NULL)
#define image_free(...) abort()
#define border_free(...) abort()
#define translate_intuitext(...) abort()
#define free_intuitext_chain(...) abort()
#define M68KEmu_HeapAlloc(...) (abort(), 0UL)
#define gt_strinfo_sync_one(...) abort()
#define gt_labels_drop(...) ((void)0)
#define gt_disp_drop(...) ((void)0)
#define gadgets_sync_back(...) ((void)0)

static unsigned mirrors_freed, nodes_freed;
static const struct Gadget *released[8];

static void M68KEmu_HeapFree(const struct M68KEmuContext *c, ULONG addr, ULONG size)
{
    check(size == M68K_SIZEOF_GADGET, "mirror size");
    mirrors_freed++;
}

static void FreeGadgets(const struct Gadget *g)
{
    nodes_freed = 0;
    while (g && nodes_freed < sizeof(released) / sizeof(released[0]))
    {
        released[nodes_freed++] = g;
        g = g->NextGadget;
    }
    check(!g, "free terminates");
}

/* Script the link changed by Intuition and record the actual arguments.
   The fixture supplies the native position independently of the bridge. */
static struct Gadget **slot, *remaining;
static const struct Gadget *called;
static LONG count, position;
static UWORD native_position;

static UWORD AddGList(const struct Window *w, struct Gadget *g, LONG pos, LONG n,
                      const struct Requester *r)
{
    called = g;
    count = n;
    position = pos;
    *slot = g;
    return native_position;
}

static UWORD RemoveGList(const struct Window *w, const struct Gadget *g, LONG n)
{
    called = g;
    count = n;
    *slot = remaining;
    return native_position;
}

#define AddGadget(w, g, pos) AddGList(w, g, pos, 1, NULL)
#define RemoveGadget(w, g) RemoveGList(w, g, 1)

static void RefreshGList(const struct Gadget *g, const struct Window *w,
                         const struct Requester *r, LONG n)
{
    called = g;
    count = n;
}

#define NewModifyProp(g, w, r, flags, hp, vp, hb, vb, n) RefreshGList(g, w, r, n)

#include "children_thunks.inc"

static void create_slider(struct Gadget *root, struct Gadget *level, struct Gadget *slider)
{
    check(gt_mirror(&ctx, root, 0, GENERIC_KIND, ROOT) == ROOT, "context mirror");
    root->NextGadget = level;
    level->NextGadget = slider;
    check(gt_mirror(&ctx, slider, ROOT, SLIDER_KIND, SLIDER) == SLIDER, "slider mirror");
    check(m68k_read32(&ctx, ROOT) == SLIDER && !gadget_m68k(&ctx, level),
          "only the slider has a mirror after the context");
}

static void handover(void)
{
    struct Gadget root = {0}, level = {0}, slider = {0};
    create_slider(&root, &level, &slider);
    check(gadgets_from_m68k(&ctx, ROOT, -1) == &root && root.NextGadget == &level &&
          level.NextGadget == &slider && !slider.NextGadget, "window retains level text");
    a[0] = ROOT;
    thunk_gadtools_FreeGadgets_g(&ctx, NULL);
    check(nodes_freed == 3 && released[0] == &root && released[1] == &level &&
          released[2] == &slider && mirrors_freed == 2 && !ctx.num_gadmap,
          "native free reaches level text and both mirrors are released");
}

static void one_gadget(BOOL single)
{
    struct Gadget root = {0}, level = {0}, slider = {0};
    create_slider(&root, &level, &slider);
    slot = &window.FirstGadget;
    native_position = 0;
    remaining = NULL;
    a[0] = WINDOW;
    a[1] = SLIDER;
    d[0] = 0;
    d[1] = 1;
    if (single) thunk_intuition_AddGadget_t(&ctx, NULL);
    else thunk_intuition_AddGList_t(&ctx, NULL);
    check(called == &level && count == 2 && position == 0 && level.NextGadget == &slider &&
          m68k_read32(&ctx, WINDOW + M68K_WIN_FIRSTGADGET) == SLIDER,
          "add one includes the prefix and writes the visible head");

    a[0] = SLIDER;
    a[1] = WINDOW;
    d[0] = 1;
    called = NULL;
    thunk_intuition_RefreshGList_t(&ctx, NULL);
    check(called == &level && count == 2, "refresh one includes level text");
    thunk_intuition_RefreshGadgets_t(&ctx, NULL);
    check(called == &level && count == -1, "refresh through end starts at level text");

    a[0] = WINDOW;
    a[1] = SLIDER;
    if (single) thunk_intuition_RemoveGadget_t(&ctx, NULL);
    else thunk_intuition_RemoveGList_t(&ctx, NULL);
    check(called == &level && count == 2 && !window.FirstGadget, "remove one includes level text");
    a[0] = ROOT;
    thunk_gadtools_FreeGadgets_g(&ctx, NULL);
    check(nodes_freed == 3 && released[1] == &level && !ctx.num_gadmap, "free after remove");
}

/* The code under test rewrites the links through the gadget map. */
static int list_ends(const struct Gadget *g)
{
    return !g->NextGadget;
}

static void mixed(void)
{
    struct Gadget root = {0}, level = {0}, slider = {0}, view = {0};
    struct Gadget prop = { .NextGadget = &view }, dec = { .NextGadget = &prop };
    struct Gadget inc = { .NextGadget = &dec };
    struct Gadget *left, *right;
    m68k_write16(&ctx, A + M68K_GAD_TYPE, GTYP_PROPGADGET);
    m68k_write16(&ctx, B + M68K_GAD_TYPE, GTYP_BOOLGADGET);
    m68k_write32(&ctx, A, B);
    left = gadgets_from_m68k(&ctx, A, -1);
    right = gadget_native(&ctx, B);
    check(left && right && left->NextGadget == right && !right->NextGadget, "plain list");
    m68k_write32(&ctx, B, A);
    check(gadgets_from_m68k(&ctx, A, 3) == left && left->NextGadget == right &&
          !right->NextGadget, "a repeated address cannot create a native cycle");
    m68k_write32(&ctx, B, 0);
    m68k_write32(&ctx, A, 0);
    check(gadgets_from_m68k(&ctx, A, -1) == left && !left->NextGadget, "shortened plain list");

    create_slider(&root, &level, &slider);
    slider.NextGadget = &inc;
    check(gt_mirror(&ctx, &view, SLIDER, LISTVIEW_KIND, VIEW) == VIEW, "listview mirror");
    m68k_write32(&ctx, ROOT, VIEW);
    m68k_write32(&ctx, VIEW, A);
    m68k_write32(&ctx, A, SLIDER);
    m68k_write32(&ctx, SLIDER, 0);
    check(gadgets_from_m68k(&ctx, ROOT, -1) == &root && root.NextGadget == &inc &&
          inc.NextGadget == &dec && dec.NextGadget == &prop && prop.NextGadget == &view &&
          view.NextGadget == left && left->NextGadget == &level && level.NextGadget == &slider &&
          list_ends(&slider), "reordered mixed list moves both prefixes");
    m68k_write32(&ctx, ROOT, A);
    slot = &window.FirstGadget;
    native_position = 0;
    a[0] = WINDOW;
    a[1] = ROOT;
    d[0] = (ULONG)-1;
    d[1] = 3;
    thunk_intuition_AddGList_t(&ctx, NULL);
    check(called == &root && count == 4 && position == -1 && root.NextGadget == left &&
          left->NextGadget == &level && list_ends(&slider), "omitted listview takes its children");

    a[0] = A;
    a[1] = WINDOW;
    d[5] = 2;
    thunk_intuition_NewModifyProp_t(&ctx, NULL);
    check(called == left && count == 3, "prop refresh spans the following slider");
    slot = &slider.NextGadget;
    native_position = 4;
    a[0] = WINDOW;
    a[1] = B;
    d[0] = 3;
    check(thunk_intuition_AddGadget_t(&ctx, NULL) == 3 && position == 4 && called == right &&
          count == 1 && m68k_read32(&ctx, SLIDER) == B, "add after slider translates both positions");
    remaining = NULL;
    count = 0;
    check(thunk_intuition_RemoveGadget_t(&ctx, NULL) == 3 && count == 1 &&
          !slider.NextGadget && !gadget_native(&ctx, B),
          "remove returns program position and releases plain copy");

    m68k_write32(&ctx, VIEW, 0);
    a[1] = VIEW;
    d[1] = 1;
    check(thunk_intuition_AddGList_t(&ctx, NULL) == 3 && position == 4 && called == &inc &&
          count == 4 && m68k_read32(&ctx, SLIDER) == VIEW, "add listview with arrows and prop");
    slot = &window.FirstGadget;
    remaining = &inc;
    native_position = 0;
    a[1] = ROOT;
    d[0] = 3;
    thunk_intuition_RemoveGList_t(&ctx, NULL);
    check(count == 4 && called == &root && !gadget_native(&ctx, A) &&
          root.NextGadget == &level && !slider.NextGadget, "mixed removal stops before listview");
    a[0] = ROOT;
    thunk_gadtools_FreeGadgets_g(&ctx, NULL);
    check(nodes_freed == 3 && released[1] == &level && ctx.num_gadmap == 1,
          "free skips released classic copy and leaves attached listview");
    window.FirstGadget = NULL;
    a[0] = VIEW;
    thunk_gadtools_FreeGadgets_g(&ctx, NULL);
    check(nodes_freed == 4 && released[0] == &inc && released[3] == &view && !ctx.num_gadmap,
          "free from a listview mirror includes its prefix");
}

int main(void)
{
    handover();
    one_gadget(FALSE);
    one_gadget(TRUE);
    mixed();
    puts("GadTools child lists passed");
    return EXIT_SUCCESS;
}
