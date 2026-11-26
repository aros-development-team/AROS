/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    ZuneGfx Library - shape rasteriser
*/

#include <math.h>
#include <stddef.h>
#include <stdlib.h>

#include "zune_raster.h"

#define CHUNK       64      /* pixels shaded per pass, kept small for AROS stacks */
#define MAX_PENDING 16      /* opaque runs carried down into rectangles */

struct Geometry
{
    float cx, cy, hw, hh, r, bw;
    BOOL border, aa, ellipse;
    ULONG bargb;                            /* the border's colour when not sampled */
    const struct ZuneRasterPaint *bsample;  /* the border, when sampled per pixel */
};

/* An opaque single-colour rectangle still growing downwards */
struct Pending
{
    WORD x, y;
    UWORD w, h;
    ULONG argb;
};

struct Emitter
{
    const struct ZuneRasterSurface *s;
    struct Pending p[MAX_PENDING];
    WORD count;
    UWORD min_solid;
};

/* Fraction of the pixel inside the edge; f is the pixel's width along the normal */
static inline float coverage(float d, float f, BOOL aa)
{
    float c;

    if (!aa)
        return d < 0.0f ? 1.0f : 0.0f;

    c = 0.5f - d / (2.0f * (float)ZUNE_AA_HALF_BAND * f);
    return c < 0.0f ? 0.0f : (c > 1.0f ? 1.0f : c);
}

static inline ULONG channel(ULONG fill, UBYTE shift, float border, float wf, float wb, float a)
{
    float v = (((fill >> shift) & 0xFF) * wf + border * wb) / a + 0.5f;

    return (ULONG)(v > 255.0f ? 255.0f : v) << shift;
}

/* The fill under the border, coverage applied once */
static ULONG combine(float cov, float ring, BOOL has_fill, ULONG fill, ULONG border)
{
    float ba = (border >> 24) / 255.0f;
    float wf = has_fill ? (fill >> 24) / 255.0f * (cov - ring * ba) : 0.0f;
    float wb = ba * ring;
    float a = wf + wb;

    if (a * 255.0f < 0.5f)
        return 0;

    return ((ULONG)(a * 255.0f + 0.5f) << 24) |
           channel(fill, 16, (border >> 16) & 0xFF, wf, wb, a) |
           channel(fill, 8, (border >> 8) & 0xFF, wf, wb, a) |
           channel(fill, 0, border & 0xFF, wf, wb, a);
}

/*
 * Distance to the ellipse, k0 (k0 - 1) / k1 with k0 = |p / r| and
 * k1 = |p / r^2|: exact on a circle, close to the true one near the edge
 * otherwise. f is the pixel's width along the normal there.
 */
static float ellipse_distance(const struct Geometry *g, float px, float py, float *f)
{
    float ux = px / g->hw, uy = py / g->hh;
    float vx = ux / g->hw, vy = uy / g->hh;
    float k0 = sqrtf(ux * ux + uy * uy), k1 = sqrtf(vx * vx + vy * vy);

    if (k1 <= 0.0f)
    {
        *f = 1.0f;
        return -(g->hw < g->hh ? g->hw : g->hh);
    }
    *f = (fabsf(vx) + fabsf(vy)) / k1;
    return k0 * (k0 - 1.0f) / k1;
}

/* The shape's colour at one pixel */
static ULONG shade(const struct Geometry *g, WORD x, WORD y, BOOL has_fill, ULONG fill, ULONG border)
{
    float px = (x + 0.5f) - g->cx, py = (y + 0.5f) - g->cy;
    float qx = fabsf(px) - (g->hw - g->r), qy = fabsf(py) - (g->hh - g->r);
    float d, f = 1.0f, cov, ring = 0.0f;

    if (g->ellipse)
        d = ellipse_distance(g, px, py, &f);
    else if (qx > 0.0f && qy > 0.0f)
    {
        /* In a corner the distance is to the arc, and a pixel is wider diagonally */
        float len = sqrtf(qx * qx + qy * qy);

        d = len - g->r;
        f = (qx + qy) / len;
    }
    else
        d = (qx > qy ? qx : qy) - g->r;

    cov = coverage(d, f, g->aa);
    if (cov <= 0.0f)
        return 0;
    if (g->border)
        ring = cov - coverage(d + g->bw, f, g->aa);

    return combine(cov, ring, has_fill, fill, border);
}

static void flush_pending(struct Emitter *e, WORD i)
{
    struct Pending *p = &e->p[i];

    e->s->fill_rect(e->s->ctx, p->x, p->y, p->w, p->h, p->argb);
    e->p[i] = e->p[--e->count];
}

/* An opaque run on row y; it joins the run before it if they touch */
static void add_solid(struct Emitter *e, WORD x, WORD y, UWORD w, ULONG argb)
{
    struct Pending *last = e->count ? &e->p[e->count - 1] : NULL;

    if (last && last->y == y && last->x + last->w == x && last->argb == argb)
    {
        last->w += w;
        return;
    }

    if (e->count == MAX_PENDING)
        flush_pending(e, 0);

    last = &e->p[e->count++];
    last->x = x;
    last->y = y;
    last->w = w;
    last->h = 1;
    last->argb = argb;
}

/* Runs on row y that line up with a rectangle above extend it; rectangles that
 * did not continue are complete */
static void end_row(struct Emitter *e, WORD y)
{
    WORD i, j;

    for (i = 0; i < e->count; )
    {
        struct Pending *n = &e->p[i];
        BOOL merged = FALSE;

        if (n->y == y)
        {
            for (j = 0; j < e->count; j++)
            {
                struct Pending *o = &e->p[j];

                if (o->y + o->h == y && o->x == n->x && o->w == n->w && o->argb == n->argb)
                {
                    o->h++;
                    merged = TRUE;
                    break;
                }
            }
        }

        if (merged)
            e->p[i] = e->p[--e->count];
        else
            i++;
    }

    for (i = 0; i < e->count; )
    {
        struct Pending *p = &e->p[i];

        /* Complete once it ends above this row */
        if (p->y + p->h - 1 < y)
            flush_pending(e, i);
        else
            i++;
    }
}

