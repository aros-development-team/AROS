/*
    Copyright (C) 2009-2026, The AROS Development Team. All rights reserved.
*/

#include <aros/debug.h>

#include "util/os_misc.h"
#include "util/os_time.h"
#include "pipe/p_context.h"
#include "pipe/p_defines.h"
#include "pipe/p_screen.h"
#include "pipe/p_state.h"

#include "util/u_inlines.h"


#include <proto/exec.h>
#include <proto/gallium.h>

#include "mesa3dgl_types.h"
#include "mesa3dgl_support.h"
#include "mesa3dgl_gallium.h"



/* Flush, then show the rectangle (x, y, w, h) of the back buffer: blitted,
 * or the whole buffer flipped when it is scanned out */
static VOID MESA3DGLSwap(struct mesa3dgl_context *_ctx, struct mesa3dgl_drawable *d,
    LONG x, LONG y, LONG w, LONG h)
{
    D(bug("[MESA3DGL] %s()\n", __func__));

    if (d->framebuffer->render_resource)
    {
        struct pipe_context *pipe = _ctx->st->pipe;
        struct pipe_resource *zs =
            d->framebuffer->textures[ST_ATTACHMENT_DEPTH_STENCIL];

        /* Depth/stencil is undefined after a swap: invalidate it before
         * the flush, so a tiler skips storing it (as Mesa's DRI does). */
        if (zs && pipe->invalidate_resource)
            pipe->invalidate_resource(pipe, zs);

        /* Flush rendering cache before blitting / flipping. ST_FLUSH_FRONT
         * also marks the framebuffer state dirty, so the next draw
         * revalidates the drawable and picks up a swapped attachment. */
        struct pipe_fence_handle *fence = NULL;
        struct pipe_screen *screen = pipe->screen;

        st_context_flush(_ctx->st, ST_FLUSH_FRONT, &fence, NULL, NULL);

        /* The frame must be complete before it is shown. The blit below
         * reads it back through the driver's own context, which can only
         * wait for work this context has already submitted (a driver that
         * flushes asynchronously - zink - may still hold the frame here);
         * a flip shows the buffer as it is, and a driver that synchronises
         * explicitly (NVK) does not hold the display back for the GPU.
         * Wait for the flush's fence first. */
        if (fence)
        {
            screen->fence_finish(screen, NULL, fence, OS_TIMEOUT_INFINITE);
            screen->fence_reference(screen, &fence, NULL);
        }

        /* An offscreen target is read back with glReadPixels, never shown */
        if (d->offscreen_bm)
            return;

        if (d->framebuffer->scanout)
        {
            /* 3D scan-out: the rendered buffer is flipped onto the window
             * by the display (plane or compositor blit); the next buffer
             * becomes the render target. */
            MESA3DGLScanoutSwap(_ctx);
        }
        else
        {
            /* gallium.library tries the whole-window DisplayResourceRP method
             * first (vc4 presents zero-copy there) and falls back to the
             * per-cliprect DisplayResource loop (softpipe). */
            BltPipeResourceRastPort(d->driver, d->framebuffer->render_resource, x, y,
                d->visible_rp, d->left + x, d->top + y, w, h);
        }
    }


    MESA3DGLCheckAndUpdateBufferSize(d);
}

/*****************************************************************************

    NAME */

      void glASwapBuffers(

/*  SYNOPSIS */
      GLAContext ctx)

/*  FUNCTION
        Swaps the back with front buffers. MUST BE used to display the effect
        of rendering onto the target RastPort, since GLA always work in
        double buffer mode.

    INPUTS
        ctx - GL rendering context on which swap is to be performed.

    RESULT

    NOTES
        Only the visible parts of the window are updated. Covered parts keep
        their old contents, also in a smart refresh window, which gets no
        refresh message when they are uncovered. Use a simple refresh window
        and swap again on IDCMP_REFRESHWINDOW.

    BUGS

    INTERNALS

    HISTORY

*****************************************************************************/
{
    struct mesa3dgl_context *_ctx = (struct mesa3dgl_context *)ctx;
    /* The drawable the context draws to now (its own one after
     * glAMakeCurrent, an EGL surface's after glAMakeCurrentDrawables). */
    struct mesa3dgl_drawable *d = _ctx ? _ctx->draw : NULL;

    if (d)
        MESA3DGLSwap(_ctx, d, 0, 0, d->framebuffer->width, d->framebuffer->height);
}

/*****************************************************************************

    NAME */

      void glASwapBuffersRect(

/*  SYNOPSIS */
      GLAContext ctx,
      LONG x,
      LONG y,
      LONG width,
      LONG height)

/*  FUNCTION
        As glASwapBuffers(), but shows only a rectangle of the back buffer;
        the rest of the target keeps what it has. A context shown as a
        display plane (scan-out) flips the whole buffer.

    INPUTS
        ctx    - GL rendering context on which swap is to be performed.
        x, y   - top left corner of the rectangle, in the drawable with
                 (0, 0) at its top left (not GL's bottom left).
        width, height - size of the rectangle; clipped to the drawable.

    RESULT

    NOTES
        Covered parts of the window are not updated, see glASwapBuffers().
        When they are uncovered, present them again, even if they have not
        changed since the last swap.

    SEE ALSO
        glASwapBuffers()

*****************************************************************************/
{
    struct mesa3dgl_context *_ctx = (struct mesa3dgl_context *)ctx;
    struct mesa3dgl_drawable *d = _ctx ? _ctx->draw : NULL;
    LONG fw, fh;

    if (!d)
        return;
    fw = d->framebuffer->width;
    fh = d->framebuffer->height;

    if (x < 0) { width += x; x = 0; }
    if (y < 0) { height += y; y = 0; }
    if (width > fw - x) width = fw - x;
    if (height > fh - y) height = fh - y;
    if (width <= 0 || height <= 0)
        return;

    MESA3DGLSwap(_ctx, d, x, y, width, height);
}
