/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.
*/

#include "callback_fixture.h"

struct Hook { int unused; };
struct Layer { int unused; };
struct Layer_Info { struct Hook *BlankHook; };
struct Rectangle { WORD MinX, MinY, MaxX, MaxY; };
static struct Layer layer = { 0 };
static struct Hook old_hook = { 0 };
static struct Hook *previous;
static IPTR expected;
static int calls, shapes;
static BOOL front;

/* A Layer_Info of a native screen, and what layers would give to the
   hidden layer when a constructor runs. */
enum { INFO = 0x13000, RECT = 0x1400 };
static struct Layer_Info screen_info;
static struct Hook *root;

#define resolve_rp(ctx, addr) m68k_to_host(ctx, addr)
#define shadow_create_by_name(ctx, name, ptr) OBJECT

static struct Hook *install(const void *object, const struct Hook *hook)
{
    calls++;
    CHECK(object == arena + OBJECT);
    CHECK((IPTR)hook == expected);
    return previous;
}
#define InstallLayerHook install

static struct Hook *blank_hook(const void *li)
{
    struct Hook *hook;

    CHECK(li == arena + OBJECT || li == &screen_info);
    memcpy(&hook, li, sizeof(hook));
    return hook;
}

static struct Hook *InstallLayerInfoHook(void *li, struct Hook *hook)
{
    struct Hook *old = blank_hook(li);

    calls++;
    memcpy(li, &hook, sizeof(hook));
    return old;
}

/* The rectangle arrives as a native copy, in host byte order. */
static void DoHookClipRects(const struct Hook *hook, const void *rp, const struct Rectangle *rect)
{
    const UBYTE *p = (const UBYTE *)rect;

    calls++;
    CHECK((IPTR)hook == expected);
    CHECK(p < arena || p >= arena + sizeof(arena));
    CHECK(rect->MinX == 10 && rect->MinY == -10 && rect->MaxX == 100 && rect->MaxY == 50);
}

static APTR ChangeLayerShape(const void *object, const void *shape, const void *hook)
{
    shapes++;
    CHECK(!hook && shape == arena + OBJECT);
    return arena + OBJECT;
}

static void CollectPixelsLayer(const void *object, const void *region, const void *hook)
{
    CHECK(!hook);
}

static struct Layer *create_hook(BOOL upfront, const void *li, const void *bm,
    LONG x, LONG y, LONG r, LONG b, ULONG flags, const struct Hook *hook, const void *bm2)
{
    calls++;
    CHECK(upfront == front && (IPTR)hook == expected);
    CHECK(blank_hook(li) == root);
    return &layer;
}
#define CreateUpfrontLayer(li, bm, x, y, r, b, flags, bm2) \
    create_hook(TRUE, li, bm, x, y, r, b, flags, (struct Hook *)expected, bm2)
#define CreateBehindLayer(li, bm, x, y, r, b, flags, bm2) \
    create_hook(FALSE, li, bm, x, y, r, b, flags, (struct Hook *)expected, bm2)
#define CreateUpfrontHookLayer(...) create_hook(TRUE, __VA_ARGS__)
#define CreateBehindHookLayer(...) create_hook(FALSE, __VA_ARGS__)

static APTR create_tags(BOOL upfront, const void *li, const void *bm,
    LONG x, LONG y, LONG r, LONG b, ULONG flags, struct TagItem *tags)
{
    calls++;
    CHECK(upfront == front);
    CHECK(!FindTagItem(LA_ShapeHook, tags));
    CHECK(GetTagData(LA_Hidden, 0, tags) == 1);
    CHECK(GetTagData(LA_BackfillHook, 99, tags) == expected);
    CHECK(blank_hook(li) == root);
    return arena + OBJECT;
}
#define CreateUpfrontLayerTagList(...) create_tags(TRUE, __VA_ARGS__)
#define CreateBehindLayerTagList(...) create_tags(FALSE, __VA_ARGS__)

#include "callback_vectors.inc"

/* The previous hook comes back, and the new one is in its place. */
static void check_install(IPTR old)
{
    previous = (struct Hook *)old;
    screen_info.BlankHook = previous;
    const IPTR result = old > 1 ? m68k_bptr_out(&state, old) : old;

    regs.a[0] = OBJECT;
    CHECK(CALL(layers_198) == result);
    regs.a[0] = INFO;
    CHECK(CALL(layers_204) == result);
    CHECK((IPTR)screen_info.BlankHook == expected);
}