/* Splits a shaded row into opaque runs, which become rectangles, and spans */
static void emit(struct Emitter *e, WORD x, WORD y, const ULONG *row, UWORD n)
{
    UWORD i = 0, j, k;

    while (i < n)
    {
        if (!(row[i] >> 24))
        {
            i++;
            continue;
        }

        if ((row[i] >> 24) == 0xFF)
        {
            for (j = i + 1; j < n && row[j] == row[i]; j++)
                ;
            if (j - i >= e->min_solid)
            {
                add_solid(e, x + i, y, j - i, row[i]);
                i = j;
                continue;
            }
        }

        /* Blended pixels, and opaque runs too short to be worth a rectangle */
        for (k = i; k < n && (row[k] >> 24); )
        {
            if ((row[k] >> 24) == 0xFF)
            {
                for (j = k + 1; j < n && row[j] == row[k]; j++)
                    ;
                if (j - k >= e->min_solid)
                    break;
                k = j;
            }
            else
                k++;
        }

        e->s->composite_span(e->s->ctx, x + i, y, k - i, row + i);
        i = k;
    }
}

static void segment(struct Emitter *e, const struct Geometry *g, const struct ZuneRasterPaint *fill,
                    WORD y, WORD x0, WORD x1)
{
    ULONG row[CHUNK], paint[CHUNK], bpaint[CHUNK];
    WORD x;
    UWORD i, n;

    for (x = x0; x <= x1; x += CHUNK)
    {
        n = (x1 - x + 1 < CHUNK) ? x1 - x + 1 : CHUNK;

        if (fill && fill->sample)
            fill->sample(fill->ctx, x, y, n, paint);
        if (g->bsample)
            g->bsample->sample(g->bsample->ctx, x, y, n, bpaint);

        for (i = 0; i < n; i++)
            row[i] = shade(g, x + i, y, fill != NULL,
                           fill ? (fill->sample ? paint[i] : fill->argb) : 0,
                           g->bsample ? bpaint[i] : g->bargb);

        emit(e, x, y, row, n);
    }
}

#define EPS 1e-3f       /* rounding slack for the analytic spans, in pixels */

/*
 * Half-width of the pixels of a row whose centres have distance d < c, at
 * vertical offset py from the centre. Every level set of a rounded rectangle
 * is a rounded rectangle again, grown by c (shrunk when c < 0) with radius
 * max(r + c, 0), so this is one interval. 0 when the row misses it.
 */
static float level_x(const struct Geometry *g, float py, float c)
{
    float hw = g->hw + c, hh = g->hh + c, r = g->r + c, dy;

    if (r < 0.0f)
        r = 0.0f;
    if (hw <= 0.0f || py >= hh)
        return 0.0f;
    if (py <= hh - r)
        return hw;
    dy = py - (hh - r);
    return hw - r + sqrtf(r * r - dy * dy);
}

struct Span
{
    BOOL valid;
    WORD lo, hi;
};

/* The pixel range for half-width x, nudged by eps: larger for "might be
 * covered", smaller where a wrong guess would show */
static void span_from(const struct Geometry *g, float x, float eps, struct Span *s)
{
    x += eps;
    s->valid = FALSE;
    if (x <= 0.0f)
        return;
    s->lo = (WORD)floorf(g->cx - x - 0.5f) + 1;
    s->hi = (WORD)ceilf(g->cx + x - 0.5f) - 1;
    s->valid = s->lo <= s->hi;
}

static BOOL in_span(const struct Span *s, WORD x)
{
    return s->valid && x >= s->lo && x <= s->hi;
}

/* How a piece of a row is drawn */
enum { P_FILL, P_RING, P_PIXELS };

struct Piece
{
    WORD a, b;
    UBYTE kind;
};

/* The band reaching furthest from the edge: a pixel is wider than 1 along the
 * normal only in a corner, at most sqrt(2) */
static float band(const struct Geometry *g, float py)
{
    if (!g->aa)
        return 0.0f;
    return (float)ZUNE_AA_HALF_BAND * (py > g->hh - g->r ? 1.41421356f : 1.0f);
}

/*
 * Cuts row y into pieces: none outside any coverage, a constant colour where a
 * pixel is fully inside the fill or fully inside the border ring, and
 * per-pixel shading only in the antialiasing bands between them.
 */
static WORD pieces(const struct Geometry *g, WORD y, WORD x0, WORD x1, struct Piece *out)
{
    float py = fabsf((y + 0.5f) - g->cy), m = band(g, py), x;
    struct Span any, full, inner_any, inner_full;
    WORD cuts[10], n = 0, count = 0, i, j;

    inner_any.valid = inner_full.valid = FALSE;
    if (g->aa)
    {
        /* The slack goes into the level itself, so it also holds vertically: a
         * pixel centre exactly on the top edge of a pixel-aligned rectangle is
         * full. A ramp may round up by EPS of coverage, which never shows. */
        span_from(g, level_x(g, py, m + EPS), 0.0f, &any);
        if (!any.valid)
            return 0;
        span_from(g, level_x(g, py, -m + EPS), 0.0f, &full);
        if (g->border)
        {
            span_from(g, level_x(g, py, m - g->bw + EPS), 0.0f, &inner_any);
            span_from(g, level_x(g, py, -m - g->bw + EPS), 0.0f, &inner_full);
        }
    }
    else
    {
        /* A step has one boundary per set; "full" stays strictly inside it */
        x = level_x(g, py, 0.0f);
        span_from(g, x, EPS, &any);
        if (!any.valid)
            return 0;
        span_from(g, x, -EPS, &full);

        /* The usual plain fill: one piece, no edge pixels to work out */
        if (!g->border && full.valid && full.lo == any.lo && full.hi == any.hi)
        {
            out[0].a = full.lo < x0 ? x0 : full.lo;
            out[0].b = full.hi > x1 ? x1 : full.hi;
            out[0].kind = P_RING;
            return out[0].a <= out[0].b;
        }
        if (g->border)
        {
            x = level_x(g, py, -g->bw);
            span_from(g, x, EPS, &inner_any);
            span_from(g, x, -EPS, &inner_full);
        }
    }

    cuts[n++] = x0;
    cuts[n++] = x1 + 1;
#define CUT(s) do { if ((s).valid) { cuts[n++] = (s).lo; cuts[n++] = (s).hi + 1; } } while (0)
    CUT(any);
    CUT(full);
    CUT(inner_any);
    CUT(inner_full);
#undef CUT
    for (i = 1; i < n; i++)
        for (j = i; j > 0 && cuts[j - 1] > cuts[j]; j--)
        {
            WORD t = cuts[j];

            cuts[j] = cuts[j - 1];
            cuts[j - 1] = t;
        }

    for (i = 0; i + 1 < n; i++)
    {
        WORD a = cuts[i] < x0 ? x0 : cuts[i];
        WORD b = (cuts[i + 1] > x1 + 1 ? x1 + 1 : cuts[i + 1]) - 1;

        if (a > b || !in_span(&any, a))
            continue;
        out[count].a = a;
        out[count].b = b;
        if (in_span(&inner_full, a))
            out[count].kind = P_FILL;
        else if (in_span(&full, a) && !in_span(&inner_any, a))
            out[count].kind = P_RING;
        else
            out[count].kind = P_PIXELS;
        count++;
    }
    return count;
}

