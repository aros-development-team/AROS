/* Copyright (C) 2026, The AROS Development Team. All rights reserved. */
#include <graphics/gfx.h>
#include <graphics/rastport.h>
#include <intuition/screens.h>
#include <proto/graphics.h>
#include <proto/intuition.h>
#include <proto/cybergraphics.h>
#include <cybergraphx/cybergraphics.h>
#include <stdio.h>
#include <string.h>

/* A mask selecting pen planes must not suppress RGB components. */
int main(void)
{
    struct Screen *screen = LockPubScreen(NULL);
    struct BitMap *bm;
    struct RastPort rp;
    static UBYTE pixels[2][32 * 32 * 3];
    int i, result = 20;
    if (!screen)
        return 20;
    if (GetBitMapAttr(screen->RastPort.BitMap, BMA_DEPTH) <= 8)
    {
        puts("SKIP: requires a truecolor screen");
        result = 0;
        goto done;
    }
    bm = AllocBitMap(32, 32, GetBitMapAttr(screen->RastPort.BitMap, BMA_DEPTH),
                     BMF_CLEAR, screen->RastPort.BitMap);
    if (!bm)
        goto done;
    printf("Depth field %u, BMA_DEPTH %lu\n", (unsigned)bm->Depth,
           (unsigned long)GetBitMapAttr(bm, BMA_DEPTH));
    if (GetBitMapAttr(bm, BMA_DEPTH) <= 8)
        goto release;
    InitRastPort(&rp);
    rp.BitMap = bm;
    for (i = 0; i < 2; ++i)
    {
        SetWriteMask(&rp, 0xff);
        SetABPenDrMd(&rp, 0, 0, JAM2);
        RectFill(&rp, 0, 0, 31, 31);
        SetAPen(&rp, 1);
        SetWriteMask(&rp, i ? 1 : 0xff);
        /* The generic ellipse path uses DrawPixel and honours the GC mask. */
        DrawEllipse(&rp, 16, 16, 10, 8);
        SetWriteMask(&rp, 0xff);
        if (ReadPixelArray(pixels[i], 0, 0, 96, &rp, 0, 0, 32, 32, RECTFMT_RGB) != 1024)
            goto release;
    }
    if (!memcmp(pixels[0], pixels[0] + 3 * (16 * 32 + 26), 3))
        puts("No reference contrast at the rightmost point of the ellipse");
    else
    {
        result = memcmp(pixels[0], pixels[1], sizeof(pixels[0])) ? 10 : 0;
        puts(result ? "FAIL: masked ellipse differs" : "PASS: ellipses match");
    }
release:
    FreeBitMap(bm);
done:
    UnlockPubScreen(NULL, screen);
    return result;
}