static void check_backfill(ULONG value, IPTR result)
{
    calls = 0;
    expected = result;
    regs.a[1] = value;
    check_install(1);
    check_install(0);
    check_install((IPTR)&old_hook);

    root = screen_info.BlankHook;
    regs.a[1] = OBJECT;
    regs.a[3] = value;
    front = TRUE;
    CHECK(CALL(layers_186) == OBJECT);
    front = FALSE;
    CHECK(CALL(layers_192) == OBJECT);

    regs.a[2] = LIST;
    item(LIST, LA_ShapeHook, CODE);
    item(LIST + 8, TAG_MORE, MORE);
    item(MORE, LA_BackfillHook, value);
    item(MORE + 8, LA_Hidden, 1);
    item(MORE + 16, TAG_DONE, 0);
    front = TRUE;
    CHECK(CALL(layers_234) == OBJECT);
    front = FALSE;
    CHECK(CALL(layers_240) == OBJECT);
    CHECK(calls == 10);

    regs.a[0] = value;
    regs.a[2] = RECT;
    static const UBYTE words[8] = { 0, 10, 0xff, 0xf6, 0, 100, 0, 50 };
    memcpy(arena + RECT, words, sizeof(words));
    CHECK(!CALL(layers_216));
    CHECK(calls == (value == CODE ? 10 : 11));

    /* A rectangle that is not all in program memory does not reach layers. */
    const int before = calls;
    regs.a[2] = sizeof(arena) - 6;
    CHECK(!CALL(layers_216));
    regs.a[2] = 0;
    CHECK(!CALL(layers_216));
    CHECK(calls == before);
}

/* Every constructor starts with the same value in the Layer_Info. */
static void check_layer_info(ULONG li, IPTR stored, IPTR result)
{
    typedef IPTR (*Vector)(struct M68KEmuContext *, void *);
    static const Vector create[] = {
        layers_36, layers_42, layers_186, layers_192, layers_234, layers_240 };

    root = (struct Hook *)result;
    expected = 0;
    regs.a[1] = OBJECT;
    regs.a[3] = 0;
    item(LIST, LA_Hidden, 1);
    item(LIST + 8, LA_BackfillHook, 0);
    item(LIST + 16, TAG_DONE, 0);
    for (int i = 0; i < 6; i++)
    {
        memcpy(m68k_to_host_or_shadow(&state, li), &stored, sizeof(stored));
        calls = 0;
        front = !(i & 1);
        regs.a[0] = li;
        regs.a[2] = LIST;
        CHECK(CALL(create[i]) == OBJECT);
        CHECK(li == OBJECT || calls == 1);
    }
}

static void check_layer_infos(void)
{
    IPTR address;

    /* The program stored its hook, as a 68k address and as a pointer to
       it, or left a native address there. */
    item(OBJECT, CODE, CODE);
    memcpy(&address, arena + OBJECT, sizeof(address));
    check_layer_info(OBJECT, address, 0);
    check_layer_info(OBJECT, CODE, 0);
    check_layer_info(OBJECT, (IPTR)(arena + CODE), 0);
    check_layer_info(OBJECT, (IPTR)&old_hook, 0);
    check_layer_info(OBJECT, 0, 0);
    check_layer_info(OBJECT, 1, 1);
    check_layer_info(INFO, (IPTR)&old_hook, (IPTR)&old_hook);
    check_layer_info(INFO, 1, 1);

    /* The installer hands out no such value either. */
    memcpy(arena + OBJECT, &address, sizeof(address));
    regs.a[0] = OBJECT;
    regs.a[1] = 1;
    CHECK(!CALL(layers_204) && blank_hook(arena + OBJECT) == LAYERS_NOBACKFILL);
    regs.a[1] = CODE;
    CHECK(CALL(layers_204) == 1 && blank_hook(arena + OBJECT) == LAYERS_BACKFILL);
}

int main(void)
{
    state.shadow_map[0].m68k_addr = INFO;
    state.shadow_map[0].native_ptr = &screen_info;
    state.num_shadows = 1;
    check_layer_infos();
    check_backfill(CODE, 0);

    /* An old entry at that address names another native object. */
    state.shadow_map[1].m68k_addr = CODE;
    state.shadow_map[1].native_ptr = &layer;
    state.num_shadows = 2;
    check_backfill(CODE, 0);
    state.num_shadows = 1;
    check_backfill(0, 0);
    check_backfill(1, 1);

    /* A native hook that an installer returned is put back as it was. */
    IPTR handles[] = { 0, (IPTR)&old_hook };
    state.handles = handles;
    state.num_handles = 2;
    const ULONG handle = m68k_bptr_out(&state, (BPTR)&old_hook);
    check_backfill(handle, (IPTR)&old_hook);
    state.handles[1] = 0;
    check_backfill(handle, 0);
    regs.a[0] = OBJECT;
    regs.a[1] = OBJECT;
    regs.a[2] = CODE;
    CHECK(!CALL(layers_270));
    CHECK(!CALL(layers_222) && !shapes);
    regs.a[2] = 0;
    CHECK(CALL(layers_222) == OBJECT && shapes == 1);
    return failures != 0;
}