/* A piece of row y where coverage is the same everywhere */
static void constant_piece(struct Emitter *e, const struct Geometry *g, const struct ZuneRasterPaint *fill,
                           WORD y, WORD x0, WORD x1, float ring)
{
    ULONG row[CHUNK], paint[CHUNK], bpaint[CHUNK], col = 0;
    const struct ZuneRasterPaint *bs = ring != 0.0f ? g->bsample : NULL;
    BOOL constant = (!fill || !fill->sample) && !bs;
    WORD x;
    UWORD i, n;

    if (constant)
    {
        if (ring == 0.0f)
            col = fill ? fill->argb : 0;
        else
            col = combine(1.0f, ring, fill != NULL, fill ? fill->argb : 0, g->bargb);
        if (!(col >> 24))
            return;
        if ((col >> 24) == 0xFF)
        {
            add_solid(e, x0, y, x1 - x0 + 1, col);
            return;
        }
    }

    for (x = x0; x <= x1; x += CHUNK)
    {
        n = (x1 - x + 1 < CHUNK) ? x1 - x + 1 : CHUNK;
        if (constant)
        {
            for (i = 0; i < n; i++)
                row[i] = col;
            emit(e, x, y, row, n);
            continue;
        }
        if (fill && fill->sample)
        {
            fill->sample(fill->ctx, x, y, n, paint);
            if (ring == 0.0f)
            {
                /* Fully covered, no border: the paint as it is */
                emit(e, x, y, paint, n);
                continue;
            }
        }
        if (bs)
            bs->sample(bs->ctx, x, y, n, bpaint);
        for (i = 0; i < n; i++)
            row[i] = combine(1.0f, ring, fill != NULL,
                             fill ? (fill->sample ? paint[i] : fill->argb) : 0,
                             bs ? bpaint[i] : g->bargb);
        emit(e, x, y, row, n);
    }
}

static void draw_piece(struct Emitter *e, const struct Geometry *g, const struct ZuneRasterPaint *fill,
                       WORD y, const struct Piece *p)
{
    if (p->kind == P_PIXELS)
        segment(e, g, fill, y, p->a, p->b);
    else
        constant_piece(e, g, fill, y, p->a, p->b, p->kind == P_RING && g->border ? 1.0f : 0.0f);
}

/*
 * Rows whose spans are all the same: inside the straight part of every level
 * set the row is cut by. Their opaque constant pieces become one rectangle
 * each; anything else is still drawn row by row.
 */
static BOOL straight_rows(const struct Geometry *g, WORD y0, WORD y1, WORD *ya, WORD *yb)
{
    float m = g->aa ? (float)ZUNE_AA_HALF_BAND : 0.0f;
    float cs[4], limit = g->hh, l;
    WORD n = 0, i;

    cs[n++] = m;
    cs[n++] = -m;
    if (g->border)
    {
        cs[n++] = m - g->bw;
        cs[n++] = -m - g->bw;
    }
    for (i = 0; i < n; i++)
    {
        float hh = g->hh + cs[i], r = g->r + cs[i];

        if (hh <= 0.0f || g->hw + cs[i] <= 0.0f)
            continue;       /* empty for every row alike */
        l = hh - (r > 0.0f ? r : 0.0f);
        if (l < limit)
            limit = l;
    }
    limit -= EPS;
    if (limit <= 0.0f)
        return FALSE;

    *ya = (WORD)ceilf(g->cy - limit - 0.5f);
    *yb = (WORD)floorf(g->cy + limit - 0.5f);
    if (*ya < y0)
        *ya = y0;
    if (*yb > y1)
        *yb = y1;
    return *ya < *yb;
}

static void block(struct Emitter *e, const struct Geometry *g, const struct ZuneRasterPaint *fill,
                  WORD ya, WORD yb, WORD x0, WORD x1)
{
    struct Piece p[9];
    BOOL done[9];
    WORD n = pieces(g, ya, x0, x1, p), i, j, y;

    for (i = 0; i < n; i++)
    {
        done[i] = FALSE;
        float ring = p[i].kind == P_RING && g->border ? 1.0f : 0.0f;

        if (p[i].kind != P_PIXELS && (!fill || !fill->sample) && (ring == 0.0f || !g->bsample))
        {
            ULONG col = combine(1.0f, ring, fill != NULL, fill ? fill->argb : 0, g->bargb);

            if (!(col >> 24))
                done[i] = TRUE;
            else if ((col >> 24) == 0xFF)
            {
                /* One rectangle for the whole block, joined to the one above when they line up */
                struct Pending *r = NULL;

                for (j = 0; j < e->count && !r; j++)
                    if (e->p[j].y + e->p[j].h == ya && e->p[j].x == p[i].a &&
                        e->p[j].w == p[i].b - p[i].a + 1 && e->p[j].argb == col)
                        r = &e->p[j];
                if (!r)
                {
                    if (e->count == MAX_PENDING)
                        flush_pending(e, 0);
                    r = &e->p[e->count++];
                    r->x = p[i].a;
                    r->y = ya;
                    r->w = p[i].b - p[i].a + 1;
                    r->h = 0;
                    r->argb = col;
                }
                r->h += yb - ya + 1;
                done[i] = TRUE;
            }
        }
    }

    for (y = ya; y <= yb; y++)
    {
        for (i = 0; i < n; i++)
            if (!done[i])
                draw_piece(e, g, fill, y, &p[i]);
        end_row(e, y);
    }
}

/* Half the width of an a x b ellipse at height py from its centre; < 0 off it */
static float ellipse_x(float a, float b, float py)
{
    float t;

    if (a <= 0.0f || b <= 0.0f)
        return -1.0f;
    t = 1.0f - (py / b) * (py / b);
    return t < 0.0f ? -1.0f : a * sqrtf(t);
}

