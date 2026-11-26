#include "opengl_intern.h"

#include <dos/dostags.h>
#include <proto/dos.h>
#include <proto/layers.h>

/*
 * A window as a GL target, in 7 tags. GLA_NoScanout (read when the context
 * is created): zunegfx draws over what GL presents and reads it back, so GL
 * must always present into the window's bitmap, never as a display plane.
 */
void OpenGL_WindowTags(struct TagItem *tags, struct Window *window)
{
    tags[0].ti_Tag = GLA_Window;
    tags[0].ti_Data = (IPTR)window;
    tags[1].ti_Tag = GLA_NoScanout;
    tags[1].ti_Data = GL_TRUE;
    tags[2].ti_Tag = GLA_Left;
    tags[2].ti_Data = window->BorderLeft;
    tags[3].ti_Tag = GLA_Top;
    tags[3].ti_Data = window->BorderTop;
    tags[4].ti_Tag = GLA_Right;
    tags[4].ti_Data = window->BorderRight;
    tags[5].ti_Tag = GLA_Bottom;
    tags[5].ti_Data = window->BorderBottom;
    tags[6].ti_Tag = TAG_DONE;
    tags[6].ti_Data = 0;
}

/*****************************************************************************/
/* The context's owner                                                       */
/*****************************************************************************/

/*
 * V3D frees a context's memory once the task that created it has gone, but
 * the library keeps its one context for every program after. So it is
 * created in a process of the library's own, which lives until the context
 * is destroyed - and has the stack Mesa and shader compiling need.
 */
#define OWNER_STACK (2 * ZUNEGFX_SHADER_SAFESTACK)

struct DosLibrary *DOSBase = NULL;

static struct Task *g_owner;
static struct Task *g_owner_caller;
static BYTE g_owner_sig;                    /* the caller's */
static BOOL (*g_owner_job)(APTR);
static APTR g_owner_arg;
static BOOL g_owner_result;

static void gl_owner_entry(void)
{
    Signal(g_owner_caller, 1UL << g_owner_sig);         /* running */
    for (;;)
    {
        ULONG sigs = Wait(SIGBREAKF_CTRL_C | SIGBREAKF_CTRL_F);

        if (sigs & SIGBREAKF_CTRL_F)
        {
            g_owner_result = g_owner_job(g_owner_arg);
            Signal(g_owner_caller, 1UL << g_owner_sig);
        }
        if (sigs & SIGBREAKF_CTRL_C)
            break;
    }
    /* Gone before the caller runs again, which may unload this code */
    Forbid();
    Signal(g_owner_caller, 1UL << g_owner_sig);
}

/* Runs job in the owner and returns its result; in the caller without one */
static BOOL OpenGL_InOwner(BOOL (*job)(APTR), APTR arg)
{
    BYTE sig = AllocSignal(-1);

    if (sig < 0)
        return job(arg);
    g_owner_caller = FindTask(NULL);
    g_owner_sig = sig;

    if (!g_owner)
    {
        if (!DOSBase)
            DOSBase = (struct DosLibrary *)OpenLibrary("dos.library", 39);
        if (DOSBase)
            g_owner = (struct Task *)CreateNewProcTags(NP_Entry, (IPTR)gl_owner_entry,
                                                       NP_Name, (IPTR)"zunegfx OpenGL",
                                                       NP_StackSize, OWNER_STACK,
                                                       TAG_DONE);
        if (!g_owner)
        {
            FreeSignal(sig);
            return job(arg);
        }
        Wait(1UL << sig);
    }

    g_owner_job = job;
    g_owner_arg = arg;
    Signal(g_owner, SIGBREAKF_CTRL_F);
    Wait(1UL << sig);
    FreeSignal(sig);
    return g_owner_result;
}

/* At expunge, once the context is destroyed */
void OpenGL_StopOwner(void)
{
    BYTE sig;

    if (g_owner && (sig = AllocSignal(-1)) >= 0)
    {
        g_owner_caller = FindTask(NULL);
        g_owner_sig = sig;
        Signal(g_owner, SIGBREAKF_CTRL_C);
        Wait(1UL << sig);
        FreeSignal(sig);
        g_owner = NULL;
    }
    if (DOSBase)
        CloseLibrary((struct Library *)DOSBase);
    DOSBase = NULL;
}

