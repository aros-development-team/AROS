/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    ZuneGfx Library - CyberGraphics Backend Clipping Implementation

    Clip regions go on the target's layer, a board's own while it is clipped,
    so graphics.library clips exactly. What writes pixels directly checks
    the region itself.
*/

#include <aros/debug.h>
#include <exec/types.h>
#include <graphics/gfx.h>
#include <graphics/regions.h>
#include <graphics/layers.h>
#include <proto/graphics.h>
#include <proto/layers.h>
#include <proto/cybergraphics.h>
#include <libraries/cybergraphics.h>

#include "../backend_interface.h"
#include "cybergfx_backend.h"
#include "cybergfx_pixel_format.h"
#include "../../zunegfx_intern.h"
#include "../../raster/zune_clip.h"

/* Puts back the region that was on the layer before us */
static void uninstall(struct RenderContext *rctx)
{
    struct Region *removed;

    if (!rctx->clipping_installed)
        return;
    removed = InstallClipRegion(rctx->installed_layer, rctx->saved_clip_region);
    if (removed)
        DisposeRegion(removed);
    rctx->saved_clip_region = NULL;
    rctx->clipping_installed = FALSE;
    rctx->installed_layer = NULL;
}

/* A board has no layer to clip with, so it gets one while it is clipped */
static void free_board_layer(struct RenderContext *rctx)
{
    if (rctx->clip_layer)
        DeleteLayer(0, rctx->clip_layer);
    if (rctx->clip_li)
        DisposeLayerInfo(rctx->clip_li);
    rctx->clip_layer = NULL;
    rctx->clip_li = NULL;
    rctx->clip_board = NULL;
}

static struct Layer *board_layer(struct RenderContext *rctx)
{
    struct DrawingBoard *board = rctx->target_board;

    if (rctx->clip_layer && rctx->clip_board == board)
        return rctx->clip_layer;
    free_board_layer(rctx);
    if (!board->bitmap || !(rctx->clip_li = NewLayerInfo()))
        return NULL;
    /* No backfill: creating and deleting it leaves the pixels alone */
    InstallLayerInfoHook(rctx->clip_li, LAYERS_NOBACKFILL);
    rctx->clip_layer = CreateUpfrontHookLayer(rctx->clip_li, board->bitmap, 0, 0,
                                              board->width - 1, board->height - 1,
                                              LAYERSIMPLE, LAYERS_NOBACKFILL, NULL);
    if (!rctx->clip_layer)
    {
        free_board_layer(rctx);
        return NULL;
    }
    rctx->clip_board = board;
    return rctx->clip_layer;
}

struct RastPort *CybergfxBoardRP(struct RenderContext *rctx)
{
    if (rctx->clip_layer && rctx->clip_board == rctx->target_board)
        return rctx->clip_layer->rp;
    return rctx->target_board->rastport;
}

/*****************************************************************************
 * CybergfxSetupClipping
 *
 * Installs the region on the target's layer - a board's own while it is
 * clipped - inside the region that was there, which is saved and put back
 * by CybergfxClearClipping.
 *****************************************************************************/
BOOL CybergfxSetupClipping(struct RenderContext *rctx, struct Region *region)
{
    struct Layer *layer;
    struct Region *install, *outer, *prev;

    if (!rctx || !region)
        return FALSE;

    /* A new target: leave the old one's layer as it was */
    if (rctx->target_board)
        layer = rctx->clip_board == rctx->target_board ? rctx->clip_layer : NULL;
    else
        layer = rctx->target_rastport ? rctx->target_rastport->Layer : NULL;
    if (rctx->installed_layer != layer)
        uninstall(rctx);

    if (rctx->target_board)
        layer = board_layer(rctx);
    if (!layer)
        return TRUE;    /* the rasteriser still clips to rctx->clip_region */

    install = NewRegion();
    if (!install || !OrRegionRegion(region, install))
    {
        if (install)
            DisposeRegion(install);
        return FALSE;
    }
    /* Never wider than what clipped the layer before, Zune's scrolling say */
    outer = rctx->clipping_installed ? rctx->saved_clip_region : layer->ClipRegion;
    if (outer)
        AndRegionRegion(outer, install);

    prev = InstallClipRegion(layer, install);
    if (rctx->clipping_installed)
        DisposeRegion(prev);    /* ours, from the last call */
    else
        rctx->saved_clip_region = prev;
    rctx->clipping_installed = TRUE;
    rctx->installed_layer = layer;
    return TRUE;
}

