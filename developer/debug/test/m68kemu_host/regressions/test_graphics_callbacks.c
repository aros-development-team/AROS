/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.
*/

#include "callback_fixture.h"

static int clears, driver_clears, renders;
#define video_extra(ctx, v) 0
#define video_viewport(ctx, v) 0

static ULONG VideoControl(const void *cm, struct TagItem *tags)
{
    struct TagItem *t;
    while ((t = NextTagItem(&tags)))
    {
        if (t->ti_Tag == VTAG_ALPHAHOOK_SET)
        {
            CHECK(t->ti_Data == 0);
            clears++;
        }
        if (t->ti_Tag == VTAG_ALPHAHOOK_GET)
        {
            t->ti_Tag = VTAG_ALPHAHOOK_SET;
            t->ti_Data = (IPTR)&renders;
        }
        if (t->ti_Tag == VTAG_COMPOSITING_GET)
        {
            t->ti_Tag = VTAG_COMPOSITING_SET;
            t->ti_Data = 23;
        }
        if (t->ti_Tag == VTAG_NEXTBUF_CM)
            CHECK(!t->ti_Data);
    }
    return 7;
}

static void SetDisplayDriverCallback(const void *callback, const void *data)
{
    CHECK(!callback);
    driver_clears++;
}

static LONG DoRenderFunc(const void *rp, const void *src, const void *rect,
                         const void *func, const void *data, BOOL update)
{
    renders++;
    CHECK(!func);
    return 4;
}

static LONG DoPixelFunc(const void *rp, LONG x, LONG y, const void *func,
                        const void *data, BOOL update)
{
    renders++;
    CHECK(!func);
    return 4;
}

static void DoCDrawMethodTagList(const void *hook, const void *rp, const struct TagItem *tags)
{
    renders++;
    CHECK(!hook);
}

#include "callback_vectors.inc"

int main(void)
{
    regs.a[0] = OBJECT;
    regs.a[1] = LIST;
    item(LIST, VTAG_ALPHAHOOK_SET, CODE);
    item(LIST + 8, TAG_MORE, MORE);
    item(MORE, VTAG_COMPOSITING_GET, 0);
    item(MORE + 8, VTAG_ALPHAHOOK_GET, 9);
    item(MORE + 16, VTAG_ALPHAHOOK_SET, 0);
    item(MORE + 24, VTAG_NEXTBUF_CM, OBJECT);
    item(MORE + 32, TAG_DONE, 0);
    CHECK(CALL(graphics_708) == 7 && clears == 1);
    CHECK(m68k_read32(&state, LIST) == VTAG_ALPHAHOOK_SET);
    CHECK(m68k_read32(&state, LIST + 4) == CODE);
    CHECK(m68k_read32(&state, MORE) == VTAG_COMPOSITING_SET);
    CHECK(m68k_read32(&state, MORE + 4) == 23);
    CHECK(m68k_read32(&state, MORE + 8) == VTAG_ALPHAHOOK_GET);
    CHECK(m68k_read32(&state, MORE + 12) == 0);
    CHECK(m68k_read32(&state, MORE + 28) == OBJECT);

    regs.a[0] = CODE;
    regs.a[1] = OBJECT;
    CHECK(!CALL(graphics_648) && !driver_clears);
    regs.a[0] = 0;
    CHECK(!CALL(graphics_648) && !driver_clears);
    regs.a[0] = OBJECT;
    regs.a[3] = CODE;
    CHECK(!CALL(graphics_1194));
    regs.a[1] = CODE;
    CHECK((LONG)CALL(graphics_1200) == -1);
    regs.a[0] = CODE;
    regs.a[1] = OBJECT;
    CHECK(!CALL(cybergraphics_156));
    CHECK(!renders);
    return failures != 0;
}
