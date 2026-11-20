/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    ZuneGfx Library - SIMD Implementation

    This file implements SIMD-accelerated operations for anti-aliased rendering.
*/
#define DEBUG 0
#include <aros/debug.h>

#include "cybergfx_antialiasing.h"
#include "cybergfx_pixel_format.h"
#include "cybergfx_simd.h"
#include <math.h>
#include <string.h>

#if defined(__SSE2__)
#include <emmintrin.h>
#endif

#if defined(__x86_64__) || defined(__i386__)
#include <immintrin.h>
#endif

#if defined(__ARM_NEON) || defined(__ARM_NEON__)
#include <arm_neon.h>
#endif

#if defined(__x86_64__) || defined(__i386__)
#if defined(__GNUC__) || defined(__clang__)
#define CYBERGFX_TARGET_AVX2 __attribute__((target("avx2")))
#define CYBERGFX_CAN_BUILD_AVX2 1
#elif defined(__AVX2__)
#define CYBERGFX_TARGET_AVX2
#define CYBERGFX_CAN_BUILD_AVX2 1
#else
#define CYBERGFX_TARGET_AVX2
#define CYBERGFX_CAN_BUILD_AVX2 0
#endif
#else
#define CYBERGFX_TARGET_AVX2
#define CYBERGFX_CAN_BUILD_AVX2 0
#endif

/* SIMD capability detection */
cybergfx_simd_level cybergfx_get_simd_level(void) {
  static BOOL initialized = FALSE;
  static cybergfx_simd_level cached = CYBERGFX_SIMD_NONE;

  if (initialized) {
    return cached;
  }

#if defined(__x86_64__) || defined(__i386__)
#if defined(__GNUC__) || defined(__clang__)
  if (__builtin_cpu_supports("avx2")) {
    cached = CYBERGFX_SIMD_AVX2;
  } else if (__builtin_cpu_supports("sse2")) {
    cached = CYBERGFX_SIMD_SSE2;
  }
#endif
#if defined(__AVX2__)
  if (cached == CYBERGFX_SIMD_NONE) {
    cached = CYBERGFX_SIMD_AVX2;
  }
#endif
#if defined(__SSE2__)
  if (cached == CYBERGFX_SIMD_NONE) {
    cached = CYBERGFX_SIMD_SSE2;
  }
#endif
#elif defined(__aarch64__) || defined(__ARM_NEON) || defined(__ARM_NEON__)
  cached = CYBERGFX_SIMD_NEON;
#else
  cached = CYBERGFX_SIMD_NONE;
#endif

  initialized = TRUE;
  D(bug("Using SIMD level: %d\n", cached));
  return cached;
}

/*****************************************************************************/
/* Scalar implementations                                                     */
/*****************************************************************************/

#if defined(__SSE2__)
static inline __m128i cybergfx_tint_argb32_sse2(__m128i pixels,
                                                __m128i tint16) {
  const __m128i zero = _mm_setzero_si128();
  __m128i lo = _mm_unpacklo_epi8(pixels, zero);
  __m128i hi = _mm_unpackhi_epi8(pixels, zero);
  lo = _mm_mullo_epi16(lo, tint16);
  hi = _mm_mullo_epi16(hi, tint16);
  lo = _mm_srli_epi16(lo, 8);
  hi = _mm_srli_epi16(hi, 8);
  /* tint16 is laid out {a,r,g,b}, matching the native byte order of the
   * unpacked pixel, so the result is already native -- no swap on store. */
  return _mm_packus_epi16(lo, hi);
}
#endif

/*****************************************************************************/
/* SSE2 implementations                                                      */
/*****************************************************************************/

#if defined(__SSE2__)
static inline __m128 cybergfx_clamp_ps(__m128 v, __m128 lo, __m128 hi) {
  return _mm_min_ps(_mm_max_ps(v, lo), hi);
}

