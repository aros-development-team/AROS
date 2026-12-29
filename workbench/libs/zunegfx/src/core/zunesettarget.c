/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    ZuneGfx Library - ZuneSetTarget
*/

#include <aros/libcall.h>
#include <exec/types.h>

#include "../../include/zunegfx.h"
#include "../backends/backend_interface.h"
#include "../zunegfx_intern.h"

#define DEBUG 0
#include <aros/debug.h>

/*****************************************************************************

    NAME */
AROS_LH2(BOOL, ZuneSetTarget,

         /*  SYNOPSIS */
         AROS_LHA(struct RenderContext *, rctx, A0),
         AROS_LHA(struct DrawingBoard *, board, A1),

         /*  LOCATION */
         struct Library *, ZuneGfxBase, 10, zunegfx)

/*  FUNCTION
    Switch the render target of a RenderContext.

    board = NULL: Render to the window's RastPort, or the RastPort the
                  context was made for
    board != NULL: Render to the DrawingBoard

INPUTS
    rctx - RenderContext to modify
    board - Target DrawingBoard, or NULL for the window or RastPort

RESULT
    TRUE if target was switched successfully, FALSE otherwise.

*****************************************************************************/
{
  AROS_LIBFUNC_INIT

  ENTER_FUNCTION("ZuneSetTarget");

  if (!rctx || !rctx->valid) {
    D(bug("ZuneGfx: ZuneSetTarget - invalid RenderContext\n"));
    EXIT_FUNCTION("ZuneSetTarget");
    return FALSE;
  }

  if (board && !board->valid) {
    D(bug("ZuneGfx: ZuneSetTarget - invalid DrawingBoard\n"));
    EXIT_FUNCTION("ZuneSetTarget");
    return FALSE;
  }

  D(bug("ZuneGfx: ZuneSetTarget(rctx=%p, board=%p)\n", rctx, board));

  /* Update target */
  rctx->target_board = board;

  if (board) {
    /* Switching to DrawingBoard */
    rctx->target_rastport = board->rastport;
    D(bug("ZuneGfx: Target set to DrawingBoard %p (%dx%d)\n",
          board, board->width, board->height));
  } else {
    /* Switching to window */
    if (rctx->window) {
      rctx->target_rastport = rctx->window->RPort;
      D(bug("ZuneGfx: Target set to window %p RastPort\n", rctx->window));
    } else if (rctx->rastport) {
      rctx->target_rastport = rctx->rastport;
    } else {
      D(bug("ZuneGfx: Warning - no window, keeping current target_rastport\n"));
    }
  }

  EXIT_FUNCTION("ZuneSetTarget");
  return TRUE;

  AROS_LIBFUNC_EXIT
}
