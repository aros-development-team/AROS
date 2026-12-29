/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    ZuneGfx Library - OpenGL Backend Drawing Primitives

    Drawing operations: pixel, line, polyline, rectangle, circle, ellipse, clear.
    Also includes RenderContext and color management.
*/

#include "opengl_intern.h"
#include "../../raster/zune_clip.h"
#include "../../raster/zune_paint.h"

/*****************************************************************************/
/* RenderContext Management                                                   */
/*****************************************************************************/

BOOL OpenGLInitRenderContext(struct RenderContext *rctx)
{
    if (!rctx) {
        return FALSE;
    }

    rctx->backend_context = NULL;

    return TRUE;
}

void OpenGLCleanupRenderContext(struct RenderContext *rctx)
{
    if (!rctx) {
        return;
    }

    /* The batch is shared; what this context left in it goes out now */
    if (rctx->batching_enabled)
        OpenGL_BatchFlush(rctx);
    OpenGL_FreeCanvases(rctx->window);
}

/*****************************************************************************/
/* Color Management                                                          */
/*****************************************************************************/

BOOL OpenGLPrepareColor(struct RenderContext *rctx,
                               struct InternalColor *color)
{
    if (!color) {
        return FALSE;
    }

    color->pen = -1;
    color->pen_allocated = FALSE;

    return TRUE;
}

void OpenGLReleaseColor(struct RenderContext *rctx,
                               struct InternalColor *color)
{
    /* Nothing to release for OpenGL colors */
}

/*****************************************************************************/
/* Drawing Operations                                                        */
/*****************************************************************************/

void OpenGLDrawPixel(struct RenderContext *rctx, WORD x, WORD y,
                            struct InternalColor *color, BOOL antialias)
{
    if (!rctx || !color) {
        return;
    }

    if (!OpenGL_SwitchToTarget(rctx)) {
        cybergfx_backend_ops.DrawPixel(rctx, x, y, color, antialias);
        return;
    }

    /* The scissor holds only the clip's bounds */
    if (!OpenGL_ClipContains(rctx, x, y))
        return;

    /* A quad covers exactly the pixel; a point on its corner may not */
    if (OpenGL_BatchIsActive(rctx) &&
        OpenGL_BatchAddQuad(rctx, x, y, 1, 1, color->r, color->g, color->b, color->a))
        return;

    if (glUseProgram_ptr)
        glUseProgram_ptr(0);
    glDisable(GL_TEXTURE_2D);
    OpenGL_SetColor(color);
    OpenGL_FillQuad(x, y, 1, 1);
}

void OpenGLDrawPolyline(struct RenderContext *rctx, struct ZunePoint *points,
                        UWORD count, UWORD width,
                        struct InternalColor *color, BOOL antialias)
{
    struct ZuneRasterSurface surface;
    struct ZuneRasterClip clip;

    if (!rctx || !color) {
        return;
    }

    if (!OpenGL_SwitchToTarget(rctx)) {
        cybergfx_backend_ops.DrawPolyline(rctx, points, count, width, color, antialias);
        return;
    }

    OpenGL_RasterSurface(rctx, &surface, &clip);
    ZuneRasterDrawStroke(rctx, &surface, &clip, points, count, width, color, antialias);
}

void OpenGLDrawLine(struct RenderContext *rctx, WORD startX, WORD startY,
                           WORD endX, WORD endY, UWORD width,
                           struct InternalColor *color, BOOL antialias)
{
    struct ZunePoint p[2] = { { startX, startY }, { endX, endY } };

    OpenGLDrawPolyline(rctx, p, 2, width, color, antialias);
}

/* The shader's paint uniforms: paint 0 is the fill, 1 the border */
struct SDFPaints
{
    GLfloat geom[2][4];
    GLfloat radial[2];
    GLfloat count[2];
    GLfloat pos[2][ZUNE_SDF_STOPS];
    GLfloat col[2][ZUNE_SDF_STOPS][4];
};

static void sdf_stop(struct SDFPaints *u, int p, int i, float pos, ULONG argb)
{
    u->pos[p][i] = pos;
    u->col[p][i][0] = ((argb >> 16) & 0xFF) / 255.0f;
    u->col[p][i][1] = ((argb >> 8) & 0xFF) / 255.0f;
    u->col[p][i][2] = (argb & 0xFF) / 255.0f;
    u->col[p][i][3] = (argb >> 24) / 255.0f;
}

