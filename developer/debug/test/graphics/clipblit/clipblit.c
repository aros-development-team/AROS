/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    ClipBlit() with the same RastPort as source and destination.

    A layer on a private bitmap, partly covered by a second layer, holds a
    pattern that is also kept in a bitmap of its own. Every blit is done twice:
    from the separate bitmap, where nothing can overlap, and within the layer.
    Both must leave the same pixels.

    On a truecolor bitmap, a colour set with RPTAG_FgColor must also survive a
    blit that clears.
*/

#include <cybergraphx/cybergraphics.h>
#include <dos/dos.h>
#include <graphics/gfx.h>
#include <graphics/layers.h>
#include <graphics/rastport.h>
#include <graphics/rpattr.h>
#include <intuition/screens.h>
#include <proto/cybergraphics.h>
#include <proto/graphics.h>
#include <proto/intuition.h>
#include <proto/layers.h>

#include <stdio.h>
#include <string.h>

#define WIDTH   112
#define HEIGHT  72

/* The rectangle that is blitted, with room around it for the moves */
#define XSRC    32
#define YSRC    20
#define XSIZE   48
#define YSIZE   32

static UBYTE before[WIDTH * HEIGHT * 3];
static UBYTE want[WIDTH * HEIGHT * 3];
static UBYTE got[WIDTH * HEIGHT * 3];

static const UBYTE minterms[] =
{
    0x0A, 0xC0, 0x30, 0x50, 0x60, 0x80, 0x90, 0xA0, 0xE0, 0xF0
};

static const struct
{
    WORD dx, dy;
} moves[] =
{
    {  0,  0 },
    {  1,  0 }, { -1,  0 }, { 13, 0 }, { -13, 0 },
    {  0,  1 }, {  0, -1 }, {  0, 9 }, {  0, -9 },
    {  5, -2 }, { -7,  4 }, {  3, -6 }, { -2,  7 }, { 30, 18 }
};

static ULONG checks, failures;

static void check(BOOL okay, CONST_STRPTR label, ULONG minterm, LONG dx, LONG dy)
{
    checks++;
    if (!okay)
    {
        failures++;
        printf("FAIL minterm 0x%02lX moved by %ld,%ld: %s\n",
               (unsigned long)minterm, (long)dx, (long)dy, label);
    }
}

static BOOL readback(struct RastPort *rp, BOOL truecolor, UBYTE *buffer)
{
    if (truecolor)
        return ReadPixelArray(buffer, 0, 0, WIDTH * 3, rp, 0, 0, WIDTH, HEIGHT,
                              RECTFMT_RGB) == WIDTH * HEIGHT;

    return ReadPixelArray8(rp, 0, 0, WIDTH - 1, HEIGHT - 1, buffer, NULL)
           == WIDTH * HEIGHT;
}

static void draw_pattern(struct RastPort *rp)
{
    WORD x, y;

    for (y = 0; y < HEIGHT; y += 3)
        for (x = 0; x < WIDTH; x += 3)
        {
            SetAPen(rp, ((x * x) / 9 + (y * 5) / 3 + x / 7) & 3);
            RectFill(rp, x, y, (x + 2 < WIDTH) ? x + 2 : WIDTH - 1, y + 2);
        }
}

static void exercise(struct RastPort *pattern, struct RastPort *rp, BOOL truecolor)
{
    ULONG m, i;
    BOOL okay;

    for (m = 0; m < sizeof(minterms); m++)
        for (i = 0; i < sizeof(moves) / sizeof(moves[0]); i++)
        {
            UBYTE minterm = minterms[m];
            WORD dx = moves[i].dx, dy = moves[i].dy;

            /* For the plain copy only moves along one axis are checked */
            if (minterm == 0xC0 && dx && dy)
                continue;

            ClipBlit(pattern, 0, 0, rp, 0, 0, WIDTH, HEIGHT, 0xC0);
            okay = readback(rp, truecolor, before);
            ClipBlit(pattern, XSRC, YSRC, rp, XSRC + dx, YSRC + dy,
                     XSIZE, YSIZE, minterm);
            okay &= readback(rp, truecolor, want);

            ClipBlit(pattern, 0, 0, rp, 0, 0, WIDTH, HEIGHT, 0xC0);
            ClipBlit(rp, XSRC, YSRC, rp, XSRC + dx, YSRC + dy,
                     XSIZE, YSIZE, minterm);
            okay &= readback(rp, truecolor, got);

            check(okay, "cannot read the pixels", minterm, dx, dy);
            if (!okay)
                continue;

            check(!memcmp(want, got, sizeof(got)), "wrong pixels", minterm, dx, dy);

            /* The comparison means nothing if the blit had nothing to change */
            if (minterm != 0xA0 && (dx || dy || minterm == 0x0A))
                check(memcmp(before, want, sizeof(want)) != 0,
                      "the reference blit changed nothing", minterm, dx, dy);

            if (minterm == 0x0A && !dx && !dy)
            {
                ClipBlit(pattern, 0, 0, rp, 0, 0, WIDTH, HEIGHT, 0xC0);
                SetAPen(rp, 0);
                RectFill(rp, XSRC, YSRC, XSRC + XSIZE - 1, YSRC + YSIZE - 1);
                okay = readback(rp, truecolor, want);
                check(okay && !memcmp(want, got, sizeof(got)),
                      "not cleared to pen 0", minterm, dx, dy);
            }
        }
}

