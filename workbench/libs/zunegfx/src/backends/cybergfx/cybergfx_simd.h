/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    ZuneGfx Library - SIMD Abstraction Layer

    This header provides a unified interface for SIMD operations across
    different architectures (SSE2, NEON) used in anti-aliased rendering.
*/

#ifndef CYBERGFX_SIMD_H
#define CYBERGFX_SIMD_H

struct ZunePixelLayout;

#include "../../zunegfx_intern.h"
#include <exec/types.h>

/* SIMD capability levels */
typedef enum {
  CYBERGFX_SIMD_NONE = 0,
  CYBERGFX_SIMD_SSE2, /* 128-bit, 4-wide float (2001+) */
  CYBERGFX_SIMD_AVX2, /* 256-bit, 8-wide float (2013+) */
  CYBERGFX_SIMD_NEON  /* 128-bit, 4-wide float (ARM) */
} cybergfx_simd_level;

/* Detect available SIMD support */
cybergfx_simd_level cybergfx_get_simd_level(void);






/* Batch pixel blending for 8 pixels (AVX2 optimized) */

/* Pack RGBA components into ARGB32 format (batch of 4)
 *
 * Vectorized packing of 4 sets of RGBA components into ARGB32 pixels.
 * Uses SIMD when available for optimal performance.
 *
 * Parameters:
 *   a: Array of 4 alpha values (0-255)
 *   r: Array of 4 red values (0-255)
 *   g: Array of 4 green values (0-255)
 *   b: Array of 4 blue values (0-255)
 *   pixels_out: Output array for 4 ARGB32 pixels
 */
void cybergfx_make_argb32_batch4(const UBYTE a[4], const UBYTE r[4],
                                 const UBYTE g[4], const UBYTE b[4],
                                 ULONG pixels_out[4]);

/* Texture helpers */
void cybergfx_blit_argb32_unity(const UBYTE *src, ULONG *dst, LONG width,
                                const struct InternalColor *tint,
                                const struct ZunePixelLayout *dl);

/* Circle helpers */

/* Texture alpha blending - batch operations for ARGB32 textures
 *
 * These functions perform Porter-Duff "source over" alpha compositing
 * on batches of 4 or 8 pixels using SIMD instructions when available.
 *
 * The blending formula is:
 *   out = src * src_alpha + dst * (1 - src_alpha)
 *
 * Parameters:
 *   dst: Array of destination pixels (ARGB32 format, modified in-place)
 *   src: Array of source pixels (ARGB32 format)
 *
 * Note: Pixels are expected in native ARGB32 format (0xAARRGGBB)
 */
void cybergfx_blend_argb32_batch4(ULONG dst[4], const ULONG src[4],
                                  const struct ZunePixelLayout *dl);
void cybergfx_blend_argb32_batch8(ULONG dst[8], const ULONG src[8],
                                  const struct ZunePixelLayout *dl);

/* Texture alpha blending for scanlines
 *
 * Blends an entire row of source pixels over destination pixels.
 * Automatically uses the best available SIMD path (AVX2 > SSE2 > scalar).
 *
 * Parameters:
 *   dst: Destination pixel buffer (ARGB32 format, modified in-place)
 *   src: Source pixel buffer (ARGB32 format)
 *   count: Number of pixels to blend
 */
void cybergfx_blend_argb32_row(ULONG *dst, const ULONG *src, LONG count,
                               const struct ZunePixelLayout *dl);

#endif /* CYBERGFX_SIMD_H */
