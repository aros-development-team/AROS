/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    ZuneGfx Library - OpenGL Backend Core

    This file implements the core OpenGL rendering backend for ZuneGfx:
    backend lifecycle, availability checks, context switching, pixel access,
    batching, blitting, and DrawingBoard management.

    Drawing primitives are in opengl_drawing.c.
    Shader management is in opengl_shaders.c.
    FBO management is in opengl_fbo.c.
    GL context management is in opengl_context.c.
    Sync/blit helpers are in opengl_sync.c.
    Pixel buffer utilities are in opengl_pixel_utils.c.
    Global variable definitions are in opengl_globals.c.
*/

#include "opengl_intern.h"
#include "../cybergfx/cybergfx_backend.h"

/* Forward declarations for static functions */
static ULONG OpenGLGetCapabilities(void);

/*****************************************************************************/
/* Library/Capability Checking                                               */
/*****************************************************************************/

/*
 * OpenGL_CheckLibrary - Verify GL library is available
 *
 * The gl.library is opened centrally in DetectLibraries() (zunegfx_core.c).
 * This function just checks if it's available and stores a reference.
 *
 * Returns TRUE if library is available.
 */
BOOL OpenGL_CheckLibrary(OpenGLPrivateData *priv)
{
    if (!priv) {
        return FALSE;
    }

    /* GLBase is opened in DetectLibraries() */
    if (GLBase) {
        priv->GLBase = GLBase;
        priv->gl_available = TRUE;
        return TRUE;
    }

    priv->gl_available = FALSE;
    return FALSE;
}

/*****************************************************************************/
/* Backend Lifecycle                                                         */
/*****************************************************************************/

static BOOL OpenGLInitBackend(ZuneBackendContext *ctx)
{
    OpenGLPrivateData *priv;

    if (!ctx) {
        return FALSE;
    }

    /* Allocate private data */
    priv = AllocVec(sizeof(OpenGLPrivateData), MEMF_PUBLIC | MEMF_CLEAR);
    if (!priv) {
        return FALSE;
    }

    /* Check if GL library is available (opened in DetectLibraries) */
    if (!OpenGL_CheckLibrary(priv)) {
        FreeVec(priv);
        return FALSE;
    }

    /* Initialize global context state */
    priv->gl_context = NULL;
    priv->context_created = FALSE;
    priv->current_window = NULL;
    priv->current_width = 0;
    priv->current_height = 0;

    /* Mark as initialized */
    priv->initialized = TRUE;

    InitSemaphore(&priv->lock);
    NewMinList(&priv->canvases);

    /* Store private data in context AND global pointer */
    ctx->private_data = priv;
    g_opengl_priv = priv;  /* Global access for drawing functions */

    ctx->capabilities = BACKEND_CAP_BASIC |
                        BACKEND_CAP_OPENGL |
                        BACKEND_CAP_HARDWARE |
                        BACKEND_CAP_BLENDING |
                        BACKEND_CAP_ANTIALIASING |
                        BACKEND_CAP_TEXTURES;
    ctx->initialized = TRUE;

    /* The master context and shaders; failing, retried at the first window */
    OpenGL_PreInitializeShaders();

    return TRUE;
}

static void OpenGLCleanupBackend(ZuneBackendContext *ctx)
{

    if (!ctx || !ctx->private_data) {
        return;
    }

    OpenGLPrivateData *priv = (OpenGLPrivateData *)ctx->private_data;

    OpenGL_MakeCurrentForCleanup();

    /* Destroy VBO before destroying the GL context */
    OpenGL_DestroyQuadVBO();
    OpenGL_CleanupRaster();
    OpenGL_BatchCleanup();
    OpenGL_FreeCanvases(NULL);

    /* Destroy shaders before destroying the GL context */
    OpenGL_DestroyShaders();

    /* Destroy the master context if it exists */
    if (priv->master_context) {
        glADestroyContext((GLAContext)priv->master_context);
        /* If global context is the same as master (promoted), clear it too */
        if (priv->gl_context == priv->master_context) {
            priv->gl_context = NULL;
            priv->context_created = FALSE;
        }
        priv->master_context = NULL;
        priv->master_context_created = FALSE;
        priv->gl_current = NULL;
    }

    /* Destroy the global GL context if it exists and is separate from master */
    if (priv->gl_context) {
        glADestroyContext((GLAContext)priv->gl_context);
        priv->gl_context = NULL;
        priv->context_created = FALSE;
        priv->gl_current = NULL;
    }

    /* GL library is closed centrally in CleanupZuneGfx() */
    priv->GLBase = NULL;
    priv->gl_available = FALSE;

    /* Clear global pointer */
    g_opengl_priv = NULL;

    /* Free private data */
    FreeVec(priv);
    ctx->private_data = NULL;
    ctx->initialized = FALSE;
}

/*****************************************************************************/
/* Availability and Compatibility                                            */
/*****************************************************************************/

static BOOL OpenGLIsAvailable(void)
{
    /* Opened at first use, not with zunegfx: it loads all of Mesa */
    if (!GLBase && !g_opengl_available_checked)
        GLBase = OpenLibrary("gl.library", 20);

    if (GLBase != NULL) {
        g_opengl_available_cached = TRUE;
        g_opengl_available_checked = TRUE;
        return TRUE;
    }

    /* Return cached FALSE result if already checked and still not available */
    if (g_opengl_available_checked) {
        return g_opengl_available_cached;
    }

    /*
     * Check if GLBase was opened in DetectLibraries().
     */
    g_opengl_available_cached = (GLBase != NULL);
    g_opengl_available_checked = TRUE;
    return g_opengl_available_cached;
}

