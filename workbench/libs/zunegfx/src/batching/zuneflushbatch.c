/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    ZuneGfx Library - ZuneFlushBatch
*/

#include <aros/debug.h>
#include <aros/libcall.h>
#include <exec/types.h>

#include "../backends/backend_interface.h"
#include "../zunegfx_intern.h"

/*****************************************************************************

    NAME */
AROS_LH1(void, ZuneFlushBatch,

         /*  SYNOPSIS */
         AROS_LHA(struct RenderContext *, rctx, A0),

         /*  LOCATION */
         struct Library *, ZuneGfxBase, 21, zunegfx)

/*  FUNCTION
    Manually flushes the current batch without ending the batch session.
    This is useful when you need to ensure certain operations are completed
    before continuing.

INPUTS
    rctx - RenderContext with active batch session (must not be NULL)

RESULT
    None

NOTES
    After flushing, batching continues to be active and new operations
    will start a new batch.

SEE ALSO
    ZuneBeginBatch(), ZuneEndBatch()

*****************************************************************************/
{
  AROS_LIBFUNC_INIT

  if (!ValidateRenderContext(rctx))
    return;

  ZuneBackend *backend = ZuneGetRenderContextBackend(rctx);
  if (backend && backend->ops && backend->ops->FlushBatch) {
    backend->ops->FlushBatch(rctx);
  }

  AROS_LIBFUNC_EXIT
}
