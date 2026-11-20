#ifndef ZUNEGFX_WORKLOADS_H
#define ZUNEGFX_WORKLOADS_H

/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    The shape workloads zunegfx_bench times and zunegfx_glcheck compares:
    40 shapes per workload in a 640 x 400 area, offset by origin_x/origin_y.
*/

#include <libraries/zunegfx.h>
#include <proto/zunegfx.h>
#include <string.h>

#define SHAPES      40      /* 32 buttons and 8 panels per workload */

/*****************************************************************************/
/* Workloads                                                                 */
/*****************************************************************************/

static WORD origin_x, origin_y;     /* window borders when drawing to the window */

static void layout(int i, struct ZuneRect *r)
{
    if (i < 32)
    {
        r->x = 8 + (i % 8) * 78;
        r->y = 8 + (i / 8) * 30;
        r->width = 72;
        r->height = 24;
    }
    else
    {
        r->x = 8 + ((i - 32) % 4) * 156;
        r->y = 140 + ((i - 32) / 4) * 128;
        r->width = 150;
        r->height = 120;
    }
    r->x += origin_x;
    r->y += origin_y;
}

static ULONG colour(int i)
{
    return ZUNE_COLOR_RGB24(60 + i * 4, 120 + (i * 7) % 100, 200 - i * 3);
}

static void rects(struct RenderContext *rctx, const struct ZuneShapeStyle *base, BOOL vary_fill)
{
    struct ZuneShapeStyle st = *base;
    struct ZuneBrush brush;
    struct ZuneRect r;
    int i;

    for (i = 0; i < SHAPES; i++)
    {
        layout(i, &r);
        if (vary_fill)
        {
            /* A colour per shape, keeping the workload's fill alpha */
            brush = ZUNE_BRUSH_LITERAL_SOLID((colour(i) & 0xFFFFFF) | (base->fill->data.solid.color & 0xFF000000));
            st.fill = &brush;
        }
        ZuneDrawRect(rctx, &r, &st);
    }
}

static void circles(struct RenderContext *rctx, const struct ZuneShapeStyle *base)
{
    struct ZuneShapeStyle st = *base;
    struct ZuneBrush brush;
    struct ZuneRect r;
    struct ZunePoint c;
    int i;

    for (i = 0; i < SHAPES; i++)
    {
        layout(i, &r);
        c.x = r.x + r.width / 2;
        c.y = r.y + r.height / 2;
        if (base->fill)
        {
            brush = ZUNE_BRUSH_LITERAL_SOLID(colour(i));
            st.fill = &brush;
        }
        ZuneDrawCircle(rctx, &c, (r.width < r.height ? r.width : r.height) / 2, &st);
    }
}

static void w_rect_aa(struct RenderContext *c)
{ rects(c, ZUNE_STYLE(.fill = ZUNE_BRUSH_SOLID(0xFFFFFFFF), .flags = ZUNE_SHAPE_ANTIALIAS), TRUE); }
static void w_round_aa(struct RenderContext *c)
{ rects(c, ZUNE_STYLE(.fill = ZUNE_BRUSH_SOLID(0xFFFFFFFF), .stroke_color = ZUNE_BLACK, .stroke_width = 2,
                      .corner_radius = 8, .flags = ZUNE_SHAPE_ANTIALIAS), TRUE); }
static void w_round(struct RenderContext *c)
{ rects(c, ZUNE_STYLE(.fill = ZUNE_BRUSH_SOLID(0xFFFFFFFF), .stroke_color = ZUNE_BLACK, .stroke_width = 2,
                      .corner_radius = 8), TRUE); }
static void w_frame(struct RenderContext *c)
{ rects(c, ZUNE_STYLE(.fill = ZUNE_BRUSH_SOLID(0xFFFFFFFF), .stroke_color = ZUNE_BLACK, .stroke_width = 1), TRUE); }
static void w_outline_aa(struct RenderContext *c)
{ rects(c, ZUNE_STYLE(.stroke_color = ZUNE_WHITE, .stroke_width = 1, .corner_radius = 8,
                      .flags = ZUNE_SHAPE_ANTIALIAS), FALSE); }
static void w_translucent_aa(struct RenderContext *c)
{ rects(c, ZUNE_STYLE(.fill = ZUNE_BRUSH_SOLID(0x80FFFFFF), .stroke_color = ZUNE_BLACK, .stroke_width = 2,
                      .corner_radius = 8, .flags = ZUNE_SHAPE_ANTIALIAS), TRUE); }

static void w_gradient_aa(struct RenderContext *rctx)
{
    static const struct ZuneGradientStop stops[2] = { { 0.0f, 0xFF2080FF }, { 1.0f, 0xFF80FF20 } };
    struct ZuneBrush brush;
    struct ZuneRect r;
    int i;

    for (i = 0; i < SHAPES; i++)
    {
        layout(i, &r);
        memset(&brush, 0, sizeof brush);
        brush.type = ZUNE_BRUSH_TYPE_LINEAR_GRADIENT;
        brush.data.linear.end.x = r.width;      /* relative to the shape */
        brush.data.linear.stops = stops;
        brush.data.linear.stop_count = 2;
        ZuneDrawRect(rctx, &r, ZUNE_STYLE(.fill = &brush, .stroke_color = ZUNE_BLACK, .stroke_width = 2,
                                          .corner_radius = 8, .flags = ZUNE_SHAPE_ANTIALIAS));
    }
}