static BOOL OpenGLIsCompatible(struct RenderContext *rctx)
{
    if (!rctx) {
        /* NULL rctx means checking general compatibility */
        return OpenGLIsAvailable();
    }

    D(bug("[ZuneGfx:OpenGL] IsCompatible: rctx=%p window=%p target_board=%p\n",
          rctx, rctx->window, rctx->target_board));
    if (rctx->target_board) {
        D(bug("[ZuneGfx:OpenGL] IsCompatible: board->parent_window=%p\n",
              rctx->target_board->parent_window));
    }

    /*
     * NEW ARCHITECTURE: OpenGL compatibility is based on having a Window.
     *
     * OpenGL requires a Window to create a GL context. The RenderContext should
     * have rctx->window set (via ZuneCreateRenderContextForWindow) for OpenGL to work.
     *
     * With the new architecture:
     * - RenderContext is bound to a Window (required for GL context)
     * - DrawingBoards always have BitMap (for legacy compatibility)
     * - OpenGL adds FBO to DrawingBoard for accelerated rendering
     * - Switching targets uses glBindFramebuffer() (fast)
     */

    /* Check if RenderContext has a window - required for GL context */
    if (rctx->window) {
        return TRUE;
    }

    /* Legacy path: Check for DrawingBoard with parent_window */
    if (rctx->target_board && rctx->target_board->parent_window) {
        return TRUE;
    }

    /* No Window means we can't create a GL context - fall back to CyberGraphics */
    return FALSE;
}

static ULONG OpenGLGetCapabilities(void)
{
    if (!OpenGLIsAvailable()) {
        return 0;
    }

    return BACKEND_CAP_BASIC |
           BACKEND_CAP_OPENGL |
           BACKEND_CAP_HARDWARE |
           BACKEND_CAP_BLENDING |
           BACKEND_CAP_ANTIALIASING |
           BACKEND_CAP_TEXTURES;
}

static ULONG OpenGLGetPixelFormat(struct BitMap *bitmap)
{
    /* OpenGL backend uses CyberGfx bitmaps as backing store */
    if (CyberGfxBase && bitmap) {
        return GetCyberMapAttr(bitmap, CYBRMATTR_PIXFMT);
    }
    return 0;
}

/*****************************************************************************/
/* Context Switching Helpers                                                 */
/*****************************************************************************/

/*
 * OpenGL_SwitchToWindow - Switch the GL context to render to a different window
 *
 * Retargets the single global context with glASetRast().
 *
 * Returns TRUE if switch was successful.
 */
BOOL OpenGL_SwitchToWindow(struct RenderContext *rctx)
{
    struct Window *window = NULL;
    struct RastPort *rastport;

    if (!rctx || !g_opengl_priv) {
        return FALSE;
    }

    /* Get the target window */
    if (rctx->target_rastport) {
        rastport = rctx->target_rastport;
        if (rastport->Layer && rastport->Layer->Window) {
            window = (struct Window *)rastport->Layer->Window;
        }
    }

    return window ? OpenGL_TargetWindow(window) : FALSE;
}

/*
 * The context on the window's inner area, its canvas bound
 */
BOOL OpenGL_TargetWindow(struct Window *window)
{
    UWORD width, height;

    if (!g_opengl_priv) {
        return FALSE;
    }

    /* Calculate window dimensions */
    width = window->Width - window->BorderLeft - window->BorderRight;
    height = window->Height - window->BorderTop - window->BorderBottom;

    /* Ensure global context exists (creates it if this is the first window) */
    if (!OpenGL_EnsureGlobalContext(window)) {
        return FALSE;
    }

    /* Check if we need to switch targets (including from DrawingBoard to Window) */
    if (g_opengl_priv->current_target_type != OPENGL_TARGET_WINDOW ||
        g_opengl_priv->current_window != window ||
        g_opengl_priv->current_width != width ||
        g_opengl_priv->current_height != height ||
        (g_fbo_available && !g_opengl_priv->canvas)) {

        struct TagItem setrast_tags[7];

        OpenGL_WindowTags(setrast_tags, window);

        /* Switch render target */
        glASetRast((GLAContext)g_opengl_priv->gl_context, setrast_tags);

        /* Update state */
        g_opengl_priv->current_target_type = OPENGL_TARGET_WINDOW;
        g_opengl_priv->current_window = window;
        g_opengl_priv->current_board = NULL;
        g_opengl_priv->current_width = width;
        g_opengl_priv->current_height = height;
        g_opengl_priv->origin_x = window->BorderLeft;
        g_opengl_priv->origin_y = window->BorderTop;

        /* Make context current (may be needed after SetRast) */
        glAMakeCurrent((GLAContext)g_opengl_priv->gl_context);

        /* Draw into the window's canvas; without FBOs, straight into GL's buffer */
        g_opengl_priv->canvas = OpenGL_WindowCanvas(window, width, height);
        if (!g_opengl_priv->canvas && glBindFramebuffer_ptr) {
            glBindFramebuffer_ptr(GL_FRAMEBUFFER, 0);
        }

        /* Re-setup orthographic projection for new dimensions */
        OpenGL_SetupOrthoProjection(width, height);
    }

    return TRUE;
}

/*****************************************************************************/
/* Window Canvases                                                           */
/*****************************************************************************/

struct OpenGLCanvas
{
    struct MinNode node;
    struct Window *window;
    OpenGLFBOData *fbo;
};

/*
 * The window's canvas, bound, sized to its inner area. A new one starts as
 * what the window shows. NULL without FBOs.
 */
