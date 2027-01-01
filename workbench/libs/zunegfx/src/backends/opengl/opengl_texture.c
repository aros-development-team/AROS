/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    ZuneGfx Library - OpenGL Backend Textures

    A texture keeps its pixels in memory, as with CyberGraphics, which reads
    and writes them. GL holds a copy, uploaded when a draw needs it after the
    pixels have changed.
*/

#include "opengl_intern.h"
#include "../cybergfx/cybergfx_backend.h"
#include "../../texture/texture_intern.h"

struct OpenGLTexture
{
    GLuint id;
    BOOL dirty;     /* the pixels changed since the upload */
};

static struct OpenGLTexture *gl_texture(struct ZuneTexture *texture)
{
    return texture->backend_type == BACKEND_OPENGL ? texture->backend_handle : NULL;
}

static void mark_dirty(struct ZuneTexture *texture)
{
    struct OpenGLTexture *gt = gl_texture(texture);

    if (gt)
        gt->dirty = TRUE;
}

/* One texel as logical 0xAARRGGBB, as ZuneGetTexturePixel() reads it */
static ULONG texel(const struct ZuneTexture *texture, const UBYTE *p)
{
    switch (texture->format)
    {
    case ZUNE_TEXTURE_FORMAT_ARGB32:
        return ((ULONG)p[0] << 24) | ((ULONG)p[1] << 16) | ((ULONG)p[2] << 8) | p[3];
    case ZUNE_TEXTURE_FORMAT_RGB24:
        return 0xFF000000 | ((ULONG)p[0] << 16) | ((ULONG)p[1] << 8) | p[2];
    case ZUNE_TEXTURE_FORMAT_ARGB16:
    {
        UWORD v = *(const UWORD *)p;

        return ((ULONG)(v >> 12) * 0x11 << 24) | ((ULONG)((v >> 8) & 15) * 0x11 << 16) |
               ((ULONG)((v >> 4) & 15) * 0x11 << 8) | (v & 15) * 0x11;
    }
    case ZUNE_TEXTURE_FORMAT_RGB16:
    {
        UWORD v = *(const UWORD *)p;

        return 0xFF000000 | ((ULONG)((v >> 11) << 3) << 16) | ((ULONG)(((v >> 5) & 63) << 2) << 8) |
               ((v & 31) << 3);
    }
    case ZUNE_TEXTURE_FORMAT_L8:
    case ZUNE_TEXTURE_FORMAT_A8:    /* grey, as CyberGraphics draws it */
        return 0xFF000000 | (ULONG)p[0] * 0x010101;
    }
    return 0;
}

/* Brings the GL copy up to date; FALSE if GL cannot hold the texture */
static BOOL upload(struct ZuneTexture *texture, struct OpenGLTexture *gt)
{
    ULONG bpp = GetTextureFormatBPP(texture->format) / 8;
    GLint max_size = 0;
    UBYTE *rgba, *d;
    UWORD x, y;

    if (gt->id && !gt->dirty)
        return TRUE;

    glGetIntegerv(GL_MAX_TEXTURE_SIZE, &max_size);
    if (texture->width > max_size || texture->height > max_size)
        return FALSE;
    if (!(rgba = AllocVec((ULONG)texture->width * texture->height * 4, MEMF_ANY)))
        return FALSE;

    for (y = 0, d = rgba; y < texture->height; y++)
    {
        const UBYTE *s = (const UBYTE *)texture->pixel_data + (ULONG)y * texture->pitch;

        for (x = 0; x < texture->width; x++, s += bpp, d += 4)
        {
            ULONG c = texel(texture, s);

            d[0] = c >> 16;
            d[1] = c >> 8;
            d[2] = c;
            d[3] = c >> 24;
        }
    }

    if (!gt->id)
    {
        glGenTextures(1, &gt->id);
        glBindTexture(GL_TEXTURE_2D, gt->id);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    }
    glBindTexture(GL_TEXTURE_2D, gt->id);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, texture->width, texture->height, 0, GL_RGBA,
                 GL_UNSIGNED_BYTE, rgba);
    FreeVec(rgba);
    gt->dirty = FALSE;
    return TRUE;
}

BOOL OpenGLInitTexture(struct ZuneTexture *texture)
{
    struct OpenGLTexture *gt;

    if (!CybergfxInitTexture(texture))
        return FALSE;
    if (!(gt = AllocVec(sizeof(*gt), MEMF_ANY | MEMF_CLEAR)))
        return FALSE;
    gt->dirty = TRUE;
    texture->backend_handle = gt;
    texture->backend_type = BACKEND_OPENGL;
    return TRUE;
}

