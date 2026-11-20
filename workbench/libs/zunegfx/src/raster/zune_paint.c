/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    ZuneGfx Library - fills resolved to plain data
*/

#include <math.h>
#include <stddef.h>

#include "zune_paint.h"

/* The gradient's colour at t, clamped to the first and last stop */
static ULONG gradient(const struct ZunePaint *p, float t)
{
    const struct ZunePaintStop *s = p->stops;
    UWORD i, n = p->stop_count;
    ULONG c0, c1, out = 0;
    float f;
    UBYTE shift;

    if (!n)
        return 0;
    if (t <= s[0].position)
        return s[0].argb;
    if (t >= s[n - 1].position)
        return s[n - 1].argb;

    for (i = 1; i < n - 1 && t >= s[i].position; i++)
        ;
    f = s[i].position - s[i - 1].position;
    if (f <= 0.0f)
        return s[i].argb;
    f = (t - s[i - 1].position) / f;

    c0 = s[i - 1].argb;
    c1 = s[i].argb;
    for (shift = 0; shift <= 24; shift += 8)
    {
        float a = (c0 >> shift) & 0xFF, b = (c1 >> shift) & 0xFF;

        out |= (ULONG)(a + (b - a) * f + 0.5f) << shift;
    }
    return out;
}

static WORD wrap(WORD v, WORD size, UBYTE mode)
{
    switch (mode)
    {
    case ZUNE_PAINT_WRAP_REPEAT:
        v %= size;
        return v < 0 ? v + size : v;

    case ZUNE_PAINT_WRAP_MIRROR:
        v %= 2 * size;
        if (v < 0)
            v += 2 * size;
        return v < size ? v : 2 * size - 1 - v;

    default:
        return v < 0 ? 0 : (v >= size ? size - 1 : v);
    }
}

void ZunePaint_Row(void *paint, WORD x, WORD y, UWORD len, ULONG *argb)
{
    const struct ZunePaint *p = paint;
    float px = x + 0.5f - p->x0, py = y + 0.5f - p->y0;
    UWORD i;

    switch (p->kind)
    {
    case ZUNE_PAINT_LINEAR:
    {
        float t = px * p->dx + py * p->dy;

        for (i = 0; i < len; i++, t += p->dx)
            argb[i] = gradient(p, t);
        break;
    }

    case ZUNE_PAINT_RADIAL:
        for (i = 0; i < len; i++, px += 1.0f)
            argb[i] = gradient(p, sqrtf(px * px + py * py) * p->inv_r);
        break;

    case ZUNE_PAINT_TEXTURE:
    {
        const UBYTE *row = p->texels + (ULONG)(p->sy + wrap(y - p->oy, p->sh, p->wrap_v)) * p->pitch +
                           (ULONG)p->sx * 4;

        for (i = 0; i < len; i++)
        {
            const UBYTE *t = row + (ULONG)wrap(x + i - p->ox, p->sw, p->wrap_u) * 4;

            argb[i] = ((ULONG)t[0] << 24) | ((ULONG)t[1] << 16) | ((ULONG)t[2] << 8) | t[3];
        }
        break;
    }

    case ZUNE_PAINT_PATTERN:
    {
        UWORD bits = p->bits[(UWORD)(y - p->oy) & 1];

        for (i = 0; i < len; i++)
            argb[i] = bits & (0x8000 >> ((UWORD)(x + i - p->ox) & 15)) ? p->fg : p->bg;
        break;
    }

    default:
        for (i = 0; i < len; i++)
            argb[i] = p->argb;
        break;
    }
}