OpenGLFBOData *OpenGL_WindowCanvas(struct Window *window, UWORD width, UWORD height)
{
    struct OpenGLCanvas *c;
    BOOL fresh = FALSE;

    if (!g_fbo_available)
        return NULL;

    ForeachNode(&g_opengl_priv->canvases, c)
        if (c->window == window)
            break;
    if (!c->node.mln_Succ)
    {
        if (!(c = AllocVec(sizeof(*c), MEMF_ANY | MEMF_CLEAR)))
            return NULL;
        c->window = window;
        AddTail((struct List *)&g_opengl_priv->canvases, (struct Node *)c);
    }
    if (c->fbo && (c->fbo->width != width || c->fbo->height != height))
    {
        OpenGL_DestroyFBO(c->fbo);
        c->fbo = NULL;
    }
    if (!c->fbo)
    {
        if (!(c->fbo = OpenGL_CreateFBO(width, height)))
            return NULL;
        fresh = TRUE;
    }
    if (!OpenGL_BindFBO(c->fbo))
        return NULL;
    if (fresh)
        OpenGL_UploadRastPortToFBO(window->RPort, window->BorderLeft, window->BorderTop, width, height);
    return c->fbo;
}

/* Frees the canvas of window, or of every window with NULL */
void OpenGL_FreeCanvases(struct Window *window)
{
    struct OpenGLCanvas *c, *next;

    if (!g_opengl_priv)
        return;
    ForeachNodeSafe(&g_opengl_priv->canvases, c, next)
    {
        if (window && c->window != window)
            continue;
        if (c->fbo == g_opengl_priv->canvas)
        {
            g_opengl_priv->canvas = NULL;
            g_opengl_priv->current_target_type = OPENGL_TARGET_NONE;
        }
        if (c->fbo)
            OpenGL_DestroyFBO(c->fbo);
        Remove((struct Node *)c);
        FreeVec(c);
    }
}

/*
 * OpenGL_SwitchToDrawingBoard - Switch the global GL context to render to a DrawingBoard
 *
 * Uses FBO binding to switch the render target to an off-screen DrawingBoard.
 *
 * Returns TRUE if switch was successful.
 */
BOOL OpenGL_SwitchToDrawingBoard(struct RenderContext *rctx)
{
    struct DrawingBoard *board;
    OpenGLFBOData *fbo;

    if (!rctx || !rctx->target_board || !g_opengl_priv) {
        return FALSE;
    }

    board = rctx->target_board;

    /*
     * CRITICAL: Ensure the global context is current before any GL operations.
     * Another application/compositor may have made a different context current.
     * FBOs are per-context, so we MUST use the same context that created the FBO.
     */
    if (g_opengl_priv->context_created) {
        OpenGL_MakeCurrent();
    }

    /*
     * FBO-based DrawingBoard switching
     *
     * Instead of using glASetRast (which causes crashes when switching between
     * targets with different dimensions), we use FBOs:
     * - Each DrawingBoard gets its own FBO
     * - Switching is done via glBindFramebuffer (very fast)
     * - No internal Mesa framebuffer reallocation needed
     */
    if (board->width == 0 || board->height == 0) {
        return FALSE;
    }

    /*
     * We need a GL context before we can create/use FBOs.
     * If no context exists yet, we need to create one first.
     * This requires a window - check multiple sources:
     * 1. DrawingBoard's parent_window (set by user)
     * 2. RenderContext's target_rastport Layer->Window
     */
    if (!g_opengl_priv->context_created) {
        struct Window *window = NULL;

        /* First, check if DrawingBoard has a parent_window set */
        if (board->parent_window) {
            window = board->parent_window;
        }
        /* Otherwise, try to get window from RenderContext's target_rastport */
        else if (rctx->target_rastport && rctx->target_rastport->Layer && rctx->target_rastport->Layer->Window) {
            window = (struct Window *)rctx->target_rastport->Layer->Window;
        }

        if (window) {
            /* Create context for the window */
            if (!OpenGL_EnsureGlobalContext(window)) {
                return FALSE;
            }
        } else {
            /* No window available - DrawingBoards require a window for GL context */
            return FALSE;
        }
    }

    /* Check if FBO support is available */
    if (!g_fbo_available) {
        /*
         * FBO not available (e.g., SoftPipe renderer).
         *
         * The legacy glASetRast method doesn't work reliably for off-screen
         * DrawingBoards because Mesa/SoftPipe can only render to window
         * RastPorts, not arbitrary bitmaps.
         *
         * Return FALSE to trigger fallback to CyberGfx/software rendering
         * for DrawingBoard operations. This ensures rendering actually works.
         */
        D(bug("[ZuneGfx:OpenGL] SwitchToDrawingBoard: FBO not available, fallback to CyberGfx\n"));
        return FALSE;
    }

    /* Get or create FBO for this DrawingBoard */
    fbo = (OpenGLFBOData *)board->backend_data;

    if (!fbo) {
        /* Create FBO for this DrawingBoard */
        fbo = OpenGL_CreateFBO(board->width, board->height);
        if (!fbo) {
            return FALSE;
        }

        /* Store FBO in DrawingBoard */
        board->backend_data = fbo;
    }

    /* Check if we need to switch to this FBO */
    if (g_opengl_priv->current_target_type != OPENGL_TARGET_DRAWINGBOARD ||
        g_opengl_priv->current_board != board) {

        D(bug("[ZuneGfx:OpenGL] SwitchToDrawingBoard: Binding FBO %u (was target_type=%d)\n",
              fbo->fbo_id, g_opengl_priv->current_target_type));

        /* Bind the FBO - this is much faster than glASetRast! */
        if (!OpenGL_BindFBO(fbo)) {
            D(bug("[ZuneGfx:OpenGL] SwitchToDrawingBoard: BindFBO FAILED\n"));
            return FALSE;
        }

        /* Update state */
        g_opengl_priv->current_target_type = OPENGL_TARGET_DRAWINGBOARD;
        g_opengl_priv->current_board = board;
        g_opengl_priv->current_window = NULL;
        g_opengl_priv->current_width = board->width;
        g_opengl_priv->current_height = board->height;
        g_opengl_priv->origin_x = 0;
        g_opengl_priv->origin_y = 0;
    } else {
        D(bug("[ZuneGfx:OpenGL] SwitchToDrawingBoard: Already on same board, just reset projection\n"));
        /*
         * Already on the same DrawingBoard - FBO is already bound.
         * However, we must ensure viewport and projection are correct,
         * as they may have been modified by other GL operations
         * (e.g., ZuneReload's texture drawing or window resize).
         *
         * This is a lightweight operation compared to full FBO binding,
         * but ensures rendering uses correct coordinate system.
         */
        glViewport(0, 0, fbo->width, fbo->height);
        glMatrixMode(GL_PROJECTION);
        glLoadIdentity();
        glOrtho(0, fbo->width, fbo->height, 0, -1, 1);
        glMatrixMode(GL_MODELVIEW);
        glLoadIdentity();
    }

    /* The CPU drew into the bitmap since: start from there */
    if (fbo->stale) {
        OpenGL_UploadRastPortToFBO(board->rastport, 0, 0, board->width, board->height);
        fbo->stale = FALSE;
    }

    return TRUE;
}

