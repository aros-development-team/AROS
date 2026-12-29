/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    ZuneGfx Library - ZuneCreateTextureFromDatatype
*/

#include "../backends/backend_interface.h"
#include "../../include/zunegfx.h"
#include <aros/libcall.h>
#define DEBUG 0
#include <aros/debug.h>
#include <exec/types.h>
#include <proto/exec.h>

#include "../zunegfx_intern.h"
#include "texture_intern.h"

/*****************************************************************************

    NAME */
AROS_LH3(struct ZuneTexture *, ZuneCreateTextureFromDatatype,

         /*  SYNOPSIS */
         AROS_LHA(struct RenderContext *, rctx, A0),
         AROS_LHA(APTR, dt_object, A1),
         AROS_LHA(ULONG, flags, D0),

         /*  LOCATION */
         struct Library *, ZuneGfxBase, 73, zunegfx)

/*  FUNCTION
    Creates an ARGB32 texture from a picture datatype object. The object
    stays the caller's.

INPUTS
    rctx - RenderContext whose backend holds the texture (may be NULL)
    dt_object - Picture datatype object
    flags - ZUNE_TEXTURE_* flags

RESULT
    New texture, or NULL on failure.

SEE ALSO
    ZuneCreateTextureFromFile(), ZuneDestroyTexture()

*****************************************************************************/
{
    AROS_LIBFUNC_INIT

    struct IntZuneGfxBase *base = ZRB(ZuneGfxBase);
    struct ZuneTexture *texture = CreateTextureFromDatatypeInternal(dt_object, flags);

    if (texture) {
        ZuneBackend *backend = GetTextureBackend(rctx, texture);
        if (backend && backend->ops && backend->ops->InitTexture) {
            if (backend->ops->InitTexture(texture)) {
                texture->backend_type = backend->ops->type;
            }
        }
        AddTextureToList(base, texture);
    }

    return texture;

    AROS_LIBFUNC_EXIT
}
