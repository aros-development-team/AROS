/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    ZuneGfx Library - OpenGL Backend Pixel Utility Functions

    Helper functions for pixel buffer manipulation, texture upload/download,
    and brush-to-texture conversion.
*/

#include "opengl_intern.h"
#include "../../raster/zune_paint.h"

/*****************************************************************************/
/* Pixel Buffer Helper Functions                                             */
/*****************************************************************************/

/*
 * OpenGL_FlipPixelBufferY - Flip a pixel buffer vertically in-place
 *
 * OpenGL and screen coordinates have opposite Y directions:
 * - Screen: Y=0 at top
 * - OpenGL: Y=0 at bottom
 *
 * Parameters:
 *   buffer - RGBA pixel buffer to flip (modified in place)
 *   width  - Width in pixels
 *   height - Height in pixels
 *   temp   - Temporary row buffer (must be at least width*4 bytes)
 */
void OpenGL_FlipPixelBufferY(UBYTE *buffer, UWORD width, UWORD height, UBYTE *temp)
{
    ULONG row_size = (ULONG)width * 4;
    UWORD top, bottom;

    for (top = 0, bottom = height - 1; top < bottom; top++, bottom--) {
        UBYTE *top_row = buffer + top * row_size;
        UBYTE *bottom_row = buffer + bottom * row_size;

        CopyMem(top_row, temp, row_size);
        CopyMem(bottom_row, top_row, row_size);
        CopyMem(temp, bottom_row, row_size);
    }
}

/*
 * OpenGL_FlipPixelBufferYCopy - Copy pixel buffer with vertical flip
 *
 * Copies src to dst while flipping vertically.
 */
void OpenGL_FlipPixelBufferYCopy(const UBYTE *src, UBYTE *dst, UWORD width, UWORD height)
{
    ULONG row_size = (ULONG)width * 4;
    UWORD row;

    for (row = 0; row < height; row++) {
        const UBYTE *src_row = src + row * row_size;
        UBYTE *dst_row = dst + (height - 1 - row) * row_size;
        CopyMem((APTR)src_row, dst_row, row_size);
    }
}

/*
 * OpenGL_ReadPixelsToBuffer - Read pixels from current GL framebuffer
 *
 * Allocates a buffer and reads pixels from the current GL framebuffer.
 * The buffer is Y-flipped to match screen coordinates.
 *
 * Returns allocated buffer (caller must FreeVec), or NULL on failure.
 */
UBYTE *OpenGL_ReadPixelsToBuffer(WORD x, WORD y, UWORD width, UWORD height, BOOL flip_y)
{
    UBYTE *buffer;
    ULONG buffer_size = (ULONG)width * height * 4;
    GLenum gl_error;

    D(bug("[ZuneGfx:OpenGL] ReadPixelsToBuffer: pos=%d,%d size=%dx%d flip=%d\n",
          x, y, width, height, flip_y));

    buffer = AllocVec(buffer_size, MEMF_ANY);
    if (!buffer) {
        D(bug("[ZuneGfx:OpenGL] ReadPixelsToBuffer: FAILED to allocate %lu bytes\n", buffer_size));
        return NULL;
    }

    /* Clear any pending GL errors */
    while (glGetError() != GL_NO_ERROR) {}

    glReadPixels(x, y, width, height, GL_RGBA, GL_UNSIGNED_BYTE, buffer);

    gl_error = glGetError();
    if (gl_error != GL_NO_ERROR) {
        D(bug("[ZuneGfx:OpenGL] ReadPixelsToBuffer: glReadPixels ERROR 0x%04x\n", gl_error));
    }

    /* Sample first few pixels to verify we got data */
    D(bug("[ZuneGfx:OpenGL] ReadPixelsToBuffer: first pixel RGBA = %02x %02x %02x %02x\n",
          buffer[0], buffer[1], buffer[2], buffer[3]));
    if (buffer_size > 16) {
        D(bug("[ZuneGfx:OpenGL] ReadPixelsToBuffer: pixel[4] RGBA = %02x %02x %02x %02x\n",
              buffer[16], buffer[17], buffer[18], buffer[19]));
    }

    if (flip_y) {
        UBYTE *temp = AllocVec(width * 4, MEMF_ANY);
        if (temp) {
            OpenGL_FlipPixelBufferY(buffer, width, height, temp);
            FreeVec(temp);
        }
    }

    D(bug("[ZuneGfx:OpenGL] ReadPixelsToBuffer: success, buffer=%p\n", buffer));
    return buffer;
}