/*****************************************************************************
 * CybergfxClipPixel
 *
 * Validates that a pixel write stays inside a DrawingBoard. When rendering
 * to a RastPort we trust the OS clipping and therefore always return TRUE.
 *****************************************************************************/
BOOL CybergfxClipPixel(struct RenderContext *rctx, WORD x, WORD y) {
    struct Layer *layer;

    if (!rctx) {
        return FALSE;
    }

    /* For drawing boards we must stay inside the buffer bounds */
    if (rctx->target_board) {
        struct DrawingBoard *board = rctx->target_board;
        if (x < 0 || y < 0 || x >= board->width || y >= board->height)
            return FALSE;
        return ZuneClip_Contains(rctx->clip_region, x, y);
    }

    /* A RastPort: what its layer and the context let through */
    layer = rctx->target_rastport ? rctx->target_rastport->Layer : NULL;
    return ZuneClip_Contains(layer ? layer->ClipRegion : NULL, x, y) &&
           ZuneClip_Contains(rctx->clip_region, x, y);
}

/*****************************************************************************
 * CybergfxClipRectangle
 *
 * Clamps a rectangle to the DrawingBoard bounds. For RastPort rendering the
 * rectangle is left untouched because the OS applies clipping later.
 *****************************************************************************/
BOOL CybergfxClipRectangle(struct RenderContext *rctx, WORD x, WORD y, WORD width, WORD height,
                          WORD *out_x, WORD *out_y, WORD *out_width, WORD *out_height) {
    if (!rctx || !out_x || !out_y || !out_width || !out_height) {
        return FALSE;
    }

    if (width <= 0 || height <= 0) {
        return FALSE;
    }

    /* Rendering directly to RastPort - clipping handled by AROS. */
    if (!rctx->target_board) {
        *out_x = x;
        *out_y = y;
        *out_width = width;
        *out_height = height;
        return TRUE;
    }

    struct DrawingBoard *board = rctx->target_board;
    WORD left = x;
    WORD top = y;
    WORD right = x + width - 1;
    WORD bottom = y + height - 1;

    WORD min_x = 0;
    WORD min_y = 0;
    WORD max_x = board->width - 1;
    WORD max_y = board->height - 1;

    if (right < min_x || bottom < min_y || left > max_x || top > max_y) {
        return FALSE;
    }

    if (left < min_x)
        left = min_x;
    if (top < min_y)
        top = min_y;
    if (right > max_x)
        right = max_x;
    if (bottom > max_y)
        bottom = max_y;

    *out_x = left;
    *out_y = top;
    *out_width = right - left + 1;
    *out_height = bottom - top + 1;
    return TRUE;
}

/*****************************************************************************
 * CybergfxClearClipping
 *
 * Restores the previous clip region on the Layer (saved during SetupClipping).
 * For DrawingBoard targets, this is a no-op.
 *****************************************************************************/
void CybergfxClearClipping(struct RenderContext *rctx) {
    if (!rctx)
        return;

    uninstall(rctx);
    free_board_layer(rctx);
}

/*****************************************************************************
 * CybergfxGetClipBounds
 *
 * CybergfxGetClipBounds
 *
 * Returns the buffer bounds for DrawingBoards; RastPorts report infinite
 * bounds because the system handles clipping.
 *****************************************************************************/
