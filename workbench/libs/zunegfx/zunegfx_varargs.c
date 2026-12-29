/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    Desc: Varargs forms of the tag-based creation calls
*/

/* The proto headers provide these as macros; these are for programs built
   with NO_INLINE_STDARG */

#define NO_INLINE_STDARG
#include <exec/types.h>
#include <utility/tagitem.h>
#include <proto/zunegfx.h>

extern struct Library *ZuneGfxBase;

struct RenderContext *ZuneCreateRenderContext(Tag tag1, ...)
{
    AROS_SLOWSTACKTAGS_PRE_AS(tag1, struct RenderContext *)
    retval = ZuneCreateRenderContextA(AROS_SLOWSTACKTAGS_ARG(tag1));
    AROS_SLOWSTACKTAGS_POST
}

struct DrawingBoard *ZuneCreateDrawingBoard(Tag tag1, ...)
{
    AROS_SLOWSTACKTAGS_PRE_AS(tag1, struct DrawingBoard *)
    retval = ZuneCreateDrawingBoardA(AROS_SLOWSTACKTAGS_ARG(tag1));
    AROS_SLOWSTACKTAGS_POST
}

struct ZuneTexture *ZuneCreateTextureTags(Tag tag1, ...)
{
    AROS_SLOWSTACKTAGS_PRE_AS(tag1, struct ZuneTexture *)
    retval = ZuneCreateTextureTagList(AROS_SLOWSTACKTAGS_ARG(tag1));
    AROS_SLOWSTACKTAGS_POST
}