/* Paint p from brush, for the shape at (x, y); FALSE if the shader has no form for it */
static BOOL sdf_paint(struct RenderContext *rctx, const struct ZuneBrush *brush, WORD x, WORD y,
                      UWORD width, UWORD height, struct SDFPaints *u, int p)
{
    struct ZunePaint z;
    UWORD i;

    if (!ZuneResolvePaint(rctx, brush, x, y, width, height, &z))
        return FALSE;
    switch (z.kind)
    {
    case ZUNE_PAINT_SOLID:
        u->count[p] = 1;
        sdf_stop(u, p, 0, 0.0f, z.argb);
        return TRUE;

    case ZUNE_PAINT_LINEAR:
    case ZUNE_PAINT_RADIAL:
        if (z.stop_count > ZUNE_SDF_STOPS)
            return FALSE;
        u->geom[p][0] = z.x0 - x;
        u->geom[p][1] = z.y0 - y;
        u->geom[p][2] = z.kind == ZUNE_PAINT_RADIAL ? z.inv_r : z.dx;
        u->geom[p][3] = z.dy;
        u->radial[p] = z.kind == ZUNE_PAINT_RADIAL;
        u->count[p] = z.stop_count;
        for (i = 0; i < z.stop_count; i++)
            sdf_stop(u, p, i, z.stops[i].position, z.stops[i].argb);
        return TRUE;

    default:
        return FALSE;
    }
}

/*
 * A rounded rectangle through the SDF shader. Circles use it too: a circle is
 * a square whose corner radius is half its side, so both shapes get the
 * coverage model the CPU rasteriser uses; with ellipse set, the ellipse
 * filling the rectangle. The caller checks for shaders.
 * FALSE, having drawn nothing, for a border the shader cannot paint.
 */
static BOOL OpenGL_DrawSDFRoundedRect(struct RenderContext *rctx, WORD x, WORD y,
                                      UWORD width, UWORD height, float corner_radius,
                                      BOOL ellipse, UBYTE border_width, struct ZuneBrush *fill_brush,
                                      struct InternalColor *border_color)
{
    struct SDFPaints u;
    BOOL has_fill = fill_brush != NULL;
    BOOL has_border = border_width > 0 && border_color;
    GLuint brush_texture = 0;

    memset(&u, 0, sizeof(u));
    if (has_border)
    {
        if (!rctx->stroke_brush)
        {
            u.count[1] = 1;
            sdf_stop(&u, 1, 0, 0.0f, ((ULONG)border_color->a << 24) | ((ULONG)border_color->r << 16) |
                                     ((ULONG)border_color->g << 8) | border_color->b);
        }
        else if (!sdf_paint(rctx, rctx->stroke_brush, x, y, width, height, &u, 1))
            return FALSE;
    }

    /* Textures and patterns are sampled into a texture of the shape's size */
    if (has_fill && !sdf_paint(rctx, fill_brush, x, y, width, height, &u, 0))
    {
        brush_texture = OpenGL_BrushToTexture(rctx, fill_brush, x, y, width, height);
        has_fill = brush_texture != 0;
    }

    glUseProgram_ptr(g_rounded_rect_program);
    if (brush_texture)
    {
        glActiveTexture(GL_TEXTURE0);
        glBindTexture(GL_TEXTURE_2D, brush_texture);
    }
    glUniform2f_ptr(g_uniform_rect_size, (GLfloat)width, (GLfloat)height);
    glUniform1f_ptr(g_uniform_rect_radius, (GLfloat)corner_radius);
    glUniform1f_ptr(g_uniform_ellipse, ellipse ? 1.0f : 0.0f);
    glUniform1f_ptr(g_uniform_border_width, (GLfloat)border_width);
    glUniform1f_ptr(g_uniform_has_fill, has_fill ? 1.0f : 0.0f);
    glUniform1f_ptr(g_uniform_has_border, has_border ? 1.0f : 0.0f);
    glUniform1f_ptr(g_uniform_fill_textured, brush_texture ? 1.0f : 0.0f);
    glUniform1i_ptr(g_uniform_fill_texture, 0);
    glUniform4fv_ptr(g_uniform_paint_geom, 2, &u.geom[0][0]);
    glUniform1fv_ptr(g_uniform_paint_radial, 2, u.radial);
    glUniform1fv_ptr(g_uniform_paint_count, 2, u.count);
    glUniform1fv_ptr(g_uniform_paint_pos, 2 * ZUNE_SDF_STOPS, &u.pos[0][0]);
    glUniform4fv_ptr(g_uniform_paint_col, 2 * ZUNE_SDF_STOPS, &u.col[0][0][0]);

