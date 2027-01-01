/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    ZuneGfx Library - ZunePresent
*/

#include <aros/libcall.h>
#include <exec/types.h>
#include <graphics/gfx.h>
#include <graphics/rastport.h>
#include <proto/graphics.h>

#include "../backends/backend_interface.h"
#include "../zunegfx_intern.h"
#include "../../include/zunegfx.h"
#include "drawingboard_intern.h"

#define DEBUG 0
#include <aros/debug.h>

/*****************************************************************************

    NAME */
AROS_LH7(void, ZunePresent,

         /*  SYNOPSIS */
         AROS_LHA(struct RenderContext *, rctx, A0),
         AROS_LHA(WORD, src_x, D0),
         AROS_LHA(WORD, src_y, D1),
         AROS_LHA(WORD, dst_x, D2),
         AROS_LHA(WORD, dst_y, D3),
         AROS_LHA(UWORD, width, D4),
         AROS_LHA(UWORD, height, D5),

         /*  LOCATION */
         struct Library *, ZuneGfxBase, 26, zunegfx)

/*  FUNCTION
    Shows a rectangle of what has been drawn in the window, or in the
    context's RastPort. Drawing into the target's buffer (an OpenGL FBO) is
    not visible until presented; with CyberGraphics a window target is
    drawn straight into, and presenting it does nothing.

INPUTS
    rctx - RenderContext with a DrawingBoard or its window as target
    src_x, src_y - Source coordinates in the DrawingBoard, or for a window
                   target in the window, as drawn
    dst_x, dst_y - Destination coordinates in the window or RastPort
    width, height - Size of area to present

RESULT
    None

NOTES
    The RenderContext must have a window or a RastPort.

SEE ALSO
    ZuneBlit(), ZuneCapture(), ZuneCreateDrawingBoardForRenderContext()

*****************************************************************************/
{
  AROS_LIBFUNC_INIT

  ENTER_FUNCTION("ZunePresent");

  D(bug("ZuneGfx: ZunePresent(rctx=%p, src=%d,%d dst=%d,%d %dx%d)\n",
        rctx, src_x, src_y, dst_x, dst_y, width, height));

  if (!rctx) {
    D(bug("ZuneGfx: Invalid RenderContext for ZunePresent\n"));
    EXIT_FUNCTION("ZunePresent");
    return;
  }

  if (!rctx->rastport || !rctx->rastport->BitMap) {
    D(bug("ZuneGfx: RenderContext has no valid RastPort\n"));
    EXIT_FUNCTION("ZunePresent");
    return;
  }

  if (width == 0 || height == 0) {
    EXIT_FUNCTION("ZunePresent");
    return;
  }

  /* A window target: only a backend with its own buffer has anything to show */
  if (!rctx->target_board) {
    ZuneBackend *backend = ZuneGetRenderContextBackend(rctx);

    if (backend && backend->ops) {
      if (backend->ops->FlushBatch)
        backend->ops->FlushBatch(rctx);
      if (backend->ops->PresentDrawingBoard)
        backend->ops->PresentDrawingBoard(rctx, src_x, src_y, dst_x, dst_y, width, height);
    }
    EXIT_FUNCTION("ZunePresent");
    return;
  }

  if (!rctx->target_board->bitmap || !rctx->target_board->valid) {
    D(bug("ZuneGfx: RenderContext has no valid DrawingBoard\n"));
    EXIT_FUNCTION("ZunePresent");
    return;
  }

  {
    ZuneBackend *backend = ZuneGetRenderContextBackend(rctx);
    BOOL presented = FALSE;

    D(bug("ZuneGfx: ZunePresent - backend=%p\n", backend));

    if (backend && backend->ops) {
      if (backend->ops->FlushBatch) {
        backend->ops->FlushBatch(rctx);
      }

      /* The backend's own present first: OpenGL swaps the rectangle from
       * its FBO through the driver, without reading it back */
      if (backend->ops->PresentDrawingBoard) {
        presented = backend->ops->PresentDrawingBoard(rctx,
                        src_x, src_y, dst_x, dst_y, width, height);
      }

      if (!presented) {
        /* Fallback: sync FBO to bitmap, then blit bitmap to window */
        D(bug("ZuneGfx: ZunePresent - using sync+blit fallback\n"));
        if (backend->ops->CopyRegionFromDrawingBoard) {
          backend->ops->CopyRegionFromDrawingBoard(rctx, src_x, src_y, width, height);
        } else if (backend->ops->CopyFromDrawingBoard) {
          backend->ops->CopyFromDrawingBoard(rctx);
        }
      }
    }

    if (!presented) {
      /* Blit from DrawingBoard bitmap to the window's or context's RastPort */
      BltBitMapRastPort(rctx->target_board->bitmap, src_x, src_y,
                        rctx->rastport, dst_x, dst_y,
                        width, height, 0xC0);
    }
  }

  EXIT_FUNCTION("ZunePresent");

  AROS_LIBFUNC_EXIT
}
