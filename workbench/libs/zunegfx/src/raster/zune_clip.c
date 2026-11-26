/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    ZuneGfx Library - a clip region on a rasteriser surface
*/

#include "zune_clip.h"

BOOL ZuneClip_Bounds(struct ZuneRasterClip *clip, const struct Region *region)
{
    const struct Rectangle *b;

    if (!region)
        return TRUE;
    if (!region->RegionRectangle)
        return FALSE;
    b = &region->bounds;
    if (b->MinX > clip->x0) clip->x0 = b->MinX;
    if (b->MinY > clip->y0) clip->y0 = b->MinY;
    if (b->MaxX < clip->x1) clip->x1 = b->MaxX;
    if (b->MaxY < clip->y1) clip->y1 = b->MaxY;
    return clip->x0 <= clip->x1 && clip->y0 <= clip->y1;
}

BOOL ZuneClip_Box(struct ZuneRasterClip *clip, WORD x, WORD y, UWORD w, UWORD h)
{
    if (x > clip->x0) clip->x0 = x;
    if (y > clip->y0) clip->y0 = y;
    if (x + w - 1 < clip->x1) clip->x1 = x + w - 1;
    if (y + h - 1 < clip->y1) clip->y1 = y + h - 1;
    return w && h && clip->x0 <= clip->x1 && clip->y0 <= clip->y1;
}

BOOL ZuneClip_IsComplex(const struct Region *region)
{
    return region && region->RegionRectangle && region->RegionRectangle->Next;
}

BOOL ZuneClip_Contains(const struct Region *region, WORD x, WORD y)
{
    const struct RegionRectangle *r;

    if (!region)
        return TRUE;
    if (x < region->bounds.MinX || x > region->bounds.MaxX ||
        y < region->bounds.MinY || y > region->bounds.MaxY)
        return FALSE;
    x -= region->bounds.MinX;
    y -= region->bounds.MinY;
    for (r = region->RegionRectangle; r && r->bounds.MinY <= y; r = r->Next)
        if (y <= r->bounds.MaxY && x >= r->bounds.MinX && x <= r->bounds.MaxX)
            return TRUE;
    return FALSE;
}

/*
 * Region rectangles are relative to the region's bounds and sorted by their
 * top, so the walk ends at the first one below the last row (y1).
 */
#define RECT_LOOP(cs, r, ox, oy, y1) \
    WORD ox = (cs)->region->bounds.MinX, oy = (cs)->region->bounds.MinY; \
    for (r = (cs)->region->RegionRectangle; r && r->bounds.MinY + oy <= (y1); r = r->Next)

static void clip_fill_rect(void *ctx, WORD x, WORD y, UWORD w, UWORD h, ULONG argb)
{
    struct ZuneClipSurface *cs = ctx;
    const struct RegionRectangle *r;
    WORD x1 = x + w - 1, y1 = y + h - 1;

    RECT_LOOP(cs, r, ox, oy, y1)
    {
        WORD l = r->bounds.MinX + ox, t = r->bounds.MinY + oy;
        WORD rt = r->bounds.MaxX + ox, b = r->bounds.MaxY + oy;

        if (l < x) l = x;
        if (t < y) t = y;
        if (rt > x1) rt = x1;
        if (b > y1) b = y1;
        if (l <= rt && t <= b)
            cs->inner.fill_rect(cs->inner.ctx, l, t, rt - l + 1, b - t + 1, argb);
    }
}

static void clip_composite_span(void *ctx, WORD x, WORD y, UWORD len, const ULONG *argb)
{
    struct ZuneClipSurface *cs = ctx;
    const struct RegionRectangle *r;
    WORD x1 = x + len - 1;

    RECT_LOOP(cs, r, ox, oy, y)
    {
        WORD l = r->bounds.MinX + ox, rt = r->bounds.MaxX + ox;

        if (y > r->bounds.MaxY + oy)
            continue;
        if (l < x) l = x;
        if (rt > x1) rt = x1;
        if (l <= rt)
            cs->inner.composite_span(cs->inner.ctx, l, y, rt - l + 1, argb + (l - x));
    }
}

static void clip_begin(void *ctx, WORD x0, WORD y0, WORD x1, WORD y1)
{
    struct ZuneClipSurface *cs = ctx;

    cs->inner.begin(cs->inner.ctx, x0, y0, x1, y1);
}

static void clip_finish(void *ctx)
{
    struct ZuneClipSurface *cs = ctx;

    cs->inner.finish(cs->inner.ctx);
}

BOOL ZuneClip_Surface(struct ZuneClipSurface *cs, struct ZuneRasterSurface *surface,
                      struct ZuneRasterClip *clip, const struct Region *region)
{
    if (!ZuneClip_Bounds(clip, region))
        return FALSE;
    if (!ZuneClip_IsComplex(region))
        return TRUE;

    cs->inner = *surface;
    cs->region = region;
    surface->ctx = cs;
    surface->fill_rect = cs->inner.fill_rect ? clip_fill_rect : NULL;
    surface->composite_span = clip_composite_span;
    surface->begin = cs->inner.begin ? clip_begin : NULL;
    surface->finish = cs->inner.finish ? clip_finish : NULL;
    return TRUE;
}
