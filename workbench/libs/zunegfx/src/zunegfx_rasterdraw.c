/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    ZuneGfx Library - draw calls handed to the rasteriser

    Turns the backend interface's arguments into the rasteriser's, so every
    backend that draws through it gets the same geometry and paint. The
    backend only supplies the surface and its clip.
*/

#include <exec/types.h>
#include <stdlib.h>

#include "include/zunegfx.h"
#include "zunegfx_intern.h"
#include "raster/zune_paint.h"

static ULONG color_argb(const struct InternalColor *c)
{
    return ((ULONG)c->a << 24) | ((ULONG)c->r << 16) | ((ULONG)c->g << 8) | c->b;
}

/* The points as floats; NULL if there is no memory for them */
static struct ZuneRasterPoint *raster_points(const struct ZunePoint *points, UWORD count,
                                             struct ZuneRasterPoint *stack, UWORD stack_count)
{
    struct ZuneRasterPoint *pts = stack;
    UWORD i;

    if (count > stack_count && !(pts = malloc(count * sizeof(*pts))))
        return NULL;
    for (i = 0; i < count; i++)
    {
        pts[i].x = points[i].x;
        pts[i].y = points[i].y;
    }
    return pts;
}

void ZuneRasterDrawShape(struct RenderContext *rctx, const struct ZuneRasterSurface *surface,
                         const struct ZuneRasterClip *clip, const struct ZuneRasterShape *shape,
                         struct ZuneBrush *fill_brush, struct InternalColor *border_color,
                         BOOL antialias)
{
    struct ZuneRasterPaint paint, *fill = NULL;
    struct ZunePaint brush;
    ULONG border_argb = 0;

    if (fill_brush && ZuneResolvePaint(rctx, fill_brush, shape->x, shape->y, &brush))
    {
        ZunePaint_ForRaster(&brush, &paint);
        fill = &paint;
    }
    if (border_color)
        border_argb = color_argb(border_color);

    ZuneRaster_Shape(surface, shape, fill, border_color ? &border_argb : NULL, antialias, clip);
}

void ZuneRasterDrawPolygon(struct RenderContext *rctx, const struct ZuneRasterSurface *surface,
                           const struct ZuneRasterClip *clip, const struct ZunePoint *points,
                           UWORD count, struct ZuneBrush *brush, BOOL antialias)
{
    struct ZuneRasterPoint stack_pts[32], *pts;
    struct ZuneRasterPaint paint;
    struct ZunePaint resolved;
    WORD min_x, min_y;
    UWORD i;

    if (!points || count < 3 || !brush)
        return;

    /* Brush coordinates are relative to the bounding box */
    min_x = points[0].x;
    min_y = points[0].y;
    for (i = 1; i < count; i++)
    {
        if (points[i].x < min_x)
            min_x = points[i].x;
        if (points[i].y < min_y)
            min_y = points[i].y;
    }
    if (!ZuneResolvePaint(rctx, brush, min_x, min_y, &resolved) ||
        !(pts = raster_points(points, count, stack_pts, 32)))
        return;

    ZunePaint_ForRaster(&resolved, &paint);
    ZuneRaster_Polygon(surface, pts, count, &paint, antialias, clip);

    if (pts != stack_pts)
        free(pts);
}

void ZuneRasterDrawStroke(const struct ZuneRasterSurface *surface,
                          const struct ZuneRasterClip *clip, const struct ZunePoint *points,
                          UWORD count, UWORD width, struct InternalColor *color, BOOL antialias)
{
    struct ZuneRasterPoint stack_pts[32], *pts;
    struct ZuneRasterPaint paint = { 0, NULL, NULL };

    if (!points || count < 2 || !color || !(pts = raster_points(points, count, stack_pts, 32)))
        return;

    paint.argb = color_argb(color);
    ZuneRaster_Stroke(surface, pts, count, width, &paint, antialias, clip);

    if (pts != stack_pts)
        free(pts);
}
