/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    Host test for the zunegfx shape rasteriser (src/raster/zune_raster.c).

    Every case is drawn into a memory surface and checked against the GLSL
    shader's formula, so the CPU and GPU backends are held to one result,
    and against properties any shape must have: each pixel produced at most
    once, nothing outside the clip, crisp pixel-aligned edges, exact border
    widths, mirror symmetry. Polygons and strokes are checked against a
    brute-force evaluation of every edge instead. Build and run with "make".
*/

#include <stdlib.h>

#include "raster_test.h"

static const ULONG BG = 0xFF404040;
static int failures;

static void check(int ok, const char *name, const char *what)
{
    if (!ok)
    {
        printf("FAIL  %s: %s\n", name, what);
        failures++;
    }
}

/* A horizontal gradient, to exercise sampled paint */
static void gradient(void *ctx, WORD x, WORD y, UWORD len, ULONG *out)
{
    UWORD i;

    (void)ctx;
    (void)y;
    for (i = 0; i < len; i++)
        out[i] = argb(255, (UBYTE)(x + i) * 2, 200, (UBYTE)(255 - (x + i) * 2));
}

/* A vertical, translucent one for a sampled border */
static void border_gradient(void *ctx, WORD x, WORD y, UWORD len, ULONG *out)
{
    UWORD i;

    (void)ctx;
    (void)x;
    for (i = 0; i < len; i++)
        out[i] = argb((UBYTE)(255 - y), (UBYTE)(y * 3), 40, (UBYTE)(255 - y * 3));
}

struct Case
{
    const char *name;
    struct ZuneRasterShape shape;
    int has_fill;
    ULONG fill;
    int sampled;
    int has_border;     /* 1 = the colour, 2 = border_gradient */
    ULONG border;
    BOOL aa;
};

static void run(const struct Case *t, const struct ZuneRasterClip *clip, struct Canvas *c)
{
    struct ZuneRasterPaint paint = { t->fill, t->sampled ? gradient : NULL, NULL };
    struct ZuneRasterPaint border = { t->border, t->has_border == 2 ? border_gradient : NULL, NULL };

    canvas_clear(c, BG);
    canvas_draw(c, &t->shape, t->has_fill ? &paint : NULL, t->has_border ? &border : NULL, t->aa, clip);
}

static void test_case(const struct Case *t)
{
    static struct Canvas c;
    int x, y, worst = 0, twice = 0;
    char msg[96];

    run(t, NULL, &c);

    for (y = 0; y < CH; y++)
        for (x = 0; x < CW; x++)
        {
            ULONG fill_col = t->fill, border_col = t->border;
            ULONG ref;
            int d;

            if (t->sampled)
                gradient(NULL, x, y, 1, &fill_col);
            if (t->has_border == 2)
                border_gradient(NULL, x, y, 1, &border_col);
            ref = reference(&t->shape, t->has_fill, fill_col, t->has_border ? &border_col : NULL, t->aa, x, y, BG);
            d = channel_diff(c.px[y][x], ref);
            if (d > worst)
                worst = d;
            if (c.writes[y][x] > 1)
                twice++;
        }

    snprintf(msg, sizeof msg, "differs from the shader by %d/255", worst);
    check(worst <= 2, t->name, msg);
    snprintf(msg, sizeof msg, "%d pixels produced more than once", twice);
    check(twice == 0, t->name, msg);
    check(c.overflow == 0, t->name, "wrote outside the canvas");

    /* Symmetric shapes come out symmetric (a sampled gradient is not) */
    if (!t->sampled && t->has_border != 2)
    {
        const struct ZuneRasterShape *s = &t->shape;
        int asym = 0;

        for (y = s->y; y < s->y + s->height; y++)
            for (x = s->x; x < s->x + s->width; x++)
            {
                int mx = 2 * s->x + s->width - 1 - x, my = 2 * s->y + s->height - 1 - y;

                if (c.px[y][x] != c.px[y][mx] || c.px[y][x] != c.px[my][x])
                    asym++;
            }
        check(asym == 0, t->name, "not mirror symmetric");
    }

    printf("%-4s  %-44s max diff %d/255, %d rects, %d spans\n",
           worst <= 2 && twice == 0 ? "ok" : "FAIL", t->name, worst, c.fills, c.spans);
}