/* The pixels of row y whose centres are inside an ellipse half hx wide */
static BOOL ellipse_span(const struct Geometry *g, float hx, WORD *a, WORD *b)
{
    if (hx < 0.0f)
        return FALSE;
    *a = (WORD)ceilf(g->cx - hx - 0.5f);
    *b = (WORD)floorf(g->cx + hx - 0.5f);
    return *a <= *b;
}

/*
 * Row y of an ellipse. An ellipse grown by the band reaches every pixel with
 * coverage, one shrunk by the band and the border holds only fully covered
 * fill. A pixel more on both keeps them safe where the distance is only
 * close to the true one.
 */
static void ellipse_row(struct Emitter *e, const struct Geometry *g, const struct ZuneRasterPaint *fill,
                        WORD y, WORD x0, WORD x1)
{
    float m = (g->aa ? (float)ZUNE_AA_HALF_BAND * 1.41421356f : 0.0f) + 1.0f;
    float in = m + (g->border ? g->bw : 0.0f), py = (y + 0.5f) - g->cy;
    WORD a, b, fa, fb;

    if (!ellipse_span(g, ellipse_x(g->hw + m, g->hh + m, py), &a, &b))
        return;
    if (a < x0) a = x0;
    if (b > x1) b = x1;
    if (a > b)
        return;
    if (!ellipse_span(g, ellipse_x(g->hw - in, g->hh - in, py), &fa, &fb) || fa > b || fb < a)
    {
        segment(e, g, fill, y, a, b);
        return;
    }
    if (fa < a) fa = a;
    if (fb > b) fb = b;
    if (a < fa)
        segment(e, g, fill, y, a, fa - 1);
    if (fill)
        constant_piece(e, g, fill, y, fa, fb, 0.0f);
    if (fb < b)
        segment(e, g, fill, y, fb + 1, b);
}

void ZuneRaster_Shape(const struct ZuneRasterSurface *surface,
                      const struct ZuneRasterShape *shape,
                      const struct ZuneRasterPaint *fill,
                      const struct ZuneRasterPaint *border, BOOL antialias,
                      const struct ZuneRasterClip *clip)
{
    struct Geometry g;
    struct Emitter e;
    WORD x0, y0, x1, y1, y, ya = 0, yb = -1;
    BOOL straight;

    if (!surface || !shape || !shape->width || !shape->height)
        return;

    g.hw = shape->width * 0.5f;
    g.hh = shape->height * 0.5f;
    g.cx = shape->x + g.hw;
    g.cy = shape->y + g.hh;
    g.r = shape->radius < 0.0f ? 0.0f : shape->radius;
    if (g.r > g.hw)
        g.r = g.hw;
    if (g.r > g.hh)
        g.r = g.hh;
    g.bw = shape->border;
    g.border = border && shape->border > 0;
    g.aa = antialias;
    g.ellipse = shape->ellipse;
    g.bargb = g.border && !border->sample ? border->argb : 0;
    g.bsample = g.border && border->sample ? border : NULL;
    if (!fill && !g.border)
        return;

    /* Coverage never reaches past the shape's own pixels; clip only the output */
    x0 = shape->x;
    y0 = shape->y;
    x1 = shape->x + shape->width - 1;
    y1 = shape->y + shape->height - 1;
    if (clip)
    {
        if (x0 < clip->x0) x0 = clip->x0;
        if (y0 < clip->y0) y0 = clip->y0;
        if (x1 > clip->x1) x1 = clip->x1;
        if (y1 > clip->y1) y1 = clip->y1;
    }
    if (x0 > x1 || y0 > y1)
        return;

    if (surface->begin)
        surface->begin(surface->ctx, x0, y0, x1, y1);

    e.s = surface;
    e.count = 0;
    e.min_solid = antialias ? 8 : 1;

    straight = !g.ellipse && straight_rows(&g, y0, y1, &ya, &yb);
    for (y = y0; y <= y1; y++)
    {
        struct Piece p[9];
        WORD n, i;

        if (g.ellipse)
        {
            ellipse_row(&e, &g, fill, y, x0, x1);
            end_row(&e, y);
            continue;
        }
        if (straight && y == ya)
        {
            block(&e, &g, fill, ya, yb, x0, x1);
            y = yb;
            continue;
        }
        n = pieces(&g, y, x0, x1, p);
        for (i = 0; i < n; i++)
            draw_piece(&e, &g, fill, y, &p[i]);
        end_row(&e, y);
    }

    while (e.count)
        flush_pending(&e, e.count - 1);

    if (surface->finish)
        surface->finish(surface->ctx);
}

/*****************************************************************************/
/* Polygons                                                                  */
/*****************************************************************************/

#define MAX_CROSSINGS 64    /* edges crossing one row */
#define MAX_NEAR      32    /* edges near enough to one row to shade it */
#define STACK_EDGES   32    /* polygons with more edges allocate them */

struct Edge
{
    float ax, ay, dx, dy, inv_len2;
    float ylo, yhi;
    float slope;            /* dx / dy, 0 when horizontal */
    float f;                /* a pixel's width along the normal */
    float reach;            /* furthest centre with coverage strictly between 0 and 1 */
};

static void sort_floats(float *v, WORD n)
{
    WORD i, j;

    for (i = 1; i < n; i++)
        for (j = i; j > 0 && v[j - 1] > v[j]; j--)
        {
            float t = v[j];

            v[j] = v[j - 1];
            v[j - 1] = t;
        }
}

static void sort_words(WORD *v, WORD n)
{
    WORD i, j;

    for (i = 1; i < n; i++)
        for (j = i; j > 0 && v[j - 1] > v[j]; j--)
        {
            WORD t = v[j];

            v[j] = v[j - 1];
            v[j - 1] = t;
        }
}

/* Distance to the nearest edge, and that edge's footprint */
static float edge_distance(const struct Edge *const *near, WORD n, float px, float py, float *f)
{
    float best = 1e30f;
    WORD i;

    *f = 1.0f;
    for (i = 0; i < n; i++)
    {
        const struct Edge *e = near[i];
        float qx = px - e->ax, qy = py - e->ay;
        float t = (qx * e->dx + qy * e->dy) * e->inv_len2, d2;

        t = t < 0.0f ? 0.0f : (t > 1.0f ? 1.0f : t);
        qx -= t * e->dx;
        qy -= t * e->dy;
        d2 = qx * qx + qy * qy;

        /* Edges meeting at the nearest vertex tie; the wider footprint wins,
         * whatever the edge order */
        if (d2 < best - 1e-4f || (d2 <= best + 1e-4f && e->f > *f))
        {
            if (d2 < best)
                best = d2;
            *f = e->f;
        }
    }
    return sqrtf(best);
}