static inline __m128 cybergfx_smoothstep_ps_half(__m128 x) {
  const __m128 edge0 = _mm_set1_ps(-0.5f);
  const __m128 edge1 = _mm_set1_ps(0.5f);
  __m128 t = _mm_div_ps(_mm_sub_ps(x, edge0), _mm_sub_ps(edge1, edge0));
  t = cybergfx_clamp_ps(t, _mm_set1_ps(0.0f), _mm_set1_ps(1.0f));
  __m128 t2 = _mm_mul_ps(t, t);
  return _mm_mul_ps(
      t2, _mm_sub_ps(_mm_set1_ps(3.0f), _mm_mul_ps(_mm_set1_ps(2.0f), t)));
}

#endif /* __SSE2__ */

/*****************************************************************************/
/* AVX2 implementations (256-bit, 8-wide)                                   */
/*****************************************************************************/

#if CYBERGFX_CAN_BUILD_AVX2
static inline __m256i CYBERGFX_TARGET_AVX2
cybergfx_tint_argb32_avx2(__m256i pixels, __m256i tint16) {
  const __m256i zero = _mm256_setzero_si256();
  __m256i lo = _mm256_unpacklo_epi8(pixels, zero);
  __m256i hi = _mm256_unpackhi_epi8(pixels, zero);
  lo = _mm256_mullo_epi16(lo, tint16);
  hi = _mm256_mullo_epi16(hi, tint16);
  lo = _mm256_srli_epi16(lo, 8);
  hi = _mm256_srli_epi16(hi, 8);
  /* Already native -- see cybergfx_tint_argb32_sse2() */
  return _mm256_packus_epi16(lo, hi);
}

#endif /* CYBERGFX_CAN_BUILD_AVX2 */

/*****************************************************************************/
/* NEON implementations                                                      */
/*****************************************************************************/

#if defined(__ARM_NEON) || defined(__ARM_NEON__)
#endif /* __ARM_NEON */

/*****************************************************************************/
/* Blending helpers                                                          */
/*****************************************************************************/

#if defined(__SSE2__)
#endif /* __SSE2__ */

/*****************************************************************************/
/* Dispatch helpers                                                          */
/*****************************************************************************/

/*****************************************************************************/
/* Texture SIMD helpers                                                      */
/*****************************************************************************/

static void
cybergfx_blit_argb32_unity_scalar(const UBYTE *src, ULONG *dst, LONG width,
                                  const struct InternalColor *tint,
                                  const struct ZunePixelLayout *dl) {
  if (width <= 0) {
    return;
  }

  if (!tint) {
    UBYTE perm[16];

    /* An untinted copy only needs the component reorder */
    if (zunegfx_build_src_permute(dl, perm)) {
      memcpy(dst, src, (ULONG)width * sizeof(ULONG));
    } else {
      LONG i;

      for (i = 0; i < width; i++) {
        UBYTE a, r, g, b;

        unpack_argb32(*(const ULONG *)(src + i * 4), &a, &r, &g, &b);
        dst[i] = pack_pixel(dl, a, r, g, b);
      }
    }
    return;
  }

  UBYTE tr = tint->r, tg = tint->g, tb = tint->b, ta = tint->a;

  for (LONG i = 0; i < width; i++) {
    UBYTE a, r, g, b;

    unpack_argb32(*(const ULONG *)(src + i * 4), &a, &r, &g, &b);

    a = (a * ta) >> 8;
    r = (r * tr) >> 8;
    g = (g * tg) >> 8;
    b = (b * tb) >> 8;

    dst[i] = pack_pixel(dl, a, r, g, b);
  }
}

#if defined(__SSE2__)
static void cybergfx_blit_argb32_unity_sse2(const UBYTE *src, ULONG *dst,
                                            LONG width,
                                            const struct InternalColor *tint,
                                            const struct ZunePixelLayout *dl) {
  if (width <= 0) {
    return;
  }

  if (!tint) {
    memcpy(dst, src, (ULONG)width * sizeof(ULONG));
    return;
  }

  __m128i tint16_sse = _mm_setr_epi16(tint->a, tint->r, tint->g, tint->b,
                                      tint->a, tint->r, tint->g, tint->b);

  LONG i = 0;
  for (; i + 3 < width; i += 4) {
    __m128i pixels = _mm_loadu_si128((const __m128i *)(src + i * 4));
    __m128i out = cybergfx_tint_argb32_sse2(pixels, tint16_sse);
    _mm_storeu_si128((__m128i *)(dst + i), out);
  }

  for (; i < width; i++) {
    cybergfx_blit_argb32_unity_scalar(src + i * 4, dst + i, 1, tint, dl);
  }
}
#endif