/* The polygon's colour at pixel (x, y) by brute force: parity and distance over every edge */
static ULONG polygon_reference(const struct ZuneRasterPoint *p, int n, ULONG fill, BOOL aa, int x, int y)
{
    float xc = x + 0.5f, yc = y + 0.5f, best = 1e30f, f = 1.0f, cov, a;
    int i, inside = 0;
    ULONG src;

    for (i = 0; i < n; i++)
    {
        const struct ZuneRasterPoint *s = &p[i], *e = &p[(i + 1) % n];
        float dx = e->x - s->x, dy = e->y - s->y, len2 = dx * dx + dy * dy, t, qx, qy;

        if (len2 <= 0.0f)
            continue;
        if (fminf(s->y, e->y) <= yc && yc < fmaxf(s->y, e->y) && s->x + (yc - s->y) * dx / dy <= xc)
            inside ^= 1;
        t = fminf(fmaxf(((xc - s->x) * dx + (yc - s->y) * dy) / len2, 0.0f), 1.0f);
        qx = xc - s->x - t * dx;
        qy = yc - s->y - t * dy;
        t = qx * qx + qy * qy;
        if (t < best - 1e-4f || (t <= best + 1e-4f && (fabsf(dx) + fabsf(dy)) / sqrtf(len2) > f))
        {
            best = fminf(best, t);
            f = (fabsf(dx) + fabsf(dy)) / sqrtf(len2);
        }
    }
    best = inside ? -sqrtf(best) : sqrtf(best);
    cov = aa ? fminf(fmaxf(0.5f - best / (2.0f * (float)ZUNE_AA_HALF_BAND * f), 0.0f), 1.0f)
             : (best < 0.0f ? 1.0f : 0.0f);
    a = (fill >> 24) * cov;
    if (a < 0.5f)
        return BG;
    src = (ULONG)(a + 0.5f) << 24 | (fill & 0xFFFFFF);
    return over(BG, src);
}

static void draw_polygon(struct Canvas *c, const struct ZuneRasterPoint *p, int n, ULONG fill, BOOL aa,
                         const struct ZuneRasterClip *clip)
{
    struct ZuneRasterSurface s = { c, cv_begin, cv_fill_rect, cv_composite_span, NULL };
    struct ZuneRasterPaint paint = { fill, NULL, NULL };

    canvas_clear(c, BG);
    ZuneRaster_Polygon(&s, p, n, &paint, aa, clip);
}

static void test_polygon(const char *name, const struct ZuneRasterPoint *p, int n, ULONG fill, BOOL aa)
{
    static struct Canvas c;
    int x, y, worst = 0, twice = 0;
    char msg[96];

    draw_polygon(&c, p, n, fill, aa, NULL);
    for (y = 0; y < CH; y++)
        for (x = 0; x < CW; x++)
        {
            int d = channel_diff(c.px[y][x], polygon_reference(p, n, fill, aa, x, y));

            if (d > worst)
                worst = d;
            if (c.writes[y][x] > 1)
                twice++;
        }

    snprintf(msg, sizeof msg, "differs from brute force by %d/255", worst);
    check(worst <= 1, name, msg);
    snprintf(msg, sizeof msg, "%d pixels produced more than once", twice);
    check(twice == 0, name, msg);
    check(c.overflow == 0, name, "wrote outside the canvas");
    printf("%-4s  %-44s max diff %d/255, %d rects, %d spans\n",
           worst <= 1 && twice == 0 ? "ok" : "FAIL", name, worst, c.fills, c.spans);
}

