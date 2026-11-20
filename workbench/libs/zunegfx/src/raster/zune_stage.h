#ifndef ZUNE_STAGE_H
#define ZUNE_STAGE_H

/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    ZuneGfx Library - a rasteriser surface for a GPU

    Collects the composited pixels of one shape in a transparent, premultiplied
    RGBA buffer, to be blended in one draw (ONE, ONE_MINUS_SRC_ALPHA). Opaque
    rectangles skip the buffer and go to fill_rect, if set; a sampled paint
    makes many small ones, better left in the buffer. The rasteriser produces
    each pixel once, so a pixel is stored, never blended, here.

    Plain C with no AROS calls, so the host test compiles it unchanged.
*/

#include "zune_raster.h"

struct ZuneStage
{
    /* Set by the owner; fill_rect NULL keeps opaque rectangles in the buffer */
    void (*fill_rect)(void *ctx, WORD x, WORD y, UWORD w, UWORD h, ULONG argb);
    void *ctx;

    /* The shape's extent, from begin, and its buffer */
    WORD x0, y0;
    UWORD w, h;
    UBYTE *rgba;            /* w * h pixels, R G B A bytes */
    UBYTE *row_used;        /* rows cleared so far */
    unsigned long cap;      /* pixels the buffer holds */

    /* Composited pixels, inclusive; empty while bx0 > bx1 */
    WORD bx0, by0, bx1, by1;
};

/* A surface writing into stage; stage must outlive the draw */
void ZuneStage_Surface(struct ZuneStage *stage, struct ZuneRasterSurface *surface);

/*
 * After the shape: FALSE when nothing was composited. Otherwise the box
 * bx0..bx1 x by0..by1 is ready to upload, starting at ZuneStage_Box() with a
 * row length of w pixels.
 */
BOOL ZuneStage_Finish(struct ZuneStage *stage);
const UBYTE *ZuneStage_Box(const struct ZuneStage *stage);

void ZuneStage_Free(struct ZuneStage *stage);

#endif /* ZUNE_STAGE_H */