#if CYBERGFX_CAN_BUILD_AVX2
static void CYBERGFX_TARGET_AVX2 cybergfx_blit_argb32_unity_avx2(
    const UBYTE *src, ULONG *dst, LONG width, const struct InternalColor *tint,
    const struct ZunePixelLayout *dl) {
  if (width <= 0) {
    return;
  }

  if (!tint) {
    memcpy(dst, src, (ULONG)width * sizeof(ULONG));
    return;
  }

  __m256i tint16_avx = _mm256_setr_epi16(
      tint->a, tint->r, tint->g, tint->b, tint->a, tint->r, tint->g, tint->b,
      tint->a, tint->r, tint->g, tint->b, tint->a, tint->r, tint->g, tint->b);

  LONG i = 0;
  for (; i + 7 < width; i += 8) {
    __m256i pixels = _mm256_loadu_si256((const __m256i *)(src + i * 4));
    __m256i out = cybergfx_tint_argb32_avx2(pixels, tint16_avx);
    _mm256_storeu_si256((__m256i *)(dst + i), out);
  }

  for (; i < width; i++) {
    cybergfx_blit_argb32_unity_scalar(src + i * 4, dst + i, 1, tint, dl);
  }
}
#endif

/*
 * The vector tint paths emit native ARGB32, so they only serve a destination
 * that orders its components that way. Anything else takes the scalar path,
 * which packs through the layout.
 */
void cybergfx_blit_argb32_unity(const UBYTE *src, ULONG *dst, LONG width,
                                const struct InternalColor *tint,
                                const struct ZunePixelLayout *dl) {
  UBYTE perm[16];

  if (zunegfx_build_src_permute(dl, perm)) {
    cybergfx_simd_level level = cybergfx_get_simd_level();

#if CYBERGFX_CAN_BUILD_AVX2
    if (level == CYBERGFX_SIMD_AVX2) {
      cybergfx_blit_argb32_unity_avx2(src, dst, width, tint, dl);
      return;
    }
#endif
#if defined(__SSE2__)
    if (level == CYBERGFX_SIMD_SSE2) {
      cybergfx_blit_argb32_unity_sse2(src, dst, width, tint, dl);
      return;
    }
#endif
    (void)level;
  }

  cybergfx_blit_argb32_unity_scalar(src, dst, width, tint, dl);
}

/*****************************************************************************/
/* ARGB32 Packing                                                            */
/*****************************************************************************/

/* Scalar implementation */
static void cybergfx_make_argb32_batch4_scalar(const UBYTE a[4],
                                               const UBYTE r[4],
                                               const UBYTE g[4],
                                               const UBYTE b[4],
                                               ULONG pixels_out[4]) {
  for (WORD i = 0; i < 4; i++) {
    pixels_out[i] = (((ULONG)a[i]) << 24) | (((ULONG)r[i]) << 16) |
                    (((ULONG)g[i]) << 8) | ((ULONG)b[i]);
  }
}