static void draw_stroke(struct Canvas *c, const struct ZuneRasterPoint *p, int n, UWORD width, ULONG col, BOOL aa,
                        const struct ZuneRasterClip *clip)
{
    struct ZuneRasterSurface s = { c, cv_begin, cv_fill_rect, cv_composite_span, NULL };
    struct ZuneRasterPaint paint = { col, NULL, NULL };

    canvas_clear(c, BG);
    ZuneRaster_Stroke(&s, p, n, width, &paint, aa, clip);
}

/* The antialiased stroke at pixel (x, y) by brute force: the nearest of every segment's rectangle */
static ULONG stroke_reference(const struct ZuneRasterPoint *p, int n, UWORD width, ULONG col, int x, int y)
{
    float w = width * 0.5f, join = fmaxf(w, 0.5f), best = 1e30f, f = 1.0f, cov, a;
    float xc = x + 0.5f, yc = y + 0.5f;
    int i;

    for (i = 0; i + 1 < n; i++)
    {
        float x0 = p[i].x + 0.5f, y0 = p[i].y + 0.5f, x1 = p[i + 1].x + 0.5f, y1 = p[i + 1].y + 0.5f;
        float e0 = i ? join : 0.5f, e1 = i + 2 < n ? join : 0.5f;
        float dx, dy, l, ux, uy, mx, my, along, across, qa, qc, d, bf;

        if (!(width & 1))
        {
            if (fabsf(x1 - x0) >= fabsf(y1 - y0))
                y0 -= 0.5f, y1 -= 0.5f;
            else
                x0 -= 0.5f, x1 -= 0.5f;
        }
        dx = x1 - x0;
        dy = y1 - y0;
        l = sqrtf(dx * dx + dy * dy);
        ux = l > 0 ? dx / l : 1;
        uy = l > 0 ? dy / l : 0;
        mx = (x0 + x1) / 2 + ux * (e1 - e0) / 2;
        my = (y0 + y1) / 2 + uy * (e1 - e0) / 2;
        along = (xc - mx) * ux + (yc - my) * uy;
        across = -(xc - mx) * uy + (yc - my) * ux;
        qa = fabsf(along) - (l / 2 + (e0 + e1) / 2);
        qc = fabsf(across) - w;
        bf = fabsf(ux) + fabsf(uy);
        if (qa > 0 && qc > 0)
        {
            float gx = (copysignf(qa, along) * ux - copysignf(qc, across) * uy);
            float gy = (copysignf(qa, along) * uy + copysignf(qc, across) * ux);

            d = sqrtf(qa * qa + qc * qc);
            bf = (fabsf(gx) + fabsf(gy)) / d;
        }
        else
            d = fmaxf(qa, qc);
        if (d < best - 1e-4f || (d <= best + 1e-4f && bf > f))
        {
            best = fminf(best, d);
            f = bf;
        }
    }
    cov = fminf(fmaxf(0.5f - best / (2.0f * (float)ZUNE_AA_HALF_BAND * f), 0.0f), 1.0f);
    a = (col >> 24) * cov;
    if (a < 0.5f)
        return BG;
    return over(BG, (ULONG)(a + 0.5f) << 24 | (col & 0xFFFFFF));
}

static void test_stroke(const char *name, const struct ZuneRasterPoint *p, int n, UWORD width, ULONG col)
{
    static struct Canvas c;
    int x, y, worst = 0, twice = 0;
    char msg[96];

    draw_stroke(&c, p, n, width, col, TRUE, NULL);
    for (y = 0; y < CH; y++)
        for (x = 0; x < CW; x++)
        {
            int d = channel_diff(c.px[y][x], stroke_reference(p, n, width, col, x, y));

            if (d > worst)
                worst = d;
            if (c.writes[y][x] > 1)
                twice++;
        }
    snprintf(msg, sizeof msg, "differs from brute force by %d/255", worst);
    check(worst <= 1, name, msg);
    snprintf(msg, sizeof msg, "%d pixels produced more than once", twice);
    check(twice == 0, name, msg);
    check(c.overflow == 0, name, "wrote outside the canvas");
    printf("%-4s  %-44s max diff %d/255, %d rects, %d spans\n",
           worst <= 1 && twice == 0 ? "ok" : "FAIL", name, worst, c.fills, c.spans);
}

