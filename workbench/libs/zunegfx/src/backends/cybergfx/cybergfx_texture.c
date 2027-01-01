/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    ZuneGfx Library - CyberGraphics Backend Texture Implementation

    Texture upload, scaled and tinted drawing, and tiling through a
    per-texture pre-tiled cache.
*/

#include <cybergraphx/cybergraphics.h>
#include <exec/memory.h>
#include <graphics/gfx.h>
#include <graphics/rastport.h>
#include <hidd/gfx.h>
#include <proto/cybergraphics.h>
#include <proto/exec.h>
#include <proto/graphics.h>
#include <proto/datatypes.h>
#include <proto/oop.h>

#include "../../zunegfx_intern.h"
#include "../backend_interface.h"
#include "cybergfx_backend.h"
#include "cybergfx_pixel_format.h"
#include "cybergfx_simd.h"
#include "../../raster/zune_clip.h"
#include "libraries/zunegfx.h"
#include <string.h>

#define DEBUG 0
#include <aros/debug.h>

/*****************************************************************************/
/* Constants and Limits */
/*****************************************************************************/

#define CYBERGFX_MAX_TEXTURE_SIZE 4096
#define CYBERGFX_MIN_TEXTURE_SIZE 1

/* Smallest pre-tiled cache, per side */
#define TILED_CACHE_MAX_WIDTH 256
#define TILED_CACHE_MAX_HEIGHT 256

/*****************************************************************************/
/* Forward Declarations */
/*****************************************************************************/

static void FreeTiledCache(struct ZuneTexture *texture);

/*****************************************************************************/
/* Texture Helper Functions */
/*****************************************************************************/

static ULONG GetCyberPixelFormat(ULONG zune_format) {
  switch (zune_format) {
  case ZUNE_TEXTURE_FORMAT_ARGB32:
    return PIXFMT_ARGB32;
  case ZUNE_TEXTURE_FORMAT_RGB24:
    return PIXFMT_RGB24;
  case ZUNE_TEXTURE_FORMAT_RGB16:
    return PIXFMT_RGB16;
  case ZUNE_TEXTURE_FORMAT_L8:
  case ZUNE_TEXTURE_FORMAT_A8:
    return PIXFMT_LUT8;
  default:
    return PIXFMT_ARGB32; /* Default fallback */
  }
}

static ULONG GetBytesPerPixel(ULONG format) {
  switch (format) {
  case ZUNE_TEXTURE_FORMAT_ARGB32:
    return 4;
  case ZUNE_TEXTURE_FORMAT_RGB24:
    return 3;
  case ZUNE_TEXTURE_FORMAT_RGB16:
    return 2;
  case ZUNE_TEXTURE_FORMAT_L8:
  case ZUNE_TEXTURE_FORMAT_A8:
    return 1;
  default:
    return 4;
  }
}

static ULONG ConvertPixelWithTint(ULONG pixel, ULONG format,
                                  struct InternalColor *tint) {
  if (!tint)
    return pixel;

  UBYTE r, g, b, a;
  UBYTE tr = tint->r, tg = tint->g, tb = tint->b, ta = tint->a;

  /* Extract components based on format */
  switch (format) {
  case ZUNE_TEXTURE_FORMAT_ARGB32:
    unpack_argb32(pixel, &a, &r, &g, &b);
    break;
  case ZUNE_TEXTURE_FORMAT_RGB24:
    a = 0xFF;
    r = (pixel >> 16) & 0xFF;
    g = (pixel >> 8) & 0xFF;
    b = pixel & 0xFF;
    break;
  case ZUNE_TEXTURE_FORMAT_RGB16:
    a = 0xFF;
    r = ((pixel >> 11) & 0x1F) << 3;
    g = ((pixel >> 5) & 0x3F) << 2;
    b = (pixel & 0x1F) << 3;
    break;
  default:
    return pixel;
  }

  /* Apply tint */
  r = (r * tr) >> 8;
  g = (g * tg) >> 8;
  b = (b * tb) >> 8;
  a = (a * ta) >> 8;

  /* Reconstruct pixel in native format */
  switch (format) {
  case ZUNE_TEXTURE_FORMAT_ARGB32:
    return pack_argb32(a, r, g, b);
  case ZUNE_TEXTURE_FORMAT_RGB24:
    return (r << 16) | (g << 8) | b;
  case ZUNE_TEXTURE_FORMAT_RGB16:
    return ((r >> 3) << 11) | ((g >> 2) << 5) | (b >> 3);
  default:
    return pixel;
  }
}

/*****************************************************************************/
/* Texture Operations Implementation */
/*****************************************************************************/

BOOL CybergfxInitTexture(struct ZuneTexture *texture) {
  ENTER_FUNCTION("CybergfxInitTexture");

  if (!texture) {
    D(bug("CybergfxInitTexture: Invalid texture pointer\n"));
    return FALSE;
  }

  /* Validate texture dimensions */
  if (texture->width == 0 || texture->height == 0 ||
      texture->width > CYBERGFX_MAX_TEXTURE_SIZE ||
      texture->height > CYBERGFX_MAX_TEXTURE_SIZE) {
    D(bug("CybergfxInitTexture: Invalid texture dimensions %dx%d\n",
          texture->width, texture->height));
    return FALSE;
  }

  /* Ensure pixel data is allocated */
  if (!texture->pixel_data) {
    ULONG bytes_per_pixel = GetBytesPerPixel(texture->format);
    texture->pitch = texture->width * bytes_per_pixel;
    texture->data_size = texture->pitch * texture->height;

    /* Must match FreeTextureData(), which uses FreeVec() */
    texture->pixel_data =
        AllocVec(texture->data_size, MEMF_PUBLIC | MEMF_CLEAR);
    if (!texture->pixel_data) {
      D(bug("CybergfxInitTexture: Failed to allocate pixel data\n"));
      return FALSE;
    }
  }

  /* Initialize backend-specific data if needed */
  texture->backend_handle = NULL;
  texture->hardware_texture = FALSE;
  texture->backend_type = BACKEND_CYBERGFX;

  D(bug("CybergfxInitTexture: Initialized %dx%d texture (format=%d)\n",
        texture->width, texture->height, texture->format));

  EXIT_FUNCTION("CybergfxInitTexture");
  return TRUE;
}

void CybergfxCleanupTexture(struct ZuneTexture *texture) {
  ENTER_FUNCTION("CybergfxCleanupTexture");

  if (!texture) {
    D(bug("CybergfxCleanupTexture: Invalid texture pointer\n"));
    return;
  }

  /* Free pre-tiled cache if present */
  FreeTiledCache(texture);

  /* Free backend-specific resources */
  if (texture->backend_handle) {
    texture->backend_handle = NULL;
  }

  /* Note: pixel_data cleanup is handled by the core library */

  D(bug("CybergfxCleanupTexture: Cleaned up texture\n"));

  EXIT_FUNCTION("CybergfxCleanupTexture");
}

