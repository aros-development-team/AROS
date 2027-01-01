/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    Shared by the rasteriser tests: a memory surface for ZuneRaster_Shape, and
    the GLSL rounded-rect shader transcribed to C as the reference.
*/

#ifndef RASTER_TEST_H
#define RASTER_TEST_H

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "zune_raster.h"

#define CW 120
#define CH 90

struct Canvas
{
    ULONG px[CH][CW];
    UBYTE writes[CH][CW];
    struct ZuneRasterClip extent;   /* from begin */
    int fills, spans, overflow;
};

static inline ULONG argb(UBYTE a, UBYTE r, UBYTE g, UBYTE b)
{
    return ((ULONG)a << 24) | ((ULONG)r << 16) | ((ULONG)g << 8) | b;
}

/* Source over destination, straight alpha; the same rule as the cybergfx surface */
static inline ULONG over(ULONG dst, ULONG src)
{
    ULONG sa = src >> 24, da = dst >> 24, inv, oa;
    ULONG out = 0;
    int shift;

    if (sa == 0)
        return dst;
    if (sa == 255)
        return src;
    inv = 255 - sa;
    oa = sa * 255 + da * inv;
    for (shift = 0; shift <= 16; shift += 8)
        out |= ((((src >> shift) & 0xFF) * sa * 255 + ((dst >> shift) & 0xFF) * da * inv + oa / 2) / oa) << shift;
    return out | ((oa + 127) / 255) << 24;
}

static inline void mark(struct Canvas *c, WORD x, WORD y)
{
    if (x < 0 || y < 0 || x >= CW || y >= CH)
        c->overflow++;
    else
        c->writes[y][x]++;
}

static inline void cv_begin(void *ctx, WORD x0, WORD y0, WORD x1, WORD y1)
{
    struct Canvas *c = ctx;

    c->extent.x0 = x0;
    c->extent.y0 = y0;
    c->extent.x1 = x1;
    c->extent.y1 = y1;
}

static inline void cv_fill_rect(void *ctx, WORD x, WORD y, UWORD w, UWORD h, ULONG col)
{
    struct Canvas *c = ctx;
    UWORD i, j;

    c->fills++;
    for (j = 0; j < h; j++)
        for (i = 0; i < w; i++)
        {
            mark(c, x + i, y + j);
            if (x + i < CW && y + j < CH)
                c->px[y + j][x + i] = col | 0xFF000000;
        }
}

static inline void cv_composite_span(void *ctx, WORD x, WORD y, UWORD len, const ULONG *col)
{
    struct Canvas *c = ctx;
    UWORD i;

    c->spans++;
    for (i = 0; i < len; i++)
    {
        mark(c, x + i, y);
        if (x + i < CW && y < CH)
            c->px[y][x + i] = over(c->px[y][x + i], col[i]);
    }
}

static inline void canvas_clear(struct Canvas *c, ULONG bg)
{
    int x, y;

    memset(c, 0, sizeof(*c));
    for (y = 0; y < CH; y++)
        for (x = 0; x < CW; x++)
            c->px[y][x] = bg;
}

static inline void canvas_draw(struct Canvas *c, const struct ZuneRasterShape *shape,
                        const struct ZuneRasterPaint *fill, const struct ZuneRasterPaint *border, BOOL aa,
                        const struct ZuneRasterClip *clip)
{
    struct ZuneRasterSurface s = { c, cv_begin, cv_fill_rect, cv_composite_span, NULL };

    ZuneRaster_Shape(&s, shape, fill, border, aa, clip);
}

/*
 * The GLSL rounded-rect fragment shader, transcribed: the colour the GPU puts
 * at pixel (x, y) over an opaque background. fill_col is the fill colour at
 * that pixel, or 0 when the shape has no fill.
 */
static inline ULONG reference(const struct ZuneRasterShape *s, int has_fill, ULONG fill_col,
                       const ULONG *border, BOOL aa, int x, int y, ULONG bg)
{
    float hw = s->width * 0.5f, hh = s->height * 0.5f;
    float r = fminf(s->radius, fminf(hw, hh));
    float px = (x + 0.5f) - (s->x + hw), py = (y + 0.5f) - (s->y + hh);
    float qx = fabsf(px) - hw + r, qy = fabsf(py) - hh + r;
    float ox = fmaxf(qx, 0.0f), oy = fmaxf(qy, 0.0f);
    float dist = fminf(fmaxf(qx, qy), 0.0f) + sqrtf(ox * ox + oy * oy) - r;
    float w = 2.0f * (float)ZUNE_AA_HALF_BAND, cov, ring = 0.0f, f[4], b[4], o[4];
    int i;

    /* The quad is the rectangle: nothing outside it */
    if (x < s->x || y < s->y || x >= s->x + s->width || y >= s->y + s->height)
        return bg;

    if (s->ellipse)
    {
        float ux = px / hw, uy = py / hh, vx = px / (hw * hw), vy = py / (hh * hh);
        float k0 = sqrtf(ux * ux + uy * uy), k1 = sqrtf(vx * vx + vy * vy);

        dist = k1 > 0.0f ? k0 * (k0 - 1.0f) / k1 : -fminf(hw, hh);
        if (k1 > 0.0f)
            w *= (fabsf(vx) + fabsf(vy)) / k1;
    }
    else if (qx > 0.0f && qy > 0.0f)
        w *= (qx + qy) / sqrtf(qx * qx + qy * qy);
#define COVER(d) (aa ? fminf(fmaxf(0.5f - (d) / w, 0.0f), 1.0f) : ((d) < 0.0f ? 1.0f : 0.0f))
    cov = COVER(dist);
    if (border && s->border > 0)
        ring = cov - COVER(dist + s->border);
#undef COVER

    for (i = 0; i < 4; i++)
    {
        int shift = i == 3 ? 24 : 16 - 8 * i;

        f[i] = has_fill ? ((fill_col >> shift) & 0xFF) / 255.0f : 0.0f;
        b[i] = border ? ((*border >> shift) & 0xFF) / 255.0f : 0.0f;
    }
    /* premultiplied: fill under the border, coverage applied once */
    for (i = 0; i < 3; i++)
        o[i] = f[i] * f[3] * (cov - ring * b[3]) + b[i] * b[3] * ring;
    o[3] = f[3] * (cov - ring * b[3]) + b[3] * ring;

    return argb(255,
                (UBYTE)lroundf((o[0] + ((bg >> 16) & 0xFF) / 255.0f * (1 - o[3])) * 255),
                (UBYTE)lroundf((o[1] + ((bg >> 8) & 0xFF) / 255.0f * (1 - o[3])) * 255),
                (UBYTE)lroundf((o[2] + (bg & 0xFF) / 255.0f * (1 - o[3])) * 255));
}

static inline int channel_diff(ULONG a, ULONG b)
{
    int d = 0, shift;

    for (shift = 0; shift <= 16; shift += 8)
    {
        int e = abs((int)((a >> shift) & 0xFF) - (int)((b >> shift) & 0xFF));

        if (e > d)
            d = e;
    }
    return d;
}

#endif
