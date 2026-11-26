/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    ZuneGfx Library - resolving a ZuneBrush into a ZunePaint
*/

#include <exec/types.h>
#include <graphics/view.h>
#include <proto/graphics.h>
#include <stddef.h>

#include "include/zunegfx.h"
#include "zunegfx_intern.h"
#include "raster/zune_paint.h"

/* The stops are handed over as they are, so the two layouts must agree */
typedef char stop_layout_matches[(sizeof(struct ZunePaintStop) == sizeof(struct ZuneGradientStop) &&
                                  offsetof(struct ZunePaintStop, argb) == offsetof(struct ZuneGradientStop, color))
                                 ? 1 : -1];

/* Wrap modes are handed over as they are too */
typedef char wrap_modes_match[(ZUNE_BRUSH_WRAP_CLAMP == ZUNE_PAINT_WRAP_CLAMP &&
                               ZUNE_BRUSH_WRAP_REPEAT == ZUNE_PAINT_WRAP_REPEAT &&
                               ZUNE_BRUSH_WRAP_MIRROR == ZUNE_PAINT_WRAP_MIRROR) ? 1 : -1];

static ULONG pen_argb(struct ColorMap *cm, LONG pen)
{
    ULONG rgb[3];

    GetRGB32(cm, pen, 1, rgb);
    return 0xFF000000 | ((rgb[0] >> 24) << 16) | ((rgb[1] >> 24) << 8) | (rgb[2] >> 24);
}

/*
 * Resolves brush for a shape whose top left is (x, y), width x height:
 * gradient and texture coordinates in a brush are relative to that corner,
 * and a ZUNE_BRUSH_SCALE texture is stretched over the size. FALSE if the brush
 * cannot be drawn (no stops, an invalid texture, no colour map for pens).
 */
BOOL ZuneResolvePaint(struct RenderContext *rctx, const struct ZuneBrush *brush, WORD x, WORD y,
                      UWORD width, UWORD height, struct ZunePaint *paint)
{
    struct InternalColor ic;

    if (!brush || !paint)
        return FALSE;

    paint->ox = x;
    paint->oy = y;

    switch (brush->type)
    {
    case ZUNE_BRUSH_TYPE_SOLID:
    case ZUNE_BRUSH_TYPE_PEN:
        if (!ZuneBrushToInternalColor(rctx, brush, &ic))
            return FALSE;
        paint->kind = ZUNE_PAINT_SOLID;
        paint->argb = ((ULONG)ic.a << 24) | ((ULONG)ic.r << 16) | ((ULONG)ic.g << 8) | ic.b;
        return TRUE;

    case ZUNE_BRUSH_TYPE_LINEAR_GRADIENT:
    {
        float vx = brush->data.linear.end.x - brush->data.linear.start.x;
        float vy = brush->data.linear.end.y - brush->data.linear.start.y;
        float len2 = vx * vx + vy * vy;

        if (!brush->data.linear.stops || !brush->data.linear.stop_count)
            return FALSE;
        paint->kind = ZUNE_PAINT_LINEAR;
        paint->x0 = x + brush->data.linear.start.x;
        paint->y0 = y + brush->data.linear.start.y;
        paint->dx = len2 > 0.0f ? vx / len2 : 0.0f;
        paint->dy = len2 > 0.0f ? vy / len2 : 0.0f;
        paint->stops = (const struct ZunePaintStop *)brush->data.linear.stops;
        paint->stop_count = brush->data.linear.stop_count;
        return TRUE;
    }

    case ZUNE_BRUSH_TYPE_RADIAL_GRADIENT:
        if (!brush->data.radial.stops || !brush->data.radial.stop_count || !brush->data.radial.radius)
            return FALSE;
        paint->kind = ZUNE_PAINT_RADIAL;
        paint->x0 = x + brush->data.radial.center.x;
        paint->y0 = y + brush->data.radial.center.y;
        paint->inv_r = 1.0f / brush->data.radial.radius;
        paint->stops = (const struct ZunePaintStop *)brush->data.radial.stops;
        paint->stop_count = brush->data.radial.stop_count;
        return TRUE;

    case ZUNE_BRUSH_TYPE_TEXTURE:
    case ZUNE_BRUSH_TYPE_DATATYPE:
    {
        BOOL plain = brush->type == ZUNE_BRUSH_TYPE_TEXTURE;
        struct ZuneTexture *tex = plain ? brush->data.texture.texture : brush->data.datatype.texture;
        const struct ZuneRect *src = plain ? &brush->data.texture.source : &brush->data.datatype.source;

        /* Texels are read as ARGB32; other formats are not */
        if (!tex || !tex->valid || !tex->pixel_data || tex->format != ZUNE_TEXTURE_FORMAT_ARGB32)
            return FALSE;
        paint->kind = ZUNE_PAINT_TEXTURE;
        paint->texels = tex->pixel_data;
        paint->pitch = tex->pitch;
        paint->sx = src->x;
        paint->sy = src->y;
        paint->sw = src->width ? src->width : tex->width;
        paint->sh = src->height ? src->height : tex->height;
        if (paint->sx < 0 || paint->sy < 0 || !paint->sw || !paint->sh ||
            paint->sx + paint->sw > tex->width || paint->sy + paint->sh > tex->height)
            return FALSE;
        paint->wrap_u = plain ? brush->data.texture.wrap_u : brush->data.datatype.wrap_u;
        paint->wrap_v = plain ? brush->data.texture.wrap_v : brush->data.datatype.wrap_v;
        paint->dw = paint->dh = 0;
        if ((brush->flags & ZUNE_BRUSH_SCALE) && width && height)
        {
            paint->dw = width;
            paint->dh = height;
        }
        paint->tint = plain ? brush->data.texture.tint : 0;
        return TRUE;
    }

    case ZUNE_BRUSH_TYPE_PATTERN:
    {
        struct ColorMap *cm = brush->data.pattern.colormap ? brush->data.pattern.colormap
                                                           : (rctx ? rctx->colormap : NULL);

        if (!cm || !brush->data.pattern.pattern)
            return FALSE;
        paint->kind = ZUNE_PAINT_PATTERN;
        paint->bits[0] = brush->data.pattern.pattern[0];
        paint->bits[1] = brush->data.pattern.pattern[1];
        paint->fg = pen_argb(cm, brush->data.pattern.fg_pen);
        paint->bg = pen_argb(cm, brush->data.pattern.bg_pen);
        return TRUE;
    }

    default:
        return FALSE;
    }
}