BOOL CybergfxGetClipBounds(struct RenderContext *rctx, WORD *min_x, WORD *min_y,
                          WORD *max_x, WORD *max_y) {
    if (!rctx || !min_x || !min_y || !max_x || !max_y) {
        return FALSE;
    }

    if (!rctx->target_board) {
        /* No explicit bounds; rely on RastPort clipping */
        *min_x = -32768;
        *min_y = -32768;
        *max_x = 32767;
        *max_y = 32767;
        return FALSE;
    }

    *min_x = 0;
    *min_y = 0;
    *max_x = rctx->target_board->width - 1;
    *max_y = rctx->target_board->height - 1;
    return TRUE;
}

/*****************************************************************************
 * CybergfxClipFillPixelArray
 *
 * CybergfxClipFillPixelArray
 *
 * Ensures FillPixelArray stays inside DrawingBoard bounds; RastPorts are
 * left to AROS clipping, but coordinates are still validated for boards.
 *****************************************************************************/
void CybergfxClipFillPixelArray(struct RenderContext *rctx, struct RastPort *rastport,
                               WORD x, WORD y, WORD width, WORD height, ULONG color) {
    if (!rctx || !rastport) {
        return;
    }

    WORD clipped_x = x;
    WORD clipped_y = y;
    WORD clipped_width = width;
    WORD clipped_height = height;

    if (!CybergfxClipRectangle(rctx, x, y, width, height,
                               &clipped_x, &clipped_y, &clipped_width, &clipped_height)) {
        return;
    }

    FillPixelArray(rastport, clipped_x, clipped_y, clipped_width, clipped_height, color);
}

/*****************************************************************************
 * CybergfxClipFillPixelArrayDirect
 *
 * CybergfxClipFillPixelArrayDirect
 *
 * Performs a buffer-safe fill for locked DrawingBoards by clamping to the
 * buffer dimensions. RastPort paths never call this helper.
 *****************************************************************************/
void CybergfxClipFillPixelArrayDirect(struct RenderContext *rctx, ULONG *pixels,
                                     UWORD pitch_pixels, UWORD buffer_width, UWORD buffer_height,
                                     WORD x, WORD y, WORD width, WORD height, ULONG pixel) {
    if (!rctx || !pixels) {
        return;
    }

    WORD clipped_x, clipped_y, clipped_width, clipped_height;
    if (!CybergfxClipRectangle(rctx, x, y, width, height,
                               &clipped_x, &clipped_y, &clipped_width, &clipped_height)) {
        return;
    }

    WORD end_x = clipped_x + clipped_width;
    WORD end_y = clipped_y + clipped_height;

    if (clipped_x < 0) clipped_x = 0;
    if (clipped_y < 0) clipped_y = 0;
    if (end_x > buffer_width) end_x = buffer_width;
    if (end_y > buffer_height) end_y = buffer_height;

    for (WORD py = clipped_y; py < end_y; py++) {
        for (WORD px = clipped_x; px < end_x; px++) {
            pixels[py * pitch_pixels + px] = pixel;
        }
    }
}

/*****************************************************************************
 * CybergfxWritePixelClamped
 *
 * Writes a single ARGB pixel into a locked DrawingBoard buffer while enforcing
 * buffer bounds. Intended for tight loops that previously repeated the same
 * bounds checks.
 *****************************************************************************/
void CybergfxWritePixelClamped(ULONG *pixels, UWORD pitch_pixels,
                               UWORD buffer_width, UWORD buffer_height,
                               WORD x, WORD y, ULONG pixel) {
    if (!pixels) {
        return;
    }

    if (x < 0 || y < 0) {
        return;
    }

    if ((UWORD)x >= buffer_width || (UWORD)y >= buffer_height) {
        return;
    }

    pixels[(ULONG)y * pitch_pixels + (ULONG)x] = pixel;
}