#if defined(__SSE2__)
/* SSE2 implementation - pack 4 ARGB32 pixels using integer SIMD */
static void cybergfx_make_argb32_batch4_sse2(const UBYTE a[4], const UBYTE r[4],
                                             const UBYTE g[4], const UBYTE b[4],
                                             ULONG pixels_out[4]) {
  /* Load bytes into 128-bit registers (only lower 32 bits used) */
  __m128i va =
      _mm_cvtsi32_si128(*(const int *)a); /* a[0-3] in lowest 4 bytes */
  __m128i vr = _mm_cvtsi32_si128(*(const int *)r);
  __m128i vg = _mm_cvtsi32_si128(*(const int *)g);
  __m128i vb = _mm_cvtsi32_si128(*(const int *)b);

  /* Unpack bytes to 16-bit integers (zero extend) */
  va = _mm_unpacklo_epi8(
      va, _mm_setzero_si128()); /* a[0] a[1] a[2] a[3] as 16-bit */
  vr = _mm_unpacklo_epi8(vr, _mm_setzero_si128());
  vg = _mm_unpacklo_epi8(vg, _mm_setzero_si128());
  vb = _mm_unpacklo_epi8(vb, _mm_setzero_si128());

  /* Unpack to 32-bit integers */
  va = _mm_unpacklo_epi16(
      va, _mm_setzero_si128()); /* a[0] a[1] a[2] a[3] as 32-bit */
  vr = _mm_unpacklo_epi16(vr, _mm_setzero_si128());
  vg = _mm_unpacklo_epi16(vg, _mm_setzero_si128());
  vb = _mm_unpacklo_epi16(vb, _mm_setzero_si128());

  /* Shift to correct positions: A<<24 | R<<16 | G<<8 | B */
  va = _mm_slli_epi32(va, 24);
  vr = _mm_slli_epi32(vr, 16);
  vg = _mm_slli_epi32(vg, 8);
  /* b stays at position 0 */

  /* Combine all channels with OR */
  __m128i result = _mm_or_si128(va, vr);
  result = _mm_or_si128(result, vg);
  result = _mm_or_si128(result, vb);

  /* Store result */
  _mm_storeu_si128((__m128i *)pixels_out, result);
}
#endif

#if defined(__ARM_NEON) || defined(__ARM_NEON__)
/* NEON implementation - pack 4 ARGB32 pixels using integer SIMD */
static void cybergfx_make_argb32_batch4_neon(const UBYTE a[4], const UBYTE r[4],
                                             const UBYTE g[4], const UBYTE b[4],
                                             ULONG pixels_out[4]) {
  /* Load bytes into 8x8 vectors (only lower 4 bytes used) */
  uint8x8_t va = vld1_u8(a); /* Load a[0-7], but only use first 4 */
  uint8x8_t vr = vld1_u8(r);
  uint8x8_t vg = vld1_u8(g);
  uint8x8_t vb = vld1_u8(b);

  /* Widen to 16-bit */
  uint16x4_t va16 = vget_low_u16(vmovl_u8(va));
  uint16x4_t vr16 = vget_low_u16(vmovl_u8(vr));
  uint16x4_t vg16 = vget_low_u16(vmovl_u8(vg));
  uint16x4_t vb16 = vget_low_u16(vmovl_u8(vb));

  /* Widen to 32-bit */
  uint32x4_t va32 = vmovl_u16(va16);
  uint32x4_t vr32 = vmovl_u16(vr16);
  uint32x4_t vg32 = vmovl_u16(vg16);
  uint32x4_t vb32 = vmovl_u16(vb16);

  /* Shift to correct positions */
  va32 = vshlq_n_u32(va32, 24);
  vr32 = vshlq_n_u32(vr32, 16);
  vg32 = vshlq_n_u32(vg32, 8);

  /* Combine all channels with OR */
  uint32x4_t result = vorrq_u32(va32, vr32);
  result = vorrq_u32(result, vg32);
  result = vorrq_u32(result, vb32);

  /* Store result */
  vst1q_u32(pixels_out, result);
}
#endif

/* Dispatcher function */
void cybergfx_make_argb32_batch4(const UBYTE a[4], const UBYTE r[4],
                                 const UBYTE g[4], const UBYTE b[4],
                                 ULONG pixels_out[4]) {
  static void (*impl)(const UBYTE[4], const UBYTE[4], const UBYTE[4],
                      const UBYTE[4], ULONG[4]) = NULL;

  if (!impl) {
    cybergfx_simd_level level = cybergfx_get_simd_level();

#if defined(__SSE2__)
    if (level >= CYBERGFX_SIMD_SSE2) {
      impl = cybergfx_make_argb32_batch4_sse2;
    } else
#endif
#if defined(__ARM_NEON) || defined(__ARM_NEON__)
        if (level == CYBERGFX_SIMD_NEON) {
      impl = cybergfx_make_argb32_batch4_neon;
    } else
#endif
    {
      impl = cybergfx_make_argb32_batch4_scalar;
    }
  }

  impl(a, r, g, b, pixels_out);
}

/*****************************************************************************/
/* ARGB32 Alpha Blending - Texture Compositing                               */
/*****************************************************************************/

