/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    ZuneGfx Library - ZuneBeginBatch
*/

#include <aros/debug.h>
#include <aros/libcall.h>
#include <exec/types.h>

#include "../backends/backend_interface.h"
#include "../zunegfx_intern.h"

/*****************************************************************************

    NAME */
AROS_LH1(void, ZuneBeginBatch,

         /*  SYNOPSIS */
         AROS_LHA(struct RenderContext *, rctx, A0),

         /*  LOCATION */
         struct Library *, ZuneGfxBase, 19, zunegfx)

/*  FUNCTION
    Begins a batch rendering session. Until ZuneEndBatch() the backend may
    hold geometry back and submit it together, which matters for OpenGL.

INPUTS
    rctx - RenderContext for batching (must not be NULL)

RESULT
    None

NOTES
    The result is always as if each call had drawn immediately, in call
    order and into the target current at the time of the call.

SEE ALSO
    ZuneEndBatch(), ZuneFlushBatch(), ZuneIsBatchingEnabled()

*****************************************************************************/
{
  AROS_LIBFUNC_INIT

  if (!ValidateRenderContext(rctx))
    return;

  rctx->batching_enabled = TRUE;

  /* The backend may now hold geometry back (OpenGL defers submission) */
  ZuneBackend *backend = ZuneGetRenderContextBackend(rctx);
  if (backend && backend->ops && backend->ops->BeginBatch) {
    backend->ops->BeginBatch(rctx);
  }

  AROS_LIBFUNC_EXIT
}
