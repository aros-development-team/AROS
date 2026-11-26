/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    ZuneGfx Library - Core Internal Functions

    This module provides internal core functionality including library
    initialization, RenderContext management, and backend detection.
*/

#include "exec/lists.h"
#include "../../include/zunegfx.h"
#include <aros/libcall.h>
#include <clib/arossupport_protos.h>
#define DEBUG 0
#include <aros/debug.h>
#include <cybergraphx/cybergraphics.h>
#include <exec/libraries.h>
#include <exec/memory.h>
#include <exec/types.h>
#include <graphics/gfx.h>
#include <graphics/rastport.h>
#include <intuition/screens.h>
#include <proto/cybergraphics.h>
#include <proto/exec.h>
#include <proto/graphics.h>
#include <proto/intuition.h>
#include <proto/oop.h>

#include "graphics/view.h"

#include "../backends/backend_interface.h"
#include "../zunegfx_intern.h"

/*****************************************************************************/
/* Library Helper Functions */
/*****************************************************************************/

BOOL DetectLibraries(void) {
  ENTER_FUNCTION("DetectLibraries");

  /* Try to open CyberGraphics library */
  CyberGfxBase = OpenLibrary("cybergraphics.library", 0);
  if (CyberGfxBase) {
    D(bug("ZuneGfx: CyberGraphics library v%ld.%ld available\n",
          (long)CyberGfxBase->lib_Version, (long)CyberGfxBase->lib_Revision));
  } else {
    D(bug("ZuneGfx: CyberGraphics library not available, using "
          "graphics.library\n"));
  }

  /* Try to open GL library (mesa3dgl or hostgl) */
  GLBase = OpenLibrary("gl.library", 20);
  if (GLBase) {
    D(bug("ZuneGfx: GL library v%ld.%ld available\n",
          (long)GLBase->lib_Version, (long)GLBase->lib_Revision));
  } else {
    D(bug("ZuneGfx: GL library not available, OpenGL backend disabled\n"));
  }

  EXIT_FUNCTION("DetectLibraries");
  return TRUE;
}

/*****************************************************************************/
/* Library Initialization */
/*****************************************************************************/

BOOL InitializeZuneGfx(struct IntZuneGfxBase *base) {
  ENTER_FUNCTION("InitializeZuneGfx");

  if (!base)
    return FALSE;

  /* Initialize library base */
  InitSemaphore(&base->lock);
  NEWLIST(&base->drawingboards);
  NEWLIST(&base->renderports);
  NEWLIST(&base->textures);

  /* Detect libraries first */
  if (!DetectLibraries()) {
    D(bug("ZuneGfx: Library detection failed\n"));
    return FALSE;
  }

  /* Initialize backend system */
  if (!ZuneInitBackends()) {
    D(bug("ZuneGfx: Backend system initialization failed\n"));
    return FALSE;
  }

  /* Register available backends */
  extern BOOL RegisterCyberGfxBackend(void);
  extern BOOL RegisterOpenGLBackend(void);

  /* Register backends in priority order (highest priority first) */
  RegisterOpenGLBackend();   /* Highest priority if available */
  RegisterCyberGfxBackend(); /* Medium priority */

  /*
   * Pre-initialize OpenGL shaders if OpenGL backend is available.
   * This opens a small backdrop window, creates a GL context, and compiles
   * shaders. This avoids a delay when the first application window opens.
   * The pre-init context becomes the master context for context sharing.
   */
  if (ZuneIsBackendAvailable(BACKEND_OPENGL)) {
    extern BOOL OpenGL_PreInitializeShaders(void);
    BOOL shader_result;
    D(bug("ZuneGfx: Pre-initializing OpenGL shaders...\n"));
    shader_result = OpenGL_PreInitializeShaders();
    D(bug("ZuneGfx: PreInitializeShaders returned %d\n", shader_result));
    if (shader_result) {
      D(bug("ZuneGfx: OpenGL shaders pre-initialized successfully\n"));
    } else {
      D(bug("ZuneGfx: OpenGL shader pre-initialization failed (will retry on first window)\n"));
    }
  }

  D(bug("ZuneGfx: Library initialized successfully\n"));

  /* Display backend information */
  ZuneBackend *best_backend = ZuneFindBestBackend(NULL);
  D(bug("ZuneGfx: Best Backend: %s\n",
        best_backend ? (const char *)ZuneGetBackendName(best_backend)
                     : "None"));
  D(bug("ZuneGfx: CyberGraphics: %s\n",
        ZuneIsBackendAvailable(BACKEND_CYBERGFX) ? "Available"
                                                 : "Not Available"));
  D(bug("ZuneGfx: OpenGL: %s\n", ZuneIsBackendAvailable(BACKEND_OPENGL)
                                          ? "Available"
                                          : "Not Available"));

  EXIT_FUNCTION("InitializeZuneGfx");
  return TRUE;
}