/*
 * Blending is on with straight alpha unless a draw says otherwise. Only
 * window switches used to set it, so a DrawingBoard inherited whatever the
 * last draw left behind. Pass-through so it wraps the switch result.
 */
static BOOL OpenGL_SetDefaultBlend(BOOL switched)
{
    if (switched) {
        glEnable(GL_BLEND);
        glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    }
    return switched;
}

/*
 * OpenGL_SwitchToTarget - Unified function to switch GL context to any target
 *
 * Determines if the RenderContext targets a Window or DrawingBoard and calls
 * the appropriate switching function.
 *
 * Returns TRUE if switch was successful.
 */
BOOL OpenGL_SwitchToTarget(struct RenderContext *rctx)
{
    if (!rctx || !g_opengl_priv) {
        return FALSE;
    }

    /*
     * Batched geometry carries no target of its own - it lands in whatever
     * framebuffer is bound when the flush happens. Draw it into the target it
     * was recorded for before binding a different one.
     */
    if (rctx->target_board) {
        /* While the CPU holds the pixels, CyberGraphics draws into them */
        if (rctx->target_board->pixels_locked) {
            return FALSE;
        }
        if (g_opengl_priv->current_target_type != OPENGL_TARGET_DRAWINGBOARD ||
            g_opengl_priv->current_board != rctx->target_board) {
            OpenGL_BatchFlush(rctx);
            OpenGL_StageFlush();
        }
        return OpenGL_SetDefaultBlend(OpenGL_SwitchToDrawingBoard(rctx)) &&
               (OpenGL_ApplyClip(rctx), TRUE);
    }

    {
        struct Window *window = NULL;

        if (rctx->target_rastport && rctx->target_rastport->Layer) {
            window = (struct Window *)rctx->target_rastport->Layer->Window;
        }
        if (g_opengl_priv->current_target_type != OPENGL_TARGET_WINDOW ||
            g_opengl_priv->current_window != window) {
            OpenGL_BatchFlush(rctx);
            OpenGL_StageFlush();
        }
    }

    /* Otherwise it's a Window-based RastPort */
    return OpenGL_SetDefaultBlend(OpenGL_SwitchToWindow(rctx)) &&
           (OpenGL_ApplyClip(rctx), TRUE);
}

/*
 * Set up 2D orthographic projection for pixel-perfect rendering
 */
void OpenGL_SetupOrthoProjection(UWORD width, UWORD height)
{

    /* Set viewport to full render area */
    glViewport(0, 0, width, height);

    /* Set up orthographic projection */
    glMatrixMode(GL_PROJECTION);
    glLoadIdentity();
    /* Y-axis flipped: the top at the top, in the target's drawing coordinates */
    glOrtho(g_opengl_priv->origin_x, g_opengl_priv->origin_x + width,
            g_opengl_priv->origin_y + height, g_opengl_priv->origin_y, -1, 1);

    glMatrixMode(GL_MODELVIEW);
    glLoadIdentity();

    /* Enable blending for alpha */
    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);

    /* Disable depth test for 2D */
    glDisable(GL_DEPTH_TEST);
}

/*
 * Set current GL color from InternalColor
 */
void OpenGL_SetColor(struct InternalColor *color)
{
    if (!color) {
        glColor4f(1.0f, 1.0f, 1.0f, 1.0f);
        return;
    }

    glColor4ub(color->r, color->g, color->b, color->a);
}

/*****************************************************************************/
/* Direct Pixel Access                                                       */
/*****************************************************************************/

/*
 * A locked board is the bitmap's, as with CyberGraphics: what GL drew is
 * copied out first, and copied back in before GL draws again.
 */
static BOOL OpenGL_Lock(struct RenderContext *rctx);
static void OpenGL_Unlock(BOOL locked);

static APTR OpenGLLockPixels(struct DrawingBoard *board, ULONG *pitch_out)
{
    BOOL locked, synced;

    if (!board) {
        return NULL;
    }
    locked = OpenGL_Lock(NULL);
    synced = OpenGL_SyncBoard(board);
    OpenGL_Unlock(locked);
    return synced ? cybergfx_backend_ops.LockPixels(board, pitch_out) : NULL;
}

static void OpenGLUnlockPixels(struct DrawingBoard *board)
{
    OpenGLFBOData *fbo;
    BOOL locked;

    if (!board || !board->pixels_locked) {
        return;
    }
    cybergfx_backend_ops.UnlockPixels(board);
    locked = OpenGL_Lock(NULL);
    if ((fbo = (OpenGLFBOData *)board->backend_data)) {
        fbo->stale = TRUE;
    }
    OpenGL_Unlock(locked);
}

