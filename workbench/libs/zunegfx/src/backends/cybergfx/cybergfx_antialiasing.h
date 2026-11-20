#ifndef CYBERGFX_ANTIALIASING_H
#define CYBERGFX_ANTIALIASING_H

/*
 * Helpers for the antialiased line rasteriser (Wu) and the brush sampler.
 * Rectangles and circles are rasterised in src/raster.
 */

#include "../../zunegfx_intern.h"
#include "cybergfx_backend.h"
#include "cybergfx_pixel_format.h"
#include <exec/types.h>
#include <math.h>
#define DEBUG 0
#include <aros/debug.h>

static inline float rfpart(float input) { return 1.0f - (input - floorf(input)); }

static inline float fpart(float input) { return input - floorf(input); }

static inline LONG cybergfx_fast_ftoi(float f) { return (LONG)(f + 0.5f); }

static inline void blend_over(UBYTE *r, UBYTE *g, UBYTE *b, UBYTE cr, UBYTE cg, UBYTE cb, float a) {
    /* Fixed-point blending: alpha scaled to 0-256 for efficient integer math */
    UWORD alpha = (UWORD)(a * 256.0f + 0.5f);
    UWORD inv_alpha = 256 - alpha;
    *r = (UBYTE)((inv_alpha * (*r) + alpha * cr) >> 8);
    *g = (UBYTE)((inv_alpha * (*g) + alpha * cg) >> 8);
    *b = (UBYTE)((inv_alpha * (*b) + alpha * cb) >> 8);
}

static inline float clamp(float x, float a, float b) { return x < a ? a : (x > b ? b : x); }

#endif