BOOL CybergfxUpdateTexture(struct ZuneTexture *texture, APTR data, UWORD x,
                           UWORD y, UWORD width, UWORD height) {
  ENTER_FUNCTION("CybergfxUpdateTexture");

  if (!texture || !data || !texture->pixel_data) {
    D(bug("CybergfxUpdateTexture: Invalid parameters\n"));
    return FALSE;
  }

  /* Bounds checking */
  if (x + width > texture->width || y + height > texture->height) {
    D(bug("CybergfxUpdateTexture: Update region out of bounds\n"));
    return FALSE;
  }

  if (texture->pixels_locked)
    return FALSE;
  FreeTiledCache(texture); /* pre-tiled from the old pixels */

  ULONG bytes_per_pixel = GetBytesPerPixel(texture->format);
  UBYTE *src = (UBYTE *)data;
  UBYTE *dst = (UBYTE *)texture->pixel_data + (y * texture->pitch) +
               (x * bytes_per_pixel);

  /* Copy data row by row */
  for (UWORD row = 0; row < height; row++) {
    CopyMem(src, dst, width * bytes_per_pixel);
    src += width * bytes_per_pixel;
    dst += texture->pitch;
  }

  D(bug("CybergfxUpdateTexture: Updated region (%d,%d) %dx%d\n", x, y, width,
        height));

  EXIT_FUNCTION("CybergfxUpdateTexture");
  return TRUE;
}

/**
 * CybergfxDrawTextureToRastPortFast
 *
 * Fast path for drawing ARGB32 textures without scaling or tinting.
 * Uses WritePixelArray/WritePixelArrayAlpha for bulk operations.
 *
 * Returns TRUE if fast path was used, FALSE if fallback needed.
 */
static BOOL CybergfxDrawTextureToRastPortFast(struct RenderContext *rctx,
                                              struct ZuneTexture *texture,
                                              WORD dest_x, WORD dest_y,
                                              UWORD width, UWORD height,
                                              WORD src_x, WORD src_y,
                                              BOOL needs_alpha_blend) {
  struct RastPort *rastport = rctx->target_rastport;

  if (!rastport || !rastport->BitMap)
    return FALSE;

  /* Only handle ARGB32 format in fast path */
  if (texture->format != ZUNE_TEXTURE_FORMAT_ARGB32)
    return FALSE;

  /* Calculate source pointer offset */
  UBYTE *src_pixels = (UBYTE *)texture->pixel_data +
                      (src_y * texture->pitch) + (src_x * 4);

  D(bug("CybergfxDrawTextureToRastPortFast: Using bulk %s for %dx%d texture\n",
        needs_alpha_blend ? "WritePixelArrayAlpha" : "WritePixelArray", width, height));

  if (needs_alpha_blend) {
    /* Blends onto what is there */
    WritePixelArrayAlpha(src_pixels, 0, 0, texture->pitch,
                         rastport, dest_x, dest_y, width, height,
                         0xffffffff);
  } else {
    /* Opaque: a plain copy */
    WritePixelArray(src_pixels, 0, 0, texture->pitch,
                    rastport, dest_x, dest_y, width, height,
                    RECTFMT_ARGB);
  }

  return TRUE;
}

void CybergfxDrawTextureToRastPort(struct RenderContext *rctx,
                                   struct ZuneTexture *texture, WORD dest_x,
                                   WORD dest_y, UWORD dest_width,
                                   UWORD dest_height, WORD src_x, WORD src_y,
                                   UWORD src_width, UWORD src_height,
                                   struct InternalColor *tint, ULONG scale_x,
                                   ULONG scale_y) {

  /* A board's goes through its clip layer while clipped */
  struct RastPort *rastport =
      rctx->target_board ? CybergfxBoardRP(rctx) : rctx->target_rastport;

  ULONG bytes_per_pixel = GetBytesPerPixel(texture->format);
  UBYTE *src_pixels = (UBYTE *)texture->pixel_data;

  D(bug("CybergfxDrawTextureToRastPort: texture->pitch=%d, bytes_per_pixel=%d, "
        "texture dimensions=%dx%d\n",
        texture->pitch, bytes_per_pixel, texture->width, texture->height));
  D(bug("CybergfxDrawTextureToRastPort: scale_x=0x%08X, scale_y=0x%08X\n",
        scale_x, scale_y));

  /* Unscaled, untinted ARGB32 straight to a RastPort: one WritePixelArray(Alpha) */
  BOOL unity_scale = (scale_x == 0x10000 && scale_y == 0x10000 &&
                      dest_width == src_width && dest_height == src_height);

  /* Blend unless OPAQUE, or no ALPHA */
  BOOL needs_alpha_blend = (texture->flags & ZUNE_TEXTURE_ALPHA) != 0 &&
                           (texture->flags & ZUNE_TEXTURE_OPAQUE) == 0;

  if (unity_scale && !tint && rctx->target_rastport && !rctx->target_board) {
    /* Check if we can use the fast path */
    if (CybergfxDrawTextureToRastPortFast(rctx, texture, dest_x, dest_y,
                                          dest_width, dest_height,
                                          src_x, src_y, needs_alpha_blend)) {
      /* Fast path succeeded, we're done */
      return;
    }
    /* Fast path failed, fall through to slow path */
    D(bug("CybergfxDrawTextureToRastPort: Fast path unavailable, using slow path\n"));
  }

  /*
   * Scaled, tinted or not ARGB32: rows of ARGB32 built here, written a band
   * at a time, so the layer clips and the display is updated as for the
   * fast path.
   */
  {
    const UWORD band = 16;
    UWORD rows = dest_height < band ? dest_height : band;
    ULONG *buf = AllocVec((ULONG)dest_width * rows * 4, MEMF_ANY);
    UWORD y0;

    if (!buf)
      return;

    for (y0 = 0; y0 < dest_height; y0 += rows) {
      UWORD h = (dest_height - y0 < rows) ? dest_height - y0 : rows;
      BOOL translucent = FALSE;
      ULONG *out = buf;

      for (UWORD dy = y0; dy < y0 + h; dy++) {
        UWORD sy = src_y + ((2 * dy + 1) * (ULONG)src_height) / (2 * dest_height);   /* pixel centre */
        if (sy >= texture->height)
          sy = texture->height - 1;

        for (UWORD dx = 0; dx < dest_width; dx++) {
          UWORD sx = src_x + ((2 * dx + 1) * (ULONG)src_width) / (2 * dest_width);
          UBYTE *pixel_ptr;
          ULONG pixel = 0;
          UBYTE a, r, g, b;

          if (sx >= texture->width)
            sx = texture->width - 1;
          pixel_ptr = src_pixels + (sy * texture->pitch) + (sx * bytes_per_pixel);

          switch (bytes_per_pixel) {
          case 4:
            pixel = *(ULONG *)pixel_ptr;
            break;
          case 3:
            pixel = (pixel_ptr[0] << 16) | (pixel_ptr[1] << 8) | pixel_ptr[2];
            break;
          case 2:
            pixel = *(UWORD *)pixel_ptr;
            break;
          case 1:
            pixel = *pixel_ptr;
            break;
          }

          if (tint)
            pixel = ConvertPixelWithTint(pixel, texture->format, tint);

          switch (texture->format) {
          case ZUNE_TEXTURE_FORMAT_RGB24:
            a = 0xFF;
            r = (pixel >> 16) & 0xFF;
            g = (pixel >> 8) & 0xFF;
            b = pixel & 0xFF;
            break;
          case ZUNE_TEXTURE_FORMAT_RGB16:
            a = 0xFF;
            r = ((pixel >> 11) & 0x1F) << 3;
            g = ((pixel >> 5) & 0x3F) << 2;
            b = (pixel & 0x1F) << 3;
            break;
          default:
            unpack_argb32(pixel, &a, &r, &g, &b);
            break;
          }

          if (a < 255)
            translucent = TRUE;
          *out++ = pack_argb32(a, r, g, b);
        }
      }

      if (translucent)
        WritePixelArrayAlpha(buf, 0, 0, dest_width * 4, rastport,
                             dest_x, dest_y + y0, dest_width, h, 0xffffffff);
      else
        WritePixelArray(buf, 0, 0, dest_width * 4, rastport,
                        dest_x, dest_y + y0, dest_width, h, RECTFMT_ARGB);
    }
    FreeVec(buf);
  }
}