/* Scalar implementation of Porter-Duff "source over" blending */
static void cybergfx_blend_argb32_batch4_scalar(ULONG dst[4], const ULONG src[4],
                                               const struct ZunePixelLayout *dl) {
  for (WORD i = 0; i < 4; i++) {
    UBYTE sa, sr, sg, sb, da, dr, dg, db;

    /* Source is always native ARGB32; the destination uses its own order */
    unpack_argb32(src[i], &sa, &sr, &sg, &sb);

    /* Fast path: fully transparent source */
    if (sa == 0)
      continue;

    /* Fast path: fully opaque source */
    if (sa == 255) {
      dst[i] = pack_pixel(dl, 0xFF, sr, sg, sb);
      continue;
    }

    unpack_pixel(dl, dst[i], &da, &dr, &dg, &db);
    (void)da;

    /* Fixed-point blending: alpha in 1-256 range */
    ULONG alpha = sa + 1;
    ULONG inv_alpha = 257 - alpha;

    dst[i] = pack_pixel(dl, 0xFF,
                        (UBYTE)((alpha * sr + inv_alpha * dr) >> 8),
                        (UBYTE)((alpha * sg + inv_alpha * dg) >> 8),
                        (UBYTE)((alpha * sb + inv_alpha * db) >> 8));
  }
}

#if defined(__SSE2__)
/* SSE2 implementation - blend 4 ARGB32 pixels in parallel
 *
 * Uses 16-bit fixed-point arithmetic for blending.
 * Formula: out = src * alpha + dst * (256 - alpha) >> 8
 */
static void cybergfx_blend_argb32_batch4_sse2(ULONG dst[4], const ULONG src[4]) {
  const __m128i zero = _mm_setzero_si128();
  const __m128i alpha_mask = _mm_set1_epi32(0x000000FF);
  const __m128i const_256 = _mm_set1_epi16(256);
  const __m128i const_ff = _mm_set1_epi32(0xFF);

  /* Load source and destination pixels */
  __m128i vsrc = _mm_loadu_si128((const __m128i *)src);
  __m128i vdst = _mm_loadu_si128((const __m128i *)dst);

  /* Native ARGB32: alpha is the low byte of each 32-bit word */
  __m128i valpha32 = _mm_and_si128(vsrc, const_ff);

  /* Check for fully transparent (alpha == 0) or fully opaque (alpha == 255) */
  __m128i alpha_zero = _mm_cmpeq_epi32(valpha32, zero);
  __m128i alpha_full = _mm_cmpeq_epi32(valpha32, const_ff);

  /* If all alphas are 0, return unchanged dst */
  if (_mm_movemask_epi8(alpha_zero) == 0xFFFF) {
    return;
  }

  /* If all alphas are 255, return src */
  if (_mm_movemask_epi8(alpha_full) == 0xFFFF) {
    _mm_storeu_si128((__m128i *)dst, vsrc);
    return;
  }

  /* Unpack pixels to 16-bit for blending */
  __m128i src_lo = _mm_unpacklo_epi8(vsrc, zero);  /* pixels 0,1 as 16-bit ARGB */
  __m128i src_hi = _mm_unpackhi_epi8(vsrc, zero);  /* pixels 2,3 as 16-bit ARGB */
  __m128i dst_lo = _mm_unpacklo_epi8(vdst, zero);
  __m128i dst_hi = _mm_unpackhi_epi8(vdst, zero);

  /* Create alpha vectors for each pixel pair (broadcast alpha to all channels) */
  /* For pixels 0,1: extract alpha and broadcast */
  __m128i alpha_lo = _mm_shufflelo_epi16(src_lo, _MM_SHUFFLE(0, 0, 0, 0));
  alpha_lo = _mm_shufflehi_epi16(alpha_lo, _MM_SHUFFLE(0, 0, 0, 0));

  /* For pixels 2,3 */
  __m128i alpha_hi = _mm_shufflelo_epi16(src_hi, _MM_SHUFFLE(0, 0, 0, 0));
  alpha_hi = _mm_shufflehi_epi16(alpha_hi, _MM_SHUFFLE(0, 0, 0, 0));

  /* Calculate inverse alpha (256 - alpha) */
  __m128i inv_alpha_lo = _mm_sub_epi16(const_256, alpha_lo);
  __m128i inv_alpha_hi = _mm_sub_epi16(const_256, alpha_hi);

  /* Blend: result = (src * alpha + dst * inv_alpha) >> 8 */
  __m128i blend_lo = _mm_add_epi16(
    _mm_mullo_epi16(src_lo, alpha_lo),
    _mm_mullo_epi16(dst_lo, inv_alpha_lo)
  );
  __m128i blend_hi = _mm_add_epi16(
    _mm_mullo_epi16(src_hi, alpha_hi),
    _mm_mullo_epi16(dst_hi, inv_alpha_hi)
  );

  /* Shift right by 8 and pack back to 8-bit */
  blend_lo = _mm_srli_epi16(blend_lo, 8);
  blend_hi = _mm_srli_epi16(blend_hi, 8);
  __m128i result = _mm_packus_epi16(blend_lo, blend_hi);

  /* Set alpha channel to 255 */
  result = _mm_or_si128(result, alpha_mask);

  /* Handle per-pixel transparency: blend result with original based on alpha */
  /* Use alpha_zero mask to select between original dst and blended result */
  result = _mm_or_si128(
    _mm_and_si128(alpha_zero, vdst),
    _mm_andnot_si128(alpha_zero, result)
  );

  _mm_storeu_si128((__m128i *)dst, result);
}
#endif

