/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    ZuneGfx Library - CyberGraphics shapes, polygons and lines

    All shapes go through the shared rasteriser (src/raster). This file only
    provides the surfaces it draws into: a locked DrawingBoard, written in
    place, or a RastPort, read and written back a band of rows at a time.
*/

#include <cybergraphx/cybergraphics.h>
#include <exec/types.h>
#include <graphics/gfx.h>
#include <graphics/clip.h>
#include <proto/cybergraphics.h>
#include <proto/graphics.h>
#include <stdlib.h>
#define DEBUG 0
#include <aros/debug.h>

#include "../../zunegfx_intern.h"
#include "../../raster/zune_raster.h"
#include "../../raster/zune_clip.h"
#include "../backend_interface.h"
#include "cybergfx_backend.h"
#include "cybergfx_pixel_format.h"

#define BAND_ROWS 32

struct CybergfxSurface
{
    const struct ZunePixelLayout *dl;   /* the destination's pixels */

    /* Locked DrawingBoard */
    ULONG *pixels;
    ULONG pitch;                        /* in pixels */

    /* RastPort: columns bx0..bx1 of rows band_y..by1, NULL band if allocation failed */
    struct RastPort *rp;
    ULONG *band;
    WORD bx0, bx1, by1;

    struct ZuneClipSurface cs;          /* ZuneSetClipRegion's, if not a rectangle */
    WORD band_y;                        /* first row held, -1 = none */
    UWORD band_rows;
    BOOL dirty[BAND_ROWS];
};

/* Source over destination, straight alpha on both sides */
static ULONG over(const struct ZunePixelLayout *dl, ULONG dst, ULONG src)
{
    ULONG sa = src >> 24, inv, oa;
    UBYTE da, dr, dg, db;

    if (sa == 0)
        return dst;
    if (sa == 255)
        return pack_pixel(dl, 255, (src >> 16) & 0xFF, (src >> 8) & 0xFF, src & 0xFF);

    unpack_pixel(dl, dst, &da, &dr, &dg, &db);
    inv = 255 - sa;
    if (da == 255)
    {
        /* The usual case. Same result as below with oa = 255 * 255, but the
         * constant divisor becomes a multiply */
        return pack_pixel(dl, 255,
                          ((((src >> 16) & 0xFF) * sa + dr * inv) * 255 + 32512) / 65025,
                          ((((src >> 8) & 0xFF) * sa + dg * inv) * 255 + 32512) / 65025,
                          (((src & 0xFF) * sa + db * inv) * 255 + 32512) / 65025);
    }
    oa = sa * 255 + da * inv;           /* output alpha, scaled by 255 */

    return pack_pixel(dl, (oa + 127) / 255,
                      (((src >> 16) & 0xFF) * sa * 255 + dr * da * inv + oa / 2) / oa,
                      (((src >> 8) & 0xFF) * sa * 255 + dg * da * inv + oa / 2) / oa,
                      ((src & 0xFF) * sa * 255 + db * da * inv + oa / 2) / oa);
}

/*****************************************************************************/
/* Locked DrawingBoard                                                       */
/*****************************************************************************/

static void board_fill_rect(void *ctx, WORD x, WORD y, UWORD w, UWORD h, ULONG argb)
{
    struct CybergfxSurface *s = ctx;
    ULONG pixel = pack_pixel(s->dl, 255, (argb >> 16) & 0xFF, (argb >> 8) & 0xFF, argb & 0xFF);
    UWORD i, j;

    for (j = 0; j < h; j++)
    {
        ULONG *row = s->pixels + (ULONG)(y + j) * s->pitch + x;

        for (i = 0; i < w; i++)
            row[i] = pixel;
    }
}

static void board_composite_span(void *ctx, WORD x, WORD y, UWORD len, const ULONG *argb)
{
    struct CybergfxSurface *s = ctx;
    ULONG *row = s->pixels + (ULONG)y * s->pitch + x;
    UWORD i;

    for (i = 0; i < len; i++)
        row[i] = over(s->dl, row[i], argb[i]);
}

/*****************************************************************************/
/* RastPort                                                                  */
/*****************************************************************************/

/* A RastPort's alpha cannot be trusted: FillPixelArray does not store it,
 * a window has none to speak of. Blend onto its pixels as opaque. */
static const struct ZunePixelLayout opaque_layout = { 24, 16, 8, 0, 4, FALSE, TRUE };

static void rp_flush(struct CybergfxSurface *s)
{
    WORD w = s->bx1 - s->bx0 + 1, start = -1, i;

    if (s->band_y < 0)
        return;

    /* Write back contiguous dirty rows in one call each */
    for (i = 0; i <= s->band_rows; i++)
    {
        BOOL dirty = i < s->band_rows && s->dirty[i];

        if (dirty && start < 0)
            start = i;
        else if (!dirty && start >= 0)
        {
            WritePixelArray(s->band + (ULONG)start * w, 0, 0, (ULONG)w * 4, s->rp,
                            s->bx0, s->band_y + start, w, i - start, CYBERGFX_PIXELFORMAT_ARGB32);
            start = -1;
        }
        if (i < s->band_rows)
            s->dirty[i] = FALSE;
    }
    s->band_y = -1;
}

