/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    ZuneGfx Library - ZuneLockDrawingBoardPixels
*/

#include <aros/libcall.h>
#include <exec/types.h>

#include "../zunegfx_intern.h"
#include "../../include/zunegfx.h"
#include "drawingboard_intern.h"

#define DEBUG 0
#include <aros/debug.h>

/*****************************************************************************

    NAME */
AROS_LH2(APTR, ZuneLockDrawingBoardPixels,

         /*  SYNOPSIS */
         AROS_LHA(struct RenderContext *, rctx, A0), AROS_LHA(ULONG *, pitch, A1),

         /*  LOCATION */
         struct Library *, ZuneGfxBase, 14, zunegfx)

/*  FUNCTION
    Locks the target board's bitmap for direct pixel access. With OpenGL
    the FBO is synced to the bitmap first.

INPUTS
    rctx - RenderContext whose target board is locked
    pitch - Pointer to store bytes per scanline (may be NULL)

RESULT
    Pointer to pixel buffer, or NULL if locking failed.

NOTES
    The DrawingBoard must be unlocked with ZuneUnlockDrawingBoardPixels().
    Only one lock is allowed per DrawingBoard at a time.
    Create the board with ZUNE_DRAWINGBOARD_LINEARMEM for this to work
    everywhere.

SEE ALSO
    ZuneUnlockDrawingBoardPixels(), ZuneGetPixel(), ZuneSetPixel()

*****************************************************************************/
{
  AROS_LIBFUNC_INIT

  ENTER_FUNCTION("ZuneLockDrawingBoardPixels");

  D(bug("ZuneGfx: ZuneLockDrawingBoardPixels(board=%p)\n", rctx->target_board));

  return LockDrawingBoardPixelsInternal(rctx, pitch);

  AROS_LIBFUNC_EXIT
}