static ULONG OpenGLGetPixel(struct DrawingBoard *board, WORD x, WORD y)
{
    return cybergfx_backend_ops.GetPixel(board, x, y);
}

static void OpenGLSetPixel(struct DrawingBoard *board, WORD x, WORD y,
                           struct InternalColor *color)
{
    cybergfx_backend_ops.SetPixel(board, x, y, color);
}

/*****************************************************************************/
/* Batching Operations                                                       */
/*****************************************************************************/

static void OpenGLBeginBatch(struct RenderContext *rctx)
{
    if (!rctx)
        return;

    rctx->batching_enabled = TRUE;

    /* Initialize geometry batch buffer on first use */
    OpenGL_BatchInit(rctx);
}

static void OpenGLEndBatch(struct RenderContext *rctx)
{
    if (!rctx) {
        return;
    }

    /* Flush accumulated geometry first */
    OpenGL_BatchFlush(rctx);

    rctx->batching_enabled = FALSE;

    /* Flush GL commands; ZunePresent() shows them */
    if (g_opengl_priv && g_opengl_priv->gl_context) {
        glFlush();
    }
}

static void OpenGLFlushBatch(struct RenderContext *rctx)
{
    if (!rctx) {
        return;
    }

    /* Flush accumulated geometry */
    OpenGL_BatchFlush(rctx);

    /* Flush GL commands to the pipeline. */
    if (g_opengl_priv && g_opengl_priv->gl_context) {
        glFlush();
    }
}

static BOOL OpenGLIsBatching(struct RenderContext *rctx)
{
    if (!rctx) {
        return FALSE;
    }
    return rctx->batching_enabled;
}

/*****************************************************************************/
/* Blitting Operations                                                       */
/*****************************************************************************/

static void OpenGLBlitRenderContexts(struct RenderContext *source,
                                  struct RenderContext *dest, WORD src_x,
                                  WORD src_y, WORD dest_x, WORD dest_y,
                                  UWORD width, UWORD height)
{
    struct DrawingBoard *src_board, *dst_board;

    if (!source || !dest) {
        return;
    }

    src_board = source->target_board;
    dst_board = dest->target_board;

    /*
     * ZERO-COPY PATH: Both source and destination are DrawingBoards with FBOs
     *
     * This is the optimal case - we can blit directly from one FBO texture
     * to another FBO without involving the CPU at all. All data stays on GPU.
     */
    if (src_board && src_board->backend_data &&
        dst_board && dst_board->backend_data &&
        g_fbo_available) {

        OpenGLFBOData *src_fbo = (OpenGLFBOData *)src_board->backend_data;
        OpenGLFBOData *dst_fbo = (OpenGLFBOData *)dst_board->backend_data;

        if (src_fbo->valid && dst_fbo->valid && !src_fbo->stale && !dst_fbo->stale) {
            OpenGL_BlitFBOToFBO(src_board, dst_board,
                                src_x, src_y, dest_x, dest_y, width, height);
            return;
        }
    }

    /*
     * FALLBACK PATH: Use software blitting via CyberGfx
     *
     * This handles cases where:
     * - Source or destination is a Window (not DrawingBoard)
     * - FBOs are not available
     * - One or both boards don't have valid FBO data
     */

    /* Both bitmaps have to be current; the destination's FBO then is not */
    OpenGL_SyncBoard(src_board);
    OpenGL_SyncBoard(dst_board);
    if (dst_board && dst_board->backend_data) {
        ((OpenGLFBOData *)dst_board->backend_data)->stale = TRUE;
    }

    /* Use BltBitMapRastPort for the actual blit if both have rastports */
    if (src_board && src_board->rastport && src_board->rastport->BitMap &&
        dst_board && dst_board->rastport && dst_board->rastport->BitMap) {

        BltBitMapRastPort(src_board->rastport->BitMap,
                          src_x, src_y,
                          dst_board->rastport,
                          dest_x, dest_y,
                          width, height,
                          0xC0);  /* Copy */
    }
}

static void OpenGLBlitToScreen(struct RenderContext *source,
                               struct RastPort *screen_rp, WORD src_x,
                               WORD src_y, WORD dest_x, WORD dest_y,
                               UWORD width, UWORD height)
{
    struct DrawingBoard *board;
    OpenGLFBOData *fbo;

    if (!source || !screen_rp) {
        return;
    }

    board = source->target_board;

    /*
     * FBO-based software blitting
     *
     * If this DrawingBoard has an FBO, we need to:
     * 1. Bind the FBO to read from it
     * 2. Read pixels using glReadPixels
     * 3. Write pixels to the destination RastPort
     *
     * If no FBO, just swap buffers (window rendering path).
     */
    if (board && board->backend_data && g_fbo_available) {
        UBYTE *pixelbuffer;
        UBYTE *flipped_buffer;
        ULONG row, src_row, dst_row;

        fbo = (OpenGLFBOData *)board->backend_data;

        if (!CyberGfxBase) {
            return;
        }

        /* Clamp dimensions to FBO size */
        if (src_x + width > fbo->width) width = fbo->width - src_x;
        if (src_y + height > fbo->height) height = fbo->height - src_y;
        if (width == 0 || height == 0) return;

        /* Allocate buffers */
        pixelbuffer = AllocVec(width * height * 4, MEMF_ANY);
        if (!pixelbuffer) {
            return;
        }

        flipped_buffer = AllocVec(width * height * 4, MEMF_ANY);
        if (!flipped_buffer) {
            FreeVec(pixelbuffer);
            return;
        }

        /* Bind the FBO for reading */
        glBindFramebuffer_ptr(GL_FRAMEBUFFER, fbo->fbo_id);

        /* Ensure GL operations are complete */
        glFinish();

        /* Read pixels from FBO */
        glReadPixels(src_x, src_y, width, height, GL_RGBA, GL_UNSIGNED_BYTE, pixelbuffer);

        /* Unbind FBO; the next draw binds its target again */
        glBindFramebuffer_ptr(GL_FRAMEBUFFER, 0);
        g_opengl_priv->current_target_type = OPENGL_TARGET_NONE;

        /*
         * Flip the image vertically because:
         * - OpenGL has Y=0 at bottom
         * - Screen coordinates have Y=0 at top
         */
        for (row = 0; row < height; row++) {
            src_row = row * width * 4;
            dst_row = (height - 1 - row) * width * 4;
            CopyMem(pixelbuffer + src_row, flipped_buffer + dst_row, width * 4);
        }

        /* Write to destination RastPort */
        WritePixelArray(flipped_buffer, 0, 0, width * 4,
                        screen_rp, dest_x, dest_y,
                        width, height, RECTFMT_RGBA);

        FreeVec(flipped_buffer);
        FreeVec(pixelbuffer);
    } else {
        /*
         * No FBO: rendering went directly to window's GL buffer.
         * Just swap buffers to make it visible.
         */
        if (g_opengl_priv && g_opengl_priv->gl_context) {
            OpenGL_PresentWindow();
        }
    }
}

