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
    /* Never wider than the region already on the layer (e.g. Zune's scrolling) */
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
 * FALSE if the pixel lies outside the board, or outside the layer's or the
 * context's clip region.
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
 * CybergfxClearClipping
 *
 * Puts back the layer's previous region and frees a board's clip layer.
 *****************************************************************************/
void CybergfxClearClipping(struct RenderContext *rctx) {
    if (!rctx)
        return;

    uninstall(rctx);
    free_board_layer(rctx);
}

/*****************************************************************************
 * CybergfxWritePixelClamped
 *
 * Writes one packed pixel to a locked board, dropping it outside the buffer.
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