    /* The shader writes premultiplied colour */
    glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);

    /* Draw the quad using VBO if available, otherwise immediate mode */
    if (g_vbo_available && g_quad_vbo != 0 && glBindBuffer_ptr) {
        glPushMatrix();
        glTranslatef((GLfloat)x, (GLfloat)y, 0.0f);
        glScalef((GLfloat)width, (GLfloat)height, 1.0f);

        glBindBuffer_ptr(GL_ARRAY_BUFFER, g_quad_vbo);

        glEnableClientState(GL_VERTEX_ARRAY);
        glEnableClientState(GL_TEXTURE_COORD_ARRAY);

        glVertexPointer(2, GL_FLOAT, 4 * sizeof(GLfloat), (void*)0);
        glTexCoordPointer(2, GL_FLOAT, 4 * sizeof(GLfloat), (void*)(2 * sizeof(GLfloat)));

        glDrawArrays(GL_QUADS, 0, 4);

        glDisableClientState(GL_TEXTURE_COORD_ARRAY);
        glDisableClientState(GL_VERTEX_ARRAY);

        glBindBuffer_ptr(GL_ARRAY_BUFFER, 0);
        glPopMatrix();
    } else {
        glBegin(GL_QUADS);
        glTexCoord2f(0.0f, 0.0f); glVertex2i(x, y);
        glTexCoord2f(1.0f, 0.0f); glVertex2i(x + width, y);
        glTexCoord2f(1.0f, 1.0f); glVertex2i(x + width, y + height);
        glTexCoord2f(0.0f, 1.0f); glVertex2i(x, y + height);
        glEnd();
    }

    /* Cleanup */
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    if (brush_texture)
        glDeleteTextures(1, &brush_texture);

    glUseProgram_ptr(0);
    return TRUE;
}

/* A shape without a shader for it, through the rasteriser */
static void OpenGL_RasterShape(struct RenderContext *rctx, const struct ZuneRasterShape *shape,
                               struct ZuneBrush *fill_brush, struct InternalColor *border_color,
                               BOOL antialias)
{
    struct ZuneRasterSurface surface;
    struct ZuneRasterClip clip;

    OpenGL_RasterSurface(rctx, &surface, &clip);
    ZuneRasterDrawShape(rctx, &surface, &clip, shape, fill_brush, border_color, antialias);
}

static BOOL OpenGL_HasSDF(void)
{
    return g_shaders_available && g_rounded_rect_program && glUseProgram_ptr;
}

void OpenGLDrawRectangle(struct RenderContext *rctx, WORD x, WORD y,
                                UWORD width, UWORD height, UBYTE border_width,
                                UBYTE corner_radius, struct ZuneBrush *fill_brush,
                                struct InternalColor *border_color, BOOL filled,
                                BOOL antialias)
{
    struct ZuneRasterShape shape = { x, y, width, height, (float)corner_radius, border_width };

    if (!rctx || !width || !height) {
        return;
    }

    if (!OpenGL_SwitchToTarget(rctx)) {
        cybergfx_backend_ops.DrawRectangle(rctx, x, y, width, height, border_width, corner_radius,
                                           fill_brush, border_color, filled, antialias);
        return;
    }

    if (!filled)
        fill_brush = NULL;
    if (!border_width)
        border_color = NULL;

    /* The scissor holds only a rectangle: a shaped clip goes to the rasteriser */
    if (OpenGL_ClipIsComplex(rctx))
    {
        OpenGL_RasterShape(rctx, &shape, fill_brush, border_color, antialias);
    }
    /* A square-cornered, borderless, solid fill is a quad, and can join the batch */
    else if (corner_radius == 0 && !border_color && fill_brush &&
        fill_brush->type == ZUNE_BRUSH_TYPE_SOLID)
    {
        ULONG color = fill_brush->data.solid.color;
        UBYTE cr = (color >> 16) & 0xFF;
        UBYTE cg = (color >> 8) & 0xFF;
        UBYTE cb = color & 0xFF;
        UBYTE ca = (color >> 24) & 0xFF;

        /* Piled up shapes came first */
        OpenGL_StageFlush();
        if (OpenGL_BatchIsActive(rctx) &&
            OpenGL_BatchAddQuad(rctx, x, y, width, height, cr, cg, cb, ca))
            return;

        glColor4ub(cr, cg, cb, ca);

        if (g_vbo_available && g_quad_vbo != 0 && glBindBuffer_ptr) {
            glPushMatrix();
            glTranslatef((GLfloat)x, (GLfloat)y, 0.0f);
            glScalef((GLfloat)width, (GLfloat)height, 1.0f);

            glBindBuffer_ptr(GL_ARRAY_BUFFER, g_quad_vbo);
            glEnableClientState(GL_VERTEX_ARRAY);
            glVertexPointer(2, GL_FLOAT, 4 * sizeof(GLfloat), (void*)0);
            glDrawArrays(GL_QUADS, 0, 4);
            glDisableClientState(GL_VERTEX_ARRAY);
            glBindBuffer_ptr(GL_ARRAY_BUFFER, 0);

            glPopMatrix();
        } else {
            OpenGL_FillQuad(x, y, width, height);
        }
    }
    else if (antialias && OpenGL_HasSDF())
    {
        /* Drawn now, so what is batched or piled up goes first */
        if (OpenGL_BatchIsActive(rctx))
            OpenGL_BatchFlush(rctx);
        OpenGL_StageFlush();
        if (corner_radius > width / 2) corner_radius = width / 2;
        if (corner_radius > height / 2) corner_radius = height / 2;
        if (!OpenGL_DrawSDFRoundedRect(rctx, x, y, width, height, corner_radius, FALSE, border_width,
                                       fill_brush, border_color))
            OpenGL_RasterShape(rctx, &shape, fill_brush, border_color, antialias);
    }
    else
    {
        OpenGL_RasterShape(rctx, &shape, fill_brush, border_color, antialias);
    }
}