/*
 * OpenGL_CreateMasterContext - Create the master GL context
 *
 * The master context is created once against the first window that needs
 * GL rendering. It is published through ZuneGetMasterGLContext().
 *
 * Returns TRUE if the master context was created successfully.
 */
static BOOL master_job(APTR arg)
{
    struct Window *window = arg;
    struct TagItem tags[9];
    WORD tag_idx = 0;
    GLAContext master_ctx;

    OpenGL_WindowTags(tags, window);
    tag_idx = 6;

    tags[tag_idx].ti_Tag = GLA_NoDepth;
    tags[tag_idx].ti_Data = GL_TRUE;
    tag_idx++;

    tags[tag_idx].ti_Tag = GLA_NoStencil;
    tags[tag_idx].ti_Data = GL_TRUE;
    tag_idx++;

    tags[tag_idx].ti_Tag = TAG_DONE;
    tags[tag_idx].ti_Data = 0;

    master_ctx = glACreateContext(tags);
    if (!master_ctx) {
        D(bug("[ZuneGfx:OpenGL] CreateMasterContext: glACreateContext FAILED\n"));
        return FALSE;
    }

    g_opengl_priv->master_context = (APTR)master_ctx;
    g_opengl_priv->master_context_created = TRUE;

    /* Make it current to initialize GL state */
    glAMakeCurrent(master_ctx);

    D(bug("[ZuneGfx:OpenGL] CreateMasterContext: master=%p\n", master_ctx));

    /* Load FBO functions now that we have a context */
    OpenGL_LoadFBOFunctions();

    /* Shaders too: the owner has the stack to compile them */
    if (!g_shaders_available)
        OpenGL_InitShaders();

    return TRUE;
}

BOOL OpenGL_CreateMasterContext(struct Window *window)
{
    if (!window || !GLBase) {
        return FALSE;
    }

    if (!g_opengl_priv) {
        return FALSE;
    }

    /* Already created? */
    if (g_opengl_priv->master_context_created && g_opengl_priv->master_context) {
        return TRUE;
    }

    return OpenGL_InOwner(master_job, window);
}

/*
 * OpenGL_PreInitializeShaders - Initialize shaders during library init
 *
 * Creates a small off-screen layer and compiles the shaders against its GL
 * context. The context is kept alive for the library lifetime since GL
 * shader objects are bound to the context that created them.
 */
/* The pre-init layer as a GL target, in 4 tags */
static void preinit_tags(struct TagItem *tags)
{
    tags[0].ti_Tag = GLA_Screen;
    tags[0].ti_Data = (IPTR)g_preinit_screen;
    tags[1].ti_Tag = GLA_RastPort;
    tags[1].ti_Data = (IPTR)g_preinit_layer->rp;
    tags[2].ti_Tag = GLA_NoScanout;
    tags[2].ti_Data = GL_TRUE;
    tags[3].ti_Tag = TAG_DONE;
    tags[3].ti_Data = 0;
}

