/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    ZuneGfx Library - OpenGL Backend Drawing Primitives

    Drawing operations: pixel, line, rectangle, circle, clear.
    Also includes RenderContext and color management.
*/

#include "opengl_intern.h"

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

    /* A quad covers exactly the pixel; a point on its corner may not */
    if (OpenGL_BatchIsActive(rctx) &&
        OpenGL_BatchAddQuad(rctx, x, y, 1, 1, color->r, color->g, color->b, color->a))
        return;

    if (glUseProgram_ptr)
        glUseProgram_ptr(0);
    glDisable(GL_TEXTURE_2D);
    OpenGL_SetColor(color);
    OpenGL_FillQuad(x, y, 1, 1);

    OpenGL_FlushIfNotBatching(rctx);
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

    OpenGL_RasterSurface(rctx, FALSE, &surface, &clip);
    ZuneRasterDrawStroke(&surface, &clip, points, count, width, color, antialias);

    OpenGL_FlushIfNotBatching(rctx);
}

void OpenGLDrawLine(struct RenderContext *rctx, WORD startX, WORD startY,
                           WORD endX, WORD endY, UWORD width,
                           struct InternalColor *color, BOOL antialias)
{
    struct ZunePoint p[2] = { { startX, startY }, { endX, endY } };

    OpenGLDrawPolyline(rctx, p, 2, width, color, antialias);
}

/*
 * A rounded rectangle through the SDF shader. Circles use it too: a circle is
 * a square whose corner radius is half its side, so both shapes get the
 * coverage model the CPU rasteriser uses. The caller checks for shaders.
 */
static void OpenGL_DrawSDFRoundedRect(struct RenderContext *rctx, WORD x, WORD y,
                                      UWORD width, UWORD height, float corner_radius,
                                      UBYTE border_width, struct ZuneBrush *fill_brush,
                                      struct InternalColor *border_color, BOOL filled)
{
    float border_r = 0, border_g = 0, border_b = 0, border_a = 0;
    BOOL has_fill = (filled && fill_brush);
    BOOL has_border = (border_width > 0 && border_color);
    BOOL use_textured_shader = (has_fill && fill_brush->type != ZUNE_BRUSH_TYPE_SOLID &&
                                g_rounded_rect_textured_program != 0);
    GLuint brush_texture = 0;

    /* Extract border color */
    if (has_border) {
        border_r = border_color->r / 255.0f;
        border_g = border_color->g / 255.0f;
        border_b = border_color->b / 255.0f;
        border_a = border_color->a / 255.0f;
    }

    if (use_textured_shader) {
        /* Non-solid brush: convert to texture and use textured shader */
        brush_texture = OpenGL_BrushToTexture(rctx, fill_brush, x, y, width, height);
        if (brush_texture == 0) {
            has_fill = FALSE;
            use_textured_shader = FALSE;
        }
    }

