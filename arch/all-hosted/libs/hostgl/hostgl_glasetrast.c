/*
    Copyright 2011-2025, The AROS Development Team. All rights reserved.
*/

#include <aros/debug.h>

#include <proto/exec.h>
#include <proto/utility.h>
#include <proto/graphics.h>
#include <proto/arossupport.h>

#include "hostgl_ctx_manager.h"
#include "hostgl_funcs.h"
#include "hostgl_support.h"

/*****************************************************************************

    NAME */

      BOOL glASetRast(

/*  SYNOPSIS */
      GLAContext ctx,
      struct TagItem * tagList)

/*  FUNCTION

        Sets a new rendering target for an existing context
 
    INPUTS

        tagList - a pointer to tags to be used during creation.
 
    TAGS

        GLA_Window - pointer to Window onto which scene is to be rendered. Must
                     be provided.

    RESULT

        TRUE if the new rendering target was attached.
 
    BUGS

    INTERNALS

    HISTORY

*****************************************************************************/
{
    struct hostgl_context *_ctx = (struct hostgl_context *)ctx;

    D(bug("[HostGL] %s()\n", __func__));

    if (_ctx)
    {
        /* Check if at least one of window, rastport or screen have been passed */
        if ((GetTagData(GLA_Screen, 0, tagList) != 0) ||
            (GetTagData(GLA_Window, 0, tagList) != 0) ||
            (GetTagData(GLA_RastPort, 0, tagList) != 0))
        {
            struct Window *old_window = _ctx->window;
            struct Screen *old_screen = _ctx->Screen;
            struct RastPort *old_rp = _ctx->visible_rp;

            HostGLSelectRastPort(_ctx, tagList);
            if (!_ctx->visible_rp || !HostGLStandardInit(_ctx, tagList))
            {
                _ctx->window = old_window;
                _ctx->Screen = old_screen;
                _ctx->visible_rp = old_rp;
                return FALSE;
            }
            if (old_rp)
                FreeRastPort(old_rp);

            /* TODO: what to do with visual and framebuffer, if BPP changes, we are in trouble */

            /* After the new render target has been attached, invoke framebuffer recalculation */
            HostGL_CheckAndUpdateBufferSize(_ctx);
            return TRUE;
        }
    }
    return FALSE;
}

/* HostGL only supports the rendering target attached to its context. */
GLADrawable glACreateDrawable(GLAContext ctx, struct TagItem *tagList)
{
    (void)ctx;
    (void)tagList;
    return NULL;
}

void glADestroyDrawable(GLADrawable drawable)
{
    (void)drawable;
}

BOOL glAMakeCurrentDrawables(GLAContext ctx, GLADrawable draw, GLADrawable read)
{
    (void)ctx;
    (void)draw;
    (void)read;
    return FALSE;
}
