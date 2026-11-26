# zunegfx.library - 2D Rendering Library for AROS

zunegfx.library draws antialiased shapes, gradients, textures and text through
one API, on a CyberGraphics (CPU) or an OpenGL (GPU) backend. It is meant as
the rendering foundation for Zune, but can be used on its own.

Every drawing call takes a RenderContext and a style. The style says how
(fill, stroke, corner radius, antialiasing, clip), so the API stays a handful
of entry points instead of one per combination.

---

## Concepts

**RenderContext** - The central object, created for a Window. It holds the
backend, the current target, the font, the clip region and colour caches.
Its layout is private; use the accessors.

**Target** - Where drawing goes: the window (`ZuneSetTarget(rctx, NULL)`) or
a DrawingBoard (`ZuneSetTarget(rctx, board)`).

**DrawingBoard** - An off-screen surface. It always has a BitMap; with the
OpenGL backend it also has an FBO, and drawing goes to the FBO.

**Presenting** - Drawing is not guaranteed to be visible until presented.
With OpenGL everything is drawn into a GPU buffer (a board's FBO, or the
window's canvas) and `ZunePresent()` is the call that puts a rectangle of it
in the window. With CyberGraphics a window target is drawn straight into, and
presenting it does nothing; code written for both backends presents anyway.

**Styles** - `struct ZuneShapeStyle` for shapes and lines,
`struct ZuneTextureStyle` for textures, `struct ZuneTextStyle` for text.
Unset fields are zero and mean "none", so compound literals through
`ZUNE_STYLE()`, `ZUNE_TEXSTYLE()` and `ZUNE_TEXTSTYLE()` name only what is
used.

**ZuneBrush** - How a shape is filled: a solid colour, a pen, a linear or
radial gradient, a texture or a pattern.

**ZuneTexture** - An image that can be drawn scaled, tinted, tiled, with
rounded corners, or used as a brush.

**Colours** - Always logical `0xAARRGGBB`, whatever the target's pixel
format. `ZUNE_COLOR_ARGB32(a, r, g, b)`, `ZUNE_COLOR_RGB24(r, g, b)` and
constants such as `ZUNE_WHITE` build them.

**Coordinates** - Y grows downwards. For a window target they are the
window's (the border included, as for its RastPort); for a board they are
the board's.

---

## Quick Start

```c
#include <libraries/zunegfx.h>
#include <proto/zunegfx.h>

struct Library *ZuneGfxBase = OpenLibrary("zunegfx.library", 1);
struct RenderContext *rctx;
struct DrawingBoard *board;
UWORD w = 300, h = 200;

rctx = ZuneCreateRenderContextForWindow(window, screen->ViewPort.ColorMap,
                                        BACKEND_BEST_AVAILABLE);
board = ZuneCreateDrawingBoardForRenderContext(rctx, w, h, 0);

ZuneSetTarget(rctx, board);
ZuneClearRenderContext(rctx, ZUNE_DARKGRAY);
ZuneDrawRect(rctx, ZUNE_RECT_PTR(10, 10, 120, 80),
             ZUNE_STYLE(.fill = ZUNE_BRUSH_SOLID(ZUNE_RED),
                        .stroke_color = ZUNE_WHITE, .stroke_width = 2,
                        .corner_radius = 12, .flags = ZUNE_SHAPE_ANTIALIAS));
ZuneDrawCircle(rctx, ZUNE_POINT_PTR(200, 100), 40,
               ZUNE_STYLE(.fill = ZUNE_BRUSH_SOLID(ZUNE_BLUE),
                          .flags = ZUNE_SHAPE_ANTIALIAS));
ZuneSetFont(rctx, window->RPort->Font);
ZuneDrawTextAt(rctx, 10, 120, "Hello", 5, ZUNE_TEXTSTYLE(.color = ZUNE_WHITE));

/* Show the board in the window */
ZunePresent(rctx, 0, 0, window->BorderLeft, window->BorderTop, w, h);

ZuneDestroyDrawingBoard(rctx, board);
ZuneDestroyRenderContext(rctx);
CloseLibrary(ZuneGfxBase);
```

---

## Backends

`BACKEND_BEST_AVAILABLE` picks OpenGL when gl.library and a GPU driver are
there, CyberGraphics otherwise. `BACKEND_CYBERGFX` and `BACKEND_OPENGL` ask
for one. The backend is fixed for the RenderContext's lifetime;
`ZuneGetBackendType()` says which one it got.

OpenGL starts when it is first asked for: a context for a window that is
not limited to CyberGraphics, or `ZuneGetMasterGLContext()`. Only then is
gl.library opened and the shaders compiled, so a program that uses
CyberGraphics alone never loads Mesa.

**CyberGraphics** - Everything on the CPU. Shapes, lines and polygons are
rasterised with exact coverage and composited onto the target: directly into
a locked board, or a band at a time through `ReadPixelArray()` and
`WritePixelArray()` into a RastPort. Text goes through `Text()`, textures
through `WritePixelArray()`/`WritePixelArrayAlpha()`.

**OpenGL** - One GL context, shared by every RenderContext, owned by a
process of the library's own ("zunegfx OpenGL") so it outlives the programs
that use it. It is created and its shaders compiled when the library opens.

- A window target is drawn into a canvas of the GPU's and `ZunePresent()`
  copies a rectangle of it into the window's bitmap (`glASwapBuffersRect()`).
  zunegfx never uses display planes or scan-out: what it presents is in the
  window's bitmap and readable like any other drawing.

  *Future change:* scan-out for a window that zunegfx alone draws in, so
  frames go straight to the display without the copy. It needs a GL context
  of the window's own (switching windows rebuilds the scan-out buffers),
  nothing drawn by graphics.library in it and no reading back, and
  `glASwapBuffersRect()` to bring the damage of earlier swaps into the new
  back buffer (scan-out now flips the whole buffer and ignores the rectangle).
- A board is drawn into its FBO; `ZunePresent()` copies from there.
- Solid rectangles are GPU quads. Antialiased rounded rectangles, circles and
  ellipses go through an SDF shader, which also paints solid and gradient fills and
  strokes of up to 8 stops; a texture or pattern fill is uploaded as a
  texture for it. Everything else (lines, polygons, shapes without
  antialiasing, gradients of more stops) is rasterised on the CPU into a
  stage that collects the shapes of a frame and is drawn in one upload. Text
  is drawn from a glyph atlas.
- When a board's pixels are locked, drawing on it falls back to
  CyberGraphics.

Both backends cover the same pixels with the same coverage, so a scene looks
the same on either.

---

## RenderContext and Targets

### ZuneCreateRenderContextForWindow(window, colormap, backend_type)

Creates a RenderContext for a window. The window is required: the OpenGL
backend draws for it, and its RastPort is the default target.

### ZuneCreateRenderContextA(tags) / ZuneCreateRenderContext(tag, ...)

The same through tags: `ZUNE_RenderContext_Window`,
`ZUNE_RenderContext_ColorMap`, `ZUNE_RenderContext_Backend`.
`ZUNE_RenderContext_RastPort` instead of a window makes a context that draws
into that RastPort, clipped by its layer, such as an off-screen buffer. It is
for the CyberGraphics backend; OpenGL needs a window.

### ZuneDestroyRenderContext(rctx)

Frees the context. A clip region it installed is removed first.

### ZuneSetTarget(rctx, board)

`NULL` targets the window, a board targets the board. Cheap: with OpenGL it
binds a framebuffer.

### ZuneClearRenderContext(rctx, color)

Fills the current target with a colour. The clip region applies.

### ZuneCreateDrawingBoardForRenderContext(rctx, width, height, flags)

Creates a board. Flags:

- `ZUNE_DRAWINGBOARD_LINEARMEM` - linear memory, so
  `ZuneLockDrawingBoardPixels()` can work. The bitmap is then not a friend
  of the window's and pen drawing on it may not match the screen.
- `ZUNE_DRAWINGBOARD_ALPHA`, `ZUNE_DRAWINGBOARD_HARDWARE` - hints.

`ZuneCreateDrawingBoardA(tags)` takes `ZUNE_DrawingBoard_RenderContext`,
`_Width`, `_Height` and `_Flags`.

### ZuneDestroyDrawingBoard(rctx, board) / ZuneClearDrawingBoard(rctx, color)

Frees a board / clears the context's target board.

---

## Drawing Shapes

```c
struct ZuneShapeStyle {
  const struct ZuneBrush *fill; /* NULL = no fill */
  ULONG stroke_color;           /* only read when stroke_width > 0 */
  UWORD stroke_width;           /* 0 = no stroke */
  UBYTE corner_radius;          /* rectangles only; 0 = square */
  ULONG flags;                  /* ZUNE_SHAPE_ANTIALIAS */
  const struct ZuneRect *clip;  /* NULL = the whole shape */
  const struct ZuneBrush *stroke; /* NULL = stroke_color */
};
```

The stroke lies inside the shape's edge, at full width, and the fill runs
under it. A `stroke` brush paints it instead of `stroke_color`, with
coordinates relative to the shape like the fill's; for lines and polylines,
relative to the points' bounding box. Without `ZUNE_SHAPE_ANTIALIAS` edges are hard; with it they are
smoothed over one pixel.

`clip` draws only the part of the shape inside a rectangle, for that one
call. It costs nothing extra: the rasteriser simply covers fewer pixels, and
unlike a clip region it does not touch the window's layer.

### ZuneDrawRect(rctx, rect, style)

A rectangle, rounded when `corner_radius` is set.

### ZuneDrawCircle(rctx, center, radius, style)

A circle: a square whose corner radius is half its side.

### ZuneDrawEllipse(rctx, rect, style)

The ellipse filling `rect`, which may be any size, odd ones included. Fill,
stroke and the flags work as for the other shapes; `corner_radius` is not
read. The edge is placed by the distance `k0 (k0 - 1) / k1` (`k0 = |p / r|`,
`k1 = |p / r²|`): exact on a circle and close to the true distance near the
edge, so antialiasing and thin strokes are right, while a thick stroke on a
very flat ellipse is slightly uneven in width.

### ZuneDrawLine(rctx, start, end, style) / ZuneDrawLinePoints(rctx, x0, y0, x1, y1, style)

A line, drawn inclusive like graphics.library's `Draw()`. It reads
`stroke_color` or `stroke`, `stroke_width` (0 is 1), `clip` and the flags.

### ZuneDrawPolyline(rctx, points, count, style)

Connected segments through `count >= 2` points, stroked like a line.

### ZuneFillPolygon(rctx, points, count, style)

A closed polygon, `count >= 3`, filled with the style's brush by the even-odd
rule. Points lie on pixel corners. Without a fill nothing is drawn.

### ZuneDrawPixel(rctx, point, color)

One pixel.

### Example: a tab

A tab has its top corners rounded and its bottom open. Draw a rounded
rectangle `corner_radius` taller than the tab and clip it to the tab:

```c
ZuneDrawRect(rctx, ZUNE_RECT_PTR(x, y, w, h + r),
             ZUNE_STYLE(.fill = ZUNE_BRUSH_SOLID(face),
                        .stroke_color = edge, .stroke_width = 1,
                        .corner_radius = r,
                        .clip = ZUNE_RECT_PTR(x, y, w, h),
                        .flags = ZUNE_SHAPE_ANTIALIAS));
```

The bottom stroke and corners fall outside the clip; the sides run down to
the tab's bottom. An inactive tab draws its bottom line separately.

---

## Brushes

```c
ZUNE_BRUSH_SOLID(0xFF336699)    /* a colour */
ZUNE_BRUSH_PEN(pen)             /* a pen of the context's colour map */
```

Other brushes are filled in as structs:

| Type | Data |
|------|------|
| `ZUNE_BRUSH_TYPE_SOLID` | `solid.color` |
| `ZUNE_BRUSH_TYPE_PEN` | `pen.pen`, `pen.release_pen` |
| `ZUNE_BRUSH_TYPE_LINEAR_GRADIENT` | `linear.start`, `linear.end`, `linear.stops`, `linear.stop_count` |
| `ZUNE_BRUSH_TYPE_RADIAL_GRADIENT` | `radial.center`, `radial.radius`, `radial.stops`, `radial.stop_count` |
| `ZUNE_BRUSH_TYPE_TEXTURE` | `texture.texture`, `texture.source`, `texture.wrap_u`/`wrap_v`, `texture.tint` |
| `ZUNE_BRUSH_TYPE_DATATYPE` | `datatype.texture`, `datatype.source`, `datatype.wrap_u`/`wrap_v` |
| `ZUNE_BRUSH_TYPE_PATTERN` | `pattern.fg_pen`, `pattern.bg_pen`, `pattern.pattern` (two rows of 16 bits), `pattern.colormap` |

Gradient and texture coordinates are relative to the shape's top left corner
(for a polygon, its bounding box). Gradient stops are
`{ position 0.0-1.0, colour }` in ascending order, sampled at pixel centres.

A texture brush repeats its source rectangle (a zero width or height takes
the whole texture) as `wrap_u`/`wrap_v` say: `ZUNE_BRUSH_WRAP_CLAMP`,
`_REPEAT` or `_MIRROR`. With `ZUNE_BRUSH_SCALE` in the brush's `flags` the
source is stretched over the shape instead. A non-zero `tint` multiplies
every channel, alpha included. Texture brushes need an ARGB32 texture.

```c
static const struct ZuneGradientStop stops[] = {
    { 0.0f, ZUNE_COLOR_RGB24(40, 40, 60) }, { 1.0f, ZUNE_COLOR_RGB24(90, 90, 120) } };
struct ZuneBrush grad = { ZUNE_BRUSH_TYPE_LINEAR_GRADIENT };

grad.data.linear.start = ZUNE_POINT_LITERAL(0, 0);
grad.data.linear.end = ZUNE_POINT_LITERAL(0, 40);
grad.data.linear.stops = stops;
grad.data.linear.stop_count = 2;
ZuneDrawRect(rctx, ZUNE_RECT_PTR(10, 10, 200, 40),
             ZUNE_STYLE(.fill = &grad, .corner_radius = 6, .flags = ZUNE_SHAPE_ANTIALIAS));

/* The same gradient on the edge, reversed by swapping start and end */
grad.data.linear.start = ZUNE_POINT_LITERAL(0, 40);
grad.data.linear.end = ZUNE_POINT_LITERAL(0, 0);
ZuneDrawRect(rctx, ZUNE_RECT_PTR(10, 60, 200, 40),
             ZUNE_STYLE(.stroke = &grad, .stroke_width = 2, .corner_radius = 6,
                        .flags = ZUNE_SHAPE_ANTIALIAS));
```

---

## Text

### ZuneSetFont(rctx, font)

Sets the font for the calls below; any `TextFont`, including one from
`OpenDiskFont()`.

### ZuneDrawText(rctx, position, string, count, style) / ZuneDrawTextAt(rctx, x, y, string, count, style)

Draws text. `position` is the top left of the line; the baseline is added.
`ZuneTextStyle` has the glyph `color` and an optional `background` (0 is
none).

### ZuneTextLength(rctx, string, count) / ZuneTextFit(rctx, string, count, max_width)

The width of a string in pixels / how many characters fit in a width.

---

## Textures

### Creating

```c
ZuneCreateTexture(rctx, width, height, depth, format, flags)
ZuneCreateTextureFromData(rctx, data, width, height, depth, format, pitch, flags)
ZuneCreateTextureFromFile(rctx, filename, flags)          /* through datatypes */
ZuneCreateTextureFromDatatype(rctx, dt_object, flags)
ZuneCreateTextureFromDrawingBoard(rctx, flags)            /* the context's target board */
ZuneCreateTextureTagList(tags) / ZuneCreateTextureTags(tag, ...)
```

Formats are `ZUNE_TEXTURE_FORMAT_ARGB32` (bytes A, R, G, B), `_RGB24`,
`_RGB16`, `_ARGB16`, `_L8` and `_A8`; ARGB32 is the one every path takes.
Flags: `ZUNE_TEXTURE_ALPHA` (the alpha channel means something),
`ZUNE_TEXTURE_OPAQUE` (every pixel is opaque, so blending can be skipped).

The tags are `ZUNE_Texture_RenderContext`, `_Width`, `_Height`, `_Depth`,
`_Format`, `_Flags`, `_Data`, `_Pitch`, `_SourceDrawingBoard`,
`_SourceDatatype` and `_SourceFile`.

### Lifetime

`ZuneDestroyTexture(rctx, texture)` drops a reference and frees the texture
with the last one; `ZuneRetainTexture(texture)` adds one.
`ZuneIsTextureValid(texture)` checks a pointer.

### Pixels

```c
ZuneUpdateTextureData(rctx, texture, data, rect)   /* rect inside the texture */
ZuneLockTexturePixels(rctx, texture, &pitch) / ZuneUnlockTexturePixels(rctx, texture)
ZuneGetTexturePixel(rctx, texture, point) / ZuneSetTexturePixel(rctx, texture, point, color)
ZuneGetTextureSize(texture, &w, &h) / ZuneGetTextureFlags(texture)
```

### ZuneDrawTextureStyled(rctx, texture, dest, style)

```c
struct ZuneTextureStyle {
  const struct ZuneRect *source; /* NULL = whole texture */
  ULONG tint;                    /* 0 = untinted */
  ULONG flags;                   /* ZUNE_TEXTURE_TILE, ZUNE_TEXTURE_ANTIALIAS */
  UBYTE corner_radius;           /* 0 = square */
  const struct ZuneRect *clip;   /* NULL = the whole texture */
};
```

- The source rectangle is scaled to `dest`; a `dest` with zero width or
  height takes the source's size. Each pixel takes the texel under its
  centre.
- `tint` multiplies every channel, alpha included: `0xFFB0B0B0` darkens,
  `0x80FFFFFF` makes it half transparent.
- `ZUNE_TEXTURE_TILE` repeats the source over `dest` instead of scaling it.
- `corner_radius` rounds the corners, `ZUNE_TEXTURE_ANTIALIAS` smooths them,
  and `clip` draws only the part inside a rectangle, as for shapes. These
  three need an ARGB32 texture; other formats are drawn square and
  unclipped.

A NULL style draws the whole texture at `dest` unchanged.

```c
/* A cover: scaled to the card, corners rounded, darkened */
ZuneDrawTextureStyled(rctx, cover, &card,
                      ZUNE_TEXSTYLE(.tint = 0xFFB0B0B0, .corner_radius = 8,
                                    .flags = ZUNE_TEXTURE_ANTIALIAS));
```

On OpenGL a rounded, antialiased texture is sampled on the CPU and uploaded
for each call: fine for a few per frame, not for hundreds.

---

## Clipping

There are two ways to clip, and they combine:

- **A style's `clip`** - one rectangle, for one call. Free; use it for parts
  of shapes (tabs, segmented buttons).
- **A clip region** - any `struct Region`, until cleared. For the window
  target it also clips what graphics.library draws in the window.

The window's own layer clip region (the one Zune installs while it draws a
scrolled group) is always honoured as well.