/* Antialiased pixels x0..x1 of row y; inside by the crossings at or left of each centre */
static void polygon_band(struct Emitter *e, const struct ZuneRasterPaint *fill,
                         const struct Edge *const *near, WORD nn, const float *cross, WORD nc,
                         WORD y, WORD x0, WORD x1)
{
    ULONG row[CHUNK], paint[CHUNK];
    float yc = y + 0.5f, f, d;
    WORD x, k = 0;
    UWORD i, n;

    for (x = x0; x <= x1; x += CHUNK)
    {
        n = (x1 - x + 1 < CHUNK) ? x1 - x + 1 : CHUNK;
        if (fill->sample)
            fill->sample(fill->ctx, x, y, n, paint);

        for (i = 0; i < n; i++)
        {
            float xc = x + i + 0.5f, cov, a;
            ULONG col = fill->sample ? paint[i] : fill->argb;

            while (k < nc && cross[k] <= xc)
                k++;
            d = edge_distance(near, nn, xc, yc, &f);
            cov = coverage(k & 1 ? -d : d, f, TRUE);
            /* No border: coverage only scales the alpha */
            a = (col >> 24) * cov + 0.5f;
            row[i] = a >= 1.0f ? ((ULONG)a << 24) | (col & 0xFFFFFF) : 0;
        }
        emit(e, x, y, row, n);
    }
}

/* Any edge within this of a centre can be the nearest to an antialiased pixel */
#define REACH_MAX ((float)ZUNE_AA_HALF_BAND * 1.41421356f)

/* Row y, from the edges whose y range, widened by REACH_MAX, holds its centre */
static void polygon_row(struct Emitter *e, const struct Geometry *g, const struct ZuneRasterPaint *fill,
                        struct Edge *const *active, UWORD count, WORD y, WORD x0, WORD x1)
{
    const struct Edge *near[MAX_NEAR];
    float yc = y + 0.5f, cross[MAX_CROSSINGS];
    WORD band_lo[MAX_NEAR], band_hi[MAX_NEAR], cuts[2 * MAX_NEAR + MAX_CROSSINGS + 2];
    WORD nc = 0, nn = 0, nb = 0, ncut = 0, i, j, k = 0;
    UWORD v;

    for (v = 0; v < count; v++)
    {
        const struct Edge *ed = active[v];
        float ya, yb, xa, xb;

        if (yc >= ed->ylo && yc < ed->yhi && nc < MAX_CROSSINGS)
            cross[nc++] = ed->ax + (yc - ed->ay) * ed->slope;
        if (!g->aa || nn == MAX_NEAR)
            continue;
        near[nn++] = ed;
        if (yc <= ed->ylo - ed->reach || yc >= ed->yhi + ed->reach)
            continue;

        /* The edge's x range within reach of the row, widened by reach */
        if (ed->dy == 0.0f)
        {
            xa = ed->ax;
            xb = ed->ax + ed->dx;
        }
        else
        {
            ya = yc - ed->reach < ed->ylo ? ed->ylo : yc - ed->reach;
            yb = yc + ed->reach > ed->yhi ? ed->yhi : yc + ed->reach;
            xa = ed->ax + (ya - ed->ay) * ed->slope;
            xb = ed->ax + (yb - ed->ay) * ed->slope;
        }
        if (xa > xb)
        {
            float t = xa;

            xa = xb;
            xb = t;
        }
        band_lo[nb] = (WORD)floorf(xa - ed->reach - 0.5f) + 1;
        band_hi[nb] = (WORD)ceilf(xb + ed->reach - 0.5f) - 1;
        if (band_lo[nb] < x0)
            band_lo[nb] = x0;
        if (band_hi[nb] > x1)
            band_hi[nb] = x1;
        if (band_lo[nb] <= band_hi[nb])
            nb++;
    }
    if (!nc && !nb)
        return;
    sort_floats(cross, nc);

    if (!nb)
    {
        /* Pixels whose centres lie between a pair of crossings */
        for (i = 0; i + 1 < nc; i += 2)
        {
            WORD a = (WORD)ceilf(cross[i] - 0.5f), b = (WORD)ceilf(cross[i + 1] - 0.5f) - 1;

            if (a < x0)
                a = x0;
            if (b > x1)
                b = x1;
            if (a <= b)
                constant_piece(e, g, fill, y, a, b, 0.0f);
        }
        return;
    }

    /* Pieces between band edges and crossings are uniformly in or out */
    cuts[ncut++] = x0;
    cuts[ncut++] = x1 + 1;
    for (i = 0; i < nb; i++)
    {
        cuts[ncut++] = band_lo[i];
        cuts[ncut++] = band_hi[i] + 1;
    }
    for (i = 0; i < nc; i++)
    {
        /* The first pixel whose centre is at or right of the crossing */
        float c = ceilf(cross[i] - 0.5f);

        if (c > x0 && c <= x1)
            cuts[ncut++] = (WORD)c;
    }
    sort_words(cuts, ncut);

    for (i = 0; i + 1 < ncut; i++)
    {
        WORD a = cuts[i], b = cuts[i + 1] - 1;
        BOOL in_band = FALSE;

        if (a > b)
            continue;
        for (j = 0; j < nb && !in_band; j++)
            in_band = a >= band_lo[j] && a <= band_hi[j];
        if (in_band)
        {
            polygon_band(e, fill, near, nn, cross, nc, y, a, b);
            continue;
        }
        while (k < nc && cross[k] <= a + 0.5f)
            k++;
        if (k & 1)
            constant_piece(e, g, fill, y, a, b, 0.0f);
    }
}

