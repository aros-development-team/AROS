#ifndef ZUNE_RASTER_H
#define ZUNE_RASTER_H

/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    ZuneGfx Library - shape rasteriser

    Turns rounded rectangles, circles and polygons into pixels for any surface
    that can fill a rectangle and composite a span. Every backend shares one
    coverage model: exact signed distance, divided by the pixel's width along
    the edge normal, a linear ramp (a step without antialiasing), the border
    inside the edge at full width and the fill running under it.

    Plain C with no AROS calls, so the host test compiles it unchanged.
*/

#include <exec/types.h>

/*
 * Half-width of the antialiasing band, centred on a shape's edge. The GLSL
 * shaders read it too, so the backends cover the same pixels. At 0.5 a
 * pixel-aligned straight edge is fully crisp.
 */
#define ZUNE_AA_HALF_BAND 0.5
#define ZUNE_STR_(x) #x
#define ZUNE_STR(x) ZUNE_STR_(x)

/* Colours are logical 0xAARRGGBB with straight alpha */

struct ZuneRasterSurface
{
    void *ctx;
    /* Optional: the clipped extent of the shape, before anything is drawn */
    void (*begin)(void *ctx, WORD x0, WORD y0, WORD x1, WORD y1);
    /* An opaque, single-colour rectangle; the destination need not be read */
    void (*fill_rect)(void *ctx, WORD x, WORD y, UWORD w, UWORD h, ULONG argb);
    /* len pixels composited source-over onto the destination */
    void (*composite_span)(void *ctx, WORD x, WORD y, UWORD len, const ULONG *argb);
    /* Optional: after the shape, e.g. to write back buffered rows */
    void (*finish)(void *ctx);
};

struct ZuneRasterPaint
{
    ULONG argb;     /* the colour when sample is NULL */
    /* Writes the paint's colours for len pixels of row y from x on */
    void (*sample)(void *ctx, WORD x, WORD y, UWORD len, ULONG *argb);
    void *ctx;
};

struct ZuneRasterShape
{
    WORD x, y;      /* top left, on pixel corners */
    UWORD width, height;
    float radius;   /* a circle is a square whose radius is half its side */
    UWORD border;   /* width, drawn inside the edge; 0 = none */
    BOOL ellipse;   /* the ellipse filling the box; radius is not read */
};

struct ZuneRasterClip
{
    WORD x0, y0, x1, y1;    /* inclusive */
};

/*
 * Draws one shape. Each pixel is produced at most once, by fill_rect or by
 * composite_span. fill, border and clip may be NULL.
 */
void ZuneRaster_Shape(const struct ZuneRasterSurface *surface,
                      const struct ZuneRasterShape *shape,
                      const struct ZuneRasterPaint *fill,
                      const struct ZuneRasterPaint *border, BOOL antialias,
                      const struct ZuneRasterClip *clip);

struct ZuneRasterPoint
{
    float x, y;     /* on pixel corners: (0, 0) is the top left of pixel 0 */
};

/*
 * Fills a polygon by the even-odd rule; the last point joins the first. With
 * antialiasing, pixels near an edge are shaded by their distance to the
 * nearest edge, the same ramp as the shapes. clip may be NULL.
 */
void ZuneRaster_Polygon(const struct ZuneRasterSurface *surface,
                        const struct ZuneRasterPoint *points, UWORD count,
                        const struct ZuneRasterPaint *fill, BOOL antialias,
                        const struct ZuneRasterClip *clip);

/*
 * Strokes the line through points[0..count-1], count >= 2. Here points are
 * pixels, drawn inclusive, like graphics.library's Draw(). Each segment is a
 * box width wide: with antialiasing a rectangle reaching half a pixel past
 * its ends, without it a parallelogram along the major axis, one pixel per
 * step as Bresenham. Segments are joined as a union, so no pixel is drawn
 * twice. An even width has its extra pixel on the negative side.
 */
void ZuneRaster_Stroke(const struct ZuneRasterSurface *surface,
                       const struct ZuneRasterPoint *points, UWORD count, UWORD width,
                       const struct ZuneRasterPaint *fill, BOOL antialias,
                       const struct ZuneRasterClip *clip);

#endif /* ZUNE_RASTER_H */