/* Without antialiasing a 1 pixel line has one pixel per major step, at most half a pixel off */
static void test_step_line(int x0, int y0, int x1, int y1)
{
    static struct Canvas c;
    struct ZuneRasterPoint p[2] = { { x0, y0 }, { x1, y1 } };
    int dx = abs(x1 - x0), dy = abs(y1 - y0), major = dx >= dy, steps = (major ? dx : dy) + 1;
    int x, y, count = 0, bad = 0;
    char name[64];

    draw_stroke(&c, p, 2, 1, 0xFFFFFFFF, FALSE, NULL);
    for (y = 0; y < CH; y++)
        for (x = 0; x < CW; x++)
            if (c.px[y][x] != BG)
            {
                float t = major ? (dx ? (float)(x - x0) / (x1 - x0) : 0) : (float)(y - y0) / (y1 - y0);
                float ideal = major ? y0 + t * (y1 - y0) : x0 + t * (x1 - x0);

                count++;
                if (t < 0 || t > 1 || fabsf((major ? y : x) - ideal) > 0.5f || c.writes[y][x] != 1)
                    bad++;
            }
    snprintf(name, sizeof name, "step line (%d,%d)-(%d,%d)", x0, y0, x1, y1);
    check(count == steps && bad == 0 && c.px[y0][x0] != BG && c.px[y1][x1] != BG, name,
          "not one pixel per step through both ends");
}

