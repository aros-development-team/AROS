/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    ZuneGfx Library - ZuneEndBatch
*/

#include <aros/debug.h>
#include <aros/libcall.h>
#include <exec/types.h>

#include "../backends/backend_interface.h"
#include "../zunegfx_intern.h"

/*****************************************************************************

    NAME */
AROS_LH1(void, ZuneEndBatch,

         /*  SYNOPSIS */
         AROS_LHA(struct RenderContext *, rctx, A0),

         /*  LOCATION */
         struct Library *, ZuneGfxBase, 20, zunegfx)

/*  FUNCTION
    Ends a batch rendering session and flushes all pending operations.

INPUTS
    rctx - RenderContext with active batch session (must not be NULL)

RESULT
    None

NOTES
    This function automatically flushes any pending batch operations
    and disables batching mode for the RenderContext. It does not present;
    call ZunePresent() for that.

SEE ALSO
    ZuneBeginBatch(), ZuneFlushBatch()

*****************************************************************************/
{
  AROS_LIBFUNC_INIT

  if (!ValidateRenderContext(rctx))
    return;

  rctx->batching_enabled = FALSE;

  /* OpenGL draws what it held back; ZunePresent() shows it */
  ZuneBackend *backend = ZuneGetRenderContextBackend(rctx);
  if (backend && backend->ops && backend->ops->EndBatch) {
    backend->ops->EndBatch(rctx);
  }

  AROS_LIBFUNC_EXIT
}