void CybergfxDrawTextureToDrawingBoard(
    struct RenderContext *rctx, struct ZuneTexture *texture, WORD dest_x,
    WORD dest_y, UWORD dest_width, UWORD dest_height, WORD src_x, WORD src_y,
    UWORD src_width, UWORD src_height, struct InternalColor *tint,
    ULONG scale_x, ULONG scale_y) {
  ULONG bytes_per_pixel = GetBytesPerPixel(texture->format);
  UBYTE *src_pixels = (UBYTE *)texture->pixel_data;
  /* Rendering to DrawingBoard */
  struct DrawingBoard *board = rctx->target_board;
  D(bug("CybergfxDrawTexture: Using DrawingBoard, pixels_locked = %s\n",
        board->pixels_locked ? "TRUE" : "FALSE"));

  if (board->pixels_locked) {
    /* Use direct pixel manipulation for locked DrawingBoard */
    D(bug("CybergfxDrawTexture: Locked board detected, pixel_format = %u\n",
          board->pixel_format));

    if (board->pixel_layout.valid) {
      ULONG *dest_pixels = (ULONG *)board->pixels;
      ULONG pitch_pixels = board->pitch / 4;

      BOOL unity_scale = (scale_x == 0x10000 && scale_y == 0x10000 &&
                          dest_width == src_width && dest_height == src_height);

      /* Fast path: unscaled 32-bit texture, whole rows */
      if (unity_scale && bytes_per_pixel == 4 &&
          !ZuneClip_IsComplex(rctx->clip_region)) {
        /* Clip against the board; the fast path writes whole rows, so it
         * cannot rely on the per-pixel bounds check further down. */
        LONG cx = dest_x, cy = dest_y;
        LONG cw = (LONG)dest_width, ch = (LONG)dest_height;
        LONG sx = src_x, sy = src_y;

        if (cx < 0) { cw += cx; sx -= cx; cx = 0; }
        if (cy < 0) { ch += cy; sy -= cy; cy = 0; }
        if (cx + cw > board->width)  cw = board->width - cx;
        if (cy + ch > board->height) ch = board->height - cy;
        if (rctx->clip_region) {
          const struct Rectangle *b = &rctx->clip_region->bounds;

          if (!rctx->clip_region->RegionRectangle) cw = 0;
          if (cx < b->MinX) { cw -= b->MinX - cx; sx += b->MinX - cx; cx = b->MinX; }
          if (cy < b->MinY) { ch -= b->MinY - cy; sy += b->MinY - cy; cy = b->MinY; }
          if (cx + cw > b->MaxX + 1) cw = b->MaxX + 1 - cx;
          if (cy + ch > b->MaxY + 1) ch = b->MaxY + 1 - cy;
        }

        if (cw > 0 && ch > 0) {
          for (LONG dy = 0; dy < ch; dy++) {
            const UBYTE *src_row =
                src_pixels + ((sy + dy) * texture->pitch) + sx * 4;
            ULONG *dst_row = dest_pixels + ((cy + dy) * pitch_pixels) + cx;

            cybergfx_blit_argb32_unity(src_row, dst_row, cw, tint, &board->pixel_layout);
          }
        }
        return;
      }

      /* Render pixel by pixel using direct memory access */
      for (UWORD dy = 0; dy < dest_height; dy++) {
        UWORD sy = src_y + ((2 * dy + 1) * (ULONG)src_height) / (2 * dest_height);   /* pixel centre */
        if (sy >= texture->height)
          sy = texture->height - 1;

        for (UWORD dx = 0; dx < dest_width; dx++) {
          UWORD sx = src_x + ((2 * dx + 1) * (ULONG)src_width) / (2 * dest_width);
          if (sx >= texture->width)
            sx = texture->width - 1;

          WORD px = dest_x + dx;
          WORD py = dest_y + dy;

          /* Bounds check for destination */
          if (px >= 0 && py >= 0 && px < board->width && py < board->height &&
              ZuneClip_Contains(rctx->clip_region, px, py)) {
            /* Get source pixel */
            UBYTE *pixel_ptr =
                src_pixels + (sy * texture->pitch) + (sx * bytes_per_pixel);
            ULONG pixel = 0;

            switch (bytes_per_pixel) {
            case 4:
              pixel = *(ULONG *)pixel_ptr;
              break;
            case 3:
              pixel = 0xFF000000 | (pixel_ptr[0] << 16) | (pixel_ptr[1] << 8) |
                      pixel_ptr[2];
              break;
            case 2: {
              UWORD rgb16 = *(UWORD *)pixel_ptr;
              UBYTE r = ((rgb16 >> 11) & 0x1F) << 3;
              UBYTE g = ((rgb16 >> 5) & 0x3F) << 2;
              UBYTE b = (rgb16 & 0x1F) << 3;
              pixel = 0xFF000000 | (r << 16) | (g << 8) | b;
            } break;
            case 1:
              pixel = 0xFF000000 | (*pixel_ptr << 16) | (*pixel_ptr << 8) |
                      *pixel_ptr;
              break;
            }

            /* Apply tinting if specified */
            if (tint) {
              pixel = ConvertPixelWithTint(pixel, texture->format, tint);
            }

            /* Alpha blend the native-ARGB32 source straight onto the
             * destination in its own component order. */
            ULONG dest_pixel = dest_pixels[py * pitch_pixels + px];
            ULONG blended = blend_pixel_over(&board->pixel_layout,
                                             dest_pixel, pixel);

            /* Skip if pixel unchanged (fully transparent source) */
            if (blended == dest_pixel)
              continue;

            CybergfxWritePixelClamped(dest_pixels, pitch_pixels, board->width,
                                      board->height, px, py, blended);
          }
        }
      }
    } else {
      D(bug("CybergfxDrawTexture: Unsupported pixel format for locked "
            "DrawingBoard: %u\n",
            board->pixel_format));
    }
  } else {
    /* Unlocked pixels, draw to rastport */
    D(bug("CybergfxDrawTexture: Using unlocked DrawingBoard path\n"));
    struct RastPort *rastport = board->rastport;
    if (!rastport) {
      D(bug("CybergfxDrawTexture: No rastport in DrawingBoard\n"));
      return;
    }

    CybergfxDrawTextureToRastPort(rctx, texture, dest_x, dest_y, dest_width,
                                  dest_height, src_x, src_y, src_width,
                                  src_height, tint, scale_x, scale_y);
  }
}