void CleanupZuneGfx(struct IntZuneGfxBase *base) {
  ENTER_FUNCTION("CleanupZuneGfx");

  if (!base)
    return;

  /* Backends first: GL cleans up on the pre-init window */
  ZuneCleanupBackends();

  /* Cleanup pre-init resources (window/screen for shader compilation),
     then the process that owned the GL context */
  {
    extern void OpenGL_CleanupPreInit(void);
    extern void OpenGL_StopOwner(void);
    OpenGL_CleanupPreInit();
    OpenGL_StopOwner();
  }

  /* Close libraries */
  if (GLBase) {
    CloseLibrary(GLBase);
    GLBase = NULL;
  }

  if (CyberGfxBase) {
    CloseLibrary(CyberGfxBase);
    CyberGfxBase = NULL;
  }

  /* Note: graphics.library (GfxBase) is opened by system startup and
     should not be closed by us */

  D(bug("ZuneGfx: Library cleanup completed\n"));
  EXIT_FUNCTION("CleanupZuneGfx");
}

/*****************************************************************************/
/* RenderContext Internal Functions */
/*****************************************************************************/

void InitializeRenderContext(struct RenderContext *rctx) {
  ENTER_FUNCTION("InitializeRenderContext");

  /* Initialize basic fields */
  rctx->batching_enabled = FALSE;
  rctx->clipping_enabled = FALSE;
  rctx->clip_region = NULL;
  rctx->backend_type = BACKEND_SOFTWARE;
  rctx->backend_context = NULL;
  rctx->backend_vtable = NULL;
  rctx->pen_cache = NULL;
  rctx->color_cache = NULL;
  rctx->pen_color_cache = NULL;
  rctx->valid = TRUE;

  EXIT_FUNCTION("InitializeRenderContext");
}

void CleanupRenderContext(struct RenderContext *rctx) {
  if (!rctx)
    return;

  /* Mark as invalid */
  rctx->valid = FALSE;

  /* Drop any clip region we installed on the window's Layer, or it outlives
   * the context and clips everything drawn there afterwards. Done inline
   * rather than through the LVO, which is not callable from in here. */
  if (rctx->clipping_installed || rctx->clip_region || rctx->clip_layer) {
    ZuneBackend *backend = ZuneGetRenderContextBackend(rctx);

    if (backend && backend->ops && backend->ops->ClearClipping) {
      backend->ops->ClearClipping(rctx);
    }
    rctx->clipping_enabled = FALSE;
    if (rctx->clip_region) {
      DisposeRegion(rctx->clip_region);
      rctx->clip_region = NULL;
    }
  }

  /* Cleanup backend system */
  ZuneUnbindRenderContextFromBackend(rctx);

  /* Cleanup pen cache if present */
  if (rctx->pen_cache) {
    CleanupPenCache(rctx->pen_cache);
    FreeVec(rctx->pen_cache);
    rctx->pen_cache = NULL;
  }

  if (rctx->color_cache) {
    CleanupColorCache(rctx->color_cache);
    FreeVec(rctx->color_cache);
    rctx->color_cache = NULL;
  }

  if (rctx->pen_color_cache) {
    CleanupPenColorCache(rctx->pen_color_cache);
    FreeVec(rctx->pen_color_cache);
    rctx->pen_color_cache = NULL;
  }

  /* Clear references */
  rctx->target_rastport = NULL;
  rctx->colormap = NULL;
  rctx->target_board = NULL;
}

