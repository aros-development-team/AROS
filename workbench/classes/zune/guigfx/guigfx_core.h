/* SPDX-License-Identifier: MIT */
/* guigfx_core: the size and placement arithmetic of Guigfx.mcc, without
 * AROS calls, so that it can be tested on the host. */
#ifndef GUIGFX_CORE_H
#define GUIGFX_CORE_H

/* The scale mode bits of Guigfx_mcc.h. */
#define GG_SCALEUP            1
#define GG_SCALEDOWN          2
#define GG_KEEPASPECT_PICTURE 4
#define GG_KEEPASPECT_SCREEN  8
#define GG_SCALEMASK          15

struct gg_place
{
    long w, h;      /* size the picture is drawn at */
    long x, y;      /* its offset inside the object */
};

/* Where a picture of natural size cw x ch goes in an area of aw x ah:
 * without scaling at its natural size in the top-left corner; with a
 * KEEPASPECT bit as large as fits with its proportions, centred; else
 * stretched over the area. Sizes below 1 become 1. */
void gg_place(unsigned mode, long cw, long ch, long aw, long ah, struct gg_place *p);

/* MUIM_AskMinMax additions: the natural size is the default; the minimum
 * is 2 x 2 with SCALEDOWN, else the natural size; the maximum is
 * unlimited (maxmax) with SCALEUP, else the natural size. */
void gg_minmax(unsigned mode, long cw, long ch, long maxmax,
               long *minw, long *minh, long *defw, long *defh, long *maxw, long *maxh);

/* The natural size of a w x h picture whose pixels have the aspect
 * ax:ay (width:height) on a screen whose pixels measure rx:ry (the
 * DisplayInfo Resolution), stretching one side so that it looks right;
 * never smaller than w x h. Zero or missing values give w x h. */
void gg_correct(long w, long h, long ax, long ay, long rx, long ry, long *cw, long *ch);

/* A show rectangle (MaxX and MaxY exclusive, as Guigfx.mcc keeps it)
 * limited to a w x h picture; an empty or reversed one becomes the
 * whole picture. */
void gg_clip_rect(long w, long h, long *minx, long *miny, long *maxx, long *maxy);

#endif
