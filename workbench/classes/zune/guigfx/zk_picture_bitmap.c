/* SPDX-License-Identifier: MIT */
/* zk_picture_from_bitmap: see zk_picture.h. */
#include <exec/memory.h>
#include <graphics/gfx.h>
#include <graphics/rastport.h>
#include <cybergraphx/cybergraphics.h>
#include <proto/exec.h>
#include <proto/graphics.h>
#include <proto/cybergraphics.h>
#include "zk_picture.h"
#include "zk_picture_core.h"

UBYTE *zk_picture_from_bitmap(struct BitMap *bm, LONG w, LONG h, const ULONG *rgb32, ULONG ncolors)
{
    struct RastPort rp, temprp;
    ULONG depth;
    UBYTE *px, *pens, *line;
    LONG y;

    if (!bm || w < 1 || h < 1 || w > 16383 || h > 32767)
        return NULL;
    if (!(px = AllocVec((ULONG)w * h * 4, MEMF_ANY)))
        return NULL;
    InitRastPort(&rp);
    rp.BitMap = bm;
    depth = GetBitMapAttr(bm, BMA_DEPTH);

    if (depth > 8) {
        LONG i;
        ReadPixelArray(px, 0, 0, w * 4, &rp, 0, 0, w, h, RECTFMT_ARGB);
        for (i = 0; i < w * h; i++)
            px[4 * i] = 255;
        return px;
    }

    /* ReadPixelLine8() wants a one-line bitmap of the same depth and may
       write up to the next multiple of 16 pixels. */
    temprp = rp;
    temprp.Layer = NULL;
    if (!(temprp.BitMap = AllocBitMap((w + 15) & ~15, 1, depth, 0, NULL))) {
        FreeVec(px);
        return NULL;
    }
    if (!(pens = AllocVec((ULONG)((w + 15) & ~15) * h, MEMF_ANY))) {
        FreeBitMap(temprp.BitMap);
        FreeVec(px);
        return NULL;
    }
    for (y = 0, line = pens; y < h; y++, line += (w + 15) & ~15)
        ReadPixelLine8(&rp, 0, y, w, line, &temprp);
    zk_picture_clut_to_argb(pens, w, h, (w + 15) & ~15, (const uint32_t *)rgb32, ncolors, px);
    FreeVec(pens);
    FreeBitMap(temprp.BitMap);
    return px;
}
