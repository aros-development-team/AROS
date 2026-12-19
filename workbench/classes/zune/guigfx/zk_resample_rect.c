/* SPDX-License-Identifier: MIT */
/* zk_resample_argb_rect: see zk_resample.h. Weights are 16.16 fixed
 * point; each output index of an axis has a short list of source indices
 * with weights that add up to exactly 65536. */
#include "zk_resample.h"
#include <exec/memory.h>
#include <proto/exec.h>
#include <stddef.h>
#include <string.h>

#define ONE 65536L
#define MAX_SIDE 32767L

struct axis
{
    long *first;            /* first source index of output i */
    int *count;             /* how many follow                */
    long *at;               /* offset into weight[]           */
    long *weight;
};

static void axis_free(struct axis *a)
{
    FreeVec(a->first);
    FreeVec(a->count);
    FreeVec(a->at);
    FreeVec(a->weight);
}

static long clampi(long v, long lo, long hi)
{
    return v < lo ? lo : v > hi ? hi : v;
}

/* Source span n (in 16.16 units: n << 16) mapped to target t. */
static int axis_make(struct axis *a, long origin, long n, long t, int filter)
{
    long i, k, total = 0;
    int per = filter == ZK_RESAMPLE_NEAREST ? 1 : t < n ? (int)(n / t) + 2 : 2;

    memset(a, 0, sizeof *a);
    a->first = AllocVec((size_t)t * sizeof *a->first, MEMF_ANY);
    a->count = AllocVec((size_t)t * sizeof *a->count, MEMF_ANY);
    a->at = AllocVec((size_t)t * sizeof *a->at, MEMF_ANY);
    a->weight = AllocVec((size_t)t * per * sizeof *a->weight, MEMF_ANY);
    if (!a->first || !a->count || !a->at || !a->weight)
        return 0;

    for (i = 0; i < t; i++) {
        long *w = a->weight + total;
        int c = 0;

        a->at[i] = total;
        if (filter == ZK_RESAMPLE_NEAREST) {
            a->first[i] = origin + clampi(((2 * i + 1) * n) / (2 * t), 0, n - 1);
            w[c++] = ONE;
        } else if (t < n) {
            /* Shrinking: the share of each source pixel in the box. */
            long long s0 = (long long)i * n * ONE / t, s1 = (long long)(i + 1) * n * ONE / t;
            long j0 = (long)(s0 >> 16), j1 = (long)((s1 + ONE - 1) >> 16), sum = 0;

            for (k = j0; k < j1 && k < n; k++) {
                long long lo = s0 > ((long long)k << 16) ? s0 : (long long)k << 16;
                long long hi = s1 < ((long long)(k + 1) << 16) ? s1 : (long long)(k + 1) << 16;
                long v = hi > lo ? (long)(((hi - lo) * ONE) / (s1 - s0)) : 0;
                w[c++] = v;
                sum += v;
            }
            w[c - 1] += ONE - sum;         /* rounding goes to the last */
            a->first[i] = origin + j0;
        } else {
            /* Growing or the same size: linear between two neighbours. */
            long long ctr = ((long long)(2 * i + 1) * n * ONE) / (2 * t) - ONE / 2;
            long j = (long)(ctr >= 0 ? ctr / ONE : -((-ctr + ONE - 1) / ONE));   /* floor */
            long f = (long)(ctr - (long long)j * ONE);

            if (j < 0) { j = 0; f = 0; }
            if (j >= n - 1) { j = n - 1; f = 0; }
            a->first[i] = origin + j;
            w[c++] = ONE - f;
            if (f) w[c++] = f;
        }
        a->count[i] = c;
        total += c;
    }
    return 1;
}

int zk_resample_argb_rect(const unsigned char *source, long sw, long sh, long mod,
                          long sx, long sy, long cw, long ch,
                          unsigned char *out, long w, long h, int filter)
{
    struct axis ax, ay;
    long x, y;
    int ok = 0;

    if (!source || !out || sw < 1 || sh < 1 || sw > MAX_SIDE || sh > MAX_SIDE
        || w < 1 || h < 1 || w > MAX_SIDE || h > MAX_SIDE || mod < sw * 4
        || sx < 0 || sy < 0 || cw < 1 || ch < 1 || sx + cw > sw || sy + ch > sh
        || (filter != ZK_RESAMPLE_NEAREST && filter != ZK_RESAMPLE_SMOOTH))
        return 0;
    memset(&ax, 0, sizeof ax);
    memset(&ay, 0, sizeof ay);
    if (!axis_make(&ax, sx, cw, w, filter) || !axis_make(&ay, sy, ch, h, filter))
        goto done;

    for (y = 0; y < h; y++) {
        const long *wy = ay.weight + ay.at[y];
        for (x = 0; x < w; x++) {
            const long *wx = ax.weight + ax.at[x];
            unsigned char *o = out + 4 * ((size_t)y * w + x);
            unsigned long long sa = 0, sr = 0, sg = 0, sb = 0, sk = 0;
            int ky, kx;

            if (filter == ZK_RESAMPLE_NEAREST) {
                memcpy(o, source + (size_t)ay.first[y] * mod + 4 * (size_t)ax.first[x], 4);
                continue;
            }
            for (ky = 0; ky < ay.count[y]; ky++) {
                const unsigned char *row = source + (size_t)(ay.first[y] + ky) * mod;
                for (kx = 0; kx < ax.count[x]; kx++) {
                    const unsigned char *p = row + 4 * (size_t)(ax.first[x] + kx);
                    unsigned long long k = ((unsigned long long)wy[ky] * wx[kx]) >> 16;
                    unsigned long long ka = k * p[0];
                    sk += k;
                    sa += ka;
                    sr += ka * p[1];
                    sg += ka * p[2];
                    sb += ka * p[3];
                }
            }
            if (sa && sk) {
                /* The products lose bits to >> 16: divide by their sum. */
                unsigned long long a = (sa + sk / 2) / sk;
                o[0] = (unsigned char)(a > 255 ? 255 : a);
                o[1] = (unsigned char)((sr + sa / 2) / sa);
                o[2] = (unsigned char)((sg + sa / 2) / sa);
                o[3] = (unsigned char)((sb + sa / 2) / sa);
            } else
                o[0] = o[1] = o[2] = o[3] = 0;
        }
    }
    ok = 1;
done:
    axis_free(&ax);
    axis_free(&ay);
    return ok;
}