#if CYBERGFX_CAN_BUILD_AVX2
/* AVX2 implementation - blend 8 ARGB32 pixels in parallel */
static void CYBERGFX_TARGET_AVX2 cybergfx_blend_argb32_batch8_avx2(ULONG dst[8], const ULONG src[8]) {
  const __m256i zero = _mm256_setzero_si256();
  const __m256i alpha_mask = _mm256_set1_epi32(0x000000FF);
  const __m256i const_256 = _mm256_set1_epi16(256);
  const __m256i const_ff = _mm256_set1_epi32(0xFF);

  /* Load source and destination pixels */
  __m256i vsrc = _mm256_loadu_si256((const __m256i *)src);
  __m256i vdst = _mm256_loadu_si256((const __m256i *)dst);

  /* Native ARGB32: alpha is the low byte of each 32-bit word */
  __m256i valpha32 = _mm256_and_si256(vsrc, const_ff);

  /* Check for fully transparent or fully opaque */
  __m256i alpha_zero = _mm256_cmpeq_epi32(valpha32, zero);
  __m256i alpha_full = _mm256_cmpeq_epi32(valpha32, const_ff);

  if (_mm256_movemask_epi8(alpha_zero) == (int)0xFFFFFFFF) {
    return;
  }

  if (_mm256_movemask_epi8(alpha_full) == (int)0xFFFFFFFF) {
    _mm256_storeu_si256((__m256i *)dst, vsrc);
    return;
  }

  /* Unpack to 16-bit */
  __m256i src_lo = _mm256_unpacklo_epi8(vsrc, zero);
  __m256i src_hi = _mm256_unpackhi_epi8(vsrc, zero);
  __m256i dst_lo = _mm256_unpacklo_epi8(vdst, zero);
  __m256i dst_hi = _mm256_unpackhi_epi8(vdst, zero);

  /* Broadcast alpha */
  __m256i alpha_lo = _mm256_shufflelo_epi16(src_lo, _MM_SHUFFLE(0, 0, 0, 0));
  alpha_lo = _mm256_shufflehi_epi16(alpha_lo, _MM_SHUFFLE(0, 0, 0, 0));
  __m256i alpha_hi = _mm256_shufflelo_epi16(src_hi, _MM_SHUFFLE(0, 0, 0, 0));
  alpha_hi = _mm256_shufflehi_epi16(alpha_hi, _MM_SHUFFLE(0, 0, 0, 0));

  /* Inverse alpha */
  __m256i inv_alpha_lo = _mm256_sub_epi16(const_256, alpha_lo);
  __m256i inv_alpha_hi = _mm256_sub_epi16(const_256, alpha_hi);

  /* Blend */
  __m256i blend_lo = _mm256_add_epi16(
    _mm256_mullo_epi16(src_lo, alpha_lo),
    _mm256_mullo_epi16(dst_lo, inv_alpha_lo)
  );
  __m256i blend_hi = _mm256_add_epi16(
    _mm256_mullo_epi16(src_hi, alpha_hi),
    _mm256_mullo_epi16(dst_hi, inv_alpha_hi)
  );

  blend_lo = _mm256_srli_epi16(blend_lo, 8);
  blend_hi = _mm256_srli_epi16(blend_hi, 8);
  __m256i result = _mm256_packus_epi16(blend_lo, blend_hi);

  result = _mm256_or_si256(result, alpha_mask);

  result = _mm256_or_si256(
    _mm256_and_si256(alpha_zero, vdst),
    _mm256_andnot_si256(alpha_zero, result)
  );

  _mm256_storeu_si256((__m256i *)dst, result);
}
#endif

