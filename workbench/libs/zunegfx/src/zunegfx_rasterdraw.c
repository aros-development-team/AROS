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

/* The points' bounding box, which brush coordinates are relative to */
static void bounds(const struct ZunePoint *points, UWORD count, WORD *x, WORD *y, UWORD *w, UWORD *h)
{
    WORD min_x = points[0].x, min_y = points[0].y, max_x = min_x, max_y = min_y;
    UWORD i;

    for (i = 1; i < count; i++)
    {
        if (points[i].x < min_x)
            min_x = points[i].x;
        if (points[i].y < min_y)
            min_y = points[i].y;
        if (points[i].x > max_x)
            max_x = points[i].x;
        if (points[i].y > max_y)
            max_y = points[i].y;
    }
    *x = min_x;
    *y = min_y;
    *w = max_x - min_x;
    *h = max_y - min_y;
}

void ZuneRasterDrawShape(struct RenderContext *rctx, const struct ZuneRasterSurface *surface,
                         const struct ZuneRasterClip *clip, const struct ZuneRasterShape *shape,
                         struct ZuneBrush *fill_brush, struct InternalColor *border_color,
                         BOOL antialias)
{
    struct ZuneRasterPaint paint, border, *fill = NULL;
    struct ZunePaint brush, stroke;

    if (fill_brush && ZuneResolvePaint(rctx, fill_brush, shape->x, shape->y, shape->width,
                                       shape->height, &brush))
    {
        ZunePaint_ForRaster(&brush, &paint);
        fill = &paint;
    }
    if (border_color)
    {
        if (rctx->stroke_brush && ZuneResolvePaint(rctx, rctx->stroke_brush, shape->x, shape->y,
                                                   shape->width, shape->height, &stroke))
            ZunePaint_ForRaster(&stroke, &border);
        else
        {
            border.argb = color_argb(border_color);
            border.sample = NULL;
        }
    }

    ZuneRaster_Shape(surface, shape, fill, border_color ? &border : NULL, antialias, clip);
}

void ZuneRasterDrawPolygon(struct RenderContext *rctx, const struct ZuneRasterSurface *surface,
                           const struct ZuneRasterClip *clip, const struct ZunePoint *points,
                           UWORD count, struct ZuneBrush *brush, BOOL antialias)
{
    struct ZuneRasterPoint stack_pts[32], *pts;
    struct ZuneRasterPaint paint;
    struct ZunePaint resolved;
    WORD x, y;
    UWORD w, h;

    if (!points || count < 3 || !brush)
        return;

    bounds(points, count, &x, &y, &w, &h);
    if (!ZuneResolvePaint(rctx, brush, x, y, w, h, &resolved) ||
        !(pts = raster_points(points, count, stack_pts, 32)))
        return;

    ZunePaint_ForRaster(&resolved, &paint);
    ZuneRaster_Polygon(surface, pts, count, &paint, antialias, clip);

    if (pts != stack_pts)
        free(pts);
}

void ZuneRasterDrawStroke(struct RenderContext *rctx, const struct ZuneRasterSurface *surface,
                          const struct ZuneRasterClip *clip, const struct ZunePoint *points,
                          UWORD count, UWORD width, struct InternalColor *color, BOOL antialias)
{
    struct ZuneRasterPoint stack_pts[32], *pts;
    struct ZuneRasterPaint paint = { 0, NULL, NULL };
    struct ZunePaint stroke;
    WORD x, y;
    UWORD w, h;

    if (!points || count < 2 || !color || !(pts = raster_points(points, count, stack_pts, 32)))
        return;

    bounds(points, count, &x, &y, &w, &h);
    if (rctx->stroke_brush && ZuneResolvePaint(rctx, rctx->stroke_brush, x, y, w, h, &stroke))
        ZunePaint_ForRaster(&stroke, &paint);
    else
        paint.argb = color_argb(color);
    ZuneRaster_Stroke(surface, pts, count, width, &paint, antialias, clip);

    if (pts != stack_pts)
        free(pts);
}