static BOOL preinit_job(APTR unused)
{
    GLAContext preinit_ctx;
    struct TagItem ctx_tags[9];

    D(bug("[ZuneGfx:OpenGL] PreInitializeShaders: Initializing...\n"));

    g_preinit_screen = LockPubScreen(NULL);
    if (!g_preinit_screen) {
        D(bug("[ZuneGfx:OpenGL] PreInitializeShaders: Cannot lock public screen\n"));
        return FALSE;
    }

    /* An off-screen layer: a window would show on the screen */
    g_preinit_bm = AllocBitMap(64, 64,
        GetBitMapAttr(g_preinit_screen->RastPort.BitMap, BMA_DEPTH),
        BMF_MINPLANES, g_preinit_screen->RastPort.BitMap);
    g_preinit_li = NewLayerInfo();
    if (g_preinit_bm && g_preinit_li)
        g_preinit_layer = CreateUpfrontLayer(g_preinit_li, g_preinit_bm,
            0, 0, 63, 63, LAYERSIMPLE, NULL);
    if (!g_preinit_layer) {
        D(bug("[ZuneGfx:OpenGL] PreInitializeShaders: Cannot create pre-init layer\n"));
        OpenGL_CleanupPreInit();
        return FALSE;
    }

    preinit_tags(ctx_tags);
    ctx_tags[3].ti_Tag = GLA_DoubleBuf;
    ctx_tags[3].ti_Data = FALSE;
    ctx_tags[4].ti_Tag = GLA_NoStencil;
    ctx_tags[4].ti_Data = TRUE;
    ctx_tags[5].ti_Tag = TAG_DONE;

    preinit_ctx = glACreateContext(ctx_tags);
    if (!preinit_ctx) {
        D(bug("[ZuneGfx:OpenGL] PreInitializeShaders: Cannot create GL context\n"));
        OpenGL_CleanupPreInit();
        return FALSE;
    }

    /* Make context current */
    glAMakeCurrent(preinit_ctx);

    D(bug("[ZuneGfx:OpenGL] PreInitializeShaders: GL context created, compiling shaders...\n"));

    /* Load FBO functions */
    OpenGL_LoadFBOFunctions();

    /* Compile shaders - this is the slow part that benefits from pre-init */
    if (OpenGL_InitShaders()) {
        D(bug("[ZuneGfx:OpenGL] PreInitializeShaders: Shaders compiled successfully\n"));
        g_shaders_available = TRUE;
    } else {
        D(bug("[ZuneGfx:OpenGL] PreInitializeShaders: Shader compilation failed\n"));
    }

    /* Store this as the master context */
    if (g_opengl_priv) {
        g_opengl_priv->master_context = preinit_ctx;
        g_opengl_priv->master_context_created = TRUE;

        D(bug("[ZuneGfx:OpenGL] PreInitializeShaders: Stored as master context %p\n", preinit_ctx));
    }

    /* Unbind our context so we don't interfere with other GL users */
    glAMakeCurrent(NULL);

    D(bug("[ZuneGfx:OpenGL] PreInitializeShaders: Done\n"));

    return TRUE;
}

BOOL OpenGL_PreInitializeShaders(void)
{
    return OpenGL_InOwner(preinit_job, NULL);
}

/*
 * Expunge runs in whatever task flushed the library, and the windows the
 * context last drew to may be closed: point it at the pre-init layer and
 * make it current there, so GL objects can be deleted.
 */
void OpenGL_MakeCurrentForCleanup(void)
{
    GLAContext ctx;

    if (!g_opengl_priv)
        return;
    ctx = (GLAContext)(g_opengl_priv->gl_context ? g_opengl_priv->gl_context
                                                 : g_opengl_priv->master_context);
    if (!ctx)
        return;
    if (g_preinit_layer)
    {
        struct TagItem tags[4];

        preinit_tags(tags);
        glASetRast(ctx, tags);
    }
    glAMakeCurrent(ctx);
    g_opengl_priv->gl_current = NULL;
}

/*
 * OpenGL_CleanupPreInit - Clean up pre-init resources
 *
 * Called during library cleanup to free the pre-init layer and
 * release the public screen lock.
 */
void OpenGL_CleanupPreInit(void)
{
    D(bug("[ZuneGfx:OpenGL] CleanupPreInit: Cleaning up pre-init resources\n"));

    /* Note: We don't destroy the GL context here because it's stored as master_context
     * and may be in use. It will be cleaned up when the library is expunged.
     */

    if (g_preinit_layer) {
        DeleteLayer(0, g_preinit_layer);
        g_preinit_layer = NULL;
    }
    if (g_preinit_li) {
        DisposeLayerInfo(g_preinit_li);
        g_preinit_li = NULL;
    }
    if (g_preinit_bm) {
        FreeBitMap(g_preinit_bm);
        g_preinit_bm = NULL;
    }

    if (g_preinit_screen) {
        UnlockPubScreen(NULL, g_preinit_screen);
        g_preinit_screen = NULL;
        D(bug("[ZuneGfx:OpenGL] CleanupPreInit: Public screen unlocked\n"));
    }
}