### ZuneSetClipRegion(rctx, region)

Clips drawing to a copy of `region`, in target coordinates. Setting a new
region replaces the old one.

- **CyberGraphics, window**: the region is installed on the window's layer,
  inside the region that was already there, and graphics.library clips
  exactly. Installing a layer region rebuilds the layer's clip rectangles;
  on a smart refresh window it also copies the window's pixels outside the
  region to backing store and back. Prefer a style `clip` where one
  rectangle is enough.
- **CyberGraphics, board**: the board gets a layer of its own while it is
  clipped, so text and textures are clipped exactly too.
- **OpenGL**: the scissor holds the region's bounds. A region of more than
  one rectangle is clipped exactly: shapes through the rasteriser, text,
  textures and clears once per rectangle.

An empty region draws nothing.

### ZuneClearClipRegion(rctx)

Removes the region and puts back whatever the layer had.

### ZuneCombineRegions(rctx, region)

ORs `region` into the context's clip region, or sets it if there is none.

### ZuneCreateCircleRegion(center, radius) / ZuneCreateRoundedRectRegion(rect, corner_radius)

Regions for the shapes, for `ZuneSetClipRegion()`. Free them with
`DisposeRegion()`. Their edges are whole pixels; for smooth edges draw the
shape itself.

---

## Presenting and Synchronising