void CybergfxDrawTexture(struct RenderContext *rctx, struct ZuneTexture *texture,
                         WORD dest_x, WORD dest_y, UWORD dest_width,
                         UWORD dest_height, WORD src_x, WORD src_y,
                         UWORD src_width, UWORD src_height,
                         struct InternalColor *tint) {
  ENTER_FUNCTION("CybergfxDrawTexture");

  if (!rctx || !texture || !texture->pixel_data) {
    D(bug("CybergfxDrawTexture: Invalid parameters\n"));
    return;
  }

  /* Bounds checking */
  if (src_x + src_width > texture->width ||
      src_y + src_height > texture->height) {
    D(bug("CybergfxDrawTexture: Source region out of bounds\n"));
    return;
  }

  if (dest_width == 0 || dest_height == 0 || src_width == 0 ||
      src_height == 0) {
    D(bug("CybergfxDrawTexture: Invalid dimensions\n"));
    return;
  }

  /* Simple nearest-neighbor scaling with optional tinting */

  /* Calculate scaling factors (fixed-point 16.16) */
  ULONG scale_x = (src_width << 16) / dest_width;
  ULONG scale_y = (src_height << 16) / dest_height;

  D(bug("CybergfxDrawTexture: src=(%d,%d %dx%d) dest=(%d,%d %dx%d) "
        "scale=(0x%08X,0x%08X)\n",
        src_x, src_y, src_width, src_height, dest_x, dest_y, dest_width,
        dest_height, scale_x, scale_y));

  if (rctx->target_board) {
    CybergfxDrawTextureToDrawingBoard(rctx, texture, dest_x, dest_y, dest_width,
                                      dest_height, src_x, src_y, src_width,
                                      src_height, tint, scale_x, scale_y);
  } else if (rctx->target_rastport) {
    /* Rendering directly to RastPort */
    D(bug("CybergfxDrawTexture: Using direct RastPort path\n"));
    struct RastPort *rastport = rctx->target_rastport;
    CybergfxDrawTextureToRastPort(rctx, texture, dest_x, dest_y, dest_width,
                                  dest_height, src_x, src_y, src_width,
                                  src_height, tint, scale_x, scale_y);
  } else {
    D(bug("CybergfxDrawTexture: No valid target found!\n"));
    return;
  }

  D(bug("CybergfxDrawTexture: Drew texture region (%d,%d %dx%d) to (%d,%d "
        "%dx%d)\n",
        src_x, src_y, src_width, src_height, dest_x, dest_y, dest_width,
        dest_height));

  EXIT_FUNCTION("CybergfxDrawTexture");
}

APTR CybergfxLockTexturePixels(struct ZuneTexture *texture, ULONG *pitch) {
  ENTER_FUNCTION("CybergfxLockTexturePixels");

  if (!texture || !texture->pixel_data) {
    D(bug("CybergfxLockTexturePixels: Invalid texture\n"));
    return NULL;
  }

  if (texture->pixels_locked) {
    D(bug("CybergfxLockTexturePixels: Texture already locked\n"));
    return NULL;
  }

  texture->pixels_locked = TRUE;
  if (pitch) {
    *pitch = texture->pitch;
  }

  D(bug("CybergfxLockTexturePixels: Locked texture pixels\n"));

  EXIT_FUNCTION("CybergfxLockTexturePixels");
  return texture->pixel_data;
}

void CybergfxUnlockTexturePixels(struct ZuneTexture *texture) {
  ENTER_FUNCTION("CybergfxUnlockTexturePixels");

  if (!texture) {
    D(bug("CybergfxUnlockTexturePixels: Invalid texture\n"));
    return;
  }

  if (!texture->pixels_locked) {
    D(bug("CybergfxUnlockTexturePixels: Texture not locked\n"));
    return;
  }

  FreeTiledCache(texture); /* the pixels may have changed */
  texture->pixels_locked = FALSE;

  D(bug("CybergfxUnlockTexturePixels: Unlocked texture pixels\n"));

  EXIT_FUNCTION("CybergfxUnlockTexturePixels");
}

ULONG CybergfxGetTexturePixel(struct ZuneTexture *texture, WORD x, WORD y) {
  ENTER_FUNCTION("CybergfxGetTexturePixel");

  if (!texture || !texture->pixel_data) {
    D(bug("CybergfxGetTexturePixel: Invalid texture\n"));
    return 0;
  }

  if (x < 0 || y < 0 || x >= texture->width || y >= texture->height) {
    D(bug("CybergfxGetTexturePixel: Coordinates out of bounds\n"));
    return 0;
  }

  ULONG bytes_per_pixel = GetBytesPerPixel(texture->format);
  UBYTE *pixel_ptr = (UBYTE *)texture->pixel_data + (y * texture->pitch) +
                     (x * bytes_per_pixel);
  ULONG pixel = 0;

  switch (bytes_per_pixel) {
  case 4:
    /* ARGB32 texels are bytes A,R,G,B */
    pixel = ((ULONG)pixel_ptr[0] << 24) | ((ULONG)pixel_ptr[1] << 16) |
            ((ULONG)pixel_ptr[2] << 8) | pixel_ptr[3];
    break;
  case 3:
    pixel = (pixel_ptr[0] << 16) | (pixel_ptr[1] << 8) | pixel_ptr[2];
    break;
  case 2:
    pixel = *(UWORD *)pixel_ptr;
    break;
  case 1:
    pixel = *pixel_ptr;
    break;
  }

  D(bug("CybergfxGetTexturePixel: Got pixel 0x%08x at (%d,%d)\n", pixel, x, y));

  EXIT_FUNCTION("CybergfxGetTexturePixel");
  return pixel;
}

void CybergfxSetTexturePixel(struct ZuneTexture *texture, WORD x, WORD y,
                             struct InternalColor *color) {
  ENTER_FUNCTION("CybergfxSetTexturePixel");

  if (!texture || !texture->pixel_data || !color) {
    D(bug("CybergfxSetTexturePixel: Invalid parameters\n"));
    return;
  }

  if (x < 0 || y < 0 || x >= texture->width || y >= texture->height) {
    D(bug("CybergfxSetTexturePixel: Coordinates out of bounds\n"));
    return;
  }

  FreeTiledCache(texture);

  ULONG bytes_per_pixel = GetBytesPerPixel(texture->format);
  UBYTE *pixel_ptr = (UBYTE *)texture->pixel_data + (y * texture->pitch) +
                     (x * bytes_per_pixel);
  ULONG pixel;

  /* Convert color to texture format */
  switch (texture->format) {
  case ZUNE_TEXTURE_FORMAT_ARGB32:
    pixel = pack_argb32(color->a, color->r, color->g, color->b);
    *(ULONG *)pixel_ptr = pixel;
    break;
  case ZUNE_TEXTURE_FORMAT_RGB24:
    pixel_ptr[0] = color->r;
    pixel_ptr[1] = color->g;
    pixel_ptr[2] = color->b;
    break;
  case ZUNE_TEXTURE_FORMAT_RGB16:
    pixel = ((color->r >> 3) << 11) | ((color->g >> 2) << 5) | (color->b >> 3);
    *(UWORD *)pixel_ptr = pixel;
    break;
  case ZUNE_TEXTURE_FORMAT_L8:
  case ZUNE_TEXTURE_FORMAT_A8:
    /* For palette mode, use the red component as index */
    *pixel_ptr = color->r;
    break;
  default:
    D(bug("CybergfxSetTexturePixel: Unsupported texture format\n"));
    break;
  }

  D(bug("CybergfxSetTexturePixel: Set pixel at (%d,%d) to ARGB(%d,%d,%d,%d)\n",
        x, y, color->a, color->r, color->g, color->b));

  EXIT_FUNCTION("CybergfxSetTexturePixel");
}

ULONG CybergfxGetMaxTextureSize(void) {
  ENTER_FUNCTION("CybergfxGetMaxTextureSize");
  EXIT_FUNCTION("CybergfxGetMaxTextureSize");
  return CYBERGFX_MAX_TEXTURE_SIZE;
}