/* With the pens disabled the colour exists only in the RastPort itself */
static void clear_keeps_colour(struct RastPort *rp)
{
    struct TagItem tags[] =
    {
        { RPTAG_PenMode, FALSE },
        { RPTAG_FgColor, 0xFFC04080 },
        { TAG_DONE, 0 }
    };
    BOOL okay;

    SetAPen(rp, 0);
    RectFill(rp, 0, 0, WIDTH - 1, HEIGHT - 1);
    okay = readback(rp, TRUE, before);

    SetRPAttrsA(rp, tags);
    RectFill(rp, 0, 0, WIDTH - 1, HEIGHT - 1);
    okay &= readback(rp, TRUE, want);

    BltBitMapRastPort(rp->BitMap, 0, 0, rp, 0, 0, WIDTH, HEIGHT, 0x0A);
    RectFill(rp, 0, 0, WIDTH - 1, HEIGHT - 1);
    okay &= readback(rp, TRUE, got);

    check(okay, "cannot read the pixels", 0x0A, 0, 0);
    if (okay)
    {
        check(memcmp(before, want, sizeof(want)) != 0,
              "the colour cannot be told from pen 0", 0x0A, 0, 0);
        check(!memcmp(want, got, sizeof(got)),
              "the clear replaced the foreground colour", 0x0A, 0, 0);
    }
}

int main(void)
{
    struct Screen *screen = LockPubScreen(NULL);
    struct BitMap *bm = NULL, *patbm = NULL;
    struct Layer_Info *info = NULL;
    struct Layer *layer = NULL, *cover = NULL;
    struct RastPort pattern;
    ULONG depth;

    if (!screen)
    {
        puts("FAIL: no public screen");
        return RETURN_FAIL;
    }

    depth = GetBitMapAttr(screen->RastPort.BitMap, BMA_DEPTH);
    bm    = AllocBitMap(WIDTH + 48, HEIGHT + 16, depth, BMF_CLEAR, screen->RastPort.BitMap);
    patbm = AllocBitMap(WIDTH, HEIGHT, depth, BMF_CLEAR, screen->RastPort.BitMap);
    info  = NewLayerInfo();
    if (bm && info)
        layer = CreateUpfrontLayer(info, bm, 8, 4, 8 + WIDTH - 1, 4 + HEIGHT - 1,
                                   LAYERSMART, NULL);
    if (layer)
        cover = CreateUpfrontLayer(info, bm, 64, 40, WIDTH + 40, HEIGHT + 10,
                                   LAYERSMART, NULL);

    if (patbm && cover)
    {
        InitRastPort(&pattern);
        pattern.BitMap = patbm;
        draw_pattern(&pattern);
        exercise(&pattern, layer->rp, depth > 8);
        if (depth > 8)
            clear_keeps_colour(&pattern);
    }
    else
    {
        puts("FAIL: cannot set up the layers");
        failures++;
    }

    if (cover)
        DeleteLayer(0, cover);
    if (layer)
        DeleteLayer(0, layer);
    if (info)
        DisposeLayerInfo(info);
    WaitBlit();
    if (patbm)
        FreeBitMap(patbm);
    if (bm)
        FreeBitMap(bm);
    UnlockPubScreen(NULL, screen);

    printf("clipblit: %lu checks, %lu failed\n",
           (unsigned long)checks, (unsigned long)failures);
    return failures ? RETURN_ERROR : RETURN_OK;
}
