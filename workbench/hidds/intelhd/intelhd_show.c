/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    IntelHD Display Show method and scanout scaling helper.
*/
#include "intelhd_intern.h"

#include <proto/oop.h>

#undef HiddBitMapIntelHDAttrBase
#define HiddBitMapIntelHDAttrBase (SD(cl)->bitMapIntelHDAttrBase)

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
    struct pHidd_Display_Show mymsg = *msg;
    OOP_Object *real = NULL;

    if (msg->bitMap)
    {
        OOP_GetAttr(msg->bitMap, aHidd_BitMap_IntelHD_Self, (IPTR *)&real);
        if (real)
            mymsg.bitMap = real;
    }

    IBUG("[IntelHD] Display::Show bm=%p flags=%lu\n",
        (APTR)msg->bitMap, (unsigned long)msg->flags);

    {
        OOP_Object *ret = (OOP_Object *)OOP_DoSuperMethod(cl, o, (OOP_Msg)&mymsg);

        if (ret && msg->bitMap && mymsg.bitMap != msg->bitMap)
            ret = msg->bitMap;
        return ret;
    }
}
