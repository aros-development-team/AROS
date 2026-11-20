/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    ZuneGfx Library - OpenGL Backend Header

    This header defines the OpenGL rendering backend for ZuneGfx.
    The backend uses AROS's gl.library (mesa3dgl or hostgl) to provide
    hardware-accelerated 2D rendering using OpenGL.
*/

#ifndef OPENGL_BACKEND_H
#define OPENGL_BACKEND_H

#include <exec/types.h>
#include <exec/semaphores.h>
#include <exec/lists.h>
#include "../backend_interface.h"
#include "../../raster/zune_stage.h"

/* Forward declarations */
struct DrawingBoard;

/*****************************************************************************/
/* OpenGL Backend Constants                                                  */
/*****************************************************************************/

#define OPENGL_BACKEND_NAME     "OpenGL"

/*****************************************************************************/
/* OpenGL Backend Export                                                     */
/*****************************************************************************/

/* Backend operations table - defined in opengl_backend.c */
extern ZuneBackendOps opengl_backend_ops;

/*****************************************************************************/
/* OpenGL Backend Private Data                                               */
/*****************************************************************************/

/*
 * Target type for the current GL context binding
 */
typedef enum {
    OPENGL_TARGET_NONE = 0,
    OPENGL_TARGET_WINDOW,
    OPENGL_TARGET_DRAWINGBOARD
} OpenGLTargetType;

/*****************************************************************************/
/* FBO Data for DrawingBoards                                                */
/*****************************************************************************/

/*
 * OpenGLFBOData - FBO (Framebuffer Object) data for a DrawingBoard
 *
 * Each DrawingBoard gets its own FBO for off-screen rendering.
 * The FBO lives in the global GL context.
 * Switching between DrawingBoards is done via glBindFramebuffer (fast).
 */
typedef struct OpenGLFBOData {
    ULONG       fbo_id;             /* OpenGL framebuffer object ID */
    ULONG       texture_id;         /* Color attachment texture ID */
    ULONG       depth_rb_id;        /* Depth renderbuffer ID (optional) */
    UWORD       width;              /* FBO width */
    UWORD       height;             /* FBO height */
    BOOL        valid;              /* FBO is valid and complete */
    BOOL        dirty;              /* FBO content modified, needs sync to bitmap */
    BOOL        stale;              /* the bitmap is newer: copy it in before drawing */
} OpenGLFBOData;

/*****************************************************************************/
/* Global OpenGL Backend State                                               */
/*****************************************************************************/

/*
 * Global OpenGL backend state
 * Stored in ZuneBackendContext->private_data
 *
 * ARCHITECTURE:
 * - One global GL context, retargeted between windows with glASetRast()
 * - Each DrawingBoard gets its own FBO within that context
 * - Switching between DrawingBoards only requires glBindFramebuffer() (fast)
 */
struct OpenGLBatchState;

typedef struct OpenGLPrivateData {
    struct Library *GLBase;         /* gl.library base */
    BOOL        initialized;        /* Backend initialized successfully */
    BOOL        gl_available;       /* GL library available and working */

    /* Master GL context - published via ZuneGetMasterGLContext() */
    APTR        master_context;     /* Master GL context */
    BOOL        master_context_created; /* Master context has been created */

    /* Global GL context */
    APTR        gl_context;         /* GLAContext - the single global context */
    APTR        gl_current;         /* what glAGetCurrentContext() returns for it */
    BOOL        context_created;    /* Global context has been created */

    /* Geometry batch. The library itself defers nothing, so this is the
     * only place geometry waits between ZuneBeginBatch and ZuneEndBatch. */
    struct OpenGLBatchState *gl_batch;

    /* A window is drawn into its own FBO, a canvas kept between frames, and
     * each swap shows all of it: a swap may flip to a buffer that holds an
     * older frame (scan-out), so the back buffer cannot be drawn on directly */
    struct MinList canvases;            /* struct OpenGLCanvas, per window */
    OpenGLFBOData *canvas;              /* bound while a window is the target */

    /* Every task draws through this one context, batch and stage */
    struct SignalSemaphore lock;

    /* Shapes rasterised on the CPU (opengl_raster.c) */
    struct ZuneStage stage;
    GLuint      stage_texture;

    /* Current target tracking */
    OpenGLTargetType current_target_type;   /* Type of current target */
    struct Window *current_window;          /* Currently bound window (if WINDOW) */
    struct DrawingBoard *current_board;     /* Currently bound DrawingBoard (if DRAWINGBOARD) */
    UWORD       current_width;              /* Current framebuffer width */
    UWORD       current_height;             /* Current framebuffer height */
    WORD        origin_x, origin_y;         /* Drawing coordinates of its top left:
                                               a window's borders, as in its RastPort */

} OpenGLPrivateData;

/*****************************************************************************/
/* Public Functions                                                          */
/*****************************************************************************/

/*
 * OpenGL_PreInitializeShaders - Pre-initialize shaders during library init
 *
 * This function should be called during zunegfx library initialization
 * when we have a large stack (system startup stack). It creates a window
 * and GL context (which becomes the master context) and compiles shaders.
 *
 * IMPORTANT: The window and GL context are kept alive for the library lifetime
 * because GL shader objects are bound to the context that created them.
 *
 * Returns TRUE if shaders were compiled successfully, FALSE otherwise.
 */
BOOL OpenGL_PreInitializeShaders(void);

/*
 * OpenGL_CleanupPreInit - Cleanup pre-initialization resources
 *
 * Called during library expunge to cleanup the master GL context,
 * window, and screen that were created during shader pre-initialization.
 */
void OpenGL_CleanupPreInit(void);

/*
 * OpenGL_GetMasterContext - Get the master GL context
 *
 * Returns NULL if no master context has been created yet.
 */
APTR OpenGL_GetMasterContext(void);

/*
 * OpenGL_EnsureMasterContext - Ensure master context exists
 *
 * Creates the master GL context if it doesn't exist, using the given window.
 * Returns the master context or NULL on failure.
 */
APTR OpenGL_EnsureMasterContext(struct Window *window);

/*****************************************************************************/
/* Geometry Batch Buffer                                                     */
/*****************************************************************************/

/* Vertex format: x, y, r, g, b, a (6 floats per vertex) */
#define BATCH_VERTEX_FLOATS     6
#define BATCH_VERTEX_BYTES      (BATCH_VERTEX_FLOATS * sizeof(GLfloat))

/* Max vertices per batch. 6 vertices per quad (2 triangles):
 * 4096 vertices = ~682 quads per batch. */
#define BATCH_MAX_VERTICES      4096

/* Primitive types that can be in the batch */
typedef enum {
    BATCH_NONE = 0,
    BATCH_TRIANGLES     /* Solid filled quads (2 triangles each) */
} BatchPrimType;

typedef struct OpenGLBatchState {
    GLfloat     vertices[BATCH_MAX_VERTICES * BATCH_VERTEX_FLOATS];
    ULONG       vertex_count;   /* Number of vertices accumulated */
    BatchPrimType prim_type;    /* Current primitive type (or BATCH_NONE) */
    GLuint      vbo_id;         /* VBO for uploading batch data */
    BOOL        vbo_created;
} OpenGLBatchState;

#endif /* OPENGL_BACKEND_H */