void ZuneRaster_Polygon(const struct ZuneRasterSurface *surface,
                        const struct ZuneRasterPoint *points, UWORD count,
                        const struct ZuneRasterPaint *fill, BOOL antialias,
                        const struct ZuneRasterClip *clip)
{
    struct Geometry g = { 0 };
    struct Emitter e;
    struct Edge stack_edges[STACK_EDGES], *edges = stack_edges;
    struct Edge *stack_order[2 * STACK_EDGES], **order = stack_order, **active;
    float minx, miny, maxx, maxy;
    WORD x0, y0, x1, y1, y, m = antialias ? 1 : 0;
    UWORD v, n = 0, next = 0, na = 0, i;

    if (!surface || !points || count < 3 || !fill)
        return;

    minx = maxx = points[0].x;
    miny = maxy = points[0].y;
    for (v = 1; v < count; v++)
    {
        if (points[v].x < minx) minx = points[v].x;
        if (points[v].x > maxx) maxx = points[v].x;
        if (points[v].y < miny) miny = points[v].y;
        if (points[v].y > maxy) maxy = points[v].y;
    }

    /* Every pixel the polygon or its antialiasing band can touch */
    x0 = (WORD)floorf(minx) - m;
    y0 = (WORD)floorf(miny) - m;
    x1 = (WORD)ceilf(maxx) - 1 + m;
    y1 = (WORD)ceilf(maxy) - 1 + m;
    if (clip)
    {
        if (x0 < clip->x0) x0 = clip->x0;
        if (y0 < clip->y0) y0 = clip->y0;
        if (x1 > clip->x1) x1 = clip->x1;
        if (y1 > clip->y1) y1 = clip->y1;
    }
    if (x0 > x1 || y0 > y1)
        return;
    if (count > STACK_EDGES)
    {
        edges = malloc(count * (sizeof(*edges) + 2 * sizeof(*order)));
        if (!edges)
            return;
        order = (struct Edge **)(edges + count);
    }

    for (v = 0; v < count; v++)
    {
        const struct ZuneRasterPoint *a = &points[v], *b = &points[v + 1 == count ? 0 : v + 1];
        struct Edge *ed = &edges[n];
        float len2;

        ed->ax = a->x;
        ed->ay = a->y;
        ed->dx = b->x - a->x;
        ed->dy = b->y - a->y;
        len2 = ed->dx * ed->dx + ed->dy * ed->dy;
        if (len2 <= 0.0f)
            continue;
        ed->ylo = ed->dy > 0.0f ? a->y : b->y;
        ed->yhi = ed->dy > 0.0f ? b->y : a->y;
        ed->slope = ed->dy != 0.0f ? ed->dx / ed->dy : 0.0f;
        if (antialias)
        {
            ed->inv_len2 = 1.0f / len2;
            ed->f = (fabsf(ed->dx) + fabsf(ed->dy)) / sqrtf(len2);
            ed->reach = (float)ZUNE_AA_HALF_BAND * ed->f - EPS;
        }
        else if (ed->dy == 0.0f)
            continue;       /* only crossings matter, and it has none */

        /* By their top, so each row only looks at the edges it can meet */
        for (i = n; i > 0 && order[i - 1]->ylo > ed->ylo; i--)
            order[i] = order[i - 1];
        order[i] = ed;
        n++;
    }
    active = order + n;

    g.aa = antialias;
    if (surface->begin)
        surface->begin(surface->ctx, x0, y0, x1, y1);

    e.s = surface;
    e.count = 0;
    e.min_solid = antialias ? 8 : 1;

    for (y = y0; y <= y1; y++)
    {
        float yc = y + 0.5f, margin = antialias ? REACH_MAX : 0.0f;

        while (next < n && order[next]->ylo - margin < yc)
            active[na++] = order[next++];
        for (i = 0; i < na; )
        {
            if (active[i]->yhi + margin <= yc)
                active[i] = active[--na];
            else
                i++;
        }
        if (na)
            polygon_row(&e, &g, fill, active, na, y, x0, x1);
        end_row(&e, y);
    }

    while (e.count)
        flush_pending(&e, e.count - 1);

    if (surface->finish)
        surface->finish(surface->ctx);
    if (edges != stack_edges)
        free(edges);
}

/*****************************************************************************/
/* Strokes                                                                   */
/*****************************************************************************/

#define MAX_BOXES     32    /* segments meeting one row */

/* Points p with lo <= vx * p.x + vy * p.y < hi */
struct Slab
{
    float vx, vy, lo, hi;
    float inv_vx;           /* 1 / vx, or 0 */
};

/* One segment of a stroke: a rectangle with antialiasing, else a
 * parallelogram along the major axis, both as the meeting of two slabs */
struct Box
{
    struct Slab s[2];
    float mx, my, ux, uy, nx, ny;   /* centre and axes of the rectangle */
    float len, wid;                 /* its half extents along u and n */
    float f;                        /* a pixel's width along u or n */
    float cx[4], cy[4];             /* corners */
    float ylo, yhi;
};

/* Pixels of a row whose centres are in both slabs, each grown by grow */
static BOOL slab_pixels(const struct Box *b, float grow, float yc, WORD x0, WORD x1, WORD *lo, WORD *hi)
{
    float a = x0, z = x1;
    WORD i;

    for (i = 0; i < 2; i++)
    {
        const struct Slab *s = &b->s[i];
        float l = s->lo - grow, h = s->hi + grow, base = s->vy * yc, p, q;

        if (s->vx == 0.0f)
        {
            if (base < l || base >= h)
                return FALSE;
            continue;
        }
        if (s->vx > 0.0f)
        {
            /* l <= centre < h: first centre at or right of p, last left of q */
            p = ceilf((l - base) * s->inv_vx - 0.5f);
            q = ceilf((h - base) * s->inv_vx - 0.5f) - 1.0f;
        }
        else
        {
            /* The slab runs the other way: centres in (p, q] */
            p = floorf((h - base) * s->inv_vx - 0.5f) + 1.0f;
            q = floorf((l - base) * s->inv_vx - 0.5f);
        }
        if (p > a)
            a = p;
        if (q < z)
            z = q;
    }
    if (a > z)
        return FALSE;
    *lo = (WORD)a;
    *hi = (WORD)z;
    return TRUE;
}

/* Signed distance to the nearest box, and its footprint */
static float box_distance(const struct Box *const *boxes, const WORD *lo, const WORD *hi, WORD n,
                          WORD x, float py, float *f)
{
    float best = 1e30f, px = x + 0.5f;
    WORD i;

    *f = 1.0f;
    for (i = 0; i < n; i++)
    {
        const struct Box *b = boxes[i];
        float dx = px - b->mx, dy = py - b->my, a, c, qa, qc, d, bf = b->f;

        if (x < lo[i] || x > hi[i])
            continue;       /* no coverage from this one */
        a = dx * b->ux + dy * b->uy;
        c = dx * b->nx + dy * b->ny;
        qa = fabsf(a) - b->len;
        qc = fabsf(c) - b->wid;

        if (qa > 0.0f && qc > 0.0f)
        {
            /* Off a corner: towards it, and a pixel is wider diagonally */
            float gx, gy;

            d = sqrtf(qa * qa + qc * qc);
            if (a < 0.0f)
                qa = -qa;
            if (c < 0.0f)
                qc = -qc;
            gx = (qa * b->ux + qc * b->nx) / d;
            gy = (qa * b->uy + qc * b->ny) / d;
            bf = fabsf(gx) + fabsf(gy);
        }
        else
            d = qa > qc ? qa : qc;

        if (d < best - 1e-4f || (d <= best + 1e-4f && bf > *f))
        {
            if (d < best)
                best = d;
            *f = bf;
        }
    }
    return best;
}