### ZunePresent(rctx, src_x, src_y, dst_x, dst_y, width, height)

Puts a rectangle of what was drawn into the window, at `dst` in window
coordinates.

- Board target: `src` is in the board.
- Window target: `src` is in the window, as drawn; with OpenGL this copies
  that part of the canvas, with CyberGraphics it does nothing.

Present only the rectangles that changed: the cost follows their area.

### ZuneSync(rctx) / ZuneReload(rctx)

For mixing zunegfx with graphics.library or direct bitmap drawing on a
board. `ZuneSync()` copies what OpenGL drew into the board's bitmap;
`ZuneReload()` copies the bitmap back into the FBO. Both do nothing with
CyberGraphics. A sync reads the GPU's memory and costs milliseconds, so
group bitmap drawing between one sync and one reload:

```c
ZuneDrawRect(rctx, ...);                         /* into the FBO */
ZuneSync(rctx);
RectFill(ZuneGetBoardRastPort(board), ...);      /* the bitmap */
ZuneReload(rctx);
ZuneDrawRect(rctx, ...);                         /* sees both */
```

### ZuneBlit(src_rctx, dst_rctx, src_x, src_y, dst_x, dst_y, width, height)

Copies between the two contexts' current targets: board to board (on the
GPU when both have FBOs), board to window, window to board or window to
window.