/*****************************************************************************/
/* DrawingBoard Management                                                   */
/*****************************************************************************/

static BOOL OpenGLInitDrawingBoard(struct DrawingBoard *board, struct BitMap *like_bitmap)
{
    /*
     * The bitmap holds what the FBO syncs out, so it has to keep alpha:
     * ARGB32, not the window's format. The FBO itself comes with the first
     * draw, once there is a GL context.
     */
    board->depth = 32;
    board->bitmap = AllocBitMap(board->width, board->height, 32,
                                BMF_CLEAR | BMF_SPECIALFMT | SHIFT_PIXFMT(PIXFMT_ARGB32), NULL);
    board->pixel_format = PIXFMT_ARGB32;
    board->backend_data = NULL;

    return board->bitmap != NULL;
}

void OpenGLCleanupDrawingBoard(struct DrawingBoard *board)
{
    if (!board) {
        return;
    }

    /*
     * Destroy the FBO if one was created for this DrawingBoard
     */
    if (board->backend_data) {
        OpenGLFBOData *fbo = (OpenGLFBOData *)board->backend_data;

        /* We need an active GL context to destroy the FBO */
        if (g_opengl_priv && g_opengl_priv->gl_context) {
            glAMakeCurrent((GLAContext)g_opengl_priv->gl_context);
        }

        OpenGL_DestroyFBO(fbo);
        board->backend_data = NULL;
    }

    /* Clear current board reference if this was it */
    if (g_opengl_priv && g_opengl_priv->current_board == board) {
        g_opengl_priv->current_board = NULL;
        g_opengl_priv->current_target_type = OPENGL_TARGET_NONE;
    }
}

/*****************************************************************************/
/* Locked Entry Points                                                       */
/*****************************************************************************/

/*
 * The library is shared, and every task that draws with GL does so through
 * the one context, batch and stage. An entry point holds the lock from start
 * to end, with the context current for its task.
 *
 * Never with a bitmap locked, though: GL may need the display driver, which
 * a locked bitmap can hold, while another task waits here. A draw into a
 * locked board goes to CyberGraphics without the lock.
 */
static BOOL OpenGL_Lock(struct RenderContext *rctx)
{
    if (!g_opengl_priv || (rctx && rctx->target_board && rctx->target_board->pixels_locked))
        return FALSE;
    ObtainSemaphore(&g_opengl_priv->lock);
    OpenGL_MakeCurrent();
    return TRUE;
}

static void OpenGL_Unlock(BOOL locked)
{
    if (locked)
        ReleaseSemaphore(&g_opengl_priv->lock);
}

/* rctx is the RenderContext argument, or NULL */
/*
 * ZunePresent(): (sx, sy, w, h) of the target - a board's FBO, or the
 * window's canvas in window coordinates, as drawn - to (dx, dy) in the
 * window. One quad into GL's back buffer, then only that rectangle is
 * swapped. FALSE leaves it to the bitmap: a locked board, or one whose
 * bitmap is newer than its FBO.
 */