/* Brings row y into the band; FALSE if it cannot be read */
static BOOL rp_load(struct CybergfxSurface *s, WORD y)
{
    WORD w = s->bx1 - s->bx0 + 1;

    if (!s->band)
        return FALSE;
    if (s->band_y >= 0 && y >= s->band_y && y < s->band_y + s->band_rows)
        return TRUE;

    rp_flush(s);
    s->band_rows = (s->by1 - y + 1 < BAND_ROWS) ? s->by1 - y + 1 : BAND_ROWS;
    if (!ReadPixelArray(s->band, 0, 0, (ULONG)w * 4, s->rp, s->bx0, y, w, s->band_rows,
                        CYBERGFX_PIXELFORMAT_ARGB32))
        return FALSE;
    s->band_y = y;
    return TRUE;
}

static void rp_begin(void *ctx, WORD x0, WORD y0, WORD x1, WORD y1)
{
    struct CybergfxSurface *s = ctx;

    s->bx0 = x0;
    s->bx1 = x1;
    s->by1 = y1;
    s->band_y = -1;
    s->band = malloc((ULONG)(x1 - x0 + 1) * BAND_ROWS * sizeof(ULONG));
}

static void rp_fill_rect(void *ctx, WORD x, WORD y, UWORD w, UWORD h, ULONG argb)
{
    struct CybergfxSurface *s = ctx;
    WORD bw = s->bx1 - s->bx0 + 1, end = y + h, j;
    WORD lo = s->band_y, hi = s->band_y + s->band_rows;

    /* Rows the band holds are filled there, or its write-back would undo this */
    if (s->band_y < 0 || end <= lo || y >= hi)
    {
        FillPixelArray(s->rp, x, y, w, h, argb);
        return;
    }
    if (y < lo)
        FillPixelArray(s->rp, x, y, w, lo - y, argb);
    for (j = (y > lo ? y : lo); j < end && j < hi; j++)
    {
        ULONG *row = s->band + (ULONG)(j - lo) * bw + (x - s->bx0);
        UWORD i;

        for (i = 0; i < w; i++)
            row[i] = argb | 0xFF000000;
        s->dirty[j - lo] = TRUE;
    }
    if (end > hi)
        FillPixelArray(s->rp, x, hi, w, end - hi, argb);
}

static void rp_composite_span(void *ctx, WORD x, WORD y, UWORD len, const ULONG *argb)
{
    struct CybergfxSurface *s = ctx;
    ULONG *row;
    UWORD i;

    if (rp_load(s, y))
    {
        row = s->band + (ULONG)(y - s->band_y) * (s->bx1 - s->bx0 + 1) + (x - s->bx0);
        for (i = 0; i < len; i++)
            row[i] = over(s->dl, row[i], argb[i]);
        s->dirty[y - s->band_y] = TRUE;
        return;
    }

    /* No band: one pixel at a time */
    for (i = 0; i < len; i++)
    {
        ULONG dst = ReadRGBPixel(s->rp, x + i, y);
        ULONG out = over(s->dl, dst, argb[i]);

        if (out != dst)
            WriteRGBPixel(s->rp, x + i, y, out);
    }
}

static void rp_finish(void *ctx)
{
    struct CybergfxSurface *s = ctx;

    rp_flush(s);
    free(s->band);
    s->band = NULL;
}

/*****************************************************************************/
/* Shapes                                                                    */
/*****************************************************************************/

/* The surface and clip for the current target; FALSE if there is none */
static BOOL CybergfxSurface(struct RenderContext *rctx, struct CybergfxSurface *s,
                            struct ZuneRasterSurface *surface, struct ZuneRasterClip *clip)
{
    struct DrawingBoard *board = rctx->target_board;

    surface->ctx = s;
    surface->begin = NULL;
    surface->finish = NULL;
    clip->x0 = 0;
    clip->y0 = 0;

    if (board && board->pixels_locked && board->pixels && board->pixel_layout.valid)
    {
        s->pixels = board->pixels;
        s->pitch = board->pitch / 4;
        s->dl = &board->pixel_layout;
        surface->fill_rect = board_fill_rect;
        surface->composite_span = board_composite_span;
        clip->x1 = board->width - 1;
        clip->y1 = board->height - 1;
    }
    else
    {
        struct RastPort *rp = board ? board->rastport : rctx->target_rastport;

        if (!rp || !rp->BitMap)
            return FALSE;

        s->rp = rp;
        s->dl = &opaque_layout;
        surface->begin = rp_begin;
        surface->fill_rect = rp_fill_rect;
        surface->composite_span = rp_composite_span;
        surface->finish = rp_finish;

        /* Layer coordinates when there is a layer, which also clips */
        if (rp->Layer)
        {
            clip->x1 = rp->Layer->bounds.MaxX - rp->Layer->bounds.MinX;
            clip->y1 = rp->Layer->bounds.MaxY - rp->Layer->bounds.MinY;
        }
        else
        {
            clip->x1 = GetBitMapAttr(rp->BitMap, BMA_WIDTH) - 1;
            clip->y1 = GetBitMapAttr(rp->BitMap, BMA_HEIGHT) - 1;
        }
    }