### ZuneCapture(rctx, src_rp, src_x, src_y, dst_x, dst_y, width, height)

Copies pixels from any RastPort into the context's target board, e.g. a
window's background to draw translucent shapes over.

---

## Batching

`ZuneBeginBatch(rctx)` lets the backend hold geometry back and submit it
together; `ZuneFlushBatch(rctx)` submits it, `ZuneEndBatch(rctx)` submits it
and ends the batch. With OpenGL solid rectangles and pixels are collected
into one draw. `ZuneIsBatchingEnabled()` says whether a batch is open;
`ZuneGetBatchCount()` is always 0, since the library itself holds nothing.

---

## Direct Pixel Access

### ZuneLockDrawingBoardPixels(rctx, &pitch) / ZuneUnlockDrawingBoardPixels(rctx)

Locks the target board's bitmap and returns its memory: 32 bits a pixel in
the bitmap's own component order, `pitch` bytes a row. Create the board with
`ZUNE_DRAWINGBOARD_LINEARMEM` for this to work everywhere. While locked,
drawing on the board goes into that memory on the CPU (with OpenGL too).

### ZuneGetPixel(rctx, point) / ZuneSetPixel(rctx, point, color)

Read and write one pixel of a locked board as ARGB. Not bounds checked.

---

## Accessors

