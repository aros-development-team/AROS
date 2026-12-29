/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    Host test for ZunePaint_Row: gradients, textures and patterns, sampled
    as both backends sample them.
*/

#include <stdio.h>
#include <string.h>

#include "zune_paint.h"

static int failures;

static void expect(const char *what, ULONG got, ULONG want)
{
    if (got != want)
    {
        printf("FAIL %-40s got %08lx want %08lx\n", what, (unsigned long)got, (unsigned long)want);
        failures++;
    }
}

int main(void)
{
    static const struct ZunePaintStop bw[] = { { 0.0f, 0xFF000000 }, { 1.0f, 0xFFFFFFFF } };
    static const struct ZunePaintStop step[] = { { 0.0f, 0xFF0000FF }, { 0.5f, 0xFF0000FF },
                                                 { 0.5f, 0xFFFF0000 }, { 1.0f, 0xFFFF0000 } };
    static const UBYTE ids[2][4] = { { 1, 2, 3, 99 }, { 4, 5, 6, 99 } };
    UBYTE tex[2][4][4];     /* texel n as bytes A R G B, each distinct */
    struct ZunePaint p;
    struct ZuneRasterPaint rp;
    ULONG row[12];
    int i;

    /* Linear, 100 px left to right from x = 10: centres clamp outside, ramp inside */
    memset(&p, 0, sizeof p);
    p.kind = ZUNE_PAINT_LINEAR;
    p.x0 = 10; p.y0 = 0; p.dx = 1.0f / 100; p.dy = 0;
    p.stops = bw; p.stop_count = 2;
    ZunePaint_Row(&p, 9, 5, 1, row);
    expect("linear before start", row[0], 0xFF000000);
    ZunePaint_Row(&p, 59, 5, 1, row);
    expect("linear midpoint (t = 0.495)", row[0], 0xFF7E7E7E);
    ZunePaint_Row(&p, 110, 5, 1, row);
    expect("linear after end", row[0], 0xFFFFFFFF);

    /* Coincident stops make a hard step */
    p.stops = step; p.stop_count = 4;
    ZunePaint_Row(&p, 59, 0, 2, row);
    expect("step, left of it", row[0], 0xFF0000FF);
    expect("step, right of it", row[1], 0xFFFF0000);

    /* Radial, radius 10 at (20, 20) */
    memset(&p, 0, sizeof p);
    p.kind = ZUNE_PAINT_RADIAL;
    p.x0 = 20.5f; p.y0 = 20.5f; p.inv_r = 0.1f;
    p.stops = bw; p.stop_count = 2;
    ZunePaint_Row(&p, 20, 20, 1, row);
    expect("radial centre", row[0], 0xFF000000);
    ZunePaint_Row(&p, 25, 20, 1, row);
    expect("radial half way", row[0], 0xFF808080);
    ZunePaint_Row(&p, 40, 20, 1, row);
    expect("radial outside", row[0], 0xFFFFFFFF);

#define TEXEL(n) (((ULONG)(0x80 + (n)) << 24) | ((ULONG)(n) << 16) | ((0x10 + (n)) << 8) | (0x20 + (n)))
    /* Texture: the 3x2 source at (0, 0) of a 4-wide image, origin (100, 50) */
    memset(&p, 0, sizeof p);
    p.kind = ZUNE_PAINT_TEXTURE;
    for (i = 0; i < 8; i++)
    {
        UBYTE n = ids[i / 4][i % 4], *t = tex[i / 4][i % 4];

        t[0] = 0x80 + n; t[1] = n; t[2] = 0x10 + n; t[3] = 0x20 + n;
    }
    p.texels = &tex[0][0][0]; p.pitch = 16;
    p.sw = 3; p.sh = 2; p.ox = 100; p.oy = 50;
    p.wrap_u = ZUNE_PAINT_WRAP_REPEAT; p.wrap_v = ZUNE_PAINT_WRAP_REPEAT;
    ZunePaint_Row(&p, 98, 51, 7, row);
    {
        static const ULONG want[] = { 5, 6, 4, 5, 6, 4, 5 };

        for (i = 0; i < 7; i++)
            expect("texture repeat, row 1", row[i], TEXEL(want[i]));
    }
    p.wrap_u = ZUNE_PAINT_WRAP_MIRROR;
    ZunePaint_Row(&p, 100, 52, 7, row);
    {
        static const ULONG want[] = { 1, 2, 3, 3, 2, 1, 1 };

        for (i = 0; i < 7; i++)
            expect("texture mirror, row wraps to 0", row[i], TEXEL(want[i]));
    }
    p.wrap_u = ZUNE_PAINT_WRAP_CLAMP; p.wrap_v = ZUNE_PAINT_WRAP_CLAMP;
    ZunePaint_Row(&p, 98, 40, 6, row);
    {
        static const ULONG want[] = { 1, 1, 1, 2, 3, 3 };

        for (i = 0; i < 6; i++)
            expect("texture clamp, above", row[i], TEXEL(want[i]));
    }

    /* Stretched: 3 x 2 texels over 6 x 4 pixels, each texel twice */
    p.dw = 6; p.dh = 4;
    ZunePaint_Row(&p, 100, 52, 6, row);
    {
        static const ULONG want[] = { 4, 4, 5, 5, 6, 6 };

        for (i = 0; i < 6; i++)
            expect("texture scaled, lower half", row[i], TEXEL(want[i]));
    }

    /* A tint multiplies each channel: alpha by 0x80, red by 0xFF, the rest by 0 */
    p.tint = 0x80FF0000;
    ZunePaint_Row(&p, 100, 50, 1, row);
    expect("texture tinted", row[0],
           ((ULONG)((0x81 * 0x80 + 127) / 255) << 24) | (1 << 16));
    p.tint = 0; p.dw = p.dh = 0;

    /* Pattern: bit 15 leftmost, from the origin, two rows */
    memset(&p, 0, sizeof p);
    p.kind = ZUNE_PAINT_PATTERN;
    p.bits[0] = 0xAAAA; p.bits[1] = 0x5555;
    p.fg = 0xFFFFFFFF; p.bg = 0xFF000000;
    p.ox = 3; p.oy = 7;
    ZunePaint_Row(&p, 3, 7, 2, row);
    expect("pattern row 0, first", row[0], p.fg);
    expect("pattern row 0, second", row[1], p.bg);
    ZunePaint_Row(&p, 3, 8, 1, row);
    expect("pattern row 1, first", row[0], p.bg);
    ZunePaint_Row(&p, 2, 9, 1, row);
    expect("pattern left of origin", row[0], p.bg);

    /* Solid goes to the rasteriser as a colour, the rest as a sampler */
    p.kind = ZUNE_PAINT_SOLID; p.argb = 0x80123456;
    ZunePaint_ForRaster(&p, &rp);
    expect("solid is not sampled", rp.sample == NULL, 1);
    expect("solid colour", rp.argb, 0x80123456);
    p.kind = ZUNE_PAINT_PATTERN;
    ZunePaint_ForRaster(&p, &rp);
    expect("pattern is sampled", rp.sample == ZunePaint_Row && rp.ctx == &p, 1);

    printf("%s (%d failure%s)\n", failures ? "FAILED" : "paint: all passed", failures, failures == 1 ? "" : "s");
    return failures != 0;
}
