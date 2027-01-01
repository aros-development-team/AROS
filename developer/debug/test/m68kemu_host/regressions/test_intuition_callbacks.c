/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.
*/

#include "callback_fixture.h"

struct Window { int unused; };
static struct Window window = { 0 };
static int opened, shapes, notices;
static ULONG delivery;
static BOOL null_shape;

#define bug(...) ((void)0)
#define classic_grow(ctx, tags) ((void)0)
#define grow_note(ctx, w) ((void)0)
#define gadgets_from_m68k(ctx, addr, count) NULL
#define image_from_m68k(ctx, addr, depth) NULL
#define newwindow_tags(ctx, addr, tags) 0
#define program_window_shadow(ctx, w) OBJECT

static struct Window *OpenWindowTagList(const void *nw, struct TagItem *tags)
{
    opened++;
    CHECK(GetTagData(WA_BackFill, 0, tags) == 1);
    CHECK(GetTagData(WA_ShapeHook, 77, tags) == (null_shape ? 0u : 77u));
    return &window;
}

static APTR ChangeWindowShape(const void *w, const void *shape, const void *hook)
{
    shapes++;
    CHECK(!hook && shape == arena + OBJECT);
    return arena + OBJECT;
}

static void ChangeDecoration(ULONG id, const void *decor)
{
    CHECK(decor == NULL && id == 0);
}

static APTR StartScreenNotifyTagList(struct TagItem *tags)
{
    notices++;
    CHECK(!GetTagData(SNA_Hook, 0, tags));
    CHECK(delivery && GetTagData(delivery, 0, tags) == (IPTR)(arena + OBJECT));
    CHECK(GetTagData(SNA_Notify, 0, tags) == 7);
    return arena + OBJECT;
}

static void NewObjectA(struct TagItem *tags)
{
    CHECK(!FindTagItem(PGA_DisplayHook, tags));
}

static void SetAttrsA(struct TagItem *tags)
{
    CHECK(!FindTagItem(SA_AlphaPreCompositingHook, tags));
}

#include "callback_vectors.inc"

static void check_class_tags(BOOL forwarded)
{
    item(LIST, PGA_DisplayHook, CODE);
    item(LIST + 8, TAG_MORE, MORE);
    item(MORE, SA_AlphaPreCompositingHook, CODE);
    item(MORE + 8, TAG_DONE, 0);
    struct TagItem *tags = m68k_to_native_taglist(&state, LIST);
    native_hook_tags(&state, tags, forwarded);
    NewObjectA(tags);
    SetAttrsA(tags);
    free(tags);
}

int main(void)
{
    regs.a[1] = LIST;
    item(LIST, WA_ShapeHook, CODE);
    item(LIST + 8, WA_BackFill, 1);
    item(LIST + 16, TAG_DONE, 0);
    CHECK(CALL(intuition_606) == OBJECT);
    null_shape = TRUE;
    item(LIST, WA_ShapeHook, 0);
    CHECK(CALL(intuition_606) == OBJECT && opened == 2);

    regs.a[0] = CODE;
    regs.a[1] = OBJECT;
    regs.a[2] = CODE;
    CHECK(CALL(intuition_858) == 0 && !shapes);
    regs.a[2] = 0;
    CHECK(CALL(intuition_858) == OBJECT && shapes == 1);
    regs.d[0] = DECORATION_SET;
    CHECK(CALL(intuition_912) == 0);

    regs.a[0] = LIST;
    item(LIST, SNA_Hook, CODE);
    item(LIST + 8, SNA_Notify, 7);
    item(LIST + 16, TAG_MORE, MORE);
    item(MORE, SNA_Hook, CODE + 4);
    item(MORE + 8, TAG_DONE, 0);
    CHECK(!CALL(intuition_924) && !notices);
    delivery = SNA_MsgPort;
    item(MORE + 8, delivery, OBJECT);
    item(MORE + 16, TAG_DONE, 0);
    CHECK(CALL(intuition_924) == OBJECT && notices == 1);
    delivery = SNA_SigTask;
    item(MORE + 8, delivery, OBJECT);
    CHECK(CALL(intuition_924) == OBJECT && notices == 2);

    check_class_tags(FALSE);
    check_class_tags(TRUE);
    struct TagItem clear[] = { { SA_AlphaPreCompositingHook, 0 }, { TAG_DONE, 0 } };
    native_hook_tags(&state, clear, FALSE);
    CHECK(GetTagData(SA_AlphaPreCompositingHook, 1, clear) == 0);
    const IPTR display = (IPTR)&window;
    struct TagItem native[] = { { PGA_DisplayHook, display }, { TAG_DONE, 0 } };
    native_hook_tags(&state, native, TRUE);
    CHECK(GetTagData(PGA_DisplayHook, 0, native) == display);
    return failures != 0;
}
