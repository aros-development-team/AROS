/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    ZuneGfx Library - OpenGL Backend: shapes through the rasteriser

    What the shaders cannot draw is rasterised on the CPU, as the CyberGraphics
    backend does, into a stage (src/raster/zune_stage.c): opaque rectangles
    become quads in the geometry batch, everything else is uploaded and
    blended in one textured quad.
*/

#include "opengl_intern.h"

void OpenGL_FillQuad(WORD x, WORD y, UWORD w, UWORD h)
{
    glBegin(GL_QUADS);
    glVertex2i(x, y);
    glVertex2i(x + w, y);
    glVertex2i(x + w, y + h);
    glVertex2i(x, y + h);
    glEnd();
}

static void gl_fill_rect(void *ctx, WORD x, WORD y, UWORD w, UWORD h, ULONG argb)
{
    struct RenderContext *rctx = ctx;
    UBYTE r = argb >> 16, g = argb >> 8, b = argb;

    if (OpenGL_BatchIsActive(rctx) && OpenGL_BatchAddQuad(rctx, x, y, w, h, r, g, b, 0xFF))
        return;
    glColor4ub(r, g, b, 0xFF);
    OpenGL_FillQuad(x, y, w, h);
}

static void gl_finish(void *ctx)
{
    struct ZuneStage *st = ctx;
    struct RenderContext *rctx = st->ctx;
    GLuint tex = g_opengl_priv->stage_texture;
    UWORD w, h;

    if (!ZuneStage_Finish(st))
        return;
    w = st->bx1 - st->bx0 + 1;
    h = st->by1 - st->by0 + 1;

    /* Batched quads, this shape's among them, lie under the staged pixels */
    if (OpenGL_BatchIsActive(rctx))
        OpenGL_BatchFlush(rctx);

    if (!tex)
    {
        glGenTextures(1, &tex);
        glBindTexture(GL_TEXTURE_2D, tex);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        g_opengl_priv->stage_texture = tex;
    }
    glBindTexture(GL_TEXTURE_2D, tex);
    glPixelStorei(GL_UNPACK_ROW_LENGTH, st->w);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, ZuneStage_Box(st));
    glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);

    glEnable(GL_TEXTURE_2D);
    glColor4f(1.0f, 1.0f, 1.0f, 1.0f);
    glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);    /* the stage is premultiplied */
    OpenGL_DrawTexturedQuad(st->bx0, st->by0, w, h, FALSE);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    glDisable(GL_TEXTURE_2D);
}

/*
 * A surface on the current target, which the caller has switched to, and
 * its clip: the target, narrowed to the clip region the scissor box uses.
 * sampled says the paint changes per pixel, so its opaque runs are staged.
 */
void OpenGL_RasterSurface(struct RenderContext *rctx, BOOL sampled,
                          struct ZuneRasterSurface *surface, struct ZuneRasterClip *clip)
{
    struct ZuneStage *st = &g_opengl_priv->stage;

    if (glUseProgram_ptr)
        glUseProgram_ptr(0);
    glDisable(GL_TEXTURE_2D);

    st->fill_rect = sampled ? NULL : gl_fill_rect;
    st->ctx = rctx;
    ZuneStage_Surface(st, surface);
    surface->finish = gl_finish;

    clip->x0 = g_opengl_priv->origin_x;
    clip->y0 = g_opengl_priv->origin_y;
    clip->x1 = clip->x0 + g_opengl_priv->current_width - 1;
    clip->y1 = clip->y0 + g_opengl_priv->current_height - 1;
    if (rctx->clip_region)
    {
        const struct Rectangle *b = &rctx->clip_region->bounds;

        if (b->MinX > clip->x0) clip->x0 = b->MinX;
        if (b->MinY > clip->y0) clip->y0 = b->MinY;
        if (b->MaxX < clip->x1) clip->x1 = b->MaxX;
        if (b->MaxY < clip->y1) clip->y1 = b->MaxY;
    }
}

BOOL OpenGL_BrushIsSampled(const struct ZuneBrush *brush)
{
    return brush && brush->type != ZUNE_BRUSH_TYPE_SOLID && brush->type != ZUNE_BRUSH_TYPE_PEN;
}

void OpenGL_CleanupRaster(void)
{
    if (!g_opengl_priv)
        return;
    if (g_opengl_priv->stage_texture)
        glDeleteTextures(1, &g_opengl_priv->stage_texture);
    g_opengl_priv->stage_texture = 0;
    ZuneStage_Free(&g_opengl_priv->stage);
}