/* A six-pointed star in each layout cell */
static void polygons(struct RenderContext *rctx, struct ZuneBrush *gradient, BOOL antialias)
{
    static const BYTE star[12][2] = { { 50, 0 }, { 62, 30 }, { 93, 25 }, { 75, 50 }, { 93, 75 }, { 62, 70 },
                                      { 50, 100 }, { 38, 70 }, { 7, 75 }, { 25, 50 }, { 7, 25 }, { 38, 30 } };
    struct ZuneBrush brush;
    struct ZunePoint pts[12];
    struct ZuneRect r;
    int i, k;

    for (i = 0; i < SHAPES; i++)
    {
        layout(i, &r);
        for (k = 0; k < 12; k++)
        {
            pts[k].x = r.x + star[k][0] * r.width / 100;
            pts[k].y = r.y + star[k][1] * r.height / 100;
        }
        if (gradient)
            gradient->data.linear.end.x = r.width;
        else
            brush = ZUNE_BRUSH_LITERAL_SOLID(colour(i));
        ZuneFillPolygon(rctx, pts, 12, ZUNE_STYLE(.fill = gradient ? gradient : &brush,
                                                  .flags = antialias ? ZUNE_SHAPE_ANTIALIAS : 0));
    }
}

static void w_polygon(struct RenderContext *c)
{ polygons(c, NULL, FALSE); }

static void w_polygon_gradient_aa(struct RenderContext *c)
{
    static const struct ZuneGradientStop stops[2] = { { 0.0f, 0xFF2080FF }, { 1.0f, 0xFF80FF20 } };
    struct ZuneBrush brush;

    memset(&brush, 0, sizeof brush);
    brush.type = ZUNE_BRUSH_TYPE_LINEAR_GRADIENT;
    brush.data.linear.stops = stops;
    brush.data.linear.stop_count = 2;
    polygons(c, &brush, TRUE);
}

/* Horizontal, vertical and both diagonals across each layout cell */
static void lines(struct RenderContext *rctx, UWORD width, BOOL antialias)
{
    const struct ZuneShapeStyle *st = ZUNE_STYLE(.stroke_color = ZUNE_WHITE, .stroke_width = width,
                                                 .flags = antialias ? ZUNE_SHAPE_ANTIALIAS : 0);
    struct ZuneRect r;
    int i;

    for (i = 0; i < SHAPES; i++)
    {
        WORD x1, y1;

        layout(i, &r);
        x1 = r.x + r.width - 1;
        y1 = r.y + r.height - 1;
        ZuneDrawLinePoints(rctx, r.x, r.y + r.height / 2, x1, r.y + r.height / 2, st);
        ZuneDrawLinePoints(rctx, r.x + r.width / 2, r.y, r.x + r.width / 2, y1, st);
        ZuneDrawLinePoints(rctx, r.x, r.y, x1, y1, st);
        ZuneDrawLinePoints(rctx, r.x, y1, x1, r.y, st);
    }
}

static void w_line(struct RenderContext *c) { lines(c, 1, FALSE); }
static void w_line_aa(struct RenderContext *c) { lines(c, 1, TRUE); }
static void w_line3_aa(struct RenderContext *c) { lines(c, 3, TRUE); }

static void w_polyline_aa(struct RenderContext *rctx)
{
    struct ZunePoint pts[6];
    struct ZuneRect r;
    int i, k;

    for (i = 0; i < SHAPES; i++)
    {
        layout(i, &r);
        for (k = 0; k < 6; k++)
        {
            pts[k].x = r.x + 2 + k * (r.width - 4) / 5;
            pts[k].y = k & 1 ? r.y + 2 : r.y + r.height - 3;
        }
        ZuneDrawPolyline(rctx, pts, 6, ZUNE_STYLE(.stroke_color = ZUNE_WHITE, .stroke_width = 4,
                                                  .flags = ZUNE_SHAPE_ANTIALIAS));
    }
}

static void w_circle_aa(struct RenderContext *c)
{ circles(c, ZUNE_STYLE(.fill = ZUNE_BRUSH_SOLID(0xFFFFFFFF), .stroke_color = ZUNE_BLACK, .stroke_width = 2,
                        .flags = ZUNE_SHAPE_ANTIALIAS)); }
static void w_circle_outline_aa(struct RenderContext *c)
{ circles(c, ZUNE_STYLE(.stroke_color = ZUNE_WHITE, .stroke_width = 1, .flags = ZUNE_SHAPE_ANTIALIAS)); }
static void w_circle(struct RenderContext *c)
{ circles(c, ZUNE_STYLE(.fill = ZUNE_BRUSH_SOLID(0xFFFFFFFF))); }

static const struct
{
    const char *name;
    void (*draw)(struct RenderContext *);
} workloads[] =
{
    { "rect square AA",           w_rect_aa },
    { "rect r8 fill+border AA",   w_round_aa },
    { "rect r8 fill+border",      w_round },
    { "frame square fill+border", w_frame },
    { "outline r8 AA",            w_outline_aa },
    { "gradient r8 AA",           w_gradient_aa },
    { "50% fill r8 AA",           w_translucent_aa },
    { "circle fill+border AA",    w_circle_aa },
    { "circle outline AA",        w_circle_outline_aa },
    { "circle fill",              w_circle },
    { "polygon fill",             w_polygon },
    { "polygon gradient AA",      w_polygon_gradient_aa },
    { "line 1px",                 w_line },
    { "line 1px AA",              w_line_aa },
    { "line 3px AA",              w_line3_aa },
    { "polyline 4px AA",          w_polyline_aa },
};
#define WORKLOADS (sizeof workloads / sizeof workloads[0])

#endif /* ZUNEGFX_WORKLOADS_H */