static BOOL OpenGLPresentDrawingBoard(struct RenderContext *rctx, WORD sx, WORD sy,
                                      WORD dx, WORD dy, UWORD width, UWORD height)
{
    struct DrawingBoard *board = rctx->target_board;
    struct Window *window = rctx->window;
    OpenGLFBOData *src;
    LONG x = sx, y = sy, w = width, h = height;
    UWORD iw, ih;
    GLboolean scissor;

    if (!window || !g_opengl_priv || !g_opengl_priv->gl_context)
        return FALSE;
    if (board)
    {
        src = board->backend_data;
        if (board->pixels_locked || !src || !src->valid || src->stale)
            return FALSE;
    }
    else
    {
        if (!OpenGL_SwitchToTarget(rctx))
            return FALSE;
        src = g_opengl_priv->canvas;        /* NULL: drawn into GL's own buffer */
        x -= window->BorderLeft;
        y -= window->BorderTop;
    }
    if (!OpenGL_TargetWindow(window))
        return FALSE;
    iw = g_opengl_priv->current_width;
    ih = g_opengl_priv->current_height;
    dx -= window->BorderLeft;
    dy -= window->BorderTop;

    /* Clip to the source and the window's inner area */
    if (x < 0) { dx -= x; w += x; x = 0; }
    if (y < 0) { dy -= y; h += y; y = 0; }
    if (dx < 0) { x -= dx; w += dx; dx = 0; }
    if (dy < 0) { y -= dy; h += dy; dy = 0; }
    if (src && w > src->width - x) w = src->width - x;
    if (src && h > src->height - y) h = src->height - y;
    if (w > iw - dx) w = iw - dx;
    if (h > ih - dy) h = ih - dy;
    if (w <= 0 || h <= 0)
        return TRUE;

    if (src)
    {
        /* FBO rows run bottom up */
        GLfloat u0 = (GLfloat)x / src->width, u1 = (GLfloat)(x + w) / src->width;
        GLfloat v0 = 1.0f - (GLfloat)y / src->height, v1 = 1.0f - (GLfloat)(y + h) / src->height;

        scissor = glIsEnabled(GL_SCISSOR_TEST);
        glBindFramebuffer_ptr(GL_FRAMEBUFFER, 0);
        glViewport(0, 0, iw, ih);
        glMatrixMode(GL_PROJECTION);
        glLoadIdentity();
        glOrtho(0, iw, ih, 0, -1, 1);
        glMatrixMode(GL_MODELVIEW);
        glLoadIdentity();
        glDisable(GL_SCISSOR_TEST);
        glDisable(GL_BLEND);
        if (glUseProgram_ptr)
            glUseProgram_ptr(0);
        glEnable(GL_TEXTURE_2D);
        glBindTexture(GL_TEXTURE_2D, src->texture_id);
        glColor4f(1.0f, 1.0f, 1.0f, 1.0f);
        glBegin(GL_QUADS);
        glTexCoord2f(u0, v0); glVertex2i(dx, dy);
        glTexCoord2f(u1, v0); glVertex2i(dx + w, dy);
        glTexCoord2f(u1, v1); glVertex2i(dx + w, dy + h);
        glTexCoord2f(u0, v1); glVertex2i(dx, dy + h);
        glEnd();
        glDisable(GL_TEXTURE_2D);
    }
    glASwapBuffersRect((GLAContext)g_opengl_priv->gl_context, dx, dy, w, h);

    if (src)
    {
        /* Back to the window's canvas */
        if (g_opengl_priv->canvas)
            glBindFramebuffer_ptr(GL_FRAMEBUFFER, g_opengl_priv->canvas->fbo_id);
        OpenGL_SetupOrthoProjection(iw, ih);
        if (scissor)
            glEnable(GL_SCISSOR_TEST);
    }
    return TRUE;
}

#define LOCKED(rctx, name, params, args) \
    static void Locked##name params { BOOL l_ = OpenGL_Lock(rctx); name args; OpenGL_Unlock(l_); }
#define LOCKED_RET(rctx, type, name, params, args) \
    static type Locked##name params \
    { type r_; BOOL l_ = OpenGL_Lock(rctx); r_ = name args; OpenGL_Unlock(l_); return r_; }
/* The same for what does not draw through the stage: the shapes piled up
 * there go first */
#define LOCKED_F(rctx, name, params, args) \
    static void Locked##name params \
    { BOOL l_ = OpenGL_Lock(rctx); OpenGL_StageFlush(); name args; OpenGL_Unlock(l_); }
#define LOCKED_RET_F(rctx, type, name, params, args) \
    static type Locked##name params \
    { type r_; BOOL l_ = OpenGL_Lock(rctx); OpenGL_StageFlush(); r_ = name args; OpenGL_Unlock(l_); return r_; }

#define RECT_ARGS(t) t x, t y, UWORD w, UWORD h
LOCKED_F(c, OpenGLCleanupRenderContext, (struct RenderContext *c), (c))
LOCKED_F(c, OpenGLDrawPixel, (struct RenderContext *c, WORD x, WORD y, struct InternalColor *k, BOOL aa),
       (c, x, y, k, aa))
LOCKED(c, OpenGLDrawLine, (struct RenderContext *c, WORD x0, WORD y0, WORD x1, WORD y1, UWORD w,
                        struct InternalColor *k, BOOL aa), (c, x0, y0, x1, y1, w, k, aa))
LOCKED(c, OpenGLDrawPolyline, (struct RenderContext *c, struct ZunePoint *p, UWORD n, UWORD w,
                            struct InternalColor *k, BOOL aa), (c, p, n, w, k, aa))
LOCKED(c, OpenGLDrawRectangle, (struct RenderContext *c, RECT_ARGS(WORD), UBYTE bw, UBYTE r,
                             struct ZuneBrush *f, struct InternalColor *b, BOOL fill, BOOL aa),
       (c, x, y, w, h, bw, r, f, b, fill, aa))
LOCKED(c, OpenGLDrawCircle, (struct RenderContext *c, WORD x, WORD y, UWORD r, UBYTE bw,
                          struct ZuneBrush *f, struct InternalColor *b, BOOL fill, BOOL aa),
       (c, x, y, r, bw, f, b, fill, aa))
LOCKED(c, OpenGLDrawEllipse, (struct RenderContext *c, RECT_ARGS(WORD), UBYTE bw,
                           struct ZuneBrush *f, struct InternalColor *b, BOOL fill, BOOL aa),
       (c, x, y, w, h, bw, f, b, fill, aa))
LOCKED_F(c, OpenGLClearRenderContext, (struct RenderContext *c, struct InternalColor *k), (c, k))
LOCKED(NULL, OpenGLBeginBatch, (struct RenderContext *c), (c))
LOCKED_F(NULL, OpenGLEndBatch, (struct RenderContext *c), (c))
LOCKED_F(NULL, OpenGLFlushBatch, (struct RenderContext *c), (c))
LOCKED_F(s, OpenGLBlitRenderContexts, (struct RenderContext *s, struct RenderContext *d, WORD sx, WORD sy,
                                  RECT_ARGS(WORD)), (s, d, sx, sy, x, y, w, h))
