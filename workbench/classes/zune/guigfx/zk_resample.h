/* SPDX-License-Identifier: MIT */
/* zk_resample: scaling a picture with alpha, without AROS. */
#ifndef ZK_RESAMPLE_H
#define ZK_RESAMPLE_H
/* Filters of zk_resample_argb_rect(). */
#define ZK_RESAMPLE_NEAREST 0   /* the source pixel under each output centre */
#define ZK_RESAMPLE_SMOOTH  1   /* area average when shrinking, linear when
                                   growing, on premultiplied alpha */

/* Scales the part sx, sy, part_width x part_height of a picture of
 * source_width x source_height straight A,R,G,B pixels, rows of modulo
 * bytes, to width x height pixels written to output (width * height * 4
 * bytes, the caller's; rows packed). Each axis on its own, so the aspect
 * may change. Sizes 1..32767; the part must lie inside the picture.
 * Integer arithmetic only, fit for a repaint of a window being resized.
 * Returns 0 for bad arguments or when the weight tables cannot be
 * allocated, 1 otherwise. Implemented in zk_resample_rect.c, which
 * needs neither libm nor the Lanczos tables. */
int zk_resample_argb_rect(const unsigned char *source, long source_width,
                          long source_height, long modulo, long sx, long sy,
                          long part_width, long part_height,
                          unsigned char *output, long width, long height,
                          int filter);
#endif