BOOL CybergfxSupportsTextureFormat(ULONG format) {
  ENTER_FUNCTION("CybergfxSupportsTextureFormat");

  BOOL supported = FALSE;

  switch (format) {
  case ZUNE_TEXTURE_FORMAT_ARGB32:
  case ZUNE_TEXTURE_FORMAT_RGB24:
  case ZUNE_TEXTURE_FORMAT_RGB16:
  case ZUNE_TEXTURE_FORMAT_L8:
  case ZUNE_TEXTURE_FORMAT_A8:
    supported = TRUE;
    break;
  default:
    supported = FALSE;
    break;
  }

  D(bug("CybergfxSupportsTextureFormat: Format %d is %ssupported\n", format,
        supported ? "" : "not "));

  EXIT_FUNCTION("CybergfxSupportsTextureFormat");
  return supported;
}

/*****************************************************************************/
/* Pre-tiled Cache Management */
/*****************************************************************************/

/**
 * CalculateTiledCacheSize
 *
 * Per side, the smallest multiple of the texture that is at least
 * TILED_CACHE_MAX_*, or the texture itself if it is larger.
 */
static void CalculateTiledCacheSize(UWORD tex_width, UWORD tex_height,
                                    UWORD *cache_width, UWORD *cache_height) {
  /* For textures larger than cache max, just use the texture size */
  if (tex_width >= TILED_CACHE_MAX_WIDTH) {
    *cache_width = tex_width;
  } else {
    /* Round up to nearest multiple of texture width that's >= max */
    *cache_width = TILED_CACHE_MAX_WIDTH - (TILED_CACHE_MAX_WIDTH % tex_width);
    if (*cache_width < TILED_CACHE_MAX_WIDTH)
      *cache_width += tex_width;
  }

  if (tex_height >= TILED_CACHE_MAX_HEIGHT) {
    *cache_height = tex_height;
  } else {
    /* Round up to nearest multiple of texture height that's >= max */
    *cache_height = TILED_CACHE_MAX_HEIGHT - (TILED_CACHE_MAX_HEIGHT % tex_height);
    if (*cache_height < TILED_CACHE_MAX_HEIGHT)
      *cache_height += tex_height;
  }
}

/**
 * CreateTiledCache
 *
 * Pre-tiles the texture by doubling, into an ARGB32 buffer and, given a
 * RastPort, a bitmap friend of it for BltBitMap.
 */
static BOOL CreateTiledCache(struct ZuneTexture *texture, struct RastPort *friend_rp) {
  UWORD tex_width = texture->width;
  UWORD tex_height = texture->height;
  UWORD cache_width, cache_height;
  ULONG *cache_pixels;
  ULONG *src_pixels;
  ULONG src_pitch_pixels;
  ULONG cache_pitch_pixels;
  struct BitMap *cache_bitmap = NULL;

  /* Don't create cache if texture format is not ARGB32 */
  if (texture->format != ZUNE_TEXTURE_FORMAT_ARGB32)
    return FALSE;

  /* Don't create cache if texture is already large enough */
  if (tex_width >= TILED_CACHE_MAX_WIDTH && tex_height >= TILED_CACHE_MAX_HEIGHT)
    return FALSE;

  /* Calculate optimal cache size */
  CalculateTiledCacheSize(tex_width, tex_height, &cache_width, &cache_height);

  /* Allocate ARGB32 pixel buffer for software path and initial tiling */
  cache_pixels = AllocVec(cache_width * cache_height * sizeof(ULONG),
                          MEMF_PUBLIC | MEMF_CLEAR);
  if (!cache_pixels) {
    D(bug("CreateTiledCache: Failed to allocate %dx%d pixel cache\n",
          cache_width, cache_height));
    return FALSE;
  }

  src_pixels = (ULONG *)texture->pixel_data;
  src_pitch_pixels = texture->pitch / 4;
  cache_pitch_pixels = cache_width;

  D(bug("CreateTiledCache: Creating %dx%d cache from %dx%d texture\n",
        cache_width, cache_height, tex_width, tex_height));

  /*
   * Step 1: Copy the first tile (texture) into the cache at position (0,0)
   */
  for (UWORD y = 0; y < tex_height; y++) {
    CopyMem(src_pixels + (y * src_pitch_pixels),
            cache_pixels + (y * cache_pitch_pixels),
            tex_width * sizeof(ULONG));
  }

  /*
   * Step 2: Exponential doubling horizontally
   */
  UWORD filled_width = tex_width;
  while (filled_width < cache_width) {
    UWORD copy_width = filled_width;
    if (filled_width + copy_width > cache_width)
      copy_width = cache_width - filled_width;

    /* Copy the filled portion to double the width */
    for (UWORD y = 0; y < tex_height; y++) {
      CopyMem(cache_pixels + (y * cache_pitch_pixels),
              cache_pixels + (y * cache_pitch_pixels) + filled_width,
              copy_width * sizeof(ULONG));
    }
    filled_width += copy_width;
  }

  /*
   * Step 3: Exponential doubling vertically
   * Now we have one full row of tiles. Double the rows until we fill
   * the cache height.
   */
  UWORD filled_height = tex_height;
  while (filled_height < cache_height) {
    UWORD copy_height = filled_height;
    if (filled_height + copy_height > cache_height)
      copy_height = cache_height - filled_height;

    /* Copy filled rows to double the height */
    CopyMem(cache_pixels,
            cache_pixels + (filled_height * cache_pitch_pixels),
            cache_width * copy_height * sizeof(ULONG));
    filled_height += copy_height;
  }

  /*
   * Step 4: A bitmap friend of the target's, holding the same pixels
   */
  if (friend_rp && friend_rp->BitMap) {
    ULONG depth = GetBitMapAttr(friend_rp->BitMap, BMA_DEPTH);

    cache_bitmap = AllocBitMap(cache_width, cache_height, depth,
                               BMF_MINPLANES, friend_rp->BitMap);

    if (cache_bitmap) {
      /* Fill the cache bitmap */
      struct RastPort temp_rp;
      InitRastPort(&temp_rp);
      temp_rp.BitMap = cache_bitmap;

      WritePixelArray(cache_pixels, 0, 0, cache_width * sizeof(ULONG),
                      &temp_rp, 0, 0, cache_width, cache_height, RECTFMT_ARGB);

      D(bug("CreateTiledCache: Created %dx%d native BitMap cache (depth=%ld)\n",
            cache_width, cache_height, depth));
    } else {
      D(bug("CreateTiledCache: Failed to allocate native BitMap, using software path\n"));
    }
  }

  /* Store cache in texture */
  texture->tiled_cache_bitmap = cache_bitmap;
  texture->tiled_cache_pixels = cache_pixels;
  texture->tiled_cache_width = cache_width;
  texture->tiled_cache_height = cache_height;
  texture->tiled_cache_pitch = cache_width * sizeof(ULONG);

  D(bug("CreateTiledCache: Successfully created %dx%d pre-tiled cache (bitmap=%p, pixels=%p)\n",
        cache_width, cache_height, cache_bitmap, cache_pixels));

  return TRUE;
}

/**
 * FreeTiledCache
 *
 * Frees the pre-tiled cache associated with a texture.
 */
static void FreeTiledCache(struct ZuneTexture *texture) {
  if (!texture)
    return;

  if (texture->tiled_cache_bitmap) {
    FreeBitMap(texture->tiled_cache_bitmap);
    texture->tiled_cache_bitmap = NULL;
  }

  if (texture->tiled_cache_pixels) {
    FreeVec(texture->tiled_cache_pixels);
    texture->tiled_cache_pixels = NULL;
  }

  texture->tiled_cache_width = 0;
  texture->tiled_cache_height = 0;
  texture->tiled_cache_pitch = 0;
}