void OpenGLDrawCircle(struct RenderContext *rctx, WORD center_x, WORD center_y,
                             UWORD radius, UBYTE border_width,
                             struct ZuneBrush *fill_brush,
                             struct InternalColor *border_color, BOOL filled,
                             BOOL antialias)
{
    /* A circle is a square whose corner radius is half its side */
    struct ZuneRasterShape shape = { center_x - radius, center_y - radius, 2 * radius, 2 * radius,
                                     (float)radius, border_width };

    if (!rctx || !radius) {
        return;
    }

    if (!OpenGL_SwitchToTarget(rctx)) {
        cybergfx_backend_ops.DrawCircle(rctx, center_x, center_y, radius, border_width,
                                        fill_brush, border_color, filled, antialias);
        return;
    }

    if (!filled)
        fill_brush = NULL;
    if (!border_width)
        border_color = NULL;

    if (antialias && OpenGL_HasSDF() && !OpenGL_ClipIsComplex(rctx)) {
        if (OpenGL_BatchIsActive(rctx))
            OpenGL_BatchFlush(rctx);
        OpenGL_StageFlush();
        if (OpenGL_DrawSDFRoundedRect(rctx, shape.x, shape.y, shape.width, shape.height,
                                      (float)radius, FALSE, border_width, fill_brush, border_color))
            return;
    }
    OpenGL_RasterShape(rctx, &shape, fill_brush, border_color, antialias);
}

void OpenGLDrawEllipse(struct RenderContext *rctx, WORD x, WORD y, UWORD width, UWORD height,
                       UBYTE border_width, struct ZuneBrush *fill_brush,
                       struct InternalColor *border_color, BOOL filled, BOOL antialias)
{
    struct ZuneRasterShape shape = { x, y, width, height, 0.0f, border_width, TRUE };

    if (!rctx || !width || !height) {
        return;
    }

    if (!OpenGL_SwitchToTarget(rctx)) {
        cybergfx_backend_ops.DrawOval(rctx, x, y, width, height, border_width,
                                         fill_brush, border_color, filled, antialias);
        return;
    }

    if (!filled)
        fill_brush = NULL;
    if (!border_width)
        border_color = NULL;

    if (antialias && OpenGL_HasSDF() && !OpenGL_ClipIsComplex(rctx)) {
        if (OpenGL_BatchIsActive(rctx))
            OpenGL_BatchFlush(rctx);
        OpenGL_StageFlush();
        if (OpenGL_DrawSDFRoundedRect(rctx, x, y, width, height, 0.0f, TRUE, border_width,
                                      fill_brush, border_color))
            return;
    }
    OpenGL_RasterShape(rctx, &shape, fill_brush, border_color, antialias);
}

void OpenGLClearRenderContext(struct RenderContext *rctx,
                                  struct InternalColor *color)
{
    BOOL pass;

    if (!rctx || !color) {
        return;
    }

    if (!OpenGL_SwitchToTarget(rctx)) {
        cybergfx_backend_ops.ClearRenderContext(rctx, color);
        return;
    }

    /* Draw what was batched before this call - glClear honours the scissor
     * box, so discarding instead would lose geometry outside it. */
    if (OpenGL_BatchIsActive(rctx))
        OpenGL_BatchFlush(rctx);

    glClearColor(
        color->r / 255.0f,
        color->g / 255.0f,
        color->b / 255.0f,
        color->a / 255.0f
    );

    for (pass = OpenGL_ClipFirst(rctx); pass; pass = OpenGL_ClipNext())
        glClear(GL_COLOR_BUFFER_BIT);
}