#if defined(__ARM_NEON) || defined(__ARM_NEON__)
/* NEON implementation - blend 4 ARGB32 pixels in parallel */
static void cybergfx_blend_argb32_batch4_neon(ULONG dst[4], const ULONG src[4],
                                             const struct ZunePixelLayout *dl) {
  UBYTE perm[16];
  UBYTE abyte;
  uint8x16_t vsrc = vld1q_u8((const uint8_t *)src);
  uint8x16_t vdst = vld1q_u8((const uint8_t *)dst);
  uint8x16_t valpha;

  /* Reorder the native-ARGB32 source into the destination's component order.
   * One table lookup per four pixels, so everything below can work in the
   * destination's order with no further conversion. */
  if (!zunegfx_build_src_permute(dl, perm))
    vsrc = vqtbl1q_u8(vsrc, vld1q_u8(perm));

  /* Broadcast each pixel's alpha, which now sits where the destination keeps it */
  abyte = ZUNEGFX_ALPHA_BYTE(dl);
  {
    uint8x16_t alpha_shuffle = {
      abyte,      abyte,      abyte,      abyte,
      (UBYTE)(4  + abyte), (UBYTE)(4  + abyte), (UBYTE)(4  + abyte), (UBYTE)(4  + abyte),
      (UBYTE)(8  + abyte), (UBYTE)(8  + abyte), (UBYTE)(8  + abyte), (UBYTE)(8  + abyte),
      (UBYTE)(12 + abyte), (UBYTE)(12 + abyte), (UBYTE)(12 + abyte), (UBYTE)(12 + abyte)
    };
    valpha = vqtbl1q_u8(vsrc, alpha_shuffle);
  }

  /* Compute inverse alpha (255 - alpha) */
  uint8x16_t vinv_alpha = vsubq_u8(vdupq_n_u8(255), valpha);

  /* Blend using: result = (src * alpha + dst * inv_alpha + 128) >> 8
   * We use the NEON vmull for 8x16->16 multiplication */

  /* Split into low and high halves for 16-bit math */
  uint8x8_t src_lo = vget_low_u8(vsrc);
  uint8x8_t src_hi = vget_high_u8(vsrc);
  uint8x8_t dst_lo = vget_low_u8(vdst);
  uint8x8_t dst_hi = vget_high_u8(vdst);
  uint8x8_t alpha_lo = vget_low_u8(valpha);
  uint8x8_t alpha_hi = vget_high_u8(valpha);
  uint8x8_t inv_alpha_lo = vget_low_u8(vinv_alpha);
  uint8x8_t inv_alpha_hi = vget_high_u8(vinv_alpha);

  /* Multiply and add */
  uint16x8_t blend_lo = vmlal_u8(vmull_u8(src_lo, alpha_lo), dst_lo, inv_alpha_lo);
  uint16x8_t blend_hi = vmlal_u8(vmull_u8(src_hi, alpha_hi), dst_hi, inv_alpha_hi);

  /* Divide by 255, not 256: t += 128; t += t >> 8; t >>= 8. Plain
   * (t + 128) >> 8 loses a step per composite, so repeatedly blending a
   * transparent source over the same pixel would slowly darken it. */
  blend_lo = vaddq_u16(blend_lo, vdupq_n_u16(128));
  blend_hi = vaddq_u16(blend_hi, vdupq_n_u16(128));
  blend_lo = vaddq_u16(blend_lo, vshrq_n_u16(blend_lo, 8));
  blend_hi = vaddq_u16(blend_hi, vshrq_n_u16(blend_hi, 8));

  /* Narrow back to 8-bit */
  uint8x8_t result_lo = vshrn_n_u16(blend_lo, 8);
  uint8x8_t result_hi = vshrn_n_u16(blend_hi, 8);
  uint8x16_t result = vcombine_u8(result_lo, result_hi);

  /* Set alpha to 255 in whichever byte the destination uses for it */
  {
    UBYTE m[16];
    WORD k;

    for (k = 0; k < 16; k++)
      m[k] = ((k & 3) == abyte) ? 255 : 0;
    result = vorrq_u8(result, vld1q_u8(m));
  }

  /* Leave the destination untouched where the source is fully transparent,
   * matching the scalar and SSE2 paths (which skip those pixels entirely). */
  uint8x16_t zero_mask = vceqq_u8(valpha, vdupq_n_u8(0));
  result = vbslq_u8(zero_mask, vdst, result);

  vst1q_u8((uint8_t *)dst, result);
}
#endif

