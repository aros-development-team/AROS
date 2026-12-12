/*
    Copyright (C) 2011-2026, The AROS Development Team. All rights reserved.
*/

#include <graphics/rastport.h>
#include <graphics/rpattr.h>
#include <utility/tagitem.h>
#include <hidd/gfx.h>
#include <proto/alib.h>
#include <proto/layers.h>
#include <proto/graphics.h>
#include "pipe/p_state.h"
#include <aros/debug.h>

#include "gallium_intern.h"

/* Intersect one axis in layer coordinates, keeping the source aligned.
 * Use wide intermediates until the result fits inside the layer. */
static BOOL ClipAxis(LONG *src, LONG *dest, LONG *size, LONG lo, LONG hi)
{
    QUAD start = *dest;
    QUAD end = start + *size;
    QUAD source = *src;

    if (start < lo)
    {
        source += lo - start;
        start = lo;
    }
    if (end > hi + 1)
        end = hi + 1;
    if (end <= start || source > 0x7fffffff)
        return FALSE;

    *src = source;
    *dest = start;
    *size = end - start;
    return TRUE;
}

/*****************************************************************************

    NAME */

      AROS_LH9(void, BltPipeResourceRastPort,

/*  SYNOPSIS */
      AROS_LHA(PipeHandle_t, pipe, A0),
      AROS_LHA(struct pipe_resource *, srcPipeResource, A1),
      AROS_LHA(LONG                  , xSrc, D0),
      AROS_LHA(LONG                  , ySrc, D1),
      AROS_LHA(struct RastPort *     , destRP, A2),
      AROS_LHA(LONG                  , xDest, D2),
      AROS_LHA(LONG                  , yDest, D3),
      AROS_LHA(LONG                  , xSize, D4),
      AROS_LHA(LONG                  , ySize, D5),

/*  LOCATION */
      struct Library *, GalliumBase, 9, Gallium)

