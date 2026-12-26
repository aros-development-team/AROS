/* SPDX-License-Identifier: MIT */
/* zk_picture_core: palette pictures, masks and colour keys as straight
 * A,R,G,B pixels, without AROS calls, so they can be tested on the host. */
#ifndef ZK_PICTURE_CORE_H
#define ZK_PICTURE_CORE_H

#include <stdint.h>

/* Pen numbers (w x h bytes, rows of index_modulo bytes) to A,R,G,B with a
 * palette of RGB32 triplets (three 32-bit values per pen, the top byte of
 * each is used, as LoadRGB32() and PDTA_CRegs have them). Pens at or past
 * ncolors become opaque black. */
void zk_picture_clut_to_argb(const unsigned char *index, long w, long h,
                             long index_modulo, const uint32_t *rgb32,
                             unsigned long ncolors, unsigned char *argb);

/* A grey RGB32 palette of n pens, pen i at 255 * i / n, as Guigfx.mcc has
 * always made it (the last pen is not white). */
void zk_picture_grey_rgb32(uint32_t *rgb32, unsigned long n);

/* Alpha 0 for every pixel whose R,G,B equal rgb (0x00RRGGBB); returns how
 * many pixels became transparent. */
long zk_picture_key(unsigned char *argb, long n, uint32_t rgb);

/* Alpha 0 where the 1-bit mask plane (rows of bytes_per_row bytes, bit 7
 * of the first byte is pixel 0) has a 0. */
void zk_picture_mask(unsigned char *argb, long w, long h,
                     const unsigned char *plane, long bytes_per_row);

/* The pens of an Intuition Image: depth planes of h rows of (w + 15) / 16
 * 16-bit words each (bit 15 of a word is its leftmost pixel). As
 * DrawImage() does, a plane whose bit is set in planepick takes the next
 * plane of data; any other plane is all ones or all zeros as its bit in
 * planeonoff says. pens: w * h bytes. */
void zk_picture_image_pens(const uint16_t *data, long w, long h, int depth,
                           unsigned planepick, unsigned planeonoff, unsigned char *pens);

/* Nonzero when any of n pixels is not fully opaque. */
int zk_picture_has_alpha(const unsigned char *argb, long n);

#endif
