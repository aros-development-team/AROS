/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    ZuneGfx Library - ZuneFillPolygon
*/

#include <aros/libcall.h>
#include <exec/types.h>

#include "../backends/backend_interface.h"
#include "../../include/zunegfx.h"
#include "../zunegfx_intern.h"

#define DEBUG 0
#include <aros/debug.h>

/*****************************************************************************

    NAME */
AROS_LH4(void, ZuneFillPolygon,

         /*  SYNOPSIS */
         AROS_LHA(struct RenderContext *, rctx, A0),
         AROS_LHA(struct ZunePoint *, points, A1),
         AROS_LHA(UWORD, count, D0),
         AROS_LHA(const struct ZuneShapeStyle *, style, A2),

         /*  LOCATION */
         struct Library *, ZuneGfxBase, 118, zunegfx)

/*  FUNCTION
    Fill a closed polygon defined by a series of points.
    The polygon is automatically closed (last point connects to first).

INPUTS
    rctx   - RenderContext
    points - Array of ZunePoint structures defining polygon vertices
    count  - Number of vertices (must be >= 3)
    style  - fill brush (required), clip and ZUNE_SHAPE_ANTIALIAS

RESULT
    None

*****************************************************************************/
{
  AROS_LIBFUNC_INIT

  if (!ValidateRenderContext(rctx) || !points || count < 3 || !style
      || !style->fill) {
    return;
  }

  rctx->shape_clip = style->clip;
  ZUNE_BACKEND_CALL(rctx, FillPolygon, points, count,
                    (struct ZuneBrush *)style->fill,
                    (style->flags & ZUNE_SHAPE_ANTIALIAS) != 0);
  rctx->shape_clip = NULL;

  AROS_LIBFUNC_EXIT
}
