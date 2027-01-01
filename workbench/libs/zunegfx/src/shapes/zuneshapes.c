/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    ZuneGfx Library - Unified shape and texture drawing

    One call per shape; the style carries fill, border, radius and
    antialiasing.
*/

#include <aros/libcall.h>
#include <exec/types.h>

#include "libraries/zunegfx.h"

#define DEBUG 0
#include <aros/debug.h>

#include "../backends/backend_interface.h"
#include "../zunegfx_intern.h"
#include "../texture/texture_intern.h"

/*****************************************************************************

    NAME */
AROS_LH3(void, ZuneDrawRect,

/*  SYNOPSIS */
         AROS_LHA(struct RenderContext *, rctx, A0),
         AROS_LHA(const struct ZuneRect *, rect, A1),
         AROS_LHA(const struct ZuneShapeStyle *, style, A2),

/*  LOCATION */
         struct Library *, ZuneGfxBase, 130, zunegfx)

/*  FUNCTION
    Draws a rectangle, optionally with rounded corners, filled with
    style->fill and bordered by a stroke of stroke_width.

INPUTS
    rctx  - RenderContext
    rect  - Position and size; nothing is drawn if either side is 0
    style - fill, stroke_color or stroke, stroke_width (0 = no border),
            corner_radius, clip and ZUNE_SHAPE_ANTIALIAS

RESULT
    None

SEE ALSO
    ZuneDrawCircle(), ZuneDrawEllipse()

*****************************************************************************/
{
    AROS_LIBFUNC_INIT

    struct InternalColor border;
    struct InternalColor *border_ptr = NULL;
    struct ZuneBrush *fill;
    BOOL aa;

    if (!ValidateRenderContext(rctx) || !rect || !style)
        return;
    if (rect->width == 0 || rect->height == 0)
        return;

    fill = (struct ZuneBrush *)style->fill;
    aa = (style->flags & ZUNE_SHAPE_ANTIALIAS) != 0;

    if (style->stroke_width > 0) {
        border = ZuneColorToInternal(rctx, style->stroke_color,
                                     rctx->pixel_format);
        border_ptr = &border;
    }

    if (!fill && !border_ptr)
        return;

    rctx->shape_clip = style->clip;
    rctx->stroke_brush = style->stroke;
    ZUNE_BACKEND_CALL(rctx, DrawRectangle, rect->x, rect->y, rect->width,
                      rect->height, (UBYTE)style->stroke_width,
                      style->corner_radius, fill, border_ptr,
                      fill != NULL, aa);
    rctx->shape_clip = NULL;
    rctx->stroke_brush = NULL;

    AROS_LIBFUNC_EXIT
}

/*****************************************************************************

    NAME */
AROS_LH4(void, ZuneDrawCircle,

/*  SYNOPSIS */
         AROS_LHA(struct RenderContext *, rctx, A0),
         AROS_LHA(const struct ZunePoint *, center, A1),
         AROS_LHA(UWORD, radius, D0),
         AROS_LHA(const struct ZuneShapeStyle *, style, A2),

/*  LOCATION */
         struct Library *, ZuneGfxBase, 131, zunegfx)

/*  FUNCTION
    Draws a circle filled with style->fill and bordered by a stroke of
    stroke_width.

INPUTS
    rctx   - RenderContext
    center - Centre of the circle
    radius - Radius in pixels; 0 draws nothing
    style  - fill, stroke_color or stroke, stroke_width (0 = no border),
             clip and ZUNE_SHAPE_ANTIALIAS

RESULT
    None

SEE ALSO
    ZuneDrawRect(), ZuneDrawEllipse()

*****************************************************************************/
{
    AROS_LIBFUNC_INIT

    struct InternalColor border;
    struct InternalColor *border_ptr = NULL;
    struct ZuneBrush *fill;
    BOOL aa;

    if (!ValidateRenderContext(rctx) || !center || !style || radius == 0)
        return;

    fill = (struct ZuneBrush *)style->fill;
    aa = (style->flags & ZUNE_SHAPE_ANTIALIAS) != 0;

    if (style->stroke_width > 0) {
        border = ZuneColorToInternal(rctx, style->stroke_color,
                                     rctx->pixel_format);
        border_ptr = &border;
    }

    if (!fill && !border_ptr)
        return;

    rctx->shape_clip = style->clip;
    rctx->stroke_brush = style->stroke;
    ZUNE_BACKEND_CALL(rctx, DrawCircle, center->x, center->y, radius,
                      (UBYTE)style->stroke_width, fill, border_ptr,
                      fill != NULL, aa);
    rctx->shape_clip = NULL;
    rctx->stroke_brush = NULL;

    AROS_LIBFUNC_EXIT
}

/*****************************************************************************

    NAME */
AROS_LH3(void, ZuneDrawEllipse,

/*  SYNOPSIS */
         AROS_LHA(struct RenderContext *, rctx, A0),
         AROS_LHA(const struct ZuneRect *, rect, A1),
         AROS_LHA(const struct ZuneShapeStyle *, style, A2),

/*  LOCATION */
         struct Library *, ZuneGfxBase, 133, zunegfx)