/*
 * OpenGL_GetMasterContext - Get the master GL context
 *
 * Public function - can be called from outside the backend.
 */
APTR OpenGL_GetMasterContext(void)
{
    D(bug("[ZuneGfx:OpenGL] GetMasterContext: g_opengl_priv=%p\n", g_opengl_priv));
    
    if (!g_opengl_priv) {
        D(bug("[ZuneGfx:OpenGL] GetMasterContext: no g_opengl_priv, returning NULL\n"));
        return NULL;
    }
    
    D(bug("[ZuneGfx:OpenGL] GetMasterContext: master_context_created=%d, master_context=%p\n",
          g_opengl_priv->master_context_created, g_opengl_priv->master_context));
    
    if (!g_opengl_priv->master_context_created) {
        D(bug("[ZuneGfx:OpenGL] GetMasterContext: master not created, returning NULL\n"));
        return NULL;
    }
    
    return g_opengl_priv->master_context;
}

/*
 * OpenGL_EnsureMasterContext - Ensure master context exists
 *
 * Creates the master GL context if it doesn't exist, using the given window.
 * Public function - can be called from outside the backend.
 */
APTR OpenGL_EnsureMasterContext(struct Window *window)
{
    if (!g_opengl_priv) {
        D(bug("[ZuneGfx:OpenGL] EnsureMasterContext: g_opengl_priv is NULL\n"));
        return NULL;
    }

    /* If master context already exists, return it */
    if (g_opengl_priv->master_context_created && g_opengl_priv->master_context) {
        return g_opengl_priv->master_context;
    }

    /* Create master context */
    if (!window) {
        D(bug("[ZuneGfx:OpenGL] EnsureMasterContext: window is NULL\n"));
        return NULL;
    }

    if (!OpenGL_CreateMasterContext(window)) {
        D(bug("[ZuneGfx:OpenGL] EnsureMasterContext: CreateMasterContext failed\n"));
        return NULL;
    }

    return g_opengl_priv->master_context;
}

/*
 * OpenGL_EnsureGlobalContext - Ensure the global GL context exists
 *
 * The backend runs a single GL context, retargeted between windows with
 * glASetRast(). The master context created for the first window is promoted
 * to be that global context.
 *
 * Returns TRUE if global context is available.
 */
