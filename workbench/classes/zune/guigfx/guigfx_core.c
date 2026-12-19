/* SPDX-License-Identifier: MIT */
/* guigfx_core: see guigfx_core.h. */
#include "guigfx_core.h"

static long atleast1(long v) { return v < 1 ? 1 : v; }

void gg_place(unsigned mode, long cw, long ch, long aw, long ah, struct gg_place *p)
{
    cw = atleast1(cw); ch = atleast1(ch);
    aw = atleast1(aw); ah = atleast1(ah);
    if (!(mode & GG_SCALEMASK)) {
        p->w = cw; p->h = ch; p->x = p->y = 0;
    } else if (mode & (GG_KEEPASPECT_PICTURE | GG_KEEPASPECT_SCREEN)) {
        /* The smaller of the two factors, compared without division:
           aw / cw < ah / ch  <=>  aw * ch < ah * cw. */
        if ((long long)aw * ch <= (long long)ah * cw) {
            p->w = aw;
            p->h = atleast1((long)((long long)ch * aw / cw));
        } else {
            p->h = ah;
            p->w = atleast1((long)((long long)cw * ah / ch));
        }
        if (p->w > aw) p->w = aw;
        if (p->h > ah) p->h = ah;
        p->x = (aw - p->w) / 2;
        p->y = (ah - p->h) / 2;
    } else {
        p->w = aw; p->h = ah; p->x = p->y = 0;
    }
}

void gg_minmax(unsigned mode, long cw, long ch, long maxmax,
               long *minw, long *minh, long *defw, long *defh, long *maxw, long *maxh)
{
    cw = atleast1(cw); ch = atleast1(ch);
    *defw = cw; *defh = ch;
    if (mode & GG_SCALEDOWN) { *minw = 2; *minh = 2; }
    else { *minw = cw; *minh = ch; }
    if (mode & GG_SCALEUP) { *maxw = maxmax; *maxh = maxmax; }
    else { *maxw = cw; *maxh = ch; }
}

void gg_correct(long w, long h, long ax, long ay, long rx, long ry, long *cw, long *ch)
{
    long long num, den;
    *cw = atleast1(w); *ch = atleast1(h);
    if (ax <= 0 || ay <= 0 || rx <= 0 || ry <= 0)
        return;
    /* Screen pixels across per screen pixel down for one picture pixel. */
    num = (long long)ax * ry;
    den = (long long)ay * rx;
    if (num > den)
        *cw = atleast1((long)((*cw * num + den / 2) / den));
    else if (num < den)
        *ch = atleast1((long)((*ch * den + num / 2) / num));
}

void gg_clip_rect(long w, long h, long *minx, long *miny, long *maxx, long *maxy)
{
    if (*minx < 0) *minx = 0;
    if (*miny < 0) *miny = 0;
    if (*maxx > w) *maxx = w;
    if (*maxy > h) *maxy = h;
    if (*minx >= *maxx || *miny >= *maxy) {
        *minx = *miny = 0;
        *maxx = w;
        *maxy = h;
    }
}
