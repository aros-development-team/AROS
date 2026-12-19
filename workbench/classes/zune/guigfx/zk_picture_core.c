/* SPDX-License-Identifier: MIT */
/* zk_picture_core: see zk_picture_core.h. */
#include "zk_picture_core.h"

void zk_picture_clut_to_argb(const unsigned char *index, long w, long h,
                             long index_modulo, const uint32_t *rgb32,
                             unsigned long ncolors, unsigned char *argb)
{
    long x, y;
    for (y = 0; y < h; y++) {
        const unsigned char *in = index + (long)y * index_modulo;
        for (x = 0; x < w; x++, argb += 4) {
            unsigned long pen = in[x];
            argb[0] = 255;
            if (pen < ncolors) {
                argb[1] = (unsigned char)(rgb32[3 * pen] >> 24);
                argb[2] = (unsigned char)(rgb32[3 * pen + 1] >> 24);
                argb[3] = (unsigned char)(rgb32[3 * pen + 2] >> 24);
            } else
                argb[1] = argb[2] = argb[3] = 0;
        }
    }
}

void zk_picture_grey_rgb32(uint32_t *rgb32, unsigned long n)
{
    unsigned long i;
    for (i = 0; i < n; i++) {
        uint32_t v = (uint32_t)(255 * i / n);
        v |= v << 8;
        v |= v << 16;
        rgb32[3 * i] = rgb32[3 * i + 1] = rgb32[3 * i + 2] = v;
    }
}

long zk_picture_key(unsigned char *argb, long n, uint32_t rgb)
{
    unsigned char r = (unsigned char)(rgb >> 16), g = (unsigned char)(rgb >> 8), b = (unsigned char)rgb;
    long i, keyed = 0;
    for (i = 0; i < n; i++, argb += 4)
        if (argb[1] == r && argb[2] == g && argb[3] == b) {
            argb[0] = 0;
            keyed++;
        }
    return keyed;
}

void zk_picture_mask(unsigned char *argb, long w, long h,
                     const unsigned char *plane, long bytes_per_row)
{
    long x, y;
    for (y = 0; y < h; y++) {
        const unsigned char *row = plane + (long)y * bytes_per_row;
        for (x = 0; x < w; x++, argb += 4)
            if (!(row[x >> 3] & (0x80 >> (x & 7))))
                argb[0] = 0;
    }
}

int zk_picture_has_alpha(const unsigned char *argb, long n)
{
    long i;
    for (i = 0; i < n; i++, argb += 4)
        if (argb[0] != 255)
            return 1;
    return 0;
}

void zk_picture_image_pens(const uint16_t *data, long w, long h, int depth,
                           unsigned planepick, unsigned planeonoff, unsigned char *pens)
{
    long wpr = (w + 15) / 16, x, y;
    int p;
    const uint16_t *plane = data;

    for (y = 0; y < w * h; y++)
        pens[y] = 0;
    for (p = 0; p < depth && p < 8; p++) {
        unsigned char bit = (unsigned char)(1u << p);
        if (planepick & bit) {
            for (y = 0; y < h; y++)
                for (x = 0; x < w; x++)
                    if (plane[y * wpr + x / 16] & (0x8000u >> (x & 15)))
                        pens[y * w + x] |= bit;
            plane += wpr * h;
        } else if (planeonoff & bit) {
            for (y = 0; y < w * h; y++)
                pens[y] |= bit;
        }
    }
}
