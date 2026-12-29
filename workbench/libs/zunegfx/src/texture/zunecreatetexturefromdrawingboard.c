/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    ZuneGfx Library - ZuneCreateTextureFromDrawingBoard
*/

#include "../backends/backend_interface.h"
#include "../../include/zunegfx.h"
#include <aros/libcall.h>
#define DEBUG 0
#include <aros/debug.h>
#include <exec/types.h>

#include "../zunegfx_intern.h"
#include "texture_intern.h"

/*****************************************************************************

    NAME */
AROS_LH2(struct ZuneTexture *, ZuneCreateTextureFromDrawingBoard,

         /*  SYNOPSIS */
         AROS_LHA(struct RenderContext *, rctx, A0),
         AROS_LHA(ULONG, flags, D0),

         /*  LOCATION */
         struct Library *, ZuneGfxBase, 72, zunegfx)

/*  FUNCTION
    Creates a texture from a copy of the RenderContext's target board.

INPUTS
    rctx - RenderContext with a DrawingBoard target
    flags - ZUNE_TEXTURE_* flags

RESULT
    New texture, or NULL on failure.

SEE ALSO
    ZuneCreateTexture(), ZuneDestroyTexture()

*****************************************************************************/
{
    AROS_LIBFUNC_INIT

    struct IntZuneGfxBase *base = ZRB(ZuneGfxBase);

    ENTER_FUNCTION("ZuneCreateTextureFromDrawingBoard");

    struct ZuneTexture *texture = CreateTextureFromDrawingBoardInternal(base, rctx, flags);

    EXIT_FUNCTION("ZuneCreateTextureFromDrawingBoard");
    return texture;

    AROS_LIBFUNC_EXIT
}