/**
 * EnsureTiledCache
 *
 * Ensures that the texture has a valid pre-tiled cache.
 * Creates the cache if it doesn't exist.
 *
 * @param texture The texture to ensure cache for
 * @param friend_rp RastPort to use as friend for BitMap allocation (can be NULL)
 *
 * Returns TRUE if cache is available, FALSE otherwise.
 */
static BOOL EnsureTiledCache(struct ZuneTexture *texture, struct RastPort *friend_rp) {
  /* Already have a cache? */
  if (texture->tiled_cache_pixels || texture->tiled_cache_bitmap)
    return TRUE;

  /* Try to create one */
  return CreateTiledCache(texture, friend_rp);
}

/*****************************************************************************/
/* Tiled Rendering with Pre-tiled Cache */
/*****************************************************************************/

/**
 * RenderTiledCacheToRastPort
 *
 * Draws the pre-tiled cache: BltBitMap from the cache bitmap when the texture
 * is opaque, else WritePixelArray(Alpha) from the pixel buffer.
 */
static BOOL RenderTiledCacheToRastPort(struct RenderContext *rctx,
                                       struct ZuneTexture *texture,
                                       WORD dest_x, WORD dest_y,
                                       UWORD dest_width, UWORD dest_height) {
  struct RastPort *rastport = rctx->target_rastport;
  struct BitMap *cache_bitmap = texture->tiled_cache_bitmap;
  ULONG *cache_pixels = (ULONG *)texture->tiled_cache_pixels;
  UWORD cache_width = texture->tiled_cache_width;
  UWORD cache_height = texture->tiled_cache_height;
  ULONG cache_pitch = texture->tiled_cache_pitch;

  /* Determine if we need alpha blending */
  BOOL needs_alpha_blend = (texture->flags & ZUNE_TEXTURE_ALPHA) != 0 &&
                           (texture->flags & ZUNE_TEXTURE_OPAQUE) == 0;

  D(bug("RenderTiledCacheToRastPort: dest=(%d,%d) %dx%d, cache=%dx%d, bitmap=%p, alpha=%d\n",
        dest_x, dest_y, dest_width, dest_height, cache_width, cache_height,
        cache_bitmap, needs_alpha_blend));

  /* A layer offsets and clips, and copying from what it drew can pick up
   * pixels it left out: there the cache goes down tile by tile */
  if (cache_bitmap && !needs_alpha_blend && rastport->Layer) {
    UWORD tx, ty;

    for (ty = 0; ty < dest_height; ty += cache_height)
      for (tx = 0; tx < dest_width; tx += cache_width)
        BltBitMapRastPort(cache_bitmap, 0, 0, rastport, dest_x + tx, dest_y + ty,
                          MIN(cache_width, dest_width - tx),
                          MIN(cache_height, dest_height - ty), 0xC0);
    return TRUE;
  }

  /* No layer: blit one cache, then double across and down */
  if (cache_bitmap && !needs_alpha_blend && rastport->BitMap) {
    struct BitMap *dest_bitmap = rastport->BitMap;
    UWORD first_width, first_height;
    WORD pos, size;

    /* Calculate first tile dimensions (may be clipped) */
    first_width = (cache_width > dest_width) ? dest_width : cache_width;
    first_height = (cache_height > dest_height) ? dest_height : cache_height;

    /* Step 1: Blit the first cache chunk to destination */
    BltBitMap(cache_bitmap, 0, 0, dest_bitmap, dest_x, dest_y,
              first_width, first_height, 0xC0, -1, NULL);

    /* Step 2: Exponential doubling horizontally */
    for (pos = dest_x + cache_width, size = MIN(cache_width, dest_x + dest_width - pos);
         pos < dest_x + dest_width;
         ) {
      BltBitMap(dest_bitmap, dest_x, dest_y, dest_bitmap, pos, dest_y,
                size, MIN(cache_height, dest_height), 0xC0, -1, NULL);
      pos += size;
      size = MIN(size << 1, dest_x + dest_width - pos);
    }

    /* Step 3: Exponential doubling vertically */
    for (pos = dest_y + cache_height, size = MIN(cache_height, dest_y + dest_height - pos);
         pos < dest_y + dest_height;
         ) {
      BltBitMap(dest_bitmap, dest_x, dest_y, dest_bitmap, dest_x, pos,
                dest_width, size, 0xC0, -1, NULL);
      pos += size;
      size = MIN(size << 1, dest_y + dest_height - pos);
    }

    D(bug("RenderTiledCacheToRastPort: Used BltBitMap fast path\n"));
    return TRUE;
  }

  /*
   * FALLBACK: Use WritePixelArray for alpha blending or when no BitMap cache.
   * Tile the cache across the destination with simple iteration.
   */
  if (!cache_pixels) {
    D(bug("RenderTiledCacheToRastPort: No cache available!\n"));
    return FALSE;
  }

  for (WORD cy = 0; cy < dest_height; cy += cache_height) {
    UWORD tile_height = cache_height;
    if (cy + tile_height > dest_height)
      tile_height = dest_height - cy;

    for (WORD cx = 0; cx < dest_width; cx += cache_width) {
      UWORD tile_width = cache_width;
      if (cx + tile_width > dest_width)
        tile_width = dest_width - cx;

      if (needs_alpha_blend) {
        WritePixelArrayAlpha(cache_pixels, 0, 0, cache_pitch,
                             rastport, dest_x + cx, dest_y + cy,
                             tile_width, tile_height, 0xffffffff);
      } else {
        WritePixelArray(cache_pixels, 0, 0, cache_pitch,
                        rastport, dest_x + cx, dest_y + cy,
                        tile_width, tile_height, RECTFMT_ARGB);
      }
    }
  }

  D(bug("RenderTiledCacheToRastPort: Used WritePixelArray fallback\n"));
  return TRUE;
}

/**
 * RenderTiledCacheToDrawingBoard
 *
 * Draws the pre-tiled cache into a locked DrawingBoard.
 */