void OpenGLCleanupTexture(struct ZuneTexture *texture)
{
    struct OpenGLTexture *gt = gl_texture(texture);

    if (gt)
    {
        if (gt->id && g_opengl_priv && g_opengl_priv->gl_context)
        {
            glAMakeCurrent((GLAContext)g_opengl_priv->gl_context);
            glDeleteTextures(1, &gt->id);
        }
        FreeVec(gt);
        texture->backend_handle = NULL;
    }
    CybergfxCleanupTexture(texture);
}

BOOL OpenGLUpdateTexture(struct ZuneTexture *texture, APTR data, UWORD x, UWORD y,
                         UWORD width, UWORD height)
{
    mark_dirty(texture);
    return CybergfxUpdateTexture(texture, data, x, y, width, height);
}

void OpenGLUnlockTexturePixels(struct ZuneTexture *texture)
{
    mark_dirty(texture);
    CybergfxUnlockTexturePixels(texture);
}

void OpenGLSetTexturePixel(struct ZuneTexture *texture, WORD x, WORD y,
                           struct InternalColor *color)
{
    mark_dirty(texture);
    CybergfxSetTexturePixel(texture, x, y, color);
}

ULONG OpenGLGetMaxTextureSize(void)
{
    GLint max_size = 0;

    if (g_opengl_priv && g_opengl_priv->gl_context)
        glGetIntegerv(GL_MAX_TEXTURE_SIZE, &max_size);
    return max_size > 0 ? (ULONG)max_size : CybergfxGetMaxTextureSize();
}

/*
 * The source rectangle scaled onto the destination, nearest texel at each
 * pixel's centre. A texture with alpha is blended, as is a translucent tint;
 * anything else is copied, as CyberGraphics copies it.
 */
void OpenGLDrawTexture(struct RenderContext *rctx, struct ZuneTexture *texture,
                       WORD dest_x, WORD dest_y, UWORD dest_width, UWORD dest_height,
                       WORD src_x, WORD src_y, UWORD src_width, UWORD src_height,
                       struct InternalColor *tint)
{
    struct OpenGLTexture *gt;
    BOOL opaque, pass;
    float u0, v0, u1, v1, du, dv;

    if (!rctx || !texture || !texture->pixel_data || !dest_width || !dest_height ||
        !src_width || !src_height || src_x < 0 || src_y < 0 ||
        src_x + src_width > texture->width || src_y + src_height > texture->height)
        return;

    gt = gl_texture(texture);
    if (!gt || !OpenGL_SwitchToTarget(rctx))
    {
        CybergfxDrawTexture(rctx, texture, dest_x, dest_y, dest_width, dest_height,
                            src_x, src_y, src_width, src_height, tint);
        return;
    }
    if (OpenGL_BatchIsActive(rctx))
        OpenGL_BatchFlush(rctx);
    if (!upload(texture, gt))
    {
        CybergfxDrawTexture(rctx, texture, dest_x, dest_y, dest_width, dest_height,
                            src_x, src_y, src_width, src_height, tint);
        return;
    }

    opaque = !(texture->flags & ZUNE_TEXTURE_ALPHA) || (texture->flags & ZUNE_TEXTURE_OPAQUE);
    if (opaque && !(tint && tint->a != 255))
        glDisable(GL_BLEND);

    if (glUseProgram_ptr)
        glUseProgram_ptr(0);
    glEnable(GL_TEXTURE_2D);
    glBindTexture(GL_TEXTURE_2D, gt->id);
    if (tint)
        glColor4ub(tint->r, tint->g, tint->b, tint->a);
    else
        glColor4f(1.0f, 1.0f, 1.0f, 1.0f);

    /* Samples fall at least 1/(2 dest) texel from a texel edge unless right
     * on it; a quarter of that moves those ties to the texel CyberGraphics
     * takes, (2 dx + 1) * src / (2 dest), whatever the GPU's rounding */
    du = 0.25f / dest_width;
    dv = 0.25f / dest_height;
    u0 = (src_x + du) / texture->width;
    v0 = (src_y + dv) / texture->height;
    u1 = (src_x + src_width + du) / texture->width;
    v1 = (src_y + src_height + dv) / texture->height;
    for (pass = OpenGL_ClipFirst(rctx); pass; pass = OpenGL_ClipNext())
    {
        glBegin(GL_QUADS);
        glTexCoord2f(u0, v0); glVertex2i(dest_x, dest_y);
        glTexCoord2f(u1, v0); glVertex2i(dest_x + dest_width, dest_y);
        glTexCoord2f(u1, v1); glVertex2i(dest_x + dest_width, dest_y + dest_height);
        glTexCoord2f(u0, v1); glVertex2i(dest_x, dest_y + dest_height);
        glEnd();
    }

    glDisable(GL_TEXTURE_2D);
    glEnable(GL_BLEND);
}
