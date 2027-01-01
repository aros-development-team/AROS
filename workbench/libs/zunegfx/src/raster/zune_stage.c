/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    ZuneGfx Library - a rasteriser surface for a GPU
*/

#include <stdlib.h>
#include <string.h>

#include "zune_stage.h"

/* The stage outlives the program that grew it: on AROS, malloc() memory
 * belongs to that program and goes when it exits */
#ifdef __AROS__
#include <proto/exec.h>
#define stage_alloc(n)  AllocVec(n, MEMF_ANY)
#define stage_free(p)   FreeVec(p)
#else
#define stage_alloc(n)  malloc(n)
#define stage_free(p)   free(p)
#endif

static void stage_extent(struct ZuneStage *st, WORD x0, WORD y0, WORD x1, WORD y1)
{
    unsigned long need = (unsigned long)(x1 - x0 + 1) * (y1 - y0 + 1);

    if (need > st->cap)
    {
        stage_free(st->rgba);
        stage_free(st->row_used);
        st->rgba = stage_alloc(need * 4);
        st->row_used = stage_alloc(need);   /* rows <= pixels */
        st->cap = st->rgba && st->row_used ? need : 0;
    }
    st->x0 = x0;
    st->y0 = y0;
    st->w = st->cap ? x1 - x0 + 1 : 0;
    st->h = st->cap ? y1 - y0 + 1 : 0;
    if (st->h)
        memset(st->row_used, 0, st->h);
    st->bx0 = st->by0 = 0x7FFF;
    st->bx1 = st->by1 = -0x8000;
}

static void stage_begin(void *ctx, WORD x0, WORD y0, WORD x1, WORD y1)
{
    struct ZuneStage *st = ctx;

    if (!st->fixed)
        stage_extent(st, x0, y0, x1, y1);
}

/* The row's pixels from x on, cleared on first use; NULL outside the extent */
static UBYTE *stage_row(struct ZuneStage *st, WORD x, WORD y, UWORD len)
{
    LONG row = y - st->y0, col = x - st->x0;

    if (row < 0 || row >= st->h || col < 0 || col + len > st->w || !len)
        return NULL;
    if (!st->row_used[row])
    {
        memset(st->rgba + (unsigned long)row * st->w * 4, 0, (unsigned long)st->w * 4);
        st->row_used[row] = 1;
    }
    if (x < st->bx0) st->bx0 = x;
    if (x + len - 1 > st->bx1) st->bx1 = x + len - 1;
    if (y < st->by0) st->by0 = y;
    if (y > st->by1) st->by1 = y;
    return st->rgba + ((unsigned long)row * st->w + col) * 4;
}

static void stage_fill_rect(void *ctx, WORD x, WORD y, UWORD w, UWORD h, ULONG argb)
{
    struct ZuneStage *st = ctx;
    UBYTE *p;
    UWORD i, j;

    if (st->fill_rect)
    {
        st->fill_rect(st->ctx, x, y, w, h, argb);
        return;
    }
    for (j = 0; j < h; j++)
        if ((p = stage_row(st, x, y + j, w)))
            for (i = 0; i < w; i++, p += 4)
            {
                p[0] = argb >> 16;
                p[1] = argb >> 8;
                p[2] = argb;
                p[3] = 0xFF;
            }
}

static void stage_composite_span(void *ctx, WORD x, WORD y, UWORD len, const ULONG *argb)
{
    struct ZuneStage *st = ctx;
    UBYTE *p = stage_row(st, x, y, len);
    UWORD i;

    if (!p)
        return;
    /* Premultiplied, over what earlier shapes left */
    for (i = 0; i < len; i++, p += 4)
    {
        ULONG c = argb[i], a = c >> 24, k = 255 - a;
        ULONG r = (((c >> 16) & 0xFF) * a + 127) / 255;
        ULONG g = (((c >> 8) & 0xFF) * a + 127) / 255;
        ULONG b = ((c & 0xFF) * a + 127) / 255;

        if (k && p[3])
        {
            r += (p[0] * k + 127) / 255;
            g += (p[1] * k + 127) / 255;
            b += (p[2] * k + 127) / 255;
            a += (p[3] * k + 127) / 255;
        }
        p[0] = r;
        p[1] = g;
        p[2] = b;
        p[3] = a;
    }
}

void ZuneStage_Surface(struct ZuneStage *stage, struct ZuneRasterSurface *surface)
{
    surface->ctx = stage;
    surface->begin = stage_begin;
    surface->fill_rect = stage_fill_rect;
    surface->composite_span = stage_composite_span;
    surface->finish = NULL;
}

BOOL ZuneStage_Finish(struct ZuneStage *stage)
{
    WORD y;

    if (!stage->cap || stage->bx0 > stage->bx1)
        return FALSE;
    /* Rows inside the box that no span touched still hold old pixels */
    for (y = stage->by0; y <= stage->by1; y++)
        if (!stage->row_used[y - stage->y0])
            memset(stage->rgba + (unsigned long)(y - stage->y0) * stage->w * 4, 0,
                   (unsigned long)stage->w * 4);
    return TRUE;
}

const UBYTE *ZuneStage_Box(const struct ZuneStage *stage)
{
    return stage->rgba + ((unsigned long)(stage->by0 - stage->y0) * stage->w +
                          (stage->bx0 - stage->x0)) * 4;
}

BOOL ZuneStage_Extent(struct ZuneStage *stage, WORD x0, WORD y0, WORD x1, WORD y1)
{
    stage_extent(stage, x0, y0, x1, y1);
    stage->fixed = stage->w != 0;
    return stage->fixed;
}

void ZuneStage_Reset(struct ZuneStage *stage)
{
    if (stage->bx0 <= stage->bx1)
        memset(stage->row_used + (stage->by0 - stage->y0), 0, stage->by1 - stage->by0 + 1);
    stage->bx0 = stage->by0 = 0x7FFF;
    stage->bx1 = stage->by1 = -0x8000;
}

void ZuneStage_Free(struct ZuneStage *stage)
{
    stage_free(stage->rgba);
    stage_free(stage->row_used);
    stage->rgba = NULL;
    stage->row_used = NULL;
    stage->cap = 0;
    stage->fixed = FALSE;
}