/*  FUNCTION
        Copies part of pipe resource onto rast port. Honours the RastPort clip
        rectangle and the layer's visible ClipRects.
 
    INPUTS
        srcPipeResource - Copy from this pipe resource.
        xSrc, ySrc - This is the upper left corner of the area to copy.
        destRP - Destination RastPort.
        xDest, yDest - Upper left corner where to place the copy
        xSize, ySize - The size of the area to copy
 
    RESULT
 
    BUGS

    INTERNALS

    HISTORY

*****************************************************************************/
{
    AROS_LIBFUNC_INIT

    struct Layer *L;

    if (!pipe || !(L = destRP->Layer))
        return;

    if (!IsLayerVisible(L))
        return;

    LockLayerRom(L);
    {
        struct Rectangle *clip = NULL;
        IPTR flags = 0;
        struct TagItem tags[] = {
            { RPTAG_ClipRectangle, (IPTR)&clip },
            { RPTAG_ClipRectangleFlags, (IPTR)&flags },
            { TAG_DONE }
        };
        LONG left = 0, top = 0;
        LONG right = L->bounds.MaxX - L->bounds.MinX;
        LONG bottom = L->bounds.MaxY - L->bounds.MinY;

        GetRPAttrsA(destRP, tags);
        if (clip)
        {
            LONG x = clip->MaxX;
            LONG y = clip->MaxY;

            if (flags & RPCRF_RELRIGHT)
                x += right;
            if (flags & RPCRF_RELBOTTOM)
                y += bottom;
            if (clip->MinX > left) left = clip->MinX;
            if (clip->MinY > top) top = clip->MinY;
            if (x < right) right = x;
            if (y < bottom) bottom = y;
        }
        if (!ClipAxis(&xSrc, &xDest, &xSize, left, right) ||
            !ClipAxis(&ySrc, &yDest, &ySize, top, bottom))
        {
            UnlockLayerRom(L);
            return;
        }
    }

    {
        /* Whole-window present: a driver that can flip/overlay/blit the
         * resource itself handles this and returns TRUE. FALSE falls
         * through to the per-cliprect DisplayResource loop below. */
        struct pHidd_Gallium_DisplayResourceRP rpmsg = {
            .mID      = ((struct GalliumBase *)GalliumBase)->galliumMId_DisplayResourceRP,
            .resource = srcPipeResource,
            .srcx     = xSrc,
            .srcy     = ySrc,
            .rastport = destRP,
            .dstx     = xDest,
            .dsty     = yDest,
            .width    = xSize,
            .height   = ySize,
        };

        if (OOP_DoMethod((OOP_Object *)pipe, (OOP_Msg)&rpmsg))
        {
            UnlockLayerRom(L);
            return;
        }
    }

    struct Rectangle renderableLayerRect;
    struct pHidd_Gallium_DisplayResource drmsg = {
        .mID      = ((struct GalliumBase *)GalliumBase)->galliumMId_DisplayResource,
        .resource = srcPipeResource,
        .bitmap   = destRP->BitMap,
    };
    struct Rectangle result;
    struct ClipRect *CR;
    BOOL copied = FALSE;

    renderableLayerRect.MinX = L->bounds.MinX + xDest;
    renderableLayerRect.MaxX = L->bounds.MinX + xDest + xSize - 1;
    renderableLayerRect.MinY = L->bounds.MinY + yDest;
    renderableLayerRect.MaxY = L->bounds.MinY + yDest + ySize - 1;

    /*  Do not clip renderableLayerRect to screen rast port. CRs are already clipped and unclipped
        layer coords are needed. */

    CR = L->ClipRect;

    for (;NULL != CR; CR = CR->Next)
    {
        D(bug("Cliprect (%d, %d, %d, %d), lobs=%p\n",
            CR->bounds.MinX, CR->bounds.MinY, CR->bounds.MaxX, CR->bounds.MaxY,
            CR->lobs);)

        /* I assume this means the cliprect is visible */
        if (NULL == CR->lobs)
        {
            if (AndRectRect(&renderableLayerRect, &CR->bounds, &result))
            {
                /* This clip rect intersects renderable layer rect */
                drmsg.srcx =   xSrc + result.MinX - L->bounds.MinX - xDest; /* x in the source buffer */
                drmsg.srcy =   ySrc + result.MinY - L->bounds.MinY - yDest; /* y in the source buffer */
                drmsg.dstx =   result.MinX; /* Absolute (on bitmap) X of dest blit */
                drmsg.dsty =   result.MinY; /* Absolute (on bitmap) Y of dest blit */
                drmsg.width =  result.MaxX - result.MinX + 1; /* width of the rect in source buffer */
                drmsg.height = result.MaxY - result.MinY + 1; /* height of the rect in source buffer */

                OOP_DoMethod((OOP_Object *)pipe, (OOP_Msg)&drmsg);

                copied = TRUE;
            }
        }
    }

    /* Tell the display about the blit, the way graphics.library does after
     * every rendering operation: while it composes, the compositor shows
     * the changed rectangle (the bitmap's own UpdateRect never reaches it);
     * otherwise the display passes the change on to the bitmap. */
    if (copied)
    {
        OOP_Object * bm = HIDD_BM_OBJ(destRP->BitMap);
        IPTR display = 0;
        WORD x = renderableLayerRect.MinX;
        WORD y = renderableLayerRect.MinY;
        UWORD width  = renderableLayerRect.MaxX - renderableLayerRect.MinX + 1;
        UWORD height = renderableLayerRect.MaxY - renderableLayerRect.MinY + 1;

        OOP_GetAttr(bm, aHidd_BitMap_Display, &display);
        if (display)
            HIDD_Display_UpdateRect((OOP_Object *)display, bm, x, y, width, height);
        else
        {
            struct pHidd_BitMap_UpdateRect urmsg = {
                .mID    =   ((struct GalliumBase *)GalliumBase)->galliumMId_UpdateRect,
                .x      =   x,
                .y      =   y,
                .width  =   width,
                .height =   height
            };

            OOP_DoMethod(bm, (OOP_Msg)&urmsg);
        }
    }

    UnlockLayerRom(L);

    AROS_LIBFUNC_EXIT
}