static void stroke_band(struct Emitter *e, const struct ZuneRasterPaint *fill, const struct Box *const *boxes,
                        const WORD *lo, const WORD *hi, WORD nb, WORD y, WORD x0, WORD x1)
{
    ULONG row[CHUNK], paint[CHUNK];
    float yc = y + 0.5f, f, d;
    WORD x;
    UWORD i, n;

    for (x = x0; x <= x1; x += CHUNK)
    {
        n = (x1 - x + 1 < CHUNK) ? x1 - x + 1 : CHUNK;
        if (fill->sample)
            fill->sample(fill->ctx, x, y, n, paint);

        for (i = 0; i < n; i++)
        {
            ULONG col = fill->sample ? paint[i] : fill->argb;
            float a;

            d = box_distance(boxes, lo, hi, nb, x + i, yc, &f);
            a = (col >> 24) * coverage(d, f, TRUE) + 0.5f;
            row[i] = a >= 1.0f ? ((ULONG)a << 24) | (col & 0xFFFFFF) : 0;
        }
        emit(e, x, y, row, n);
    }
}

/* Adds lo..hi to a list kept in order of lo */
static void add_interval(WORD *lo, WORD *hi, WORD *n, WORD a, WORD b)
{
    WORD j;

    for (j = *n; j > 0 && lo[j - 1] > a; j--)
    {
        lo[j] = lo[j - 1];
        hi[j] = hi[j - 1];
    }
    lo[j] = a;
    hi[j] = b;
    (*n)++;
}

/* Joins the overlapping and touching intervals of an ordered list */
static void merge_intervals(WORD *lo, WORD *hi, WORD *n)
{
    WORD i, out = 0;

    for (i = 0; i < *n; i++)
    {
        if (out && lo[i] <= hi[out - 1] + 1)
        {
            if (hi[i] > hi[out - 1])
                hi[out - 1] = hi[i];
            continue;
        }
        lo[out] = lo[i];
        hi[out] = hi[i];
        out++;
    }
    *n = out;
}

static void stroke_row(struct Emitter *e, const struct Geometry *g, const struct ZuneRasterPaint *fill,
                       const struct Box *const *boxes, WORD nb, WORD y, WORD x0, WORD x1)
{
    WORD full_lo[MAX_BOXES], full_hi[MAX_BOXES], any_lo[5 * MAX_BOXES], any_hi[5 * MAX_BOXES];
    WORD box_lo[MAX_BOXES], box_hi[MAX_BOXES];
    WORD nf = 0, na = 0, i, j = 0, k, lo, hi;
    float yc = y + 0.5f;

    for (i = 0; i < nb; i++)
    {
        const struct Box *b = boxes[i];
        float m = (float)ZUNE_AA_HALF_BAND * b->f;

        /* Without antialiasing only "full" is used: the parallelogram itself */
        if (slab_pixels(b, g->aa ? -m + EPS : 0.0f, yc, x0, x1, &lo, &hi))
            add_interval(full_lo, full_hi, &nf, lo, hi);
        if (!g->aa)
            continue;
        box_lo[i] = x1 + 1;
        box_hi[i] = x0 - 1;
        if (slab_pixels(b, m, yc, x0, x1, &lo, &hi))
        {
            add_interval(any_lo, any_hi, &na, lo, hi);
            box_lo[i] = lo;
            box_hi[i] = hi;
        }
        for (k = 0; k < 4; k++)
        {
            /* Past a corner a pixel's footprint grows, and so does the band */
            if (fabsf(yc - b->cy[k]) >= REACH_MAX)
                continue;
            lo = (WORD)floorf(b->cx[k] - REACH_MAX - 0.5f) + 1;
            hi = (WORD)ceilf(b->cx[k] + REACH_MAX - 0.5f) - 1;
            if (lo < x0)
                lo = x0;
            if (hi > x1)
                hi = x1;
            if (lo <= hi)
            {
                add_interval(any_lo, any_hi, &na, lo, hi);
                if (lo < box_lo[i])
                    box_lo[i] = lo;
                if (hi > box_hi[i])
                    box_hi[i] = hi;
            }
        }
    }
    merge_intervals(full_lo, full_hi, &nf);

    if (!g->aa)
    {
        for (i = 0; i < nf; i++)
            constant_piece(e, g, fill, y, full_lo[i], full_hi[i], 0.0f);
        return;
    }

    /* Each touched interval holds whole full intervals; the rest is shaded */
    merge_intervals(any_lo, any_hi, &na);
    for (i = 0; i < na; i++)
    {
        WORD x = any_lo[i];

        for (; j < nf && full_lo[j] <= any_hi[i]; j++)
        {
            if (full_lo[j] > x)
                stroke_band(e, fill, boxes, box_lo, box_hi, nb, y, x, full_lo[j] - 1);
            constant_piece(e, g, fill, y, full_lo[j], full_hi[j], 0.0f);
            x = full_hi[j] + 1;
        }
        if (x <= any_hi[i])
            stroke_band(e, fill, boxes, box_lo, box_hi, nb, y, x, any_hi[i]);
    }
}

