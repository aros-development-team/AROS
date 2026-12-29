/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    ZuneGfx Library - SIMD Abstraction Layer

    SIMD helpers (SSE2, AVX2, NEON) for texture blits and blends.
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

/* a[i], r[i], g[i], b[i] packed into logical 0xAARRGGBB pixels_out[i] */
void cybergfx_make_argb32_batch4(const UBYTE a[4], const UBYTE r[4],
                                 const UBYTE g[4], const UBYTE b[4],
                                 ULONG pixels_out[4]);

/* Texture helpers */
void cybergfx_blit_argb32_unity(const UBYTE *src, ULONG *dst, LONG width,
                                const struct InternalColor *tint,
                                const struct ZunePixelLayout *dl);

/* Source over, in place: src is native ARGB32 (bytes A,R,G,B), dst in dl's
 * layout */
void cybergfx_blend_argb32_batch4(ULONG dst[4], const ULONG src[4],
                                  const struct ZunePixelLayout *dl);
void cybergfx_blend_argb32_batch8(ULONG dst[8], const ULONG src[8],
                                  const struct ZunePixelLayout *dl);

/* The same over a row of count pixels */
void cybergfx_blend_argb32_row(ULONG *dst, const ULONG *src, LONG count,
                               const struct ZunePixelLayout *dl);

#endif /* CYBERGFX_SIMD_H */