int main(void)
{
    static struct Canvas c, full;
    const ULONG yellow = 0xFFFFFF00, red = 0xFFFF0000, white = 0xFFFFFFFF;
    const ULONG blue60 = 0x991A33B3, half = 0x80FF8040;
    struct Case cases[] =
    {
        { "rect, fill, square, AA",            { 10, 10, 80, 50,  0, 0 }, 1, yellow, 0, 0, 0,      TRUE  },
        { "rect, fill + 3 px border, r=12",    { 10, 10, 80, 50, 12, 3 }, 1, yellow, 0, 1, red,    TRUE  },
        { "rect, fill + 60% border, r=12",     { 10, 10, 80, 50, 12, 2 }, 1, yellow, 0, 1, blue60, TRUE  },
        { "rect, 1 px outline, r=10",          { 10, 10, 80, 50, 10, 1 }, 0, 0,      0, 1, white,  TRUE  },
        { "rect, 50% fill + border, r=8",      { 10, 10, 80, 50,  8, 2 }, 1, half,   0, 1, red,    TRUE  },
        { "rect, gradient + border, r=10",     { 10, 10, 80, 50, 10, 2 }, 1, 0,      1, 1, white,  TRUE  },
        { "rect, r=1, border wider than half", { 10, 10, 50, 40,  1, 30}, 1, yellow, 0, 1, red,    TRUE  },
        { "rect, fill + border, r=10, no AA",  { 10, 10, 80, 50, 10, 3 }, 1, yellow, 0, 1, red,    FALSE },
        { "rect, outline, square, no AA",      { 10, 10, 80, 50,  0, 1 }, 0, 0,      0, 1, white,  FALSE },
        { "circle, fill + 3 px border, r=30",  { 30, 15, 60, 60, 30, 3 }, 1, yellow, 0, 1, red,    TRUE  },
        { "circle, 1 px outline, r=15",        { 45, 30, 30, 30, 15, 1 }, 0, 0,      0, 1, white,  TRUE  },
        { "circle, fill, r=20, no AA",         { 40, 25, 40, 40, 20, 0 }, 1, yellow, 0, 0, 0,      FALSE },
        { "rect, fill + gradient border, r=10",{ 10, 10, 80, 50, 10, 3 }, 1, yellow, 0, 2, 0,      TRUE  },
        { "rect, both gradients, r=6",         { 10, 10, 80, 50,  6, 4 }, 1, 0,      1, 2, 0,      TRUE  },
        { "rect, gradient outline, square",    { 10, 10, 80, 50,  0, 2 }, 0, 0,      0, 2, 0,      TRUE  },
        { "circle, gradient border, no AA",    { 30, 15, 60, 60, 30, 3 }, 1, half,   0, 2, 0,      FALSE },
        { "ellipse, fill + 3 px border",       { 10, 10, 80, 50, 0, 3, 1 }, 1, yellow, 0, 1, red,  TRUE  },
        { "ellipse, 1 px outline",             { 10, 15, 90, 40, 0, 1, 1 }, 0, 0,      0, 1, white, TRUE  },
        { "ellipse, 2 px outline, odd size",   { 11, 11, 81, 47, 0, 2, 1 }, 0, 0,      0, 1, white, TRUE  },
        { "ellipse, thin, 50% fill + border",  { 5, 30, 110, 12, 0, 2, 1 }, 1, half,  0, 1, red,   TRUE  },
        { "ellipse, tall, thick border",       { 40, 2, 30, 76, 0, 8, 1 }, 1, yellow, 0, 1, blue60, TRUE  },
        { "ellipse, gradients",                { 10, 10, 80, 50, 0, 4, 1 }, 1, 0,      1, 2, 0,     TRUE  },
        { "ellipse, fill + border, no AA",     { 10, 10, 80, 50, 0, 3, 1 }, 1, yellow, 0, 1, red,  FALSE },
        { "ellipse as circle",                 { 30, 15, 60, 60, 0, 3, 1 }, 1, yellow, 0, 1, red,  TRUE  },
        { "ellipse, 110x16, 6 px border",      { 5, 30, 110, 16, 0, 6, 1 }, 1, yellow, 0, 1, red,  TRUE  },
        { "ellipse, 116x6, 2 px border",       { 2, 35, 116, 6, 0, 2, 1 }, 1, yellow, 0, 1, red,   TRUE  },
        { "ellipse, 7x4",                      { 50, 30, 7, 4, 0, 1, 1 }, 1, yellow, 0, 1, red,    TRUE  },
        { "ellipse, 110x16, 6 px, no AA",      { 5, 30, 110, 16, 0, 6, 1 }, 1, yellow, 0, 1, red,  FALSE },
    };
    struct ZuneRasterClip clip = { 25, 0, 70, 30 };
    unsigned i;
    int x, y, outside = 0, mismatch = 0, solid_spans, bw;

    for (i = 0; i < sizeof cases / sizeof cases[0]; i++)
        test_case(&cases[i]);

    /* A square opaque rectangle with a border is a handful of rectangles, no spans:
     * the RastPort surface then never has to read the destination */
    run(&cases[8], NULL, &c);
    solid_spans = c.spans;
    check(solid_spans == 0 && c.fills <= 4, cases[8].name, "not drawn as plain rectangles");
    run(&cases[7], NULL, &c);
    check(c.spans == 0, cases[7].name, "a step-edged shape needed blending");

    /* Pixel-aligned straight edges are crisp: fill exactly inside, background outside */
    run(&cases[0], NULL, &c);
    for (y = 0; y < CH; y++)
        for (x = 0; x < CW; x++)
        {
            int in = x >= 10 && x < 90 && y >= 10 && y < 60;

            if (c.px[y][x] != (in ? cases[0].fill : BG))
                mismatch++;
        }
    check(mismatch == 0, "crisp edges", "pixel-aligned edge is not 100/0");

    /* Borders are exactly their width on the straight sides, with and without AA */
    for (i = 1; i < 8; i += 6)
    {
        run(&cases[i], NULL, &c);
        for (bw = 0, x = 10; x < 90 && c.px[35][x] == cases[i].border; x++)
            bw++;
        check(bw == cases[i].shape.border, cases[i].name, "border is not its width on a straight side");
    }

    /* Clipping cuts the output, never the geometry */
    run(&cases[1], NULL, &full);
    run(&cases[1], &clip, &c);
    mismatch = 0;
    for (y = 0; y < CH; y++)
        for (x = 0; x < CW; x++)
        {
            int in = x >= clip.x0 && x <= clip.x1 && y >= clip.y0 && y <= clip.y1;

            if (!in && c.writes[y][x])
                outside++;
            if (in && c.px[y][x] != full.px[y][x])
                mismatch++;
        }
    check(outside == 0, "clip", "wrote outside the clip");
    check(mismatch == 0, "clip", "clipped output differs from the unclipped shape");

    /* Polygons */
    {
        static const struct ZuneRasterPoint square[] = { { 10, 10 }, { 90, 10 }, { 90, 60 }, { 10, 60 } };
        static const struct ZuneRasterPoint tri[] = { { 12, 5 }, { 100, 30 }, { 30, 80 } };
        static const struct ZuneRasterPoint arrow[] = { { 10, 40 }, { 60, 5 }, { 60, 25 }, { 110, 25 },
                                                        { 110, 55 }, { 60, 55 }, { 60, 75 } };
        static const struct ZuneRasterPoint star[] = { { 60, 3 }, { 85.5f, 82 }, { 18.3f, 33.2f },
                                                       { 101.7f, 33.2f }, { 34.5f, 82 } };
        static const struct ZuneRasterPoint spike[] = { { 5, 45 }, { 115, 44 }, { 5, 47 } };
        static struct Canvas pc;
        int b;

        test_polygon("polygon, triangle, AA", tri, 3, yellow, TRUE);
        test_polygon("polygon, triangle, no AA", tri, 3, yellow, FALSE);
        test_polygon("polygon, concave arrow, AA", arrow, 7, red, TRUE);
        test_polygon("polygon, concave arrow, 50% fill, AA", arrow, 7, half, TRUE);
        test_polygon("polygon, self-crossing star, AA", star, 5, white, TRUE);
        test_polygon("polygon, self-crossing star, no AA", star, 5, white, FALSE);
        test_polygon("polygon, thin spike, AA", spike, 3, white, TRUE);

        /* A pixel-aligned square is the same pixels as the rectangle, and plain rectangles */
        for (b = 0; b < 2; b++)
        {
            run(&cases[0], NULL, &c);
            if (!b)
            {
                struct Case nonaa = cases[0];

                nonaa.aa = FALSE;
                run(&nonaa, NULL, &c);
            }
            draw_polygon(&pc, square, 4, cases[0].fill, b, NULL);
            check(memcmp(pc.px, c.px, sizeof c.px) == 0, "polygon square", "differs from the rectangle");
            check(pc.spans == 0 && pc.fills == 1, "polygon square", "not a single rectangle");
        }

        /* Clipping cuts the output, never the geometry */
        draw_polygon(&full, star, 5, white, TRUE, NULL);
        draw_polygon(&pc, star, 5, white, TRUE, &clip);
        mismatch = outside = 0;
        for (y = 0; y < CH; y++)
            for (x = 0; x < CW; x++)
            {
                int in = x >= clip.x0 && x <= clip.x1 && y >= clip.y0 && y <= clip.y1;

                if (!in && pc.writes[y][x])
                    outside++;
                if (in && pc.px[y][x] != full.px[y][x])
                    mismatch++;
            }
        check(outside == 0 && mismatch == 0, "polygon clip", "clipped star differs or spills");
    }

    /* Strokes */
    {
        static const struct ZuneRasterPoint diag[] = { { 10, 10 }, { 100, 70 } };
        static const struct ZuneRasterPoint steep[] = { { 30, 5 }, { 45, 85 } };
        static const struct ZuneRasterPoint zig[] = { { 10, 70 }, { 40, 15 }, { 70, 70 }, { 110, 30 } };
        static const struct ZuneRasterPoint elbow[] = { { 20, 20 }, { 90, 20 }, { 90, 80 } };
        static struct Canvas sc, rc;
        static const struct { int x0, y0, x1, y1; } steps[] =
            { { 5, 5, 110, 40 }, { 110, 40, 5, 5 }, { 7, 80, 60, 3 }, { 20, 3, 23, 85 }, { 50, 50, 50, 50 }, { 3, 3, 85, 85 } };
        UWORD wd;
        int b;

        test_stroke("stroke, diagonal 1 px, AA", diag, 2, 1, white);
        test_stroke("stroke, diagonal 5 px, AA", diag, 2, 5, yellow);
        test_stroke("stroke, steep 2 px, AA", steep, 2, 2, red);
        test_stroke("stroke, zigzag 3 px, 50%, AA", zig, 4, 3, half);
        test_stroke("stroke, zigzag 8 px, AA", zig, 4, 8, white);
        for (b = 0; b < (int)(sizeof steps / sizeof steps[0]); b++)
            test_step_line(steps[b].x0, steps[b].y0, steps[b].x1, steps[b].y1);

        /* Axis-aligned strokes are their rectangle, with or without antialiasing */
        for (wd = 1; wd <= 4; wd++)
            for (b = 0; b < 2; b++)
            {
                struct ZuneRasterPoint h[2] = { { 10, 40 }, { 80, 40 } }, v[2] = { { 60, 5 }, { 60, 70 } };
                struct ZuneRasterShape hr = { 10, 40 - wd / 2, 71, wd, 0, 0 }, vr = { 60 - wd / 2, 5, wd, 66, 0, 0 };
                struct ZuneRasterPaint paint = { white, NULL, NULL };

                draw_stroke(&sc, h, 2, wd, white, b, NULL);
                canvas_clear(&rc, BG);
                canvas_draw(&rc, &hr, &paint, NULL, b, NULL);
                check(memcmp(sc.px, rc.px, sizeof sc.px) == 0, "horizontal stroke", "differs from its rectangle");
                check(sc.spans == 0, "horizontal stroke", "needed blending");
                draw_stroke(&sc, v, 2, wd, white, b, NULL);
                canvas_clear(&rc, BG);
                canvas_draw(&rc, &vr, &paint, NULL, b, NULL);
                check(memcmp(sc.px, rc.px, sizeof sc.px) == 0, "vertical stroke", "differs from its rectangle");
            }

        /* A polyline is one shape: its corner is not drawn twice, also without antialiasing */
        draw_stroke(&sc, elbow, 3, 6, half, FALSE, NULL);
        mismatch = 0;
        for (y = 0; y < CH; y++)
            for (x = 0; x < CW; x++)
                mismatch += sc.writes[y][x] > 1;
        check(mismatch == 0, "polyline elbow, no AA", "corner drawn twice");

        draw_stroke(&full, zig, 4, 5, white, TRUE, NULL);
        draw_stroke(&sc, zig, 4, 5, white, TRUE, &clip);
        mismatch = outside = 0;
        for (y = 0; y < CH; y++)
            for (x = 0; x < CW; x++)
            {
                int in = x >= clip.x0 && x <= clip.x1 && y >= clip.y0 && y <= clip.y1;

                if (!in && sc.writes[y][x])
                    outside++;
                if (in && sc.px[y][x] != full.px[y][x])
                    mismatch++;
            }
        check(outside == 0 && mismatch == 0, "stroke clip", "clipped zigzag differs or spills");
    }

    printf("\n%s (%d failure%s)\n", failures ? "FAILED" : "all passed", failures, failures == 1 ? "" : "s");
    return failures != 0;
}