/*****************************************************************************/
/* Resource Management */
/*****************************************************************************/

void AddRenderContextToList(struct IntZuneGfxBase *base,
                         struct RenderContext *rctx) {
  if (!base || !rctx)
    return;

  ObtainSemaphore(&base->lock);
  AddTail((struct List *)&base->renderports,
          &rctx->node); /* Using draw_color field as Node */
  ReleaseSemaphore(&base->lock);
}

void RemoveRenderContextFromList(struct IntZuneGfxBase *base,
                              struct RenderContext *rctx) {
  if (!base || !rctx)
    return;

  ObtainSemaphore(&base->lock);
  Remove(&rctx->node); /* Using draw_color field as Node */
  ReleaseSemaphore(&base->lock);
}

/*****************************************************************************/
/* Internal RenderContext Creation */
/*****************************************************************************/

struct RenderContext *CreateRenderContextForWindowInternal(
    struct IntZuneGfxBase *base,
    struct Window *window,
    struct ColorMap *colormap,
    UWORD backend_type)
{
  struct RenderContext *rctx;
  ZuneBackend *backend;

  ENTER_FUNCTION("CreateRenderContextForWindowInternal");

  D(bug("ZuneGfx: ZuneCreateRenderContextForWindow(window=%p, colormap=%p)\n",
        window, colormap));

  if (!window || !colormap) {
    D(bug("ZuneGfx: Invalid parameters (window=%p, colormap=%p)\n",
          window, colormap));
    EXIT_FUNCTION("CreateRenderContextForWindowInternal");
    return NULL;
  }

  /* Allocate RenderContext structure */
  rctx = AllocVec(sizeof(struct RenderContext), MEMF_CLEAR | MEMF_PUBLIC);
  if (!rctx) {
    D(bug("ZuneGfx: Failed to allocate RenderContext\n"));
    EXIT_FUNCTION("CreateRenderContextForWindowInternal");
    return NULL;
  }

  InitializeRenderContext(rctx);

  /* Set window binding - this is key for OpenGL context creation */
  rctx->window = window;
  rctx->target_rastport = window->RPort;
  rctx->colormap = colormap;
  rctx->target_board = NULL;  /* Initially rendering to window */

  /* Allocate per-RenderContext caches */
  rctx->color_cache = AllocVec(sizeof(struct ColorCache), MEMF_CLEAR | MEMF_PUBLIC);
  if (rctx->color_cache) {
    InitColorCache(rctx->color_cache);
  }
  rctx->pen_color_cache = AllocVec(sizeof(struct PenColorCache), MEMF_CLEAR | MEMF_PUBLIC);
  if (rctx->pen_color_cache) {
    InitPenColorCache(rctx->pen_color_cache);
  }

  if (backend_type != BACKEND_BEST_AVAILABLE) {
    backend = ZuneFindBackendByType(backend_type);
    D(bug("ZuneGfx: Requested backend type %d, found: %p\n", backend_type, backend));
  } else {
    backend = ZuneFindBestBackend(rctx);
  }

  if (backend && ZuneBindRenderContextToBackend(rctx, backend)) {
    D(bug("ZuneGfx: RenderContext bound to %s backend (type %d)\n", backend->ops->name, backend->ops->type));

    /* Determine pixel format */
    if (backend->ops->GetPixelFormat && window->RPort->BitMap) {
      rctx->pixel_format = backend->ops->GetPixelFormat(window->RPort->BitMap);
    } else {
      rctx->pixel_format = PIXFMT_ARGB32;
    }
  } else {
    D(bug("ZuneGfx: No backend available, using software fallback\n"));
    rctx->backend_type = BACKEND_SOFTWARE;
    rctx->backend_context = NULL;
    rctx->backend_vtable = NULL;
    rctx->pixel_format = PIXFMT_ARGB32;
  }

  /* Add to tracking list */
  AddRenderContextToList(base, rctx);

  D(bug("ZuneGfx: RenderContext created for window %p, backend=%d\n",
        window, rctx->backend_type));

  EXIT_FUNCTION("CreateRenderContextForWindowInternal");
  return rctx;
}

