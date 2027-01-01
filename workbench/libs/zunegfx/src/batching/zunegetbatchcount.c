/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    ZuneGfx Library - ZuneGetBatchCount
*/

#include <aros/debug.h>
#include <aros/libcall.h>
#include <exec/types.h>

#include "../zunegfx_intern.h"

/*****************************************************************************

    NAME */
AROS_LH1(ULONG, ZuneGetBatchCount,

         /*  SYNOPSIS */
         AROS_LHA(struct RenderContext *, rctx, A0),

         /*  LOCATION */
         struct Library *, ZuneGfxBase, 23, zunegfx)

/*  FUNCTION
    Returns the number of operations the library holds back. It draws
    every call as it comes, so this is always 0; a backend may still
    hold geometry until ZuneFlushBatch() or ZuneEndBatch().

INPUTS
    rctx - RenderContext to check (must not be NULL)

RESULT
    Always 0.

SEE ALSO
    ZuneBeginBatch(), ZuneFlushBatch()

*****************************************************************************/
{
  AROS_LIBFUNC_INIT

  (void)rctx;

  /* The library draws every call as it comes; nothing waits here */
  return 0;

  AROS_LIBFUNC_EXIT
}
