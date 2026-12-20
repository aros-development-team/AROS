/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    IntelHD scanout scaling helper.
*/
#include "intelhd_intern.h"

/*
 * Nearest-neighbour aspect-fit scaler for the eDP letterbox backbuffer.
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
