/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    ZuneGfx Library - OpenGL Backend: shapes through the rasteriser

    What the shaders cannot draw is rasterised on the CPU, as the CyberGraphics
    backend does, into a stage (src/raster/zune_stage.c) covering the whole
    target. Shapes pile up there in drawing order and reach the GPU in one
    upload and one blended quad, before anything else draws, the target
    changes or the frame is presented (OpenGL_StageFlush).
*/

#include "opengl_intern.h"
#include "../../raster/zune_clip.h"

void OpenGL_FillQuad(WORD x, WORD y, UWORD w, UWORD h)
{
    glBegin(GL_QUADS);
    glVertex2i(x, y);
    glVertex2i(x + w, y);
    glVertex2i(x + w, y + h);
    glVertex2i(x, y + h);
    glEnd();
}

/*
 * Draws the shapes piled up in the stage into the current target, which is
 * still the one they were drawn for. Their pixels are clipped already.
 */
void OpenGL_StageFlush(void)
{
    struct ZuneStage *st;
    GLboolean scissor;
    GLuint tex;
    UWORD w, h;

    if (!g_opengl_priv || !ZuneStage_Finish(st = &g_opengl_priv->stage))
        return;

    ObtainSemaphore(&g_opengl_priv->lock);
    OpenGL_MakeCurrent();
    w = st->bx1 - st->bx0 + 1;
    h = st->by1 - st->by0 + 1;

    /* A texture of its own: refilling one a pending draw still reads
     * would make the driver finish that draw first */
    glGenTextures(1, &tex);
    glBindTexture(GL_TEXTURE_2D, tex);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glPixelStorei(GL_UNPACK_ROW_LENGTH, st->w);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, ZuneStage_Box(st));
    glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);

    scissor = glIsEnabled(GL_SCISSOR_TEST);
    glDisable(GL_SCISSOR_TEST);
    if (glUseProgram_ptr)
        glUseProgram_ptr(0);
    glEnable(GL_TEXTURE_2D);
    glEnable(GL_BLEND);
    glColor4f(1.0f, 1.0f, 1.0f, 1.0f);
    glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);    /* the stage is premultiplied */
    OpenGL_DrawTexturedQuad(st->bx0, st->by0, w, h, FALSE);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    glDisable(GL_TEXTURE_2D);
    glDeleteTextures(1, &tex);
    if (scissor)
        glEnable(GL_SCISSOR_TEST);

    ZuneStage_Reset(st);
    ReleaseSemaphore(&g_opengl_priv->lock);
}

/*
 * A surface on the current target, which the caller has switched to, and
 * its clip: the target, narrowed to the clip regions.
 */
static struct ZuneClipSurface clip_surface[2];  /* under the GL lock */

void OpenGL_RasterSurface(struct RenderContext *rctx, struct ZuneRasterSurface *surface,
                          struct ZuneRasterClip *clip)
{
    struct ZuneStage *st = &g_opengl_priv->stage;
    WORD x0 = g_opengl_priv->origin_x, y0 = g_opengl_priv->origin_y;
    UWORD w = g_opengl_priv->current_width, h = g_opengl_priv->current_height;
    const struct Region *a, *b;

    /* Batched quads came first: they go under */
    OpenGL_BatchFlush(rctx);

    /* The whole target, opaque runs included, so later shapes stay on top */
    if (!st->fixed || st->x0 != x0 || st->y0 != y0 || st->w != w || st->h != h)
    {
        OpenGL_StageFlush();
        ZuneStage_Extent(st, x0, y0, x0 + w - 1, y0 + h - 1);
    }
    st->fill_rect = NULL;
    st->ctx = rctx;
    ZuneStage_Surface(st, surface);

    clip->x0 = x0;
    clip->y0 = y0;
    clip->x1 = x0 + w - 1;
    clip->y1 = y0 + h - 1;
    OpenGL_ClipRegions(rctx, &a, &b);
    if ((rctx->shape_clip &&
         !ZuneClip_Box(clip, rctx->shape_clip->x, rctx->shape_clip->y,
                       rctx->shape_clip->width, rctx->shape_clip->height)) ||
        !ZuneClip_Surface(&clip_surface[0], surface, clip, a) ||
        !ZuneClip_Surface(&clip_surface[1], surface, clip, b))
        clip->x1 = clip->x0 - 1;    /* nothing to draw */
}

void OpenGL_CleanupRaster(void)
{
    if (!g_opengl_priv)
        return;
    ZuneStage_Free(&g_opengl_priv->stage);
}
