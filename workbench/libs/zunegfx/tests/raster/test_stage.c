/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    Host test for the GPU staging surface (src/raster/zune_stage.c).

    Each shape is drawn twice: onto a canvas the way the CPU backend draws it,
    and through the stage, whose buffer is then blended the way the GPU blends
    it (ONE, ONE_MINUS_SRC_ALPHA). The two must agree within 2/255, the
    contract between the backends.
*/

#include "raster_test.h"
#include "zune_stage.h"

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

static void gradient(void *ctx, WORD x, WORD y, UWORD len, ULONG *out)
{
    UWORD i;

    (void)ctx;
    for (i = 0; i < len; i++)
        out[i] = argb(255, (UBYTE)(x + i) * 2, (UBYTE)(y * 3), (UBYTE)(255 - (x + i) * 2));
}

enum { SHAPE, POLYGON, STROKE };

struct Case
{
    const char *name;
    int kind;
    struct ZuneRasterShape shape;
    const struct ZuneRasterPoint *pts;
    int n;
    UWORD width;
    ULONG fill;
    int sampled;
    ULONG border;   /* 0 = none */
    BOOL aa;
};

static void draw(const struct Case *t, struct ZuneRasterSurface *s, const struct ZuneRasterClip *clip)
{
    struct ZuneRasterPaint paint = { t->fill, t->sampled ? gradient : NULL, NULL };
    struct ZuneRasterPaint border = { t->border, NULL, NULL };

    switch (t->kind)
    {
    case SHAPE:
        ZuneRaster_Shape(s, &t->shape, t->fill || t->sampled ? &paint : NULL, t->border ? &border : NULL,
                         t->aa, clip);
        break;
    case POLYGON:
        ZuneRaster_Polygon(s, t->pts, t->n, &paint, t->aa, clip);
        break;
    case STROKE:
        ZuneRaster_Stroke(s, t->pts, t->n, t->width, &paint, t->aa, clip);
        break;
    }
}

/* What the GPU does with the uploaded box: premultiplied source over the canvas */
static void gpu_blend(struct Canvas *c, const struct ZuneStage *st)
{
    const UBYTE *box = ZuneStage_Box(st);
    int x, y, i;

    for (y = st->by0; y <= st->by1; y++)
        for (x = st->bx0; x <= st->bx1; x++)
        {
            const UBYTE *p = box + ((y - st->by0) * st->w + (x - st->bx0)) * 4;
            ULONG d = c->px[y][x], out = 0xFF000000;
            float inv = (255 - p[3]) / 255.0f;

            for (i = 0; i < 3; i++)
            {
                int sh = 16 - 8 * i;
                float v = p[i] + ((d >> sh) & 0xFF) * inv;

                out |= (ULONG)(v + 0.5f) << sh;
            }
            c->px[y][x] = out;
        }
}

static void test_case(const struct Case *t, const struct ZuneRasterClip *clip)
{
    static struct Canvas cpu, gpu;
    static struct ZuneStage st;
    struct ZuneRasterSurface cs = { &cpu, cv_begin, cv_fill_rect, cv_composite_span, NULL };
    struct ZuneRasterSurface gs;
    int x, y, worst = 0, outside = 0, staged;
    char msg[96];

    canvas_clear(&cpu, BG);
    canvas_clear(&gpu, BG);
    draw(t, &cs, clip);

    /* As the GL backend does: a sampled paint stays in the buffer */
    st.fill_rect = t->sampled ? NULL : cv_fill_rect;
    st.ctx = &gpu;
    ZuneStage_Surface(&st, &gs);
    draw(t, &gs, clip);
    staged = ZuneStage_Finish(&st);
    if (staged)
        gpu_blend(&gpu, &st);

    for (y = 0; y < CH; y++)
        for (x = 0; x < CW; x++)
        {
            int d = channel_diff(cpu.px[y][x], gpu.px[y][x]);

            if (d > worst)
                worst = d;
            /* A transparent texel must leave the pixel alone, so a pixel the CPU
             * never touched has to come out exactly as it was */
            if (!cpu.writes[y][x] && gpu.px[y][x] != BG)
                outside++;
        }

    snprintf(msg, sizeof msg, "differs from the CPU surface by %d/255", worst);
    check(worst <= 2, t->name, msg);
    check(outside == 0, t->name, "changed pixels the shape does not cover");
    check(staged == (cpu.spans > 0 || (t->sampled && cpu.fills > 0)), t->name, "box disagrees with the output");
    printf("%-4s  %-40s max diff %d/255, %d rects, box %dx%d\n", worst <= 2 && !outside ? "ok" : "FAIL",
           t->name, worst, gpu.fills, staged ? st.bx1 - st.bx0 + 1 : 0, staged ? st.by1 - st.by0 + 1 : 0);
}

/* Every case on top of the one before: on the CPU one by one, through one
 * stage with a fixed extent blended once, as the GL backend piles shapes up */