void DestroyRenderContextInternal(struct IntZuneGfxBase *base,
                               struct RenderContext *rctx) {
  if (!rctx)
    return;

  ENTER_FUNCTION("DestroyRenderContextInternal");

  /* Mark as invalid */
  rctx->valid = FALSE;

  /* Remove from tracking list */
  RemoveRenderContextFromList(base, rctx);

  /* Cleanup RenderContext */
  CleanupRenderContext(rctx);

  /* Free structure */
  FreeVec(rctx);

  D(bug("ZuneGfx: RenderContext destroyed internally\n"));
  EXIT_FUNCTION("DestroyRenderContextInternal");
}

struct RenderContext *CreateRenderContextInternal(struct IntZuneGfxBase *base,
                                            struct ColorMap *colormap,
                                            struct RastPort *rastport) {
  struct RenderContext *rctx;

  ENTER_FUNCTION("CreateRenderContextInternal");

  if (!colormap || !rastport) {
    D(bug(
        "ZuneGfx: Invalid parameters for internal RenderContext creation\n"));
    EXIT_FUNCTION("CreateRenderContextInternal");
    return NULL;
  }

  /* Allocate RenderContext structure */
  rctx = AllocVec(sizeof(struct RenderContext), MEMF_CLEAR | MEMF_PUBLIC);
  if (!rctx) {
    D(bug("ZuneGfx: Failed to allocate RenderContext internally\n"));
    EXIT_FUNCTION("CreateRenderContextInternal");
    return NULL;
  }

  InitializeRenderContext(rctx);

  /* Set target information */
  rctx->target_rastport = rastport;
  rctx->colormap = colormap;
  rctx->target_board = NULL; /* Screen rendering */

  /* Allocate per-RenderContext caches */
  rctx->color_cache = AllocVec(sizeof(struct ColorCache), MEMF_CLEAR | MEMF_PUBLIC);
  if (rctx->color_cache) {
    InitColorCache(rctx->color_cache);
  }
  rctx->pen_color_cache =
      AllocVec(sizeof(struct PenColorCache), MEMF_CLEAR | MEMF_PUBLIC);
  if (rctx->pen_color_cache) {
    InitPenColorCache(rctx->pen_color_cache);
  }

  /* Detect and initialize backend */
  ZuneBackend *backend = ZuneFindBestBackend(rctx);
  if (backend && ZuneBindRenderContextToBackend(rctx, backend)) {
    /* Determine pixel format from ColorMap */
    if (colormap && backend->ops && backend->ops->GetPixelFormat) {
      rctx->pixel_format = backend->ops->GetPixelFormat(rctx->target_rastport->BitMap);
    }
  } else {
    /* No active backend - rely on software fallbacks */
    D(bug("ZuneGfx: No backend available, using software fallback\n"));
    rctx->backend_type = BACKEND_SOFTWARE;
    rctx->backend_context = NULL;
    rctx->backend_vtable = NULL;

    if (rctx->target_board && rctx->target_board->pixel_format) {
      rctx->pixel_format = rctx->target_board->pixel_format;
    } else {
      rctx->pixel_format = PIXFMT_ARGB32;
    }
  }

  /* Add to tracking list */
  AddRenderContextToList(base, rctx);

  EXIT_FUNCTION("CreateRenderContextInternal");
  return rctx;
}

/*****************************************************************************/
/* Validation Functions */
/*****************************************************************************/

BOOL ValidateRenderContext(struct RenderContext *rctx) {
  if (!rctx)
    return FALSE;
  if (!rctx->valid)
    return FALSE;
  if (!rctx->target_rastport && !rctx->target_board)
    return FALSE;

  return TRUE;
}