/*
 * Dispatchers. The vector paths work in the destination's component order;
 * SSE2/AVX2 still assume alpha in the low byte, so a destination that orders
 * its components differently takes the NEON path or the scalar one.
 */
void cybergfx_blend_argb32_batch4(ULONG dst[4], const ULONG src[4],
                                  const struct ZunePixelLayout *dl) {
    UBYTE perm[16];
    BOOL identity = zunegfx_build_src_permute(dl, perm);
    cybergfx_simd_level level = cybergfx_get_simd_level();

#if defined(__ARM_NEON) || defined(__ARM_NEON__)
    if (level == CYBERGFX_SIMD_NEON) {
        cybergfx_blend_argb32_batch4_neon(dst, src, dl);
        return;
    }
#endif
#if defined(__SSE2__)
    if (identity && level >= CYBERGFX_SIMD_SSE2) {
        cybergfx_blend_argb32_batch4_sse2(dst, src);
        return;
    }
#endif
    (void)identity;
    (void)level;
    cybergfx_blend_argb32_batch4_scalar(dst, src, dl);
}

void cybergfx_blend_argb32_batch8(ULONG dst[8], const ULONG src[8],
                                  const struct ZunePixelLayout *dl) {
#if CYBERGFX_CAN_BUILD_AVX2
    UBYTE perm[16];

    if (zunegfx_build_src_permute(dl, perm)
        && cybergfx_get_simd_level() == CYBERGFX_SIMD_AVX2) {
        cybergfx_blend_argb32_batch8_avx2(dst, src);
        return;
    }
#endif
    cybergfx_blend_argb32_batch4(dst, src, dl);
    cybergfx_blend_argb32_batch4(dst + 4, src + 4, dl);
}

/* Row blending - process entire scanlines efficiently */
void cybergfx_blend_argb32_row(ULONG *dst, const ULONG *src, LONG count,
                               const struct ZunePixelLayout *dl) {
    LONG i = 0;

    if (count <= 0)
        return;

#if CYBERGFX_CAN_BUILD_AVX2
    if (cybergfx_get_simd_level() == CYBERGFX_SIMD_AVX2) {
        for (; i + 7 < count; i += 8)
            cybergfx_blend_argb32_batch8(dst + i, src + i, dl);
    }
#endif

    for (; i + 3 < count; i += 4)
        cybergfx_blend_argb32_batch4(dst + i, src + i, dl);

    if (i < count) {
        ULONG tail_dst[4], tail_src[4];
        LONG rest = count - i, k;

        for (k = 0; k < rest; k++) {
            tail_dst[k] = dst[i + k];
            tail_src[k] = src[i + k];
        }
        for (; k < 4; k++) {
            tail_dst[k] = 0;
            tail_src[k] = 0;      /* alpha 0 -> destination left alone */
        }

        cybergfx_blend_argb32_batch4_scalar(tail_dst, tail_src, dl);

        for (k = 0; k < rest; k++)
            dst[i + k] = tail_dst[k];
    }
}
