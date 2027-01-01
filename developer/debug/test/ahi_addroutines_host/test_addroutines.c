/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.
*/

#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>

#include <exec/types.h>

/* Some mixers share the full signature but use only one scale or start point. */
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-parameter"
#include "addroutines.inc"
#pragma GCC diagnostic pop

static int failures;

struct mixer {
    const char *name;
    ADDFUNC *mix;
    int inputs;
    int outputs;
    BOOL backward;
};

#define MIXERS(name, in, out) \
    { #name, name, in, out, FALSE }, { #name "B", name##B, in, out, TRUE }

static const struct mixer mixers[] = {
    MIXERS(AddLongMono, 1, 1),
    MIXERS(AddLongStereo, 1, 2),
    MIXERS(AddLongsMono, 2, 1),
    MIXERS(AddLongsStereo, 2, 2),
    MIXERS(Add71Mono, 8, 1),
    MIXERS(Add71Stereo, 8, 2),
    MIXERS(AddLong71, 1, 8),
    MIXERS(AddLongs71, 2, 8),
    MIXERS(Add7171, 8, 8)
};

/* Weight the samples directly. C division truncates, so round negative remainders down. */
static LONG reference(LONG a, LONG b, int64_t weight)
{
    const int64_t unit = INT64_C(1) << 32;
    int64_t sum = a * (unit - weight) + b * weight;

    return (LONG)(sum / unit - (sum % unit < 0));
}

static void check_pair(const struct mixer *m, LONG a, LONG b, int solo)
{
    /* Four quarter steps within one edge, ending just below the next frame.
       B reads the edge in reverse, weighted by 2^32 minus the fraction. */
    static const int64_t forward[] = { 0x3fffffff, 0x7fffffff, 0xbfffffff, 0xffffffff };
    static const int64_t backward[] = { 1, 0x40000001, 0x80000001, 0xc0000001 };
    const int64_t *weights = m->backward ? backward : forward;
    const Fixed64 step = 0x40000000LL;
    Fixed64 offset = m->backward ? 0xffffffffLL : 0x100000000LL + step - 1;
    LONG src[2 * 8], dst[4 * 8] = {0}, history[16] = {0};
    void *out = dst;
    int channels = m->outputs;
    LONG left = 65536, right = 65536;

    /* Alternate directions across channels. Read actual neighbours, bypassing history. */
    for (int c = 0; c < m->inputs; ++c) {
        src[c] = (c % 2) ? b : a;
        src[c + m->inputs] = (c % 2) ? a : b;
    }

    /* Isolate each input of a mono downmix at unity gain, without losing a low bit. */
    if (m->outputs == 1 && m->inputs > 1) {
        left = solo ? 0 : 65536;
        right = solo ? 65536 : 0;
    }
    if (m->outputs == 8 && m->inputs < 8)
        channels = 2;

    LONG mixed = m->mix(4, left, right, history, history + 2, src, &out, m->backward,
                        step, &offset, FALSE);
    for (int i = 0; i < 4; ++i) {
        for (int c = 0; c < channels; ++c) {
            int input = m->inputs == 1 ? 0 : c + solo;
            LONG start = src[m->backward * m->inputs + input];
            LONG end = src[(!m->backward) * m->inputs + input];
            LONG expected = reference(start, end, weights[i]);
            LONG actual = dst[i * m->outputs + c];
            LONG low = a < b ? a : b;
            LONG high = a > b ? a : b;

            if (i >= mixed || actual < low || actual > high || actual != expected) {
                fprintf(stderr, "%s frame %d input %d output %d: %" PRId32 " -> %" PRId32
                        " expected %" PRId32 ", got %" PRId32 "\n",
                        m->name, i, input, c, start, end, expected, actual);
                ++failures;
            }
        }
    }
}

int main(void)
{
    static const LONG pairs[][2] = {
        { 0x3f000000, -0x3f000000 },
        { -1234567, 89012 },
        { 0x50000000, -0x50000000 },
        { INT32_MAX, INT32_MIN }
    };

    for (size_t i = 0; i < sizeof mixers / sizeof mixers[0]; ++i) {
        const struct mixer *m = &mixers[i];
        int passes = m->outputs == 1 && m->inputs > 1 ? 2 : 1;

        for (int solo = 0; solo < passes; ++solo) {
            for (size_t p = 0; p < sizeof pairs / sizeof pairs[0]; ++p) {
                check_pair(m, pairs[p][0], pairs[p][1], solo);
                check_pair(m, pairs[p][1], pairs[p][0], solo);
            }
        }
    }
    return failures ? EXIT_FAILURE : EXIT_SUCCESS;
}
