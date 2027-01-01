/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    ZuneGfx Library - Accessors for the opaque objects

    RenderContext, DrawingBoard and ZuneTexture are opaque to callers, so the
    few fields that are genuinely useful from outside are reached through
    these.
*/

#include <aros/libcall.h>
#include <exec/types.h>
#include <graphics/rastport.h>

#include "libraries/zunegfx.h"

#define DEBUG 0
#include <aros/debug.h>

#include "../zunegfx_intern.h"

/*****************************************************************************

    NAME */
AROS_LH1(struct RastPort *, ZuneGetBoardRastPort,

/*  SYNOPSIS */
         AROS_LHA(struct DrawingBoard *, board, A0),

/*  LOCATION */
         struct Library *, ZuneGfxBase, 120, zunegfx)

/*  FUNCTION
    Returns the RastPort of a DrawingBoard.

INPUTS
    board - DrawingBoard (may be NULL)

RESULT
    The board's RastPort, or NULL.

*****************************************************************************/
{
    AROS_LIBFUNC_INIT
    return board ? board->rastport : NULL;
    AROS_LIBFUNC_EXIT
}

/*****************************************************************************

    NAME */
AROS_LH1(struct BitMap *, ZuneGetBoardBitMap,

/*  SYNOPSIS */
         AROS_LHA(struct DrawingBoard *, board, A0),

/*  LOCATION */
         struct Library *, ZuneGfxBase, 121, zunegfx)

/*  FUNCTION
    Returns the BitMap of a DrawingBoard.

INPUTS
    board - DrawingBoard (may be NULL)

RESULT
    The board's BitMap, or NULL.

*****************************************************************************/
{
    AROS_LIBFUNC_INIT
    return board ? board->bitmap : NULL;
    AROS_LIBFUNC_EXIT
}

/*****************************************************************************

    NAME */
AROS_LH3(void, ZuneGetBoardSize,

/*  SYNOPSIS */
         AROS_LHA(struct DrawingBoard *, board, A0),
         AROS_LHA(UWORD *, width, A1),
         AROS_LHA(UWORD *, height, A2),

/*  LOCATION */
         struct Library *, ZuneGfxBase, 122, zunegfx)

/*  FUNCTION
    Returns the size of a DrawingBoard; 0 x 0 for a NULL board.

INPUTS
    board  - DrawingBoard (may be NULL)
    width  - Receives the width (may be NULL)
    height - Receives the height (may be NULL)

RESULT
    None

*****************************************************************************/
{
    AROS_LIBFUNC_INIT

    if (width)
        *width = board ? board->width : 0;
    if (height)
        *height = board ? board->height : 0;

    AROS_LIBFUNC_EXIT
}

/*****************************************************************************

    NAME */
AROS_LH1(struct RastPort *, ZuneGetTargetRastPort,

/*  SYNOPSIS */
         AROS_LHA(struct RenderContext *, rctx, A0),

/*  LOCATION */
         struct Library *, ZuneGfxBase, 123, zunegfx)

/*  FUNCTION
    Returns the RastPort a RenderContext currently draws into.

INPUTS
    rctx - RenderContext (may be NULL)

RESULT
    The target RastPort, or NULL.

*****************************************************************************/
{
    AROS_LIBFUNC_INIT
    return rctx ? rctx->target_rastport : NULL;
    AROS_LIBFUNC_EXIT
}

/*****************************************************************************

    NAME */
AROS_LH1(struct DrawingBoard *, ZuneGetTargetBoard,

/*  SYNOPSIS */
         AROS_LHA(struct RenderContext *, rctx, A0),

/*  LOCATION */
         struct Library *, ZuneGfxBase, 124, zunegfx)

/*  FUNCTION
    Returns the DrawingBoard a RenderContext currently draws into.

INPUTS
    rctx - RenderContext (may be NULL)

RESULT
    The target DrawingBoard, or NULL for the window or RastPort.

*****************************************************************************/
{
    AROS_LIBFUNC_INIT
    return rctx ? rctx->target_board : NULL;
    AROS_LIBFUNC_EXIT
}

/*****************************************************************************

    NAME */
AROS_LH1(ULONG, ZuneGetBackendType,

/*  SYNOPSIS */
         AROS_LHA(struct RenderContext *, rctx, A0),

/*  LOCATION */
         struct Library *, ZuneGfxBase, 125, zunegfx)

/*  FUNCTION
    Returns the backend a RenderContext uses.

INPUTS
    rctx - RenderContext (may be NULL)

RESULT
    A BACKEND_* type, or 0 for a NULL context.

*****************************************************************************/
{
    AROS_LIBFUNC_INIT
    return rctx ? rctx->backend_type : 0;
    AROS_LIBFUNC_EXIT
}

/*****************************************************************************

    NAME */
AROS_LH3(void, ZuneGetTextureSize,

/*  SYNOPSIS */
         AROS_LHA(struct ZuneTexture *, texture, A0),
         AROS_LHA(UWORD *, width, A1),
         AROS_LHA(UWORD *, height, A2),

/*  LOCATION */
         struct Library *, ZuneGfxBase, 126, zunegfx)

/*  FUNCTION
    Returns the size of a texture; 0 x 0 for a NULL texture.

INPUTS
    texture - Texture (may be NULL)
    width   - Receives the width (may be NULL)
    height  - Receives the height (may be NULL)

RESULT
    None

*****************************************************************************/
{
    AROS_LIBFUNC_INIT

    if (width)
        *width = texture ? texture->width : 0;
    if (height)
        *height = texture ? texture->height : 0;

    AROS_LIBFUNC_EXIT
}

/*****************************************************************************

    NAME */
AROS_LH1(ULONG, ZuneGetTextureFlags,

/*  SYNOPSIS */
         AROS_LHA(struct ZuneTexture *, texture, A0),

/*  LOCATION */
         struct Library *, ZuneGfxBase, 127, zunegfx)

/*  FUNCTION
    Returns the ZUNE_TEXTURE_* flags of a texture.

INPUTS
    texture - Texture (may be NULL)

RESULT
    The flags, or 0 for a NULL texture.

*****************************************************************************/
{
    AROS_LIBFUNC_INIT
    return texture ? texture->flags : 0;
    AROS_LIBFUNC_EXIT
}

/*****************************************************************************

    NAME */
AROS_LH1(void, ZuneRetainTexture,

/*  SYNOPSIS */
         AROS_LHA(struct ZuneTexture *, texture, A0),

/*  LOCATION */
         struct Library *, ZuneGfxBase, 128, zunegfx)

/*  FUNCTION
    Adds a reference to a texture. ZuneDestroyTexture() drops one and frees
    the texture once the last is gone.

INPUTS
    texture - Texture (may be NULL)

RESULT
    None

SEE ALSO
    ZuneDestroyTexture()

*****************************************************************************/
{
    AROS_LIBFUNC_INIT

    if (texture)
        texture->ref_count++;

    AROS_LIBFUNC_EXIT
}