/*
 * OpenGL_ReadRastPortToBuffer - Read pixels from RastPort into buffer
 *
 * Allocates a buffer and reads pixels from a RastPort using CyberGraphics.
 *
 * Returns allocated buffer (caller must FreeVec), or NULL on failure.
 */
UBYTE *OpenGL_ReadRastPortToBuffer(struct RastPort *rp, WORD x, WORD y,
                                          UWORD width, UWORD height, BOOL force_opaque)
{
    UBYTE *buffer;
    ULONG buffer_size = (ULONG)width * height * 4;

    if (!CyberGfxBase || !rp) {
        return NULL;
    }

    buffer = AllocVec(buffer_size, MEMF_ANY);
    if (!buffer) {
        return NULL;
    }

    ReadPixelArray(buffer, 0, 0, width * 4, rp, x, y, width, height, RECTFMT_RGBA);

    if (force_opaque) {
        ULONG i;
        for (i = 3; i < buffer_size; i += 4) {
            buffer[i] = 0xFF;
        }
    }

    return buffer;
}

/*
 * OpenGL_UploadTextureFromBuffer - Create and upload a texture from pixel buffer
 *
 * Returns texture ID, or 0 on failure.
 */
GLuint OpenGL_UploadTextureFromBuffer(const UBYTE *buffer, UWORD width, UWORD height)
{
    GLuint texture;

    glGenTextures(1, &texture);
    if (texture == 0) {
        return 0;
    }

    glBindTexture(GL_TEXTURE_2D, texture);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);

    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, width, height, 0,
                 GL_RGBA, GL_UNSIGNED_BYTE, buffer);

    return texture;
}

/*
 * OpenGL_DrawTexturedQuad - Draw a textured quad
 *
 * Draws a quad with the currently bound texture.
 */
void OpenGL_DrawTexturedQuad(WORD x, WORD y, UWORD width, UWORD height, BOOL flip_texcoord)
{
    GLfloat v0 = flip_texcoord ? 1.0f : 0.0f;
    GLfloat v1 = flip_texcoord ? 0.0f : 1.0f;

    glBegin(GL_QUADS);
    glTexCoord2f(0.0f, v0); glVertex2i(x, y);
    glTexCoord2f(1.0f, v0); glVertex2i(x + width, y);
    glTexCoord2f(1.0f, v1); glVertex2i(x + width, y + height);
    glTexCoord2f(0.0f, v1); glVertex2i(x, y + height);
    glEnd();
}

/*
 * OpenGL_BrushToTexture - Convert a ZuneBrush to an OpenGL texture
 *
 * Samples the brush for the width x height area at (x, y) the way the
 * CyberGraphics backend does, and uploads it as RGBA.
 *
 * Returns texture ID, or 0 on failure. Caller must delete the texture.
 */
GLuint OpenGL_BrushToTexture(struct RenderContext *rctx, struct ZuneBrush *brush,
                                    WORD x, WORD y, UWORD width, UWORD height)
{
    struct ZunePaint paint;
    UBYTE *buffer, *dst;
    ULONG *row;
    GLuint texture;
    UWORD px, py;

    if (!width || !height || !ZuneResolvePaint(rctx, brush, x, y, width, height, &paint))
        return 0;

    /* Each row is sampled into the start of its own RGBA bytes, then
     * converted in place: byte i * 4 is written after word i is read */
    buffer = AllocVec((ULONG)width * 4 * height, MEMF_PUBLIC);
    if (!buffer)
        return 0;

    for (py = 0; py < height; py++) {
        dst = buffer + (ULONG)py * width * 4;
        row = (ULONG *)dst;
        ZunePaint_Row(&paint, x, y + py, width, row);
        for (px = 0; px < width; px++) {
            ULONG c = row[px];

            dst[px * 4 + 0] = (c >> 16) & 0xFF;
            dst[px * 4 + 1] = (c >> 8) & 0xFF;
            dst[px * 4 + 2] = c & 0xFF;
            dst[px * 4 + 3] = c >> 24;
        }
    }

    texture = OpenGL_UploadTextureFromBuffer(buffer, width, height);
    FreeVec(buffer);
    return texture;
}
