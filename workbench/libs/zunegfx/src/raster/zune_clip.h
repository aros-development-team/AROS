#ifndef ZUNE_CLIP_H
#define ZUNE_CLIP_H

/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    ZuneGfx Library - a clip region on a rasteriser surface

    Narrows a shape's clip to a region's bounds and, when the region is more
    than one rectangle, wraps the surface so only pixels inside it are drawn.
*/

#include <graphics/regions.h>

#include "zune_raster.h"

struct ZuneClipSurface
{
    struct ZuneRasterSurface inner;
    const struct Region *region;
};

/* Narrows clip to the region's bounds; FALSE when nothing is left */
BOOL ZuneClip_Bounds(struct ZuneRasterClip *clip, const struct Region *region);

/* ZuneClip_Bounds, then wraps surface in cs if the region needs it */
BOOL ZuneClip_Surface(struct ZuneClipSurface *cs, struct ZuneRasterSurface *surface,
                      struct ZuneRasterClip *clip, const struct Region *region);

/* Narrows clip to the rectangle x, y, w x h; FALSE when nothing is left */
BOOL ZuneClip_Box(struct ZuneRasterClip *clip, WORD x, WORD y, UWORD w, UWORD h);

/* TRUE when the region is not a single rectangle */
BOOL ZuneClip_IsComplex(const struct Region *region);

/* TRUE when (x, y) is inside the region, or there is none */
BOOL ZuneClip_Contains(const struct Region *region, WORD x, WORD y);

#endif /* ZUNE_CLIP_H */