/* The box of the segment from pixel p to pixel q; e0 and e1 reach past them */
static void make_box(struct Box *b, const struct ZuneRasterPoint *p, const struct ZuneRasterPoint *q,
                     float half_width, float e0, float e1, BOOL even, BOOL aa)
{
    float x0 = p->x + 0.5f, y0 = p->y + 0.5f, x1 = q->x + 0.5f, y1 = q->y + 0.5f;
    float dx = x1 - x0, dy = y1 - y0, l = sqrtf(dx * dx + dy * dy), w = half_width;
    BOOL xmajor = fabsf(dx) >= fabsf(dy);
    WORD k;

    /* An even width has no middle pixel: like the step, one more on the negative side */
    if (even && xmajor)
    {
        y0 -= 0.5f;
        y1 -= 0.5f;
    }
    else if (even)
    {
        x0 -= 0.5f;
        x1 -= 0.5f;
    }

    b->ux = l > 0.0f ? dx / l : 1.0f;
    b->uy = l > 0.0f ? dy / l : 0.0f;
    b->nx = -b->uy;
    b->ny = b->ux;
    b->len = l * 0.5f + (e0 + e1) * 0.5f;
    b->wid = w;
    b->mx = (x0 + x1) * 0.5f + b->ux * (e1 - e0) * 0.5f;
    b->my = (y0 + y1) * 0.5f + b->uy * (e1 - e0) * 0.5f;
    b->f = fabsf(b->ux) + fabsf(b->uy);

    if (aa)
    {
        float cu = b->mx * b->ux + b->my * b->uy, cn = b->mx * b->nx + b->my * b->ny;

        b->s[0].vx = b->ux;
        b->s[0].vy = b->uy;
        b->s[0].lo = cu - b->len;
        b->s[0].hi = cu + b->len;
        b->s[1].vx = b->nx;
        b->s[1].vy = b->ny;
        b->s[1].lo = cn - w;
        b->s[1].hi = cn + w;
        for (k = 0; k < 4; k++)
        {
            float su = k & 1 ? b->len : -b->len, sn = k & 2 ? w : -w;

            b->cx[k] = b->mx + su * b->ux + sn * b->nx;
            b->cy[k] = b->my + su * b->uy + sn * b->ny;
        }
    }
    else
    {
        /* Along the major axis from pixel edge to pixel edge, w across it */
        float s = xmajor ? (dx != 0.0f ? dy / dx : 0.0f) : dx / dy;
        float a0 = xmajor ? x0 : y0, a1 = xmajor ? x1 : y1, c0 = xmajor ? y0 : x0;
        float lo = a0 < a1 ? a0 - e0 : a1 - e1, hi = a0 < a1 ? a1 + e1 : a0 + e0;
        float kc = c0 - s * a0;     /* minor = s * major + kc */

        b->s[0].vx = xmajor ? 1.0f : 0.0f;
        b->s[0].vy = xmajor ? 0.0f : 1.0f;
        b->s[0].lo = lo;
        b->s[0].hi = hi;
        b->s[1].vx = xmajor ? -s : 1.0f;
        b->s[1].vy = xmajor ? 1.0f : -s;
        b->s[1].lo = kc - w;
        b->s[1].hi = kc + w;
        for (k = 0; k < 4; k++)
        {
            float am = k & 1 ? hi : lo, mn = s * am + kc + (k & 2 ? w : -w);

            b->cx[k] = xmajor ? am : mn;
            b->cy[k] = xmajor ? mn : am;
        }
    }

    for (k = 0; k < 2; k++)
        b->s[k].inv_vx = b->s[k].vx != 0.0f ? 1.0f / b->s[k].vx : 0.0f;

    b->ylo = b->yhi = b->cy[0];
    for (k = 1; k < 4; k++)
    {
        if (b->cy[k] < b->ylo) b->ylo = b->cy[k];
        if (b->cy[k] > b->yhi) b->yhi = b->cy[k];
    }
}

void ZuneRaster_Stroke(const struct ZuneRasterSurface *surface,
                       const struct ZuneRasterPoint *points, UWORD count, UWORD width,
                       const struct ZuneRasterPaint *fill, BOOL antialias,
                       const struct ZuneRasterClip *clip)
{
    struct Geometry g = { 0 };
    struct Emitter e;
    struct Box stack_boxes[STACK_EDGES], *boxes = stack_boxes;
    const struct Box *stack_active[STACK_EDGES], **active = stack_active;
    float w = (width ? width : 1) * 0.5f, join = w > 0.5f ? w : 0.5f;
    float minx = 1e30f, miny = 1e30f, maxx = -1e30f, maxy = -1e30f;
    WORD x0, y0, x1, y1, y;
    UWORD v, n, i, na = 0;

    if (!surface || !points || count < 2 || !fill)
        return;
    n = count - 1;
    if (n > STACK_EDGES)
    {
        boxes = malloc(n * (sizeof(*boxes) + sizeof(*active)));
        if (!boxes)
            return;
        active = (const struct Box **)(boxes + n);
    }

    /* Ends reach half a pixel past their point, joins far enough to close the corner */
    for (v = 0; v < n; v++)
    {
        struct Box *b = &boxes[v];

        make_box(b, &points[v], &points[v + 1], w, v ? join : 0.5f, v + 1 < n ? join : 0.5f,
                 !((width ? width : 1) & 1), antialias);
        for (i = 0; i < 4; i++)
        {
            if (b->cx[i] < minx) minx = b->cx[i];
            if (b->cx[i] > maxx) maxx = b->cx[i];
        }
        if (b->ylo < miny) miny = b->ylo;
        if (b->yhi > maxy) maxy = b->yhi;
    }

    x0 = (WORD)floorf(minx) - 1;
    y0 = (WORD)floorf(miny) - 1;
    x1 = (WORD)ceilf(maxx);
    y1 = (WORD)ceilf(maxy);
    if (clip)
    {
        if (x0 < clip->x0) x0 = clip->x0;
        if (y0 < clip->y0) y0 = clip->y0;
        if (x1 > clip->x1) x1 = clip->x1;
        if (y1 > clip->y1) y1 = clip->y1;
    }
    if (x0 <= x1 && y0 <= y1)
    {
        g.aa = antialias;
        if (surface->begin)
            surface->begin(surface->ctx, x0, y0, x1, y1);
        e.s = surface;
        e.count = 0;
        e.min_solid = antialias ? 8 : 1;

        for (y = y0; y <= y1; y++)
        {
            float yc = y + 0.5f;

            na = 0;
            for (v = 0; v < n && na < MAX_BOXES; v++)
                if (yc > boxes[v].ylo - REACH_MAX && yc < boxes[v].yhi + REACH_MAX)
                    active[na++] = &boxes[v];
            if (na)
                stroke_row(&e, &g, fill, active, na, y, x0, x1);
            end_row(&e, y);
        }
        while (e.count)
            flush_pending(&e, e.count - 1);
        if (surface->finish)
            surface->finish(surface->ctx);
    }
    if (boxes != stack_boxes)
        free(boxes);
}