static BOOL RenderTiledCacheToDrawingBoard(struct RenderContext *rctx,
                                           struct ZuneTexture *texture,
                                           WORD dest_x, WORD dest_y,
                                           UWORD dest_width, UWORD dest_height) {
  struct DrawingBoard *board = rctx->target_board;
  ULONG *cache_pixels = (ULONG *)texture->tiled_cache_pixels;
  UWORD cache_width = texture->tiled_cache_width;
  UWORD cache_height = texture->tiled_cache_height;
  ULONG *dest_pixels = (ULONG *)board->pixels;
  ULONG dest_pitch_pixels = board->pitch / 4;
  UWORD ox = 0, oy = 0;

  if (!cache_pixels || !board->pixel_layout.valid) {
    D(bug("RenderTiledCacheToDrawingBoard: No pixel cache or 32-bit layout\n"));
    return FALSE;
  }

  /* Determine if we need alpha blending */
  BOOL needs_alpha_blend = (texture->flags & ZUNE_TEXTURE_ALPHA) != 0 &&
                           (texture->flags & ZUNE_TEXTURE_OPAQUE) == 0;

  /* Clip destination to board bounds, in LONG so it cannot wrap */
  {
    LONG cw = (LONG)dest_width, ch = (LONG)dest_height;

    /* Clipped off the left or top: the tiling keeps its phase */
    if (dest_x < 0) { cw += dest_x; ox = -dest_x; dest_x = 0; }
    if (dest_y < 0) { ch += dest_y; oy = -dest_y; dest_y = 0; }
    if (dest_x + cw > board->width)  cw = board->width - dest_x;
    if (dest_y + ch > board->height) ch = board->height - dest_y;
    if (cw <= 0 || ch <= 0)
      return TRUE;
    dest_width = (UWORD)cw;
    dest_height = (UWORD)ch;
  }

  D(bug("RenderTiledCacheToDrawingBoard: dest=(%d,%d) %dx%d, cache=%dx%d\n",
        dest_x, dest_y, dest_width, dest_height, cache_width, cache_height));

  /* Process each destination row */
  for (UWORD dy = 0; dy < dest_height; dy++) {
    UWORD cache_y = (dy + oy) % cache_height;
    ULONG *cache_row = cache_pixels + (cache_y * cache_width);
    ULONG *dest_row = dest_pixels + ((dest_y + dy) * dest_pitch_pixels) + dest_x;

    if (needs_alpha_blend) {
      /* Alpha blending path - use SIMD-accelerated blending */
      UWORD dx = 0;
      while (dx < dest_width) {
        UWORD cache_x = (dx + ox) % cache_width;
        UWORD copy_width = cache_width - cache_x;
        if (dx + copy_width > dest_width)
          copy_width = dest_width - dx;

        /* Use SIMD-accelerated blending for the cache segment */
        cybergfx_blend_argb32_row(dest_row + dx, cache_row + cache_x, copy_width,
                                  &board->pixel_layout);
        dx += copy_width;
      }
    } else {
      /* Opaque path: copy in the board's component order */
      UWORD dx = 0;
      while (dx < dest_width) {
        UWORD cache_x = (dx + ox) % cache_width;
        UWORD copy_width = cache_width - cache_x;
        if (dx + copy_width > dest_width)
          copy_width = dest_width - dx;

        cybergfx_blit_argb32_unity((const UBYTE *)(cache_row + cache_x),
                                   dest_row + dx, copy_width, NULL,
                                   &board->pixel_layout);
        dx += copy_width;
      }
    }
  }

  return TRUE;
}

/*****************************************************************************/
/* Tiled Rendering without the Cache */
/*****************************************************************************/

/**
 * CybergfxDrawTextureTiledToDrawingBoard
 *
 * Tiles an ARGB32 texture straight into a locked DrawingBoard.
 *
 * Returns TRUE if successful, FALSE if fallback needed.
 */
static BOOL CybergfxDrawTextureTiledToDrawingBoard(struct RenderContext *rctx,
                                                   struct ZuneTexture *texture,
                                                   WORD dest_x, WORD dest_y,
                                                   UWORD dest_width,
                                                   UWORD dest_height) {
  struct DrawingBoard *board = rctx->target_board;

  if (!board || !board->pixels_locked || !board->pixel_layout.valid)
    return FALSE;

  /* Only handle ARGB32 textures */
  if (texture->format != ZUNE_TEXTURE_FORMAT_ARGB32)
    return FALSE;

  UWORD tex_width = texture->width;
  UWORD tex_height = texture->height;

  /* Blend unless OPAQUE, or no ALPHA */
  BOOL needs_alpha_blend = (texture->flags & ZUNE_TEXTURE_ALPHA) != 0 &&
                           (texture->flags & ZUNE_TEXTURE_OPAQUE) == 0;

  ULONG *src_pixels = (ULONG *)texture->pixel_data;
  ULONG src_pitch_pixels = texture->pitch / 4;
  ULONG *dest_pixels = (ULONG *)board->pixels;
  ULONG dest_pitch_pixels = board->pitch / 4;
  UWORD ox = 0, oy = 0;

  D(bug("CybergfxDrawTextureTiledToDrawingBoard: Tiling %dx%d to %dx%d, needs_alpha=%d (flags=0x%x)\n",
        tex_width, tex_height, dest_width, dest_height, needs_alpha_blend, texture->flags));

  /* Clip destination to board bounds. Done in LONG: dest_width/height are
   * UWORD, so clamping in place wraps instead of going negative. */
  {
    LONG cw = (LONG)dest_width, ch = (LONG)dest_height;

    if (dest_x < 0) { cw += dest_x; ox = -dest_x; dest_x = 0; }
    if (dest_y < 0) { ch += dest_y; oy = -dest_y; dest_y = 0; }
    if (dest_x >= board->width || dest_y >= board->height)
      return TRUE; /* Nothing to draw, but not an error */
    if (dest_x + cw > board->width)  cw = board->width - dest_x;
    if (dest_y + ch > board->height) ch = board->height - dest_y;
    if (cw <= 0 || ch <= 0)
      return TRUE;
    dest_width = (UWORD)cw;
    dest_height = (UWORD)ch;
  }

  /* Process each destination row */
  for (UWORD dy = 0; dy < dest_height; dy++) {
    UWORD src_y = (dy + oy) % tex_height;
    ULONG *src_row = src_pixels + (src_y * src_pitch_pixels);
    ULONG *dest_row = dest_pixels + ((dest_y + dy) * dest_pitch_pixels) + dest_x;

    if (needs_alpha_blend) {
      /* Alpha blending path - use SIMD-accelerated row blending */
      UWORD dx = 0;
      while (dx < dest_width) {
        UWORD src_x = (dx + ox) % tex_width;
        UWORD copy_width = tex_width - src_x;
        if (dx + copy_width > dest_width)
          copy_width = dest_width - dx;

        /* Use SIMD-accelerated blending for the tile segment */
        cybergfx_blend_argb32_row(dest_row + dx, src_row + src_x, copy_width,
                                  &board->pixel_layout);
        dx += copy_width;
      }
    } else {
      /* Opaque path: copy in the board's component order */
      UWORD dx = 0;
      while (dx < dest_width) {
        UWORD src_x = (dx + ox) % tex_width;
        UWORD copy_width = tex_width - src_x;
        if (dx + copy_width > dest_width)
          copy_width = dest_width - dx;

        cybergfx_blit_argb32_unity((const UBYTE *)(src_row + src_x),
                                   dest_row + dx, copy_width, NULL,
                                   &board->pixel_layout);
        dx += copy_width;
      }
    }
  }

  D(bug("CybergfxDrawTextureTiledToDrawingBoard: Completed\n"));
  return TRUE;
}

/**
 * CybergfxDrawTextureTiledToRastPort
 *
 * Tiles an ARGB32 texture into a RastPort, one WritePixelArray per row.
 *
 * Returns TRUE if successful, FALSE if fallback to slow path needed.
 */
