#ifndef HARDWARE_BCM2835ISP_H
#define HARDWARE_BCM2835ISP_H

/*
    The VideoCore ISP's parameters and statistics, for isp.device.

    Parameters are compound controls set with VCMD_S_EXT_CTRL; the
    statistics fill VIDEO_BUF_TYPE_META_CAPTURE buffers.

    From Linux include/uapi/linux/bcm2835-isp.h, under its BSD-3-Clause
    licence option:

    Copyright (c) 2019-2020 Raspberry Pi (Trading) Ltd.
    Author: Naushir Patuck (naush@raspberrypi.com)

    Redistribution and use in source and binary forms, with or without
    modification, are permitted provided that the following conditions
    are met:
    1. Redistributions of source code must retain the above copyright
       notice, this list of conditions and the following disclaimer.
    2. Redistributions in binary form must reproduce the above copyright
       notice, this list of conditions and the following disclaimer in the
       documentation and/or other materials provided with the distribution.
    3. Neither the name of the copyright holder nor the names of its
       contributors may be used to endorse or promote products derived from
       this software without specific prior written permission.

    THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS
    "AS IS" AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT
    LIMITED TO, THE IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR
    A PARTICULAR PURPOSE ARE DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT
    HOLDER OR CONTRIBUTORS BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL,
    SPECIAL, EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT
    LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES; LOSS OF USE,
    DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON ANY
    THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT
    (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE
    OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.
*/

#include <exec/types.h>

/* VCMD_S_EXT_CTRL ids; the data is the structure named */
#define VIDEO_CID_BCM2835_ISP_BASE          0x009819e0
#define VIDEO_CID_BCM2835_ISP_CC_MATRIX     (VIDEO_CID_BCM2835_ISP_BASE + 1)   /* bcm2835_isp_custom_ccm */
#define VIDEO_CID_BCM2835_ISP_LENS_SHADING  (VIDEO_CID_BCM2835_ISP_BASE + 2)   /* bcm2835_isp_lens_shading */
#define VIDEO_CID_BCM2835_ISP_BLACK_LEVEL   (VIDEO_CID_BCM2835_ISP_BASE + 3)   /* bcm2835_isp_black_level */
#define VIDEO_CID_BCM2835_ISP_GEQ           (VIDEO_CID_BCM2835_ISP_BASE + 4)   /* bcm2835_isp_geq */
#define VIDEO_CID_BCM2835_ISP_GAMMA         (VIDEO_CID_BCM2835_ISP_BASE + 5)   /* bcm2835_isp_gamma */
#define VIDEO_CID_BCM2835_ISP_DENOISE       (VIDEO_CID_BCM2835_ISP_BASE + 6)   /* bcm2835_isp_denoise */
#define VIDEO_CID_BCM2835_ISP_SHARPEN       (VIDEO_CID_BCM2835_ISP_BASE + 7)   /* bcm2835_isp_sharpen */
#define VIDEO_CID_BCM2835_ISP_DPC           (VIDEO_CID_BCM2835_ISP_BASE + 8)   /* bcm2835_isp_dpc */
#define VIDEO_CID_BCM2835_ISP_CDN           (VIDEO_CID_BCM2835_ISP_BASE + 9)   /* bcm2835_isp_cdn */

#define VIDEO_META_FMT_BCM2835_ISP_STATS    VIDEO_FOURCC('B','S','T','A')

struct bcm2835_isp_rational
{
    LONG num;
    ULONG den;
};

struct bcm2835_isp_ccm
{
    struct bcm2835_isp_rational ccm[3][3];
    LONG offsets[3];
};

struct bcm2835_isp_custom_ccm
{
    ULONG enabled;
    struct bcm2835_isp_ccm ccm;
};

#define GAIN_FORMAT_U0P8_1      0
#define GAIN_FORMAT_U1P7_0      1
#define GAIN_FORMAT_U1P7_1      2
#define GAIN_FORMAT_U2P6_0      3
#define GAIN_FORMAT_U2P6_1      4
#define GAIN_FORMAT_U3P5_0      5
#define GAIN_FORMAT_U3P5_1      6
#define GAIN_FORMAT_U4P10       7

