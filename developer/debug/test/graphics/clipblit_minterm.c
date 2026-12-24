/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    ClipBlit() within one RastPort: minterms of overlapping blits.

    Works on its own off-screen bitmap. Success prints
      clipblit_minterm: 9 checks, 0 failed
    and returns zero.
*/

#include <graphics/gfx.h>
#include <graphics/rastport.h>
#include <proto/exec.h>
#include <proto/graphics.h>

#include <stdio.h>

#define WIDTH  64
#define HEIGHT 32
#define DEPTH  8
#define MASK   0xFF

static unsigned checks, failed;

static LONG pattern(int x, int y)
{
    return (x * 3 + y * 7 + 1) & MASK;
}

/* What a pixel becomes, for the minterms used below */
static LONG result(UBYTE minterm, LONG src, LONG dst)
{
    switch (minterm)
    {
    case 0x00: return 0;            /* clear */
    case 0xF0: return MASK;         /* set */
    case 0x50: return ~dst & MASK;  /* invert the destination */
    case 0x30: return ~src & MASK;  /* inverted copy */
    case 0x60: return src ^ dst;
    default:   return src;          /* 0xC0, copy */
    }
}

static void test(struct RastPort *rp, const char *name, UBYTE minterm,
                 int sx, int sy, int dx, int dy, int w, int h)
{
    int x, y, bad = 0;

    for (y = 0; y < HEIGHT; y++)
        for (x = 0; x < WIDTH; x++)
        {
            SetAPen(rp, pattern(x, y));
            WritePixel(rp, x, y);
        }

    ClipBlit(rp, sx, sy, rp, dx, dy, w, h, minterm);

    for (y = 0; y < HEIGHT; y++)
        for (x = 0; x < WIDTH; x++)
        {
            LONG want = pattern(x, y);

            if (x >= dx && x < dx + w && y >= dy && y < dy + h)
                want = result(minterm, pattern(x - dx + sx, y - dy + sy), want);
            if ((LONG)ReadPixel(rp, x, y) != want)
                bad++;
        }

    checks++;
    if (bad)
    {
        failed++;
        printf("FAIL %s: %d wrong pixels\n", name, bad);
    }
    else
        printf("PASS %s\n", name);
}

int main(void)
{
    struct BitMap *bm = AllocBitMap(WIDTH, HEIGHT, DEPTH, BMF_CLEAR, NULL);
    struct RastPort rp;

    if (!bm)
    {
        printf("FAIL no bitmap\n");
        return 20;
    }
    InitRastPort(&rp);
    rp.BitMap = bm;

    /* An area onto itself */
    test(&rp, "clear in place", 0x00, 8, 4, 8, 4, 40, 20);
    test(&rp, "set in place", 0xF0, 8, 4, 8, 4, 40, 20);
    test(&rp, "invert destination in place", 0x50, 8, 4, 8, 4, 40, 20);
    test(&rp, "invert source in place", 0x30, 8, 4, 8, 4, 40, 20);
    test(&rp, "exclusive or in place", 0x60, 8, 4, 8, 4, 40, 20);
    test(&rp, "copy in place", 0xC0, 8, 4, 8, 4, 40, 20);

    /* The source does not matter */
    test(&rp, "clear, overlapping", 0x00, 8, 4, 12, 6, 40, 20);
    test(&rp, "invert destination, overlapping", 0x50, 8, 4, 12, 6, 40, 20);

    /* This one still depends on the order */
    test(&rp, "copy, overlapping", 0xC0, 8, 4, 12, 6, 40, 20);

    WaitBlit();
    FreeBitMap(bm);
    printf("clipblit_minterm: %u checks, %u failed\n", checks, failed);
    return failed ? 10 : 0;
}