BOOL OpenGL_EnsureGlobalContext(struct Window *window)
{
    struct TagItem setrast_tags[7];

    if (!g_opengl_priv || !GLBase) {
        return FALSE;
    }

    /* If context already exists, we're good */
    if (g_opengl_priv->context_created && g_opengl_priv->gl_context) {
        return TRUE;
    }

    /* Need a window to create the initial context */
    if (!window) {
        return FALSE;
    }

    if (!g_opengl_priv->master_context_created) {
        if (!OpenGL_CreateMasterContext(window)) {
            D(bug("[ZuneGfx:OpenGL] EnsureGlobalContext: Master context creation failed\n"));
            return FALSE;
        }
    }

    g_opengl_priv->gl_context = g_opengl_priv->master_context;
    g_opengl_priv->context_created = TRUE;

    glAMakeCurrent((GLAContext)g_opengl_priv->gl_context);

    /* The master context may have been created against a different window
     * (PreInitializeShaders builds it against its own layer), so retarget
     * it before recording this window as the current target. */
    OpenGL_WindowTags(setrast_tags, window);

    glASetRast((GLAContext)g_opengl_priv->gl_context, setrast_tags);

    g_opengl_priv->current_target_type = OPENGL_TARGET_WINDOW;
    g_opengl_priv->current_window = window;
    g_opengl_priv->current_board = NULL;
    g_opengl_priv->current_width = window->Width - window->BorderLeft - window->BorderRight;
    g_opengl_priv->current_height = window->Height - window->BorderTop - window->BorderBottom;
    g_opengl_priv->origin_x = window->BorderLeft;
    g_opengl_priv->origin_y = window->BorderTop;

    D(bug("[ZuneGfx:OpenGL] EnsureGlobalContext: Global context = master %p\n",
          g_opengl_priv->gl_context));

    /* Set up initial orthographic projection */
    OpenGL_SetupOrthoProjection(g_opengl_priv->current_width, g_opengl_priv->current_height);

    /* Initialize shaders now that we have a context */
    OpenGL_InitShaders();

    /* Initialize FBO functions now that we have a context */
    if (OpenGL_LoadFBOFunctions()) {
        /*
         * Test FBO creation with a small texture to verify it actually works.
         * AROS Mesa/SoftPipe can crash in _mesa_error->fprintf when encountering
         * unsupported formats, so we test with a tiny texture first.
         */
        GLuint test_fbo = 0, test_tex = 0;
        GLenum test_status;
        BOOL fbo_works = FALSE;

        /* Clear any pending errors */
        while (glGetError() != GL_NO_ERROR) {}

        glGenFramebuffers_ptr(1, &test_fbo);
        glGenTextures(1, &test_tex);

        if (test_fbo && test_tex) {
            glBindFramebuffer_ptr(GL_FRAMEBUFFER, test_fbo);
            glBindTexture(GL_TEXTURE_2D, test_tex);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);

            /* Try creating a small 16x16 RGBA texture */
            glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 16, 16, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);

            if (glGetError() == GL_NO_ERROR) {
                glFramebufferTexture2D_ptr(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, test_tex, 0);
                test_status = glCheckFramebufferStatus_ptr(GL_FRAMEBUFFER);

                if (test_status == GL_FRAMEBUFFER_COMPLETE) {
                    fbo_works = TRUE;
                }
            }

            /* Cleanup test resources */
            glBindFramebuffer_ptr(GL_FRAMEBUFFER, 0);
            glDeleteTextures(1, &test_tex);
            glDeleteFramebuffers_ptr(1, &test_fbo);
        }

        if (fbo_works) {
            D(bug("[ZuneGfx:OpenGL] EnsureGlobalContext: FBO test PASSED\n"));
        } else {
            g_fbo_available = FALSE;
            D(bug("[ZuneGfx:OpenGL] EnsureGlobalContext: FBO test FAILED\n"));
        }
    } else {
        D(bug("[ZuneGfx:OpenGL] EnsureGlobalContext: LoadFBOFunctions returned FALSE\n"));
    }

    /* Initialize VBO for efficient quad rendering */
    if (OpenGL_LoadVBOFunctions()) {
        OpenGL_CreateQuadVBO();
    }

    return TRUE;
}

/*
 * OpenGL_MakeCurrent - Make the global context current for this task
 *
 * glAGetCurrentContext() returns Mesa's own context, not the GLAContext, so
 * it is compared with what it returned after our context was made current.
 */
void OpenGL_MakeCurrent(void)
{
    if (!g_opengl_priv || !g_opengl_priv->gl_context)
        return;
    if (g_opengl_priv->gl_current && glAGetCurrentContext() == g_opengl_priv->gl_current)
        return;
    glAMakeCurrent((GLAContext)g_opengl_priv->gl_context);
    g_opengl_priv->gl_current = glAGetCurrentContext();
}

/*
 * OpenGL_SwapBuffers - Swap the OpenGL framebuffer to screen
 *
 * This function is called from zunegfx_drawingboard.c when blitting
 * an OpenGL DrawingBoard to screen. For OpenGL, we don't do traditional
 * bitmap blitting - we just swap the GL framebuffer.
 *
 * This is an exported function that can be called from other modules.
 */
void OpenGL_SwapBuffers(void)
{
    if (!g_opengl_priv || !g_opengl_priv->gl_context) {
        return;
    }

    glFlush();
    glASwapBuffers((GLAContext)g_opengl_priv->gl_context);
}