/*
 * AROS: the table is in place of the dmabuf; R, Gr, Gb and B grids of
 * grid_stride x grid_height UWORDs. isp.device copies it.
 */
struct bcm2835_isp_lens_shading
{
    ULONG enabled;
    ULONG grid_cell_size;       /* 16, 32, 64, 128 or 256 */
    ULONG grid_width;
    ULONG grid_stride;
    ULONG grid_height;
    ULONG ref_transform;        /* 0 */
    ULONG corner_sampled;
    ULONG gain_format;
    UWORD *table;
};

/* Levels of 16 bits */
struct bcm2835_isp_black_level
{
    ULONG enabled;
    UWORD black_level_r;
    UWORD black_level_g;
    UWORD black_level_b;
    UBYTE padding[2];
};

struct bcm2835_isp_geq
{
    ULONG enabled;
    ULONG offset;
    struct bcm2835_isp_rational slope;
};

#define BCM2835_NUM_GAMMA_PTS 33

/* Points scaled to 16 bits */
struct bcm2835_isp_gamma
{
    ULONG enabled;
    UWORD x[BCM2835_NUM_GAMMA_PTS];
    UWORD y[BCM2835_NUM_GAMMA_PTS];
};

#define CDN_MODE_FAST           0
#define CDN_MODE_HIGH_QUALITY   1

struct bcm2835_isp_cdn
{
    ULONG enabled;
    ULONG mode;
};

struct bcm2835_isp_denoise
{
    ULONG enabled;
    ULONG constant;
    struct bcm2835_isp_rational slope;
    struct bcm2835_isp_rational strength;
};

struct bcm2835_isp_sharpen
{
    ULONG enabled;
    struct bcm2835_isp_rational threshold;
    struct bcm2835_isp_rational strength;
    struct bcm2835_isp_rational limit;
};

#define DPC_MODE_OFF            0
#define DPC_MODE_NORMAL         1
#define DPC_MODE_STRONG         2

struct bcm2835_isp_dpc
{
    ULONG enabled;
    ULONG strength;
};

/* Statistics: the firmware's summary of a frame, not the hardware's own */
#define DEFAULT_AWB_REGIONS_X   16
#define DEFAULT_AWB_REGIONS_Y   12
#define NUM_HISTOGRAMS          2
#define NUM_HISTOGRAM_BINS      128
#define AWB_REGIONS             (DEFAULT_AWB_REGIONS_X * DEFAULT_AWB_REGIONS_Y)
#define FLOATING_REGIONS        16
#define AGC_REGIONS             16
#define FOCUS_REGIONS           12

struct bcm2835_isp_stats_hist
{
    ULONG r_hist[NUM_HISTOGRAM_BINS];
    ULONG g_hist[NUM_HISTOGRAM_BINS];
    ULONG b_hist[NUM_HISTOGRAM_BINS];
};

/* Sums over the 2x2 Bayer tiles counted */
struct bcm2835_isp_stats_region
{
    ULONG counted;
    ULONG notcounted;
    UQUAD r_sum;
    UQUAD g_sum;
    UQUAD b_sum;
};

struct bcm2835_isp_stats_focus
{
    UQUAD contrast_val[2][2];
    ULONG contrast_val_num[2][2];
};

struct bcm2835_isp_stats
{
    ULONG version;
    ULONG size;
    struct bcm2835_isp_stats_hist hist[NUM_HISTOGRAMS];
    struct bcm2835_isp_stats_region awb_stats[AWB_REGIONS];
    struct bcm2835_isp_stats_region floating_stats[FLOATING_REGIONS];
    struct bcm2835_isp_stats_region agc_stats[AGC_REGIONS];
    struct bcm2835_isp_stats_focus focus_stats[FOCUS_REGIONS];
};

#endif /* HARDWARE_BCM2835ISP_H */
