/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    ZuneGfx Library - ZuneCreateDrawingBoardForRenderContext
*/

#include <aros/libcall.h>
#include <exec/types.h>

#include "../zunegfx_intern.h"
#include "../../include/zunegfx.h"
#include "drawingboard_intern.h"

/*****************************************************************************

    NAME */
AROS_LH4(struct DrawingBoard *, ZuneCreateDrawingBoardForRenderContext,

         /*  SYNOPSIS */
         AROS_LHA(struct RenderContext *, rctx, A0),
         AROS_LHA(UWORD, width, D0),
         AROS_LHA(UWORD, height, D1),
         AROS_LHA(ULONG, flags, D2),

         /*  LOCATION */
         struct Library *, ZuneGfxBase, 6, zunegfx)

/*  FUNCTION
    Creates a new DrawingBoard bound to a RenderContext. It always has a
    BitMap; with OpenGL it also gets an FBO when first targeted.

    ZUNE_DRAWINGBOARD_LINEARMEM gives a lockable 32-bit bitmap. Without it
    the bitmap is a friend of the target's and may not lock.

INPUTS
    rctx - RenderContext (for a window or a RastPort)
    width - Surface width in pixels
    height - Surface height in pixels
    flags - ZUNE_DRAWINGBOARD_* flags (0 for default behavior)

RESULT
    Pointer to new DrawingBoard, or NULL if creation failed.

NOTES
    Use ZUNE_DRAWINGBOARD_LINEARMEM when you need ZuneLockDrawingBoardPixels().
    The DrawingBoard must be freed with ZuneDestroyDrawingBoard().
    The RenderContext must remain valid for the lifetime of the DrawingBoard.

*****************************************************************************/
{
  AROS_LIBFUNC_INIT

  struct IntZuneGfxBase *base = ZRB(ZuneGfxBase);
  return CreateDrawingBoardForRenderContextInternal(base, rctx, width, height, flags);

  AROS_LIBFUNC_EXIT
}
