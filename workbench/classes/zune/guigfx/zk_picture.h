/* SPDX-License-Identifier: MIT */
/* zk_picture: reads a picture file of any format the system's datatypes
 * know into memory, as zk_imageview wants it. */
#ifndef ZK_PICTURE_H
#define ZK_PICTURE_H

#include <exec/types.h>

/* The picture as w x h pixels of four bytes A, R, G, B (RECTFMT_ARGB), or
 * NULL when the file is missing, is no picture or there is no memory. A
 * picture without an alpha channel is opaque. Give it back with FreeVec().
 */
UBYTE *zk_picture_load(const char *file, LONG *w, LONG *h);

/* What zk_picture_load_info() learnt besides the pixels. */
struct zk_picture_info
{
    LONG aspect_x, aspect_y;    /* pixel aspect of the file, 1:1 if none   */
    BOOL transparent;           /* some pixel is not fully opaque          */
};

/* The same as zk_picture_load(), and in addition a file with a mask plane
 * or a transparent pen (ILBM mskHasMask, mskHasTransparentColor) gets
 * alpha 0 where it is transparent; zk_picture_load() keeps those pixels
 * opaque. info may be NULL. */
UBYTE *zk_picture_load_info(const char *file, LONG *w, LONG *h, struct zk_picture_info *info);

/* The top-left w x h pixels of a bitmap as A,R,G,B, opaque. A bitmap of up
 * to 8 planes is read as pens and coloured with rgb32 (three 32-bit values
 * per pen, see zk_picture_core.h; ncolors pens); a deeper one is read as
 * it is and rgb32 is not used. NULL when there is no memory. Needs
 * graphics.library (GfxBase) and cybergraphics.library for deep
 * bitmaps. Give the pixels back with FreeVec(). */
struct BitMap;
UBYTE *zk_picture_from_bitmap(struct BitMap *bm, LONG w, LONG h, const ULONG *rgb32, ULONG ncolors);

#endif