    if (use_textured_shader) {
        /* Use textured shader for non-solid brushes */
        glUseProgram_ptr(g_rounded_rect_textured_program);

        glEnable(GL_TEXTURE_2D);
        glActiveTexture(GL_TEXTURE0);
        glBindTexture(GL_TEXTURE_2D, brush_texture);

        if (g_uniform_tex_rect_size >= 0 && glUniform2f_ptr)
            glUniform2f_ptr(g_uniform_tex_rect_size, (GLfloat)width, (GLfloat)height);
        if (g_uniform_tex_rect_radius >= 0 && glUniform1f_ptr)
            glUniform1f_ptr(g_uniform_tex_rect_radius, (GLfloat)corner_radius);
        if (g_uniform_tex_fill_texture >= 0 && glUniform1i_ptr)
            glUniform1i_ptr(g_uniform_tex_fill_texture, 0);
        if (g_uniform_tex_border_color >= 0 && glUniform4f_ptr)
            glUniform4f_ptr(g_uniform_tex_border_color, border_r, border_g, border_b, border_a);
        if (g_uniform_tex_border_width >= 0 && glUniform1f_ptr)
            glUniform1f_ptr(g_uniform_tex_border_width, (GLfloat)border_width);
        if (g_uniform_tex_has_fill >= 0 && glUniform1f_ptr)
            glUniform1f_ptr(g_uniform_tex_has_fill, has_fill ? 1.0f : 0.0f);
        if (g_uniform_tex_has_border >= 0 && glUniform1f_ptr)
            glUniform1f_ptr(g_uniform_tex_has_border, has_border ? 1.0f : 0.0f);
    } else {
        /* Use solid color shader */
        ULONG fill_color_val = 0;
        float fill_r = 0, fill_g = 0, fill_b = 0, fill_a = 0;

        if (has_fill && fill_brush->type == ZUNE_BRUSH_TYPE_SOLID) {
            fill_color_val = fill_brush->data.solid.color;
            fill_r = ((fill_color_val >> 16) & 0xFF) / 255.0f;
            fill_g = ((fill_color_val >> 8) & 0xFF) / 255.0f;
            fill_b = (fill_color_val & 0xFF) / 255.0f;
            fill_a = ((fill_color_val >> 24) & 0xFF) / 255.0f;
        } else {
            has_fill = FALSE;
        }

        glUseProgram_ptr(g_rounded_rect_program);

        if (g_uniform_rect_size >= 0 && glUniform2f_ptr)
            glUniform2f_ptr(g_uniform_rect_size, (GLfloat)width, (GLfloat)height);
        if (g_uniform_rect_radius >= 0 && glUniform1f_ptr)
            glUniform1f_ptr(g_uniform_rect_radius, (GLfloat)corner_radius);
        if (g_uniform_fill_color >= 0 && glUniform4f_ptr)
            glUniform4f_ptr(g_uniform_fill_color, fill_r, fill_g, fill_b, fill_a);
        if (g_uniform_border_color >= 0 && glUniform4f_ptr)
            glUniform4f_ptr(g_uniform_border_color, border_r, border_g, border_b, border_a);
        if (g_uniform_border_width >= 0 && glUniform1f_ptr)
            glUniform1f_ptr(g_uniform_border_width, (GLfloat)border_width);
        if (g_uniform_has_fill >= 0 && glUniform1f_ptr)
            glUniform1f_ptr(g_uniform_has_fill, has_fill ? 1.0f : 0.0f);
        if (g_uniform_has_border >= 0 && glUniform1f_ptr)
            glUniform1f_ptr(g_uniform_has_border, has_border ? 1.0f : 0.0f);
    }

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
    if (use_textured_shader) {
        glDisable(GL_TEXTURE_2D);
        if (brush_texture != 0) {
            glDeleteTextures(1, &brush_texture);
        }
    }

    glUseProgram_ptr(0);
}

/* A shape without a shader for it, through the rasteriser */
static void OpenGL_RasterShape(struct RenderContext *rctx, const struct ZuneRasterShape *shape,
                               struct ZuneBrush *fill_brush, struct InternalColor *border_color,
                               BOOL antialias)
{
    struct ZuneRasterSurface surface;
    struct ZuneRasterClip clip;

    OpenGL_RasterSurface(rctx, OpenGL_BrushIsSampled(fill_brush), &surface, &clip);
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

    /* A square, borderless, solid fill is a quad, and can join the batch */
    if (corner_radius == 0 && !border_color && fill_brush &&
        fill_brush->type == ZUNE_BRUSH_TYPE_SOLID)
    {
        ULONG color = fill_brush->data.solid.color;
        UBYTE cr = (color >> 16) & 0xFF;
        UBYTE cg = (color >> 8) & 0xFF;
        UBYTE cb = color & 0xFF;
        UBYTE ca = (color >> 24) & 0xFF;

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
        /* Drawn now, so what is batched goes first */
        if (OpenGL_BatchIsActive(rctx))
            OpenGL_BatchFlush(rctx);
        if (corner_radius > width / 2) corner_radius = width / 2;
        if (corner_radius > height / 2) corner_radius = height / 2;
        OpenGL_DrawSDFRoundedRect(rctx, x, y, width, height, corner_radius, border_width,
                                  fill_brush, border_color, fill_brush != NULL);
    }
    else
    {
        OpenGL_RasterShape(rctx, &shape, fill_brush, border_color, antialias);
    }

    OpenGL_FlushIfNotBatching(rctx);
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

    if (antialias && OpenGL_HasSDF()) {
        if (OpenGL_BatchIsActive(rctx))
            OpenGL_BatchFlush(rctx);
        OpenGL_DrawSDFRoundedRect(rctx, shape.x, shape.y, shape.width, shape.height,
                                  (float)radius, border_width, fill_brush, border_color,
                                  fill_brush != NULL);
    } else {
        OpenGL_RasterShape(rctx, &shape, fill_brush, border_color, antialias);
    }

    OpenGL_FlushIfNotBatching(rctx);
}

void OpenGLClearRenderContext(struct RenderContext *rctx,
                                  struct InternalColor *color)
{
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

    glClear(GL_COLOR_BUFFER_BIT);

    OpenGL_FlushIfNotBatching(rctx);
}