    /* A style's clip, for this draw only */
    if (rctx->shape_clip && !ZuneClip_Box(clip, rctx->shape_clip->x, rctx->shape_clip->y,
                                          rctx->shape_clip->width, rctx->shape_clip->height))
        return FALSE;

    /* A layer clips exactly, ZuneSetClipRegion's region included */
    if (!board && rctx->target_rastport->Layer)
        return ZuneClip_Bounds(clip, rctx->target_rastport->Layer->ClipRegion) &&
               ZuneClip_Bounds(clip, rctx->clip_region);
    return ZuneClip_Surface(&s->cs, surface, clip, rctx->clip_region);
}

static void CybergfxRasterShape(struct RenderContext *rctx, const struct ZuneRasterShape *shape,
                                struct ZuneBrush *fill_brush, struct InternalColor *border_color,
                                BOOL antialias)
{
    struct CybergfxSurface s = { 0 };
    struct ZuneRasterSurface surface;
    struct ZuneRasterClip clip;

    if (CybergfxSurface(rctx, &s, &surface, &clip))
        ZuneRasterDrawShape(rctx, &surface, &clip, shape, fill_brush, border_color, antialias);
}

void CybergfxDrawRectangle(struct RenderContext *rctx, WORD x, WORD y, UWORD width, UWORD height,
                           UBYTE border_width, UBYTE border_radius, struct ZuneBrush *fill_brush,
                           struct InternalColor *border_color, BOOL filled, BOOL antialias)
{
    struct ZuneRasterShape shape = { x, y, width, height, (float)border_radius, border_width };

    if (!rctx || !width || !height)
        return;

    CybergfxRasterShape(rctx, &shape, filled ? fill_brush : NULL, border_width ? border_color : NULL,
                        antialias);
}

void CybergfxDrawCircle(struct RenderContext *rctx, WORD center_x, WORD center_y, UWORD radius,
                        UBYTE border_width, struct ZuneBrush *fill_brush,
                        struct InternalColor *border_color, BOOL filled, BOOL antialias)
{
    /* A circle is a square whose corner radius is half its side */
    struct ZuneRasterShape shape = { center_x - radius, center_y - radius, 2 * radius, 2 * radius,
                                     (float)radius, border_width };

    if (!rctx || !radius)
        return;

    CybergfxRasterShape(rctx, &shape, filled ? fill_brush : NULL, border_width ? border_color : NULL,
                        antialias);
}

void CybergfxDrawEllipse(struct RenderContext *rctx, WORD x, WORD y, UWORD width, UWORD height,
                         UBYTE border_width, struct ZuneBrush *fill_brush,
                         struct InternalColor *border_color, BOOL filled, BOOL antialias)
{
    struct ZuneRasterShape shape = { x, y, width, height, 0.0f, border_width, TRUE };

    if (!rctx || !width || !height)
        return;

    CybergfxRasterShape(rctx, &shape, filled ? fill_brush : NULL, border_width ? border_color : NULL,
                        antialias);
}

void CybergfxFillPolygon(struct RenderContext *rctx, struct ZunePoint *points, UWORD count,
                         struct ZuneBrush *brush, BOOL antialias)
{
    struct CybergfxSurface s = { 0 };
    struct ZuneRasterSurface surface;
    struct ZuneRasterClip clip;

    if (rctx && CybergfxSurface(rctx, &s, &surface, &clip))
        ZuneRasterDrawPolygon(rctx, &surface, &clip, points, count, brush, antialias);
}

static void CybergfxStroke(struct RenderContext *rctx, const struct ZunePoint *points, UWORD count,
                           UWORD width, struct InternalColor *color, BOOL antialias)
{
    struct CybergfxSurface s = { 0 };
    struct ZuneRasterSurface surface;
    struct ZuneRasterClip clip;

    if (rctx && CybergfxSurface(rctx, &s, &surface, &clip))
        ZuneRasterDrawStroke(rctx, &surface, &clip, points, count, width, color, antialias);
}

void CybergfxDrawLine(struct RenderContext *rctx, WORD start_x, WORD start_y, WORD end_x, WORD end_y,
                      UWORD width, struct InternalColor *color, BOOL antialias)
{
    struct ZunePoint p[2] = { { start_x, start_y }, { end_x, end_y } };

    CybergfxStroke(rctx, p, 2, width, color, antialias);
}

void CybergfxDrawPolyline(struct RenderContext *rctx, struct ZunePoint *points, UWORD count,
                          UWORD width, struct InternalColor *color, BOOL antialias)
{
    CybergfxStroke(rctx, points, count, width, color, antialias);
}
