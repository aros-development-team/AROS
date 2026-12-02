/*
    Copyright (C) 2009-2026, The AROS Development Team. All rights reserved.
*/

#include <aros/debug.h>

#include "util/os_misc.h"
#include "pipe/p_defines.h"
#include "pipe/p_screen.h"
#include "pipe/p_state.h"

#include "util/u_inlines.h"

#include <gallium/gallium.h>

#include <proto/exec.h>
#include <proto/utility.h>
#include <proto/gallium.h>
#include <proto/oop.h>

#include "mesa3dgl_support.h"
#include "mesa3dgl_gallium.h"

/* GalliumCoreAPI table provider (generated gca_table.c). Passed to the
 * pipe hidd via CPS_GalliumCoreAPI so a runtime-bound pipe driver can
 * call mesa3dgl's one Mesa compiler core. Builds without a table pass 0;
 * table-less drivers (softpipe) never look. */
#ifdef MESA3DGL_HAVE_COREAPI
extern const void *gallium_core_get_api(void);
#else
static inline const void *gallium_core_get_api(void) { return (const void *)0; }
#endif

/*****************************************************************************

    NAME */

      GLAContext glACreateContext(

/*  SYNOPSIS */
      struct TagItem *tagList)

/*  FUNCTION

        Crates a GL rendering context that can be later used in subsequent
        calls.
 
    INPUTS

        tagList - a pointer to tags to be used during creation.
 
    TAGS

        GLA_Left   - specifies the left rendering offset on the rastport.
                     Typically equals to window->BorderLeft.

        GLA_Top    - specifies the top rendering offset on the rastport.
                     Typically equals to window->BorderTop.

        GLA_Right  - specifies the right rendering offset on the rastport.
                     Typically equals to window->BorderRight.

        GLA_Bottom - specifies the bottom rendering offset on the rastport.
                     Typically equals to window->BorderBottom.
    
        GLA_Width  - specifies the width of the rendering area.
                     GLA_Width + GLA_Left + GLA_Right should equal the width of
                     the rastport. The GLA_Width is interchangable at cration
                     time with GLA_Right. Later durring window resizing, width
                     is calculated from scalled left, righ and window width.

        GLA_Height - specifies the height of the rendering area.
                     GLA_Height + GLA_Top + GLA_Bottom should equal the height
                     of the rastport. The GLA_Height is interchangable at
                     cration time with GLA_Bottom. Later durring window resizing
                     , height is calculated from scalled top, bottom and window
                     height.

        GLA_Screen - pointer to Screen onto which scene is to be rendered. When
                     selecting RastPort has lower priority than GLA_Window.

        GLA_Window - pointer to Window onto which scene is to be rendered. Must
                     be provided.

        GLA_RastPort - ignored. Use GLA_Window.

        GLA_DoubleBuf - ignored. All rendering is always double buffered.

        GLA_RGBMode - ignored. All rendering is done in RGB. Indexed modes are
                      not supported.

        GLA_AlphaFlag - ignored. All rendering is done with alpha channel.

        GLA_NoDepth - disables the depth/Z buffer. Depth buffer is enabled by
                      default and is 16 or 24 bit based on rendering
                      capabilities.

        GLA_NoStencil - disables the stencil buffer. Stencil buffer is enabled
                        by default.

        GLA_NoAccum - disables the accumulation buffer. Accumulation buffer is
                      enabled by default.

        GLA_ContextProfile - GLA_PROFILE_COMPAT (default) or GLA_PROFILE_CORE.
                     A core profile context can offer a newer OpenGL version
                     than a compatibility profile one.

        GLA_ContextMajorVersion, GLA_ContextMinorVersion - the lowest OpenGL
                     version the context must provide (a core profile one is
                     at least 3.2). Creation fails if it cannot be provided;
                     otherwise the highest available version is used.

        GLA_SwapInterval - 0 (default): glASwapBuffers() does not wait for
                     the display; 1: every swap waits until its frame is on
                     screen. See glASwapInterval().

        GLA_ShareContext - a GLAContext whose textures, buffers, shaders and
                     programs the new context shares. Framebuffer and vertex
                     array objects stay private to a context. The caller must ensure
                     both targets use the same display and Gallium driver.
                     The driver is reused without checking the new target
                     bitmap. The contexts may be
                     destroyed in any order.

    RESULT

        A valid GL context or NULL of creation was not succesfull.
 
    BUGS

    INTERNALS

    HISTORY

*****************************************************************************/
{
    struct mesa3dgl_context * ctx = NULL;
    struct TagItem pscreen_tags[] =
    {
            { CPS_PipeFriendBitMap,     0       },
            { CPS_PipeScreenDriver,     0       },
            { CPS_GalliumCoreAPI,       0       },
            { TAG_DONE,                 0       }
    };
    struct pipe_screen * pscreen = NULL;
    struct mesa3dgl_context * share = (struct mesa3dgl_context *)GetTagData(GLA_ShareContext, 0, tagList);
    struct st_context_attribs attribs = {0};
    enum st_context_error st_error = 0;

    D(bug("[MESA3DGL] %s()\n", __func__));

    if (!(ctx = (struct mesa3dgl_context *)AllocVec(sizeof(struct mesa3dgl_context), MEMF_PUBLIC | MEMF_CLEAR)))
    {
        bug("%s: ERROR - failed to allocate GLAContext\n", __func__);
        return NULL;
    }
    pscreen_tags[1].ti_Data = (IPTR)&ctx->driver;

    D(bug("[MESA3DGL] %s: ctx @ 0x%p\n", __func__, ctx));

    MESA3DGLSelectRastPort(ctx, tagList);
    if (!ctx->visible_rp)
    {
        bug("%s: ERROR - failed to select visible rastport\n", __func__);
        goto error_out;
    }

    D(bug("[MESA3DGL] %s: visible_rp @ 0x%p\n", __func__, ctx->visible_rp));
    pscreen_tags[0].ti_Data = (IPTR)ctx->visible_rp->BitMap;
    D(bug("[MESA3DGL] %s:   _bmap @ 0x%p\n", __func__, pscreen_tags[0].ti_Data));

    MESA3DGLStandardInit(ctx, tagList);

    if (share)
    {
        /* Objects can be shared only inside one pipe screen, so the new
         * context uses the driver and the frontend screen of the other. */
        if (!share->st || !share->stmanager || !share->screen_users)
        {
            bug("%s: ERROR - GLA_ShareContext is not a usable context\n", __func__);
            goto error_out;
        }
        ctx->driver = share->driver;
        ctx->stmanager = share->stmanager;
        ctx->screen_users = share->screen_users;
        Forbid();
        (*ctx->screen_users)++;
        Permit();
    }
    else
    {
        pscreen_tags[2].ti_Data = (IPTR)gallium_core_get_api();

        if (CreatePipeV(pscreen_tags))
        {
            pscreen = CreatePipeScreen(ctx->driver);

            if (!pscreen)
            {
                bug("%s: ERROR -  failed to create gallium pipe screen\n", __func__);
                goto error_out;
            }
        }
        else
        {
            bug("%s: ERROR -  failed to create gallium pipe\n", __func__);
            goto error_out;
        }

        D(bug("[MESA3DGL] %s: pipe screen @ 0x%p\n", __func__, pscreen));
        D(bug("[MESA3DGL] %s: pipe driver @ 0x%p\n", __func__, ctx->driver));

        if (!(ctx->stmanager = MESA3DGLNewStManager(pscreen)))
        {
            bug("%s: ERROR - failed to create ST Manager\n", __func__);
            DestroyPipeScreen(ctx->driver, pscreen);
#if (0)
            DestroyPipe(ctx->driver);
#endif
            goto error_out;
        }

        if (!(ctx->screen_users = (ULONG *)AllocVec(sizeof(ULONG), MEMF_PUBLIC | MEMF_CLEAR)))
        {
            bug("%s: ERROR - failed to allocate the screen user count\n", __func__);
            goto error_out;
        }
        *ctx->screen_users = 1;
    }

    D(bug("[MESA3DGL] %s: ST Manager @ 0x%p \n", __func__, ctx->stmanager));

    if (!MESA3DGLFillVisual(&ctx->stvis, ctx->stmanager->screen, ctx->BitsPerPixel, tagList))
    {
        bug("%s: ERROR -  failed to fill ST Visual\n", __func__);
        goto error_out;
    }

    ctx->swap_interval = GetTagData(GLA_SwapInterval, 0, tagList) ? 1 : 0;

    if (GetTagData(GLA_ContextProfile, GLA_PROFILE_COMPAT, tagList) == GLA_PROFILE_CORE)
    {
        attribs.profile = API_OPENGL_CORE;
        attribs.major = GetTagData(GLA_ContextMajorVersion, 3, tagList);
        attribs.minor = GetTagData(GLA_ContextMinorVersion, 2, tagList);
        if (attribs.major < 3 || (attribs.major == 3 && attribs.minor < 2))
        {
            attribs.major = 3;
            attribs.minor = 2;
        }
    }
    else
    {
        attribs.profile = API_OPENGL_COMPAT;
        attribs.major = GetTagData(GLA_ContextMajorVersion, 1, tagList);
        attribs.minor = GetTagData(GLA_ContextMinorVersion, 0, tagList);
    }
    attribs.visual = ctx->stvis;

    /* driconf defaults (driinfo_gallium.h) - we have no driconf, so the
     * options struct would otherwise be all-false. Without the compressed
     * fallback a driver lacking RGTC (v3d) fails compute_version()'s GL 3.0
     * test and gets pinned at GL 2.1. */
    attribs.options.allow_compressed_fallback = TRUE;

    ctx->st = st_api_create_context(ctx->stmanager, &attribs, &st_error, share ? share->st : NULL);
    if (!ctx->st)
    {
        bug("%s: ERROR -  failed to create mesa state tracker context\n", __func__);
        goto error_out;
    }
    /* for glAGetCurrentContext() */
    ctx->st->frontend_context = ctx;

    ctx->framebuffer = MESA3DGLNewFrameBuffer(ctx, &ctx->stvis);

    if (!ctx->framebuffer)
    {
        bug("%s: ERROR -  failed to create frame buffer\n", __func__);
        goto error_out;
    }

    return (GLAContext)ctx;

error_out:
    if (ctx->st) st_destroy_context(ctx->st);
    MESA3DGLReleaseScreen(ctx);
    MESA3DGLFreeContext(ctx);
    return (GLAContext)NULL;
}