static void test_pile(const struct Case *cases, unsigned n)
{
    static struct Canvas cpu, gpu;
    static struct ZuneStage st;
    struct ZuneRasterSurface cs = { &cpu, cv_begin, cv_fill_rect, cv_composite_span, NULL };
    struct ZuneRasterSurface gs;
    int x, y, worst = 0;
    unsigned i;
    char msg[96];

    canvas_clear(&cpu, BG);
    canvas_clear(&gpu, BG);
    st.fill_rect = NULL;
    st.ctx = &gpu;
    ZuneStage_Surface(&st, &gs);
    check(ZuneStage_Extent(&st, 0, 0, CW - 1, CH - 1), "pile", "no extent");
    for (i = 0; i < n; i++)
    {
        draw(&cases[i], &cs, NULL);
        draw(&cases[i], &gs, NULL);
    }
    if (ZuneStage_Finish(&st))
        gpu_blend(&gpu, &st);
    ZuneStage_Reset(&st);
    check(!ZuneStage_Finish(&st), "pile", "box not empty after a reset");

    for (y = 0; y < CH; y++)
        for (x = 0; x < CW; x++)
        {
            int d = channel_diff(cpu.px[y][x], gpu.px[y][x]);

            if (d > worst)
                worst = d;
        }
    snprintf(msg, sizeof msg, "differs from the CPU surface by %d/255", worst);
    check(worst <= 2, "pile", msg);
    printf("%-4s  %-40s max diff %d/255\n", worst <= 2 ? "ok" : "FAIL", "all cases piled in one stage", worst);
}

/* Flushed before anything was drawn, and after its storage has gone */
static void test_empty(void)
{
    struct ZuneStage st = { 0 };
    struct ZuneRasterSurface s;
    int before = failures;

    check(!ZuneStage_Finish(&st), "empty", "a new stage has a box");
    ZuneStage_Surface(&st, &s);
    ZuneStage_Extent(&st, 0, 0, CW - 1, CH - 1);
    s.fill_rect(s.ctx, 0, 0, 4, 4, BG);
    check(ZuneStage_Finish(&st), "empty", "no box after a fill");
    ZuneStage_Free(&st);
    check(!ZuneStage_Finish(&st), "empty", "a freed stage has a box");
    printf("%-4s  empty stage\n", failures == before ? "ok" : "FAIL");
}

int main(void)
{
    static const struct ZuneRasterPoint arrow[] = { { 10, 10 }, { 100, 45 }, { 10, 80 }, { 40, 45 } };
    static const struct ZuneRasterPoint star[] = { { 60, 5 }, { 85, 80 }, { 20, 30 }, { 100, 30 }, { 35, 80 } };
    static const struct ZuneRasterPoint zig[] = { { 10, 70 }, { 40, 20 }, { 70, 70 }, { 100, 20 } };
    static const struct ZuneRasterPoint diag[] = { { 5, 3 }, { 110, 85 } };
    static const struct ZuneRasterPoint hline[] = { { 10, 40 }, { 80, 40 } };
    const ULONG yellow = 0xFFFFFF00, red = 0xFFFF0000, white = 0xFFFFFFFF, half = 0x80FF8040;
    const struct Case cases[] =
    {
        { "rect, fill + 3 px border, r=12, AA", SHAPE, { 10, 10, 80, 50, 12, 3 }, NULL, 0, 0, yellow, 0, red, TRUE },
        { "rect, 50% fill + border, r=8, AA",   SHAPE, { 10, 10, 80, 50,  8, 2 }, NULL, 0, 0, half, 0, red, TRUE },
        { "rect, gradient, r=10, AA",           SHAPE, { 10, 10, 80, 50, 10, 0 }, NULL, 0, 0, 0, 1, 0, TRUE },
        { "rect, fill + border, r=10, no AA",   SHAPE, { 10, 10, 80, 50, 10, 3 }, NULL, 0, 0, yellow, 0, red, FALSE },
        { "rect, 50% fill, square, no AA",      SHAPE, { 10, 10, 80, 50,  0, 0 }, NULL, 0, 0, half, 0, 0, FALSE },
        { "circle, fill + border, r=30, AA",    SHAPE, { 30, 15, 60, 60, 30, 3 }, NULL, 0, 0, yellow, 0, red, TRUE },
        { "polygon, concave arrow, AA",         POLYGON, { 0 }, arrow, 4, 0, yellow, 0, 0, TRUE },
        { "polygon, star, 50%, AA",             POLYGON, { 0 }, star, 5, 0, half, 0, 0, TRUE },
        { "polygon, star, gradient, no AA",     POLYGON, { 0 }, star, 5, 0, 0, 1, 0, FALSE },
        { "stroke, zigzag 3 px, 50%, AA",       STROKE, { 0 }, zig, 4, 3, half, 0, 0, TRUE },
        { "stroke, diagonal 1 px, no AA",       STROKE, { 0 }, diag, 2, 1, white, 0, 0, FALSE },
        { "stroke, horizontal 2 px, no AA",     STROKE, { 0 }, hline, 2, 2, white, 0, 0, FALSE },
    };
    const struct ZuneRasterClip clip = { 25, 5, 70, 50 };
    struct Case clipped = cases[7];
    unsigned i;

    for (i = 0; i < sizeof cases / sizeof cases[0]; i++)
        test_case(&cases[i], NULL);
    clipped.name = "polygon, star, 50%, AA, clipped";
    test_case(&clipped, &clip);
    test_pile(cases, sizeof cases / sizeof cases[0]);
    test_empty();

    printf("\n%s (%d failure%s)\n", failures ? "FAILED" : "all passed", failures, failures == 1 ? "" : "s");
    return failures != 0;
}
