#ifndef ZUNE_PAINT_H
#define ZUNE_PAINT_H

/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    ZuneGfx Library - fills resolved to plain data

    A ZuneBrush depends on the RenderContext (pens, the colour map) and on the
    shape it fills, since gradient and texture coordinates are relative to the
    shape. The library resolves it once per draw into a ZunePaint, which every
    backend then samples the same way, a row at a time.

    Plain C with no AROS calls, like the rasteriser.
*/

#include <exec/types.h>

#include "zune_raster.h"

/* Same layout as struct ZuneGradientStop */
struct ZunePaintStop
{
    float position;
    ULONG argb;
};

enum
{
    ZUNE_PAINT_SOLID,
    ZUNE_PAINT_LINEAR,
    ZUNE_PAINT_RADIAL,
    ZUNE_PAINT_TEXTURE,
    ZUNE_PAINT_PATTERN
};

/* Same values as enum ZuneBrushWrapMode */
enum
{
    ZUNE_PAINT_WRAP_CLAMP,
    ZUNE_PAINT_WRAP_REPEAT,
    ZUNE_PAINT_WRAP_MIRROR
};

/* Colours are logical 0xAARRGGBB; gradients are sampled at pixel centres */
struct ZunePaint
{
    UBYTE kind;
    ULONG argb;                         /* SOLID */

    /* LINEAR: t = (px - x0) * dx + (py - y0) * dy
     * RADIAL: t = |(px, py) - (x0, y0)| * inv_r */
    float x0, y0, dx, dy, inv_r;
    const struct ZunePaintStop *stops;
    UWORD stop_count;

    /* TEXTURE: an ARGB32 image, bytes A R G B, the source rectangle
     * (sx, sy, sw, sh) repeated from the shape's top left (ox, oy) as
     * wrap_u/wrap_v say, or with dw set stretched over dw x dh, each pixel
     * taking the texel under its centre. A tint multiplies every channel. */
    const UBYTE *texels;
    ULONG pitch;                        /* in bytes */
    WORD sx, sy, ox, oy;
    UWORD sw, sh, dw, dh;
    UBYTE wrap_u, wrap_v;
    ULONG tint;                         /* 0 = none */

    /* PATTERN: two rows of 16 bits, bit 15 leftmost, repeated from (ox, oy) */
    UWORD bits[2];
    ULONG fg, bg;
};

/* The paint for len pixels of row y from x on. The signature matches the
 * rasteriser's sample callback, with the ZunePaint as its context. */
void ZunePaint_Row(void *paint, WORD x, WORD y, UWORD len, ULONG *argb);

/* Hands a paint to the rasteriser: a solid colour directly, anything else
 * sampled per row */
static inline void ZunePaint_ForRaster(struct ZunePaint *paint, struct ZuneRasterPaint *out)
{
    out->argb = paint->kind == ZUNE_PAINT_SOLID ? paint->argb : 0;
    out->sample = paint->kind == ZUNE_PAINT_SOLID ? NULL : ZunePaint_Row;
    out->ctx = paint;
}

#endif /* ZUNE_PAINT_H */
