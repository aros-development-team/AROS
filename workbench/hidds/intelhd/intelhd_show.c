/*
    IntelHD Hidd_Gfx Show method - copies bitmap to GTT framebuffer
    Copyright 2026, The AROS Development Team.
*/
#include "intelhd_intern.h"
#include <proto/oop.h>
#include <proto/exec.h>
#include <exec/tasks.h>
#include <libdrm/arosdrmmode.h>
#include <libdrm/arosdrm.h>

#undef HiddBitMapAttrBase
#undef HiddPixFmtAttrBase
#define HiddBitMapAttrBase          (SD(cl)->bitMapAttrBase)
#define HiddPixFmtAttrBase          (SD(cl)->pixFmtAttrBase)

#define DEBUG 0
#include <aros/debug.h>

/*
 * Nearest-neighbour aspect-fit scaler for the HSW eDP letterbox backbuffer.
 * dst/src pitches are in bytes; bpp is 2/3/4 (AROS 16/24/32-bit).
 */
void intelhd_scale_copy(APTR dst, ULONG dst_pitch, const APTR src, ULONG src_pitch,
                        ULONG dst_w, ULONG dst_h, ULONG src_w, ULONG src_h,
                        ULONG bpp)
{
    ULONG y, x;

    if (!dst || !src || !dst_w || !dst_h || !src_w || !src_h)
        return;

    for (y = 0; y < dst_h; y++)
    {
        ULONG sy = (y * src_h) / dst_h;
        UBYTE *s = (UBYTE *)src + sy * src_pitch;
        UBYTE *d = (UBYTE *)dst + y * dst_pitch;

        for (x = 0; x < dst_w; x++)
        {
            ULONG sx = (x * src_w) / dst_w;
            switch (bpp)
            {
            case 4:
                ((ULONG *)d)[x] = ((ULONG *)s)[sx];
                break;
            case 2:
                ((UWORD *)d)[x] = ((UWORD *)s)[sx];
                break;
            case 3:
                d[x * 3 + 0] = s[sx * 3 + 0];
                d[x * 3 + 1] = s[sx * 3 + 1];
                d[x * 3 + 2] = s[sx * 3 + 2];
                break;
            default:
                d[x] = s[sx];
                break;
            }
        }
    }
}

OOP_Object *METHOD(IntelHDDisplay, Hidd_Display, Show)
{
    OOP_Object *bm = msg->bitMap;
    struct IntelHDCardData *carddata = &(SD(cl)->carddata);
    IPTR width = 0, height = 0;

    IBUG("[IntelHD] Display::Show bm=%p flags=%lu\n", (APTR)bm,
        (unsigned long)msg->flags);

    if (bm)
    {
        IPTR pitch = 0, bpp = 0;
        OOP_Object *pf = NULL;

        /* Query through attributes so a software-cursor wrapper bitmap works
         * transparently (it forwards Get to the real bitmap). */
        OOP_GetAttr(bm, aHidd_BitMap_Width, &width);
        OOP_GetAttr(bm, aHidd_BitMap_Height, &height);
        OOP_GetAttr(bm, aHidd_BitMap_BytesPerRow, &pitch);
        OOP_GetAttr(bm, aHidd_BitMap_PixFmt, (IPTR *)&pf);
        if (pf)
            OOP_GetAttr(pf, aHidd_PixFmt_BytesPerPixel, &bpp);
        if (!bpp)
            bpp = 4;

        IBUG("[IntelHD] Display::Show bm geometry %lux%lu pitch=%lu bpp=%lu\n",
            (unsigned long)width, (unsigned long)height,
            (unsigned long)pitch, (unsigned long)bpp);

        if (width && height &&
            (width != carddata->mode_width ||
             height != carddata->mode_height ||
             bpp * 8 != carddata->mode_bpp))
        {
            intelhd_set_mode_by_resolution(carddata, carddata->selected_connector,
                width, height, pitch, bpp * 8);
        }
    }

    {
        struct TagItem hide = { aHidd_BitMap_Visible, FALSE };
        struct TagItem show = { aHidd_BitMap_Visible, TRUE };

        if (SD(cl)->shownbm && SD(cl)->shownbm != bm)
            OOP_SetAttrs(SD(cl)->shownbm, &hide);
        SD(cl)->shownbm = bm;
        if (bm)
            OOP_SetAttrs(bm, &show);
    }

    /*
     * Mirror the full bitmap immediately (like the V11 Show). graphics/compositor
     * also calls UpdateRect after Show, but doing it here guarantees the scanout
     * is fully refreshed even if a mode-switch path skips that UpdateRect.
     */
    if (bm && width && height)
    {
        struct pHidd_BitMap_UpdateRect ur;

        ur.mID = OOP_GetMethodID(IID_Hidd_BitMap, moHidd_BitMap_UpdateRect);
        ur.x = 0;
        ur.y = 0;
        ur.width = (WORD)width;
        ur.height = (WORD)height;
        OOP_DoMethod(bm, (OOP_Msg)&ur);
    }

    return bm;
}