/*  FUNCTION
    Draws the ellipse filling rect, filled with style->fill and bordered by
    a stroke of stroke_width.

INPUTS
    rctx  - RenderContext
    rect  - Bounding box; nothing is drawn if either side is 0
    style - fill, stroke_color or stroke, stroke_width (0 = no border),
            clip and ZUNE_SHAPE_ANTIALIAS

RESULT
    None

SEE ALSO
    ZuneDrawRect(), ZuneDrawCircle()

*****************************************************************************/
{
    AROS_LIBFUNC_INIT

    struct InternalColor border;
    struct InternalColor *border_ptr = NULL;
    struct ZuneBrush *fill;

    if (!ValidateRenderContext(rctx) || !rect || !style || !rect->width || !rect->height)
        return;

    fill = (struct ZuneBrush *)style->fill;
    if (style->stroke_width > 0) {
        border = ZuneColorToInternal(rctx, style->stroke_color,
                                     rctx->pixel_format);
        border_ptr = &border;
    }
    if (!fill && !border_ptr)
        return;

    rctx->shape_clip = style->clip;
    rctx->stroke_brush = style->stroke;
    ZUNE_BACKEND_CALL(rctx, DrawOval, rect->x, rect->y, rect->width, rect->height,
                      (UBYTE)style->stroke_width, fill, border_ptr, fill != NULL,
                      (style->flags & ZUNE_SHAPE_ANTIALIAS) != 0);
    rctx->shape_clip = NULL;
    rctx->stroke_brush = NULL;

    AROS_LIBFUNC_EXIT
}

/*****************************************************************************

    NAME */
AROS_LH4(void, ZuneDrawTextureStyled,

/*  SYNOPSIS */
         AROS_LHA(struct RenderContext *, rctx, A0),
         AROS_LHA(struct ZuneTexture *, texture, A1),
         AROS_LHA(const struct ZuneRect *, dest, A2),
         AROS_LHA(const struct ZuneTextureStyle *, style, A3),

/*  LOCATION */
         struct Library *, ZuneGfxBase, 132, zunegfx)

/*  FUNCTION
    Draws a texture, or part of it, into dest: scaled, or tiled with
    ZUNE_TEXTURE_TILE, optionally tinted, rounded and clipped.

INPUTS
    rctx    - RenderContext
    texture - Texture to draw
    dest    - Destination; a width or height of 0 takes the source's
    style   - source rectangle, tint, corner_radius, clip and flags
              (ZUNE_TEXTURE_TILE, ZUNE_TEXTURE_ANTIALIAS); may be NULL

RESULT
    None

*****************************************************************************/
{
    AROS_LIBFUNC_INIT

    static const struct ZuneTextureStyle plain = { NULL, 0, 0, 0, NULL };
    struct InternalColor tint;
    struct InternalColor *tint_ptr = NULL;
    WORD src_x = 0, src_y = 0;
    UWORD src_w, src_h, dst_w, dst_h;

    if (!ValidateRenderContext(rctx) || !texture || !dest)
        return;
    if (!ValidateTexture(texture))
        return;

    if (!style)
        style = &plain;

    src_w = texture->width;
    src_h = texture->height;
    if (src_w == 0 || src_h == 0)
        return;

    if (style->source) {
        src_x = style->source->x;
        src_y = style->source->y;
        if (style->source->width)
            src_w = style->source->width;
        if (style->source->height)
            src_h = style->source->height;
    }

    /* A dest without an extent takes the source's */
    dst_w = dest->width ? dest->width : src_w;
    dst_h = dest->height ? dest->height : src_h;

    if (style->tint) {
        tint = ZuneColorToInternal(rctx, style->tint, rctx->pixel_format);
        tint_ptr = &tint;
    }

    /* Rounded or clipped: the fill of a rectangle, which the rasteriser
     * and the SDF shader round and clip like any shape */
    if ((style->corner_radius || style->clip) && texture->format == ZUNE_TEXTURE_FORMAT_ARGB32) {
        struct ZuneBrush brush = { ZUNE_BRUSH_TYPE_TEXTURE };

        brush.flags = (style->flags & ZUNE_TEXTURE_TILE) ? 0 : ZUNE_BRUSH_SCALE;
        brush.data.texture.texture = texture;
        brush.data.texture.source = (struct ZuneRect){ src_x, src_y, src_w, src_h };
        brush.data.texture.wrap_u = ZUNE_BRUSH_WRAP_REPEAT;
        brush.data.texture.wrap_v = ZUNE_BRUSH_WRAP_REPEAT;
        if (tint_ptr)
            brush.data.texture.tint = ((ULONG)tint.a << 24) | ((ULONG)tint.r << 16) |
                                      ((ULONG)tint.g << 8) | tint.b;

        rctx->shape_clip = style->clip;
        ZUNE_BACKEND_CALL(rctx, DrawRectangle, dest->x, dest->y, dst_w, dst_h, 0,
                          style->corner_radius, &brush, NULL, TRUE,
                          (style->flags & ZUNE_TEXTURE_ANTIALIAS) != 0);
        rctx->shape_clip = NULL;
        return;
    }

    if (style->flags & ZUNE_TEXTURE_TILE) {
        ZuneBackend *backend = ZuneGetRenderContextBackend(rctx);
        UWORD tx, ty;

        if (backend && backend->ops && backend->ops->DrawTextureTiled &&
            backend->ops->DrawTextureTiled(rctx, texture, dest->x, dest->y, dst_w, dst_h,
                                           src_x, src_y, src_w, src_h, tint_ptr))
            return;

        /* Lay the tiles one by one, the last row and column cut short */
        for (ty = 0; ty < dst_h; ty += src_h) {
            UWORD h = (dst_h - ty < src_h) ? dst_h - ty : src_h;

            for (tx = 0; tx < dst_w; tx += src_w) {
                UWORD w = (dst_w - tx < src_w) ? dst_w - tx : src_w;

                ZUNE_BACKEND_CALL(rctx, DrawTexture, texture, dest->x + tx, dest->y + ty,
                                  w, h, src_x, src_y, w, h, tint_ptr);
            }
        }
        return;
    }

    ZUNE_BACKEND_CALL(rctx, DrawTexture, texture, dest->x, dest->y, dst_w,
                      dst_h, src_x, src_y, src_w, src_h, tint_ptr);

    AROS_LIBFUNC_EXIT
}