LOCKED_F(s, OpenGLBlitToScreen, (struct RenderContext *s, struct RastPort *rp, WORD sx, WORD sy,
                            RECT_ARGS(WORD)), (s, rp, sx, sy, x, y, w, h))
LOCKED_F(NULL, OpenGLCleanupDrawingBoard, (struct DrawingBoard *b), (b))
LOCKED_RET_F(c, BOOL, OpenGL_SyncFBOToBitmap, (struct RenderContext *c), (c))
LOCKED_RET_F(c, BOOL, OpenGL_SyncRegionFBOToBitmap, (struct RenderContext *c, RECT_ARGS(WORD)), (c, x, y, w, h))
LOCKED_RET_F(c, BOOL, OpenGLPresentDrawingBoard, (struct RenderContext *c, WORD sx, WORD sy, WORD dx, WORD dy,
                                               UWORD w, UWORD h), (c, sx, sy, dx, dy, w, h))
LOCKED_F(c, OpenGLCopyFromRastPort, (struct RenderContext *c, struct RastPort *rp, WORD sx, WORD sy,
                                RECT_ARGS(WORD)), (c, rp, sx, sy, x, y, w, h))
LOCKED(NULL, OpenGLCleanupTexture, (struct ZuneTexture *t), (t))
LOCKED_F(c, OpenGLDrawTexture, (struct RenderContext *c, struct ZuneTexture *t, RECT_ARGS(WORD),
                           WORD sx, WORD sy, UWORD sw, UWORD sh, struct InternalColor *k),
       (c, t, x, y, w, h, sx, sy, sw, sh, k))
LOCKED_RET(NULL, ULONG, OpenGLGetMaxTextureSize, (void), ())
LOCKED_F(c, OpenGLDrawText, (struct RenderContext *c, WORD x, WORD y, CONST_STRPTR s, UWORD n,
                        struct InternalColor *fg, struct InternalColor *bg), (c, x, y, s, n, fg, bg))
LOCKED(c, OpenGLFillPolygon, (struct RenderContext *c, struct ZunePoint *p, UWORD n, struct ZuneBrush *b,
                           BOOL aa), (c, p, n, b, aa))
LOCKED_RET(NULL, BOOL, OpenGLSetupClipping, (struct RenderContext *c, struct Region *r), (c, r))
LOCKED(NULL, OpenGLClearClipping, (struct RenderContext *c), (c))

/*****************************************************************************/
/* Backend Operations Table                                                  */
/*****************************************************************************/

ZuneBackendOps opengl_backend_ops = {
    .name = OPENGL_BACKEND_NAME,
    .type = BACKEND_OPENGL,
    .GetCapabilities = OpenGLGetCapabilities,

    .InitBackend = OpenGLInitBackend,
    .CleanupBackend = OpenGLCleanupBackend,
    .IsAvailable = OpenGLIsAvailable,
    .IsCompatible = OpenGLIsCompatible,
    .GetPixelFormat = OpenGLGetPixelFormat,

    .InitRenderContext = OpenGLInitRenderContext,
    .CleanupRenderContext = LockedOpenGLCleanupRenderContext,

    .PrepareColor = OpenGLPrepareColor,
    .ReleaseColor = OpenGLReleaseColor,

    .DrawPixel = LockedOpenGLDrawPixel,
    .DrawLine = LockedOpenGLDrawLine,
    .DrawPolyline = LockedOpenGLDrawPolyline,
    .DrawRectangle = LockedOpenGLDrawRectangle,
    .DrawCircle = LockedOpenGLDrawCircle,
    .DrawOval = LockedOpenGLDrawEllipse,

    .ClearRenderContext = LockedOpenGLClearRenderContext,

    .LockPixels = OpenGLLockPixels,
    .UnlockPixels = OpenGLUnlockPixels,
    .GetPixel = OpenGLGetPixel,
    .SetPixel = OpenGLSetPixel,

    .BeginBatch = LockedOpenGLBeginBatch,
    .EndBatch = LockedOpenGLEndBatch,
    .FlushBatch = LockedOpenGLFlushBatch,
    .IsBatching = OpenGLIsBatching,

    .BlitRenderContexts = LockedOpenGLBlitRenderContexts,
    .BlitToScreen = LockedOpenGLBlitToScreen,
    .PresentDrawingBoard = LockedOpenGLPresentDrawingBoard,

    .InitDrawingBoard = OpenGLInitDrawingBoard,
    .CleanupDrawingBoard = LockedOpenGLCleanupDrawingBoard,
    .CopyFromDrawingBoard = LockedOpenGL_SyncFBOToBitmap,
    .CopyRegionFromDrawingBoard = LockedOpenGL_SyncRegionFBOToBitmap,

    .CopyFromRastPort = LockedOpenGLCopyFromRastPort,

    /* Textures */
    .InitTexture = OpenGLInitTexture,
    .CleanupTexture = LockedOpenGLCleanupTexture,
    .UpdateTexture = OpenGLUpdateTexture,
    .DrawTexture = LockedOpenGLDrawTexture,
    .LockTexturePixels = CybergfxLockTexturePixels,
    .UnlockTexturePixels = OpenGLUnlockTexturePixels,
    .SetTexturePixel = OpenGLSetTexturePixel,
    .GetMaxTextureSize = LockedOpenGLGetMaxTextureSize,
    .SupportsTextureFormat = CybergfxSupportsTextureFormat,

    /* Text rendering */
    .DrawText = LockedOpenGLDrawText,

    /* Polygon fill */
    .FillPolygon = LockedOpenGLFillPolygon,

    /* Clipping */
    .SetupClipping = LockedOpenGLSetupClipping,
    .ClearClipping = LockedOpenGLClearClipping,
};