static BOOL CybergfxDrawTextureTiledToRastPort(struct RenderContext *rctx,
                                               struct ZuneTexture *texture,
                                               WORD dest_x, WORD dest_y,
                                               UWORD dest_width,
                                               UWORD dest_height) {
  struct RastPort *rastport = rctx->target_rastport;

  if (!rastport || !rastport->BitMap)
    return FALSE;

  /* Only handle ARGB32 format */
  if (texture->format != ZUNE_TEXTURE_FORMAT_ARGB32)
    return FALSE;

  UWORD tex_width = texture->width;
  UWORD tex_height = texture->height;

  /* Blend unless OPAQUE, or no ALPHA */
  BOOL needs_alpha_blend = (texture->flags & ZUNE_TEXTURE_ALPHA) != 0 &&
                           (texture->flags & ZUNE_TEXTURE_OPAQUE) == 0;

  ULONG *src_pixels = (ULONG *)texture->pixel_data;
  ULONG src_pitch_pixels = texture->pitch / 4;

  D(bug("CybergfxDrawTextureTiledToRastPort: Tiling %dx%d texture to %dx%d area, needs_alpha=%d (flags=0x%x)\n",
        tex_width, tex_height, dest_width, dest_height, needs_alpha_blend, texture->flags));

  /* Allocate a temporary row buffer for the tiled scanline */
  ULONG *row_buffer = AllocVec(dest_width * sizeof(ULONG), MEMF_PUBLIC);
  if (!row_buffer) {
    D(bug("CybergfxDrawTextureTiledToRastPort: Failed to allocate row buffer\n"));
    return FALSE;
  }

  /* Process each destination row */
  for (UWORD dy = 0; dy < dest_height; dy++) {
    /* Calculate which texture row to sample (with wrapping) */
    UWORD src_y = dy % tex_height;
    ULONG *src_row = src_pixels + (src_y * src_pitch_pixels);

    /* Build the tiled row in the buffer */
    UWORD dx = 0;
    while (dx < dest_width) {
      /* Calculate how many pixels to copy from the texture row */
      UWORD src_x = dx % tex_width;
      UWORD copy_width = tex_width - src_x;

      /* Don't copy beyond destination width */
      if (dx + copy_width > dest_width)
        copy_width = dest_width - dx;

      /* Copy pixels from texture row to buffer */
      CopyMem(src_row + src_x, row_buffer + dx, copy_width * sizeof(ULONG));
      dx += copy_width;
    }

    /* Write the entire row to the RastPort */
    if (needs_alpha_blend) {
      WritePixelArrayAlpha(row_buffer, 0, 0, dest_width * 4,
                           rastport, dest_x, dest_y + dy, dest_width, 1,
                           0xffffffff);
    } else {
      WritePixelArray(row_buffer, 0, 0, dest_width * 4,
                      rastport, dest_x, dest_y + dy, dest_width, 1,
                      RECTFMT_ARGB);
    }
  }

  FreeVec(row_buffer);

  D(bug("CybergfxDrawTextureTiledToRastPort: Completed tiling\n"));
  return TRUE;
}

/* Backend entry for tiling. The pre-tiled cache repeats the whole texture,
 * untinted; anything else is left to the library's DrawTexture loop. */
BOOL CybergfxDrawTextureTiled(struct RenderContext *rctx, struct ZuneTexture *texture,
                              WORD dest_x, WORD dest_y, UWORD dest_width, UWORD dest_height,
                              WORD src_x, WORD src_y, UWORD src_width, UWORD src_height,
                              struct InternalColor *tint) {
  if (!texture || tint || src_x || src_y ||
      src_width != texture->width || src_height != texture->height)
    return FALSE;
  return CybergfxDrawTextureTiledFast(rctx, texture, dest_x, dest_y, dest_width, dest_height);
}

/*
 * Tiles the whole texture through its pre-tiled cache, built on first use
 * and kept for the texture's lifetime. FALSE if the caller must tile.
 */
BOOL CybergfxDrawTextureTiledFast(struct RenderContext *rctx,
                                  struct ZuneTexture *texture,
                                  WORD dest_x, WORD dest_y,
                                  UWORD dest_width, UWORD dest_height) {
  D(bug("CybergfxDrawTextureTiledFast: ENTER rctx=%p target_board=%p target_rastport=%p\n",
        rctx, rctx ? rctx->target_board : NULL, rctx ? rctx->target_rastport : NULL));

  /* Validate basic parameters */
  if (!rctx || !texture || !texture->pixel_data) {
    D(bug("CybergfxDrawTextureTiledFast: Invalid params - returning FALSE\n"));
    return FALSE;
  }

  /* Only handle ARGB32 format */
  if (texture->format != ZUNE_TEXTURE_FORMAT_ARGB32)
    return FALSE;

  /* Empty texture or destination */
  if (texture->width == 0 || texture->height == 0 ||
      dest_width == 0 || dest_height == 0)
    return FALSE;

  /* Clipped, a locked board goes tile by tile through the clipped
   * CybergfxDrawTexture; an unlocked one draws through its clip layer */
  if (rctx->target_board && rctx->clip_region && rctx->target_board->pixels_locked)
    return FALSE;

  /* Get the target RastPort for friend bitmap allocation */
  struct RastPort *friend_rp = rctx->target_rastport;
  if (!friend_rp && rctx->target_board)
    friend_rp = rctx->target_board->rastport;

  /* The pre-tiled cache, if the texture is small enough to have one */
  if (EnsureTiledCache(texture, friend_rp)) {
    /* We have a pre-tiled cache - use it */

    /* Try DrawingBoard path first (fastest when locked) */
    if (rctx->target_board && rctx->target_board->pixels_locked) {
      D(bug("CybergfxDrawTextureTiledFast: Trying locked DrawingBoard path\n"));
      if (RenderTiledCacheToDrawingBoard(rctx, texture, dest_x, dest_y,
                                         dest_width, dest_height)) {
        D(bug("CybergfxDrawTextureTiledFast: Locked DrawingBoard path SUCCESS\n"));
        return TRUE;
      }
    }

    /* Try RastPort path */
    if (rctx->target_rastport && !rctx->target_board) {
      D(bug("CybergfxDrawTextureTiledFast: Trying direct RastPort path\n"));
      if (RenderTiledCacheToRastPort(rctx, texture, dest_x, dest_y,
                                     dest_width, dest_height)) {
        D(bug("CybergfxDrawTextureTiledFast: Direct RastPort path SUCCESS\n"));
        return TRUE;
      }
    }

    /* Fall back to unlocked DrawingBoard's rastport if available */
    if (rctx->target_board && rctx->target_board->rastport) {
      D(bug("CybergfxDrawTextureTiledFast: Trying unlocked DrawingBoard rastport path (board->rastport=%p, bitmap=%p)\n",
            rctx->target_board->rastport, rctx->target_board->rastport ? rctx->target_board->rastport->BitMap : NULL));
      struct RenderContext temp_rp = *rctx;
      temp_rp.target_rastport = CybergfxBoardRP(rctx);
      temp_rp.target_board = NULL;
      if (RenderTiledCacheToRastPort(&temp_rp, texture, dest_x, dest_y,
                                     dest_width, dest_height)) {
        D(bug("CybergfxDrawTextureTiledFast: Unlocked DrawingBoard rastport path SUCCESS\n"));
        return TRUE;
      }
    }
  }

  /* No cache (texture already 256x256 or more) or the cached path failed */

  /* Try DrawingBoard path first (fastest when locked) */
  if (rctx->target_board && rctx->target_board->pixels_locked) {
    if (CybergfxDrawTextureTiledToDrawingBoard(rctx, texture, dest_x, dest_y,
                                                dest_width, dest_height)) {
      return TRUE;
    }
  }

  /* Try RastPort path */
  if (rctx->target_rastport && !rctx->target_board) {
    if (CybergfxDrawTextureTiledToRastPort(rctx, texture, dest_x, dest_y,
                                           dest_width, dest_height)) {
      return TRUE;
    }
  }

  /* Fall back to unlocked DrawingBoard's rastport if available */
  if (rctx->target_board && rctx->target_board->rastport) {
    struct RenderContext temp_rp = *rctx;
    temp_rp.target_rastport = CybergfxBoardRP(rctx);
    temp_rp.target_board = NULL;
    if (CybergfxDrawTextureTiledToRastPort(&temp_rp, texture, dest_x, dest_y,
                                           dest_width, dest_height)) {
      return TRUE;
    }
  }

  return FALSE;
}