The objects are opaque; these reach what is useful outside:

```c
ZuneGetBoardRastPort(board), ZuneGetBoardBitMap(board), ZuneGetBoardSize(board, &w, &h)
ZuneGetTargetRastPort(rctx), ZuneGetTargetBoard(rctx), ZuneGetBackendType(rctx)
ZuneGetTextureSize(texture, &w, &h), ZuneGetTextureFlags(texture)
```

---

## Miscellaneous

### ZuneInitPenCache(rctx, pens, count)

Caches the colours of frequently used pens up front, for pen brushes.

### ZuneGetMasterGLContext()

The OpenGL backend's GL context, for creating a context that shares its
textures (`GLA_ShareContext`). NULL without OpenGL.

### Colour macros

```c
ZUNE_COLOR_ARGB32(a, r, g, b)   ZUNE_COLOR_RGB24(r, g, b)   ZUNE_COLOR_TRANSPARENT
ZUNE_GET_ALPHA(c)  ZUNE_GET_RED(c)  ZUNE_GET_GREEN(c)  ZUNE_GET_BLUE(c)
ZUNE_BLACK  ZUNE_WHITE  ZUNE_RED  ZUNE_GREEN  ZUNE_BLUE  ZUNE_YELLOW
ZUNE_MAGENTA  ZUNE_CYAN  ZUNE_GRAY  ZUNE_LIGHTGRAY  ZUNE_DARKGRAY
```

### Geometry macros

```c
ZUNE_RECT_PTR(x, y, w, h)    ZUNE_RECT_LITERAL(x, y, w, h)
ZUNE_POINT_PTR(x, y)         ZUNE_POINT_LITERAL(x, y)
```
