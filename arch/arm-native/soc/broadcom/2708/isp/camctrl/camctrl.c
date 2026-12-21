/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    camctrl: a C port of the Raspberry Pi camera control algorithms in
    libcamera (src/ipa/rpi/controller/rpi: awb, awb_bayes, agc_channel,
    ccm, lux, af, alsc), cut down to one AGC channel and contrast-only focus.
    The tuning is libcamera's src/ipa/rpi/vc4/data/imx708.json and
    imx708_wide.json, chosen by the sensor's model.

    The algorithms are:

    Copyright (C) 2019-2025, Raspberry Pi Ltd

    Redistribution and use in source and binary forms, with or without
    modification, are permitted provided that the following conditions are
    met:

    1. Redistributions of source code must retain the above copyright
       notice, this list of conditions and the following disclaimer.
    2. Redistributions in binary form must reproduce the above copyright
       notice, this list of conditions and the following disclaimer in the
       documentation and/or other materials provided with the distribution.

    THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS "AS
    IS" AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO,
    THE IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR
    PURPOSE ARE DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT HOLDER OR
    CONTRIBUTORS BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL,
    EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT LIMITED TO,
    PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES; LOSS OF USE, DATA, OR
    PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY OF
    LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT (INCLUDING
    NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE OF THIS
    SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.
*/

#include <math.h>
#include <string.h>

#include "camctrl.h"

#define N(a)        (sizeof(a) / sizeof((a)[0]) / 2)
#define CLAMP(x, lo, hi)  ((x) < (lo) ? (lo) : ((x) > (hi) ? (hi) : (x)))
#define MIN(a, b)   ((a) < (b) ? (a) : (b))
#define MAX(a, b)   ((a) > (b) ? (a) : (b))

/* Statistics are 13-bit; the algorithms want 16 */
#define STATS_SHIFT 3

/* --- Tuning (imx708.json, imx708_wide.json) --- */

static const double ct_r_std[] = { 2498, 0.8733, 2821, 0.7707, 2925, 0.7338, 2926, 0.7193, 2951, 0.7144, 2954, 0.7111, 3578, 0.6038, 3717, 0.5861, 3784, 0.5786, 4485, 0.5113, 4615, 0.4994, 4671, 0.4927, 5753, 0.4274, 5773, 0.4265, 7433, 0.3723 };
static const double ct_b_std[] = { 2498, 0.2606, 2821, 0.3245, 2925, 0.3499, 2926, 0.3603, 2951, 0.3639, 2954, 0.3663, 3578, 0.4516, 3717, 0.4669, 3784, 0.4737, 4485, 0.5368, 4615, 0.5486, 4671, 0.5554, 5753, 0.6246, 5773, 0.6256, 7433, 0.6881 };
static const double ct_r_wide[] = { 2750, 0.7881, 2940, 0.7559, 3650, 0.6291, 4625, 0.5336, 5715, 0.4668 };
static const double ct_b_wide[] = { 2750, 0.2849, 2940, 0.3103, 3650, 0.4206, 4625, 0.5161, 5715, 0.5898 };
static const double prior0[] = { 2000, 1.0, 3000, 0.0, 13000, 0.0 };
static const double prior800[] = { 2000, 0.0, 6000, 2.0, 13000, 2.0 };
static const double prior1500[] = { 2000, 0.0, 4000, 1.0, 6000, 6.0, 6500, 7.0, 7000, 1.0, 13000, 1.0 };
static const struct { double lux; const double *p; int n; } priors[] =
{
    { 0, prior0, N(prior0) }, { 800, prior800, N(prior800) }, { 1500, prior1500, N(prior1500) }
};
#define AWB_CT_LO       2500.0
#define AWB_CT_HI       8000.0
#define AWB_SENS_R      1.05
#define AWB_SENS_B      1.05
#define AWB_DELTA_LIMIT 0.2
#define AWB_COARSE_STEP 0.2
#define AWB_MIN_PIXELS  16
#define AWB_MIN_G       32
#define AWB_MIN_REGIONS 10
#define AWB_PERIOD      10
#define AWB_STARTUP     10
#define AWB_SPEED       0.05

struct Ccm { double ct; double m[9]; };
static const struct Ccm ccms_std[] =
{
    { 2964, { 1.72129, -0.45961, -0.26169, -0.30042, 1.56924, -0.26882, 0.15133, -1.13293, 1.98161 } },
    { 3610, { 1.54474, -0.35082, -0.19391, -0.36989, 1.67926, -0.30936, -0.00524, -0.55197, 1.55722 } },
    { 4640, { 1.52972, -0.35168, -0.17804, -0.28309, 1.67098, -0.38788, 0.01695, -0.57209, 1.55515 } },
    { 5910, { 1.56879, -0.42159, -0.14719, -0.27275, 1.59354, -0.32079, -0.02862, -0.40662, 1.43525 } },
    { 7590, { 1.41424, -0.21092, -0.20332, -0.17646, 1.71734, -0.54087, 0.01297, -0.63111, 1.61814 } },
};
static const struct Ccm ccms_wide[] =
{
    { 2868, { 1.58923, -0.36649, -0.22273, -0.43591, 1.84858, -0.41268, 0.02948, -0.77666, 1.74718 } },
    { 2965, { 1.73397, -0.42794, -0.30603, -0.36504, 1.72431, -0.35926, 0.12765, -1.10933, 1.98168 } },
    { 3603, { 1.61787, -0.42704, -0.19084, -0.37819, 1.74588, -0.36769, 0.00961, -0.59807, 1.58847 } },
    { 4620, { 1.55581, -0.35422, -0.20158, -0.31805, 1.79309, -0.47505, -0.01256, -0.54489, 1.55746 } },
    { 5901, { 1.64439, -0.48855, -0.15585, -0.29149, 1.67122, -0.37972, -0.03111, -0.44052, 1.47163 } },
    { 7610, { 1.48667, -0.26072, -0.22595, -0.21815, 1.86724, -0.64909, -0.00985, -0.64485, 1.65471 } },
};

/* Channel 0, centre-weighted metering, normal exposure and constraint modes */
static const double agc_weights[15] = { 3, 3, 3, 2, 2, 2, 2, 1, 1, 1, 1, 0, 0, 0, 0 };
static const double agc_shutter[] = { 100, 15000, 30000, 60000, 66666 };
static const double agc_gain[] = { 1.0, 1.0, 2.0, 4.0, 16.0 };
static const double agc_ytarget[] = { 0, 0.16, 1000, 0.165, 10000, 0.17 };
#define AGC_Q_LO        0.98
#define AGC_Q_HI        1.0
#define AGC_CONSTRAINT_Y 0.2
#define AGC_PERIOD      4           /* frames for a setting to reach the statistics */
#define AGC_SPEED       0.15        /* per frame */
#define AGC_STARTUP     5
#define AGC_STABLE      0.02
#define AGC_FAST_REDUCE 0.4
#define AGC_MAX_DGAIN   4.0
#define AGC_YLIMIT      0.9
#define AGAIN_MIN_CODE  112
#define AGAIN_MAX_CODE  960

/* AF, normal range and speed */
#define AF_MIN          0.0
#define AF_MAX          12.0
#define AF_DEFAULT      1.0
#define AF_CONTRAST_RATIO 0.75
#define AF_RETRIGGER_RATIO 0.8
#define AF_RETRIGGER_DELAY 10
#define AF_DROPOUT      6
#define AF_STEP_FRAMES  5
#define AF_SKIP_FRAMES  5

/* What differs between the lenses */
struct AlscCal;
struct Tuning
{
    const double *ct_r, *ct_b;              /* AWB curve */
    int nct;
    double trans_pos, trans_neg;
    const struct Ccm *ccms;
    int nccm;
    double lux_exp, lux_gain, lux_lux, lux_y;
    double af_step_coarse, af_step_fine, af_max_slew;
    double af_map[4];
    double alsc_sigma_cr, alsc_sigma_cb;
    const float *alsc_lum;
    const struct AlscCal *alsc_cr, *alsc_cb;
};
static const struct Tuning *tun;

enum { AF_IDLE, AF_TRIGGER, AF_PDAF, AF_COARSE1, AF_COARSE2, AF_FINE, AF_SETTLE };

/* --- Helpers --- */

/* Piecewise linear, extended past the ends */
static double pwl(const double *p, int n, double x)
{
    int i = 0;

    while ((i < n - 2) && (x >= p[2 * (i + 1)]))
        i++;
    return p[2 * i + 1] + (x - p[2 * i]) * (p[2 * i + 3] - p[2 * i + 1]) / (p[2 * i + 2] - p[2 * i]);
}

static double pwl_clamped(const double *p, int n, double x)
{
    return pwl(p, n, CLAMP(x, p[0], p[2 * n - 2]));
}

/* The extremum of the parabola through three points, inside [a, c] */
static double quadratic_peak(double ax, double ay, double bx, double by, double cx, double cy)
{
    double cax = cx - ax, cay = cy - ay, bax = bx - ax, bay = by - ay;
    double den = 2 * (bay * cax - cay * bax);

    if (fabs(den) > 1e-3)
    {
        double r = (bay * cax * cax - cay * bax * bax) / den + ax;

        return MAX(ax, MIN(cx, r));
    }
    return (ay < cy - 1e-3) ? ax : ((cy < ay - 1e-3) ? cx : bx);
}

/* --- AWB --- */

static double zone_r[AWB_REGIONS], zone_b[AWB_REGIONS];
static int zones;

static double prior_at(struct CamCtrl *c, double t)
{
    int i = 0;
    double y0, y1, f;

    if (c->lux <= priors[0].lux)
        y0 = y1 = pwl_clamped(priors[0].p, priors[0].n, t), f = 0;
    else if (c->lux >= priors[2].lux)
        y0 = y1 = pwl_clamped(priors[2].p, priors[2].n, t), f = 0;
    else
    {
        while (priors[i + 1].lux < c->lux)
            i++;
        y0 = pwl_clamped(priors[i].p, priors[i].n, t);
        y1 = pwl_clamped(priors[i + 1].p, priors[i + 1].n, t);
        f = (c->lux - priors[i].lux) / (priors[i + 1].lux - priors[i].lux);
    }
    return (y0 + (y1 - y0) * f) * zones / AWB_REGIONS;
}

/* Non-greyness of the zones under gains */
static double delta2_sum(double gr, double gb)
{
    double sum = 0;
    int i;

    for (i = 0; i < zones; i++)
    {
        double dr = gr * zone_r[i] - 1, db = gb * zone_b[i] - 1;

        sum += MIN(dr * dr + db * db, AWB_DELTA_LIMIT);
    }
    return sum;
}

static double coarse_search(struct CamCtrl *c)
{
    double px[80], py[80], t = AWB_CT_LO;
    int n = 0, best = 0;

    for (;;)
    {
        px[n] = t;
        py[n] = delta2_sum(1 / pwl(tun->ct_r, tun->nct, t), 1 / pwl(tun->ct_b, tun->nct, t)) - prior_at(c, t);
        if (py[n] < py[best])
            best = n;
        n++;
        if ((t == AWB_CT_HI) || (n == 80))
            break;
        t = MIN(t + t / 10 * AWB_COARSE_STEP, AWB_CT_HI);
    }
    if (n <= 2)
        return px[best];
    best = CLAMP(best, 1, n - 2);
    return quadratic_peak(px[best - 1], py[best - 1], px[best], py[best], px[best + 1], py[best + 1]);
}

/* Along the curve and across it */
static void fine_search(struct CamCtrl *c, double *t, double *r, double *b)
{
    double step = *t / 10 * AWB_COARSE_STEP * 0.1, range = tun->trans_neg + tun->trans_pos;
    double tr = pwl(tun->ct_b, tun->nct, *t + 5 * step) - pwl(tun->ct_b, tun->nct, *t - 5 * step);
    double tb = -(pwl(tun->ct_r, tun->nct, *t + 5 * step) - pwl(tun->ct_r, tun->nct, *t - 5 * step));
    double len = sqrt(tr * tr + tb * tb), best_ll = 0, best_t = 0, best_r = 0, best_b = 0;
    int deltas = (int)floor(range * 100 + 0.5) + 1, steps, i, j;

    if (len * len < 1e-6)
        return;
    tr /= len, tb /= len;
    deltas = CLAMP(deltas, 3, 12);
    steps = 5 + deltas;
    for (i = -steps; i <= steps; i++)
    {
        double tt = *t + i * step, prior = prior_at(c, tt);
        double rc = pwl(tun->ct_r, tun->nct, tt), bc = pwl(tun->ct_b, tun->nct, tt);
        double px[12], py[12], off, rt, bt, ll;
        int bp = 0;

        for (j = 0; j < deltas; j++)
        {
            px[j] = -tun->trans_neg + range * j / (deltas - 1);
            py[j] = delta2_sum(1 / (rc + tr * px[j]), 1 / (bc + tb * px[j])) - prior;
            if (py[j] < py[bp])
                bp = j;
        }
        bp = CLAMP(bp, 1, deltas - 2);
        off = quadratic_peak(px[bp - 1], py[bp - 1], px[bp], py[bp], px[bp + 1], py[bp + 1]);
        rt = rc + tr * off, bt = bc + tb * off;
        ll = delta2_sum(1 / rt, 1 / bt) - prior;
        if ((best_t == 0) || (ll < best_ll))
            best_ll = ll, best_t = tt, best_r = rt, best_b = bt;
    }
    *t = best_t, *r = best_r, *b = best_b;
}

static void awb_run(struct CamCtrl *c, const struct bcm2835_isp_stats *s)
{
    double t, r, b;
    int i;

    zones = 0;
    for (i = 0; i < AWB_REGIONS; i++)
    {
        const struct bcm2835_isp_stats_region *z = &s->awb_stats[i];
        double g;

        if (z->counted < AWB_MIN_PIXELS)
            continue;
        g = (double)(z->g_sum << STATS_SHIFT) / z->counted;
        if (g < AWB_MIN_G)
            continue;
        zone_r[zones] = (double)(z->r_sum << STATS_SHIFT) / z->counted * AWB_SENS_R / (g + 1);
        zone_b[zones] = (double)(z->b_sum << STATS_SHIFT) / z->counted * AWB_SENS_B / (g + 1);
        zones++;
    }
    if (zones <= AWB_MIN_REGIONS)
        return;

    t = coarse_search(c);
    r = pwl(tun->ct_r, tun->nct, t);
    b = pwl(tun->ct_b, tun->nct, t);
    fine_search(c, &t, &r, &b);
    c->awb_ct = t;
    c->awb_r = AWB_SENS_R / r;
    c->awb_b = AWB_SENS_B / b;
}

/* --- CCM --- */

static void ccm_for(double ct, struct bcm2835_isp_custom_ccm *out)
{
    const struct Ccm *ccms = tun->ccms;
    const int n = tun->nccm;
    double m[9], f = 0;
    int i = 0, k;

    if (ct >= ccms[n - 1].ct)
        i = n - 2, f = 1;
    else if (ct > ccms[0].ct)
    {
        while (ccms[i + 1].ct < ct)
            i++;
        f = (ct - ccms[i].ct) / (ccms[i + 1].ct - ccms[i].ct);
    }
    memset(out, 0, sizeof(*out));
    out->enabled = 1;
    for (k = 0; k < 9; k++)
    {
        m[k] = ccms[i].m[k] + (ccms[i + 1].m[k] - ccms[i].m[k]) * f;
        out->ccm.ccm[k / 3][k % 3].num = (LONG)floor(1000 * CLAMP(m[k], -8.0, 7.9999) + 0.5);
        out->ccm.ccm[k / 3][k % 3].den = 1000;
    }
}

/* --- Lux and AGC --- */

static void lux_run(struct CamCtrl *c, const struct bcm2835_isp_stats *s)
{
    double y = 0, n = 0;
    int i;

    for (i = 0; i < 15; i++)
    {
        y += (s->agc_stats[i].r_sum << STATS_SHIFT) * c->wb_r * 0.299
           + (s->agc_stats[i].g_sum << STATS_SHIFT) * 0.587
           + (s->agc_stats[i].b_sum << STATS_SHIFT) * c->wb_b * 0.114;
        n += s->agc_stats[i].counted;
    }
    if (n > 0)
        c->lux = (tun->lux_exp / c->exp_us) * (tun->lux_gain / c->again) * (y / n / tun->lux_y) * tun->lux_lux;
}

/* Weighted mean Y, 0..1, if everything got gain */
static double initial_y(struct CamCtrl *c, const struct bcm2835_isp_stats *s, double gain)
{
    double r = 0, g = 0, b = 0, px = 0;
    int i;

    for (i = 0; i < 15; i++)
    {
        double w = agc_weights[i], cnt = s->agc_stats[i].counted * w, top = 65535.0 * cnt;

        r += MIN((double)(s->agc_stats[i].r_sum << STATS_SHIFT) * w * gain, top);
        g += MIN((double)(s->agc_stats[i].g_sum << STATS_SHIFT) * w * gain, top);
        b += MIN((double)(s->agc_stats[i].b_sum << STATS_SHIFT) * w * gain, top);
        px += cnt;
    }
    if (px == 0)
        return 0;
    return (r * c->wb_r * 0.299 + g * 0.587 + b * c->wb_b * 0.114) / px / 65536;
}

/* Mean bin between the quantiles of the green histogram */
static double inter_quantile_mean(const ULONG *h, double qlo, double qhi)
{
    double cum[NUM_HISTOGRAM_BINS + 1], lo, hi, sum = 0, freq = 0, bin;
    int i;

    cum[0] = 0;
    for (i = 0; i < NUM_HISTOGRAM_BINS; i++)
        cum[i + 1] = cum[i] + h[i];
    for (i = 0; i < 2; i++)
    {
        double items = floor((i ? qhi : qlo) * cum[NUM_HISTOGRAM_BINS]), *p = i ? &hi : &lo;
        int f = 0, l = NUM_HISTOGRAM_BINS - 1;

        while (f < l)
        {
            int m = (f + l) / 2;

            if (cum[m + 1] > items)
                l = m;
            else
                f = m + 1;
        }
        *p = f + ((cum[f + 1] == cum[f]) ? 0 : (items - cum[f]) / (cum[f + 1] - cum[f]));
    }
    for (bin = floor(lo) + 1; bin <= ceil(hi); lo = bin, bin += 1)
    {
        int k = (int)floor(lo);
        double fq = (cum[k + 1] - cum[k]) * (MIN(bin, hi) - lo);

        sum += k * fq;
        freq += fq;
    }
    return freq ? sum / freq + 0.5 : hi;
}

static double gain_of(LONG code)
{
    return 1024.0 / (1024 - code);
}

static void agc_run(struct CamCtrl *c, const struct bcm2835_isp_stats *s, struct CamCtrlOut *o)
{
    double target_y, gain = 1, target, speed, stable = AGC_STABLE;
    double exp_max = MIN(agc_shutter[4], c->mode.exp_max * c->mode.line_us);
    double exp_min = c->mode.exp_min * c->mode.line_us;
    double ag_min = gain_of(AGAIN_MIN_CODE), ag_max = gain_of(AGAIN_MAX_CODE);
    double value, et, ag, dg, iqm, cgain;
    int i;
    LONG lines, code;

    c->agc_calls++;
    target_y = MIN(AGC_YLIMIT, pwl_clamped(agc_ytarget, N(agc_ytarget), c->lux));
    for (i = 0; i < 8; i++)
    {
        double extra = MIN(10.0, target_y / (initial_y(c, s, gain) + .001));

        gain *= extra;
        if (extra < 1.01)
            break;
    }
    iqm = inter_quantile_mean(s->hist[0].g_hist, AGC_Q_LO, AGC_Q_HI);
    cgain = AGC_CONSTRAINT_Y * NUM_HISTOGRAM_BINS / iqm;
    if (cgain > gain)
        gain = cgain, target_y = AGC_CONSTRAINT_Y;

    /* Target, filtered */
    target = MIN(c->exp_us * c->again * gain, exp_max * ag_max * AGC_MAX_DGAIN);
    speed = 1 - pow(1 - AGC_SPEED, AGC_PERIOD);
    if (c->agc_calls <= AGC_STARTUP)
        speed = 1, stable = 0;
    if (!c->filtered_total)
        c->filtered_total = target;
    else if (!(c->filtered_total * (1 - stable) < target && c->filtered_total * (1 + stable) > target))
    {
        if (c->filtered_total < 1.2 * target && c->filtered_total > 0.8 * target)
            speed = sqrt(speed);
        c->filtered_total = speed * target + c->filtered_total * (1 - speed);
    }

    /* Overexposed: cut exposure hard and make up with digital gain */
    value = c->filtered_total;
    if ((target_y > AGC_FAST_REDUCE) && (gain < sqrt(target_y)))
        value *= AGC_FAST_REDUCE;

    /* Exposure time first, then gain, stage by stage */
    et = CLAMP(agc_shutter[0], exp_min, exp_max);
    ag = CLAMP(agc_gain[0], ag_min, ag_max * AGC_MAX_DGAIN);
    if (et * ag < value)
    {
        for (i = 1; i < 5; i++)
        {
            double st = CLAMP(agc_shutter[i], exp_min, exp_max);

            if (st * ag >= value)
            {
                et = value / ag;
                break;
            }
            et = st;
            if (agc_gain[i] * et >= value)
            {
                ag = value / et;
                break;
            }
            ag = CLAMP(agc_gain[i], ag_min, ag_max * AGC_MAX_DGAIN);
        }
    }
    ag = MIN(ag, ag_max);

    /* What the sensor can do; the ISP makes up the rest */
    lines = CLAMP((LONG)(et / c->mode.line_us + 0.5), c->mode.exp_min, c->mode.exp_max);
    code = CLAMP((LONG)(1024 - 1024 / ag + 0.5), AGAIN_MIN_CODE, AGAIN_MAX_CODE);
    c->exp_us = lines * c->mode.line_us;
    c->again = gain_of(code);
    dg = CLAMP(c->filtered_total / (c->exp_us * c->again), 1.0, AGC_MAX_DGAIN);
    c->filtered_total = c->exp_us * c->again * dg;
    c->dgain = dg;

    o->sensor_changed = (lines != o->exposure) || (code != o->again);
    o->exposure = lines;
    o->again = code;
}

/* --- AF (contrast only) --- */

static void af_update_lens(struct CamCtrl *c)
{
    if (c->af_state >= AF_PDAF)
        c->ftarget = CLAMP(c->ftarget, AF_MIN, AF_MAX);
    if (c->af_initted)
        c->fsmooth = CLAMP(c->ftarget, c->fsmooth - tun->af_max_slew, c->fsmooth + tun->af_max_slew);
    else
    {
        c->fsmooth = c->ftarget;
        c->af_initted = TRUE;
        c->skip_count = AF_SKIP_FRAMES;
    }
}

static void af_start_scan(struct CamCtrl *c)
{
    if (!c->af_initted || (c->fsmooth <= AF_MIN + 2.0 * tun->af_step_coarse))
    {
        c->ftarget = AF_MIN;
        c->scan_step = tun->af_step_coarse;
        c->af_state = AF_COARSE2;
    }
    else if (c->fsmooth >= AF_MAX - 2.0 * tun->af_step_coarse)
    {
        c->ftarget = AF_MAX;
        c->scan_step = -tun->af_step_coarse;
        c->af_state = AF_COARSE2;
    }
    else
    {
        c->scan_step = -tun->af_step_coarse;
        c->af_state = AF_COARSE1;
    }
    c->scan_max = 0;
    c->scan_min = 1e9;
    c->scan_max_index = 0;
    c->scan_n = 0;
    c->step_count = AF_STEP_FRAMES;
}

/* The best lens position from a parabola through the top three samples */
static double af_find_peak(struct CamCtrl *c, ULONG i)
{
    double f = c->scan_focus[i];

    if (c->scan_n >= 3)
    {
        double abx, aby, cbx, cby, den;

        if (i == 0)
            i++;
        else if (i + 1 >= c->scan_n)
            i--;
        abx = c->scan_focus[i - 1] - c->scan_focus[i];
        aby = c->scan_contrast[i - 1] - c->scan_contrast[i];
        cbx = c->scan_focus[i + 1] - c->scan_focus[i];
        cby = c->scan_contrast[i + 1] - c->scan_contrast[i];
        den = 2.0 * (aby * cbx - cby * abx);
        if ((fabs(den) >= 1.0 / 64.0) && (den * abx > 0.0))
        {
            f = (aby * cbx * cbx - cby * abx * abx) / den;
            f = CLAMP(f, MIN(abx, cbx), MAX(abx, cbx));
            f += c->scan_focus[i];
        }
    }
    return f;
}

static void af_scan(struct CamCtrl *c, double contrast)
{
    if (!c->scan_n || (contrast > c->scan_max))
    {
        c->scan_max = contrast;
        c->scan_max_index = c->scan_n;
        if (c->af_state != AF_FINE)
            memcpy(c->old_scene_avg, c->prev_avg, sizeof(c->prev_avg));
    }
    if (contrast < c->scan_min)
        c->scan_min = contrast;
    if (c->scan_n < 32)
    {
        c->scan_focus[c->scan_n] = c->ftarget;
        c->scan_contrast[c->scan_n] = contrast;
        c->scan_n++;
    }

    if ((c->scan_step >= 0.0 && c->ftarget >= AF_MAX) || (c->scan_step <= 0.0 && c->ftarget <= AF_MIN)
        || (c->af_state == AF_FINE && c->scan_n >= 3) || (contrast < AF_CONTRAST_RATIO * c->scan_max)
        || (c->scan_n == 32))
    {
        double pk = af_find_peak(c, c->scan_max_index);

        if (c->af_state == AF_COARSE1 && c->scan_contrast[0] >= AF_CONTRAST_RATIO * c->scan_max)
        {
            /* the peak was not bracketed: turn round */
            c->scan_step = -c->scan_step;
            c->af_state = AF_COARSE2;
        }
        else if (c->af_state == AF_FINE)
        {
            c->ftarget = pk;
            c->af_state = AF_SETTLE;
        }
        else if (c->scan_step >= 0.0)
        {
            c->ftarget = MIN(pk + tun->af_step_fine, AF_MAX);
            c->scan_step = -tun->af_step_fine;
            c->af_state = AF_FINE;
        }
        else
        {
            c->ftarget = MAX(pk - tun->af_step_fine, AF_MIN);
            c->scan_step = tun->af_step_fine;
            c->af_state = AF_FINE;
        }
        c->scan_n = 0;
    }
    else
        c->ftarget += c->scan_step;
    c->step_count = (c->ftarget == c->fsmooth) ? 0 : AF_STEP_FRAMES;
}

static BOOL scene_changed(struct CamCtrl *c, double contrast)
{
    int i;

    if ((contrast + 1.0 < AF_RETRIGGER_RATIO * c->old_scene_contrast)
        || (c->old_scene_contrast + 1.0 < AF_RETRIGGER_RATIO * contrast))
        return TRUE;
    for (i = 0; i < 3; i++)
        if ((c->prev_avg[i] + 1.0 < AF_RETRIGGER_RATIO * c->old_scene_avg[i])
            || (c->old_scene_avg[i] + 1.0 < AF_RETRIGGER_RATIO * c->prev_avg[i]))
            return TRUE;
    return FALSE;
}

/* Continuous mode with no phase data: rescan when the scene changes and settles */
static void af_step(struct CamCtrl *c, double contrast)
{
    if (c->skip_count > 0)
    {
        c->skip_count--;
        return;
    }
    if (c->af_state == AF_PDAF)
    {
        if (++c->drop_count < AF_DROPOUT)
            return;
    }
    if (c->af_state < AF_COARSE1)
    {
        if (scene_changed(c, contrast))
        {
            c->old_scene_contrast = contrast;
            memcpy(c->old_scene_avg, c->prev_avg, sizeof(c->prev_avg));
            c->scene_count = 1;
        }
        else if (c->scene_count)
            c->scene_count++;
        if (c->scene_count >= AF_RETRIGGER_DELAY)
            af_start_scan(c);
    }
    else if (c->fsmooth == c->ftarget)
    {
        if (c->step_count > 0)
            c->step_count--;
        else if (c->af_state == AF_SETTLE)
        {
            c->af_state = AF_PDAF;
            c->drop_count = 0;
            c->scene_count = 0;
            c->old_scene_contrast = MAX(c->scan_max, c->prev_contrast);
            c->scan_n = 0;
        }
        else
            af_scan(c, contrast);
    }
}

static void af_stats(struct CamCtrl *c, const struct bcm2835_isp_stats *s)
{
    UQUAD sr = 0, sg = 0, sb = 0, sw = 1, sum = 0;
    int r, col;

    /* Middle half of the middle third, focus regions 4x3, AWB regions 16x12 */
    for (col = 1; col < 3; col++)
        sum += s->focus_stats[4 + col].contrast_val[1][1] / 1000;
    c->prev_contrast = sum / 2.0;
    for (r = 4; r < 8; r++)
        for (col = 4; col < 12; col++)
        {
            const struct bcm2835_isp_stats_region *z = &s->awb_stats[r * DEFAULT_AWB_REGIONS_X + col];

            sr += z->r_sum << STATS_SHIFT;
            sg += z->g_sum << STATS_SHIFT;
            sb += z->b_sum << STATS_SHIFT;
            sw++;
        }
    c->prev_avg[0] = (double)sr / sw;
    c->prev_avg[1] = (double)sg / sw;
    c->prev_avg[2] = (double)sb / sw;
}

/* --- Lens shading (alsc.cpp) --- */

#define ALSC_X              DEFAULT_AWB_REGIONS_X
#define ALSC_CELLS          AWB_REGIONS
#define ALSC_STRENGTH       0.5
#define ALSC_OMEGA          1.3
#define ALSC_ITER           100
#define ALSC_PERIOD         12
#define ALSC_STARTUP        10
#define ALSC_SPEED          0.05
#define ALSC_MIN_COUNT      10
#define ALSC_MIN_G          50
#define ALSC_THRESHOLD      1e-3
#define ALSC_LAMBDA_BOUND   0.05
#define ALSC_NODATA         -1.0

struct AlscCal { double ct; float t[ALSC_CELLS]; };

static const float alsc_lum_wide[ALSC_CELLS] =
{
    3.535, 3.279, 3.049, 2.722, 2.305, 1.958, 1.657, 1.647, 1.647, 1.656, 1.953, 2.289, 2.707, 3.058, 3.325, 3.589,
    3.379, 3.157, 2.874, 2.421, 1.973, 1.735, 1.472, 1.388, 1.388, 1.471, 1.724, 1.963, 2.409, 2.877, 3.185, 3.416,
    3.288, 3.075, 2.696, 2.169, 1.735, 1.472, 1.311, 1.208, 1.208, 1.306, 1.471, 1.724, 2.159, 2.695, 3.092, 3.321,
    3.238, 3.001, 2.534, 1.981, 1.572, 1.311, 1.207, 1.082, 1.082, 1.204, 1.306, 1.563, 1.973, 2.529, 3.008, 3.259,
    3.211, 2.938, 2.414, 1.859, 1.468, 1.221, 1.082, 1.036, 1.031, 1.079, 1.217, 1.463, 1.851, 2.403, 2.931, 3.229,
    3.206, 2.904, 2.356, 1.802, 1.421, 1.181, 1.037, 1.002, 1.002, 1.032, 1.175, 1.414, 1.793, 2.343, 2.899, 3.223,
    3.206, 2.904, 2.356, 1.802, 1.421, 1.181, 1.037, 1.005, 1.005, 1.032, 1.175, 1.414, 1.793, 2.343, 2.899, 3.223,
    3.211, 2.936, 2.417, 1.858, 1.468, 1.222, 1.083, 1.037, 1.032, 1.083, 1.218, 1.463, 1.848, 2.403, 2.932, 3.226,
    3.234, 2.997, 2.536, 1.979, 1.569, 1.311, 1.206, 1.084, 1.084, 1.204, 1.305, 1.565, 1.966, 2.524, 2.996, 3.251,
    3.282, 3.069, 2.697, 2.166, 1.731, 1.471, 1.311, 1.207, 1.207, 1.305, 1.466, 1.729, 2.158, 2.689, 3.077, 3.304,
    3.369, 3.146, 2.873, 2.415, 1.964, 1.722, 1.471, 1.382, 1.382, 1.466, 1.722, 1.964, 2.408, 2.871, 3.167, 3.401,
    3.524, 3.253, 3.025, 2.691, 2.275, 1.939, 1.657, 1.628, 1.628, 1.654, 1.936, 2.275, 2.687, 3.029, 3.284, 3.574,
};
static const struct AlscCal alsc_cr_wide[] =
{
    { 3000, {
        1.529, 1.526, 1.522, 1.506, 1.489, 1.473, 1.458, 1.456, 1.456, 1.458, 1.474, 1.493, 1.513, 1.531, 1.541, 1.544,
        1.527, 1.523, 1.511, 1.491, 1.474, 1.459, 1.445, 1.441, 1.441, 1.446, 1.461, 1.479, 1.499, 1.521, 1.536, 1.541,
        1.524, 1.515, 1.498, 1.477, 1.459, 1.444, 1.431, 1.426, 1.426, 1.435, 1.446, 1.466, 1.487, 1.507, 1.528, 1.538,
        1.522, 1.512, 1.491, 1.468, 1.447, 1.431, 1.423, 1.417, 1.418, 1.425, 1.435, 1.455, 1.479, 1.499, 1.523, 1.537,
        1.522, 1.509, 1.485, 1.463, 1.441, 1.423, 1.416, 1.413, 1.415, 1.418, 1.429, 1.449, 1.473, 1.495, 1.521, 1.538,
        1.522, 1.508, 1.483, 1.461, 1.438, 1.421, 1.413, 1.412, 1.412, 1.415, 1.428, 1.447, 1.471, 1.493, 1.519, 1.538,
        1.522, 1.509, 1.484, 1.462, 1.439, 1.421, 1.414, 1.411, 1.412, 1.416, 1.428, 1.447, 1.471, 1.493, 1.519, 1.537,
        1.523, 1.511, 1.487, 1.465, 1.443, 1.424, 1.417, 1.413, 1.415, 1.419, 1.429, 1.451, 1.473, 1.494, 1.519, 1.536,
        1.524, 1.514, 1.493, 1.471, 1.451, 1.434, 1.424, 1.419, 1.419, 1.428, 1.437, 1.457, 1.477, 1.498, 1.521, 1.538,
        1.527, 1.521, 1.503, 1.481, 1.462, 1.449, 1.434, 1.429, 1.429, 1.437, 1.451, 1.469, 1.488, 1.508, 1.527, 1.539,
        1.529, 1.527, 1.515, 1.495, 1.477, 1.462, 1.449, 1.444, 1.444, 1.451, 1.467, 1.481, 1.499, 1.519, 1.535, 1.543,
        1.534, 1.531, 1.527, 1.512, 1.492, 1.476, 1.463, 1.461, 1.461, 1.464, 1.479, 1.495, 1.515, 1.533, 1.543, 1.546,
    } },
    { 5000, {
        2.603, 2.599, 2.591, 2.567, 2.539, 2.515, 2.489, 2.489, 2.489, 2.491, 2.516, 2.543, 2.574, 2.597, 2.614, 2.617,
        2.596, 2.591, 2.571, 2.542, 2.516, 2.489, 2.464, 2.458, 2.458, 2.469, 2.492, 2.518, 2.547, 2.576, 2.602, 2.614,
        2.591, 2.576, 2.546, 2.519, 2.489, 2.464, 2.437, 2.427, 2.427, 2.441, 2.467, 2.492, 2.525, 2.553, 2.586, 2.605,
        2.588, 2.568, 2.534, 2.503, 2.472, 2.437, 2.423, 2.409, 2.411, 2.425, 2.441, 2.475, 2.513, 2.541, 2.577, 2.602,
        2.588, 2.565, 2.527, 2.494, 2.461, 2.425, 2.409, 2.399, 2.403, 2.409, 2.431, 2.466, 2.503, 2.534, 2.571, 2.601,
        2.586, 2.561, 2.525, 2.491, 2.454, 2.418, 2.399, 2.396, 2.395, 2.402, 2.424, 2.461, 2.501, 2.531, 2.567, 2.599,
        2.583, 2.559, 2.525, 2.491, 2.454, 2.418, 2.398, 2.393, 2.393, 2.401, 2.423, 2.459, 2.498, 2.531, 2.566, 2.597,
        2.583, 2.559, 2.526, 2.494, 2.458, 2.421, 2.404, 2.397, 2.399, 2.404, 2.426, 2.461, 2.501, 2.531, 2.566, 2.596,
        2.583, 2.563, 2.531, 2.501, 2.469, 2.435, 2.419, 2.405, 2.404, 2.422, 2.435, 2.471, 2.505, 2.537, 2.572, 2.596,
        2.585, 2.571, 2.539, 2.516, 2.486, 2.458, 2.435, 2.424, 2.424, 2.435, 2.459, 2.489, 2.521, 2.546, 2.579, 2.601,
        2.589, 2.578, 2.557, 2.532, 2.506, 2.483, 2.458, 2.449, 2.449, 2.459, 2.485, 2.507, 2.535, 2.563, 2.591, 2.605,
        2.589, 2.586, 2.575, 2.551, 2.525, 2.503, 2.481, 2.476, 2.476, 2.481, 2.504, 2.526, 2.555, 2.583, 2.604, 2.611,
    } },
};
static const struct AlscCal alsc_cb_wide[] =
{
    { 3000, {
        3.311, 3.339, 3.369, 3.374, 3.371, 3.363, 3.356, 3.353, 3.353, 3.353, 3.357, 3.362, 3.362, 3.356, 3.328, 3.311,
        3.321, 3.354, 3.374, 3.374, 3.368, 3.359, 3.352, 3.349, 3.347, 3.347, 3.349, 3.357, 3.361, 3.359, 3.343, 3.324,
        3.334, 3.368, 3.375, 3.374, 3.365, 3.356, 3.349, 3.347, 3.346, 3.346, 3.347, 3.349, 3.358, 3.361, 3.357, 3.336,
        3.346, 3.378, 3.378, 3.369, 3.363, 3.358, 3.351, 3.348, 3.347, 3.346, 3.347, 3.348, 3.354, 3.364, 3.363, 3.345,
        3.351, 3.381, 3.381, 3.368, 3.361, 3.357, 3.349, 3.347, 3.347, 3.345, 3.345, 3.347, 3.353, 3.364, 3.364, 3.347,
        3.353, 3.379, 3.379, 3.366, 3.359, 3.351, 3.348, 3.343, 3.342, 3.342, 3.343, 3.345, 3.351, 3.363, 3.363, 3.347,
        3.353, 3.376, 3.376, 3.363, 3.351, 3.347, 3.343, 3.338, 3.336, 3.338, 3.339, 3.343, 3.351, 3.361, 3.361, 3.347,
        3.351, 3.374, 3.374, 3.359, 3.351, 3.345, 3.338, 3.334, 3.333, 3.334, 3.336, 3.339, 3.347, 3.358, 3.358, 3.345,
        3.346, 3.368, 3.368, 3.359, 3.349, 3.343, 3.336, 3.332, 3.327, 3.331, 3.333, 3.337, 3.346, 3.356, 3.356, 3.341,
        3.336, 3.362, 3.364, 3.359, 3.351, 3.342, 3.334, 3.324, 3.324, 3.325, 3.329, 3.336, 3.346, 3.351, 3.351, 3.333,
        3.324, 3.349, 3.359, 3.358, 3.352, 3.341, 3.329, 3.323, 3.321, 3.322, 3.326, 3.336, 3.346, 3.347, 3.339, 3.319,
        3.311, 3.328, 3.352, 3.354, 3.352, 3.341, 3.329, 3.321, 3.319, 3.321, 3.324, 3.338, 3.343, 3.343, 3.319, 3.312,
    } },
    { 5000, {
        1.634, 1.647, 1.665, 1.668, 1.668, 1.664, 1.662, 1.662, 1.661, 1.661, 1.661, 1.663, 1.663, 1.659, 1.643, 1.636,
        1.639, 1.656, 1.668, 1.669, 1.668, 1.666, 1.664, 1.663, 1.663, 1.661, 1.661, 1.662, 1.663, 1.662, 1.654, 1.642,
        1.645, 1.663, 1.669, 1.668, 1.667, 1.667, 1.667, 1.668, 1.668, 1.665, 1.662, 1.661, 1.662, 1.664, 1.661, 1.649,
        1.651, 1.669, 1.669, 1.667, 1.666, 1.668, 1.669, 1.672, 1.672, 1.668, 1.665, 1.661, 1.661, 1.665, 1.665, 1.655,
        1.654, 1.669, 1.669, 1.666, 1.666, 1.669, 1.672, 1.673, 1.673, 1.671, 1.666, 1.661, 1.661, 1.665, 1.665, 1.659,
        1.654, 1.669, 1.669, 1.666, 1.666, 1.669, 1.671, 1.673, 1.672, 1.669, 1.667, 1.661, 1.661, 1.665, 1.665, 1.659,
        1.654, 1.668, 1.668, 1.664, 1.663, 1.667, 1.669, 1.671, 1.669, 1.668, 1.665, 1.661, 1.661, 1.663, 1.663, 1.659,
        1.653, 1.665, 1.665, 1.661, 1.661, 1.664, 1.667, 1.668, 1.668, 1.665, 1.661, 1.658, 1.659, 1.662, 1.662, 1.657,
        1.651, 1.664, 1.664, 1.659, 1.659, 1.661, 1.663, 1.663, 1.662, 1.661, 1.658, 1.656, 1.657, 1.662, 1.662, 1.655,
        1.645, 1.661, 1.663, 1.661, 1.659, 1.659, 1.659, 1.657, 1.657, 1.656, 1.654, 1.655, 1.656, 1.661, 1.661, 1.649,
        1.641, 1.654, 1.661, 1.661, 1.659, 1.657, 1.655, 1.653, 1.652, 1.651, 1.652, 1.653, 1.657, 1.658, 1.655, 1.644,
        1.635, 1.645, 1.661, 1.661, 1.661, 1.655, 1.653, 1.649, 1.648, 1.647, 1.651, 1.653, 1.657, 1.657, 1.646, 1.638,
    } },
};
static const float alsc_lum_std[ALSC_CELLS] =
{
    2.644, 2.396, 2.077, 1.863, 1.682, 1.535, 1.392, 1.382, 1.382, 1.382, 1.515, 1.657, 1.826, 2.035, 2.351, 2.604,
    2.497, 2.229, 1.947, 1.733, 1.539, 1.424, 1.296, 1.249, 1.249, 1.285, 1.401, 1.519, 1.699, 1.908, 2.183, 2.456,
    2.389, 2.109, 1.848, 1.622, 1.424, 1.296, 1.201, 1.146, 1.146, 1.188, 1.285, 1.401, 1.591, 1.811, 2.065, 2.347,
    2.317, 2.026, 1.771, 1.535, 1.339, 1.201, 1.145, 1.069, 1.069, 1.134, 1.188, 1.318, 1.505, 1.734, 1.983, 2.273,
    2.276, 1.972, 1.715, 1.474, 1.281, 1.148, 1.069, 1.033, 1.024, 1.065, 1.134, 1.262, 1.446, 1.679, 1.929, 2.233,
    2.268, 1.941, 1.682, 1.441, 1.251, 1.119, 1.033, 1.013, 1.013, 1.024, 1.105, 1.231, 1.415, 1.649, 1.898, 2.227,
    2.268, 1.941, 1.682, 1.441, 1.251, 1.119, 1.033, 1.001, 1.001, 1.024, 1.105, 1.231, 1.415, 1.649, 1.898, 2.227,
    2.268, 1.951, 1.694, 1.456, 1.265, 1.131, 1.044, 1.026, 1.019, 1.039, 1.118, 1.246, 1.429, 1.663, 1.912, 2.227,
    2.291, 1.992, 1.738, 1.505, 1.311, 1.175, 1.108, 1.044, 1.041, 1.106, 1.161, 1.292, 1.478, 1.707, 1.955, 2.252,
    2.347, 2.058, 1.803, 1.581, 1.384, 1.245, 1.175, 1.108, 1.108, 1.161, 1.239, 1.364, 1.551, 1.773, 2.023, 2.311,
    2.438, 2.156, 1.884, 1.674, 1.484, 1.373, 1.245, 1.199, 1.199, 1.239, 1.363, 1.463, 1.647, 1.858, 2.123, 2.406,
    2.563, 2.305, 1.998, 1.792, 1.615, 1.472, 1.339, 1.322, 1.322, 1.326, 1.456, 1.593, 1.767, 1.973, 2.273, 2.532,
};
static const struct AlscCal alsc_cr_std[] =
{
    { 3000, {
        1.562, 1.566, 1.566, 1.556, 1.533, 1.506, 1.475, 1.475, 1.475, 1.475, 1.506, 1.533, 1.555, 1.563, 1.562, 1.555,
        1.563, 1.564, 1.561, 1.538, 1.508, 1.482, 1.449, 1.436, 1.436, 1.449, 1.481, 1.508, 1.537, 1.557, 1.558, 1.557,
        1.564, 1.563, 1.554, 1.522, 1.482, 1.449, 1.421, 1.403, 1.403, 1.419, 1.449, 1.481, 1.519, 1.549, 1.557, 1.559,
        1.564, 1.563, 1.545, 1.506, 1.462, 1.421, 1.403, 1.378, 1.378, 1.402, 1.419, 1.459, 1.503, 1.541, 1.557, 1.559,
        1.564, 1.562, 1.537, 1.494, 1.447, 1.404, 1.378, 1.364, 1.364, 1.377, 1.402, 1.444, 1.491, 1.532, 1.556, 1.559,
        1.564, 1.559, 1.532, 1.487, 1.438, 1.395, 1.365, 1.359, 1.359, 1.364, 1.393, 1.436, 1.484, 1.527, 1.555, 1.558,
        1.564, 1.559, 1.532, 1.487, 1.438, 1.395, 1.365, 1.356, 1.356, 1.364, 1.393, 1.436, 1.484, 1.527, 1.554, 1.557,
        1.564, 1.561, 1.536, 1.492, 1.444, 1.402, 1.374, 1.364, 1.363, 1.373, 1.401, 1.442, 1.489, 1.531, 1.554, 1.557,
        1.564, 1.563, 1.544, 1.504, 1.458, 1.418, 1.397, 1.374, 1.374, 1.395, 1.416, 1.456, 1.501, 1.538, 1.556, 1.557,
        1.564, 1.562, 1.551, 1.518, 1.477, 1.441, 1.418, 1.397, 1.397, 1.416, 1.438, 1.474, 1.514, 1.546, 1.556, 1.556,
        1.562, 1.562, 1.558, 1.534, 1.499, 1.476, 1.441, 1.426, 1.426, 1.438, 1.473, 1.496, 1.531, 1.552, 1.556, 1.555,
        1.561, 1.564, 1.564, 1.552, 1.525, 1.497, 1.466, 1.461, 1.461, 1.464, 1.495, 1.523, 1.548, 1.556, 1.556, 1.552,
    } },
    { 5000, {
        2.609, 2.616, 2.617, 2.607, 2.573, 2.527, 2.483, 2.481, 2.481, 2.483, 2.529, 2.573, 2.604, 2.613, 2.613, 2.604,
        2.609, 2.615, 2.608, 2.576, 2.533, 2.489, 2.439, 2.418, 2.418, 2.439, 2.491, 2.532, 2.577, 2.605, 2.609, 2.607,
        2.611, 2.611, 2.597, 2.551, 2.489, 2.439, 2.391, 2.364, 2.364, 2.391, 2.439, 2.491, 2.551, 2.592, 2.607, 2.609,
        2.612, 2.608, 2.583, 2.526, 2.457, 2.391, 2.362, 2.318, 2.318, 2.362, 2.391, 2.458, 2.526, 2.581, 2.607, 2.611,
        2.612, 2.604, 2.571, 2.507, 2.435, 2.362, 2.317, 2.293, 2.294, 2.318, 2.363, 2.434, 2.508, 2.568, 2.604, 2.612,
        2.611, 2.602, 2.564, 2.496, 2.419, 2.349, 2.293, 2.284, 2.284, 2.294, 2.347, 2.421, 2.497, 2.562, 2.603, 2.611,
        2.609, 2.601, 2.564, 2.496, 2.419, 2.349, 2.293, 2.278, 2.278, 2.294, 2.347, 2.421, 2.497, 2.562, 2.602, 2.609,
        2.609, 2.602, 2.568, 2.503, 2.429, 2.361, 2.311, 2.292, 2.292, 2.309, 2.357, 2.429, 2.504, 2.567, 2.602, 2.609,
        2.606, 2.604, 2.579, 2.519, 2.449, 2.384, 2.348, 2.311, 2.311, 2.346, 2.383, 2.449, 2.521, 2.577, 2.604, 2.608,
        2.604, 2.603, 2.586, 2.537, 2.474, 2.418, 2.384, 2.348, 2.348, 2.383, 2.417, 2.476, 2.538, 2.586, 2.601, 2.603,
        2.603, 2.605, 2.596, 2.561, 2.508, 2.474, 2.418, 2.396, 2.396, 2.417, 2.474, 2.511, 2.562, 2.596, 2.603, 2.602,
        2.601, 2.607, 2.606, 2.589, 2.549, 2.507, 2.456, 2.454, 2.454, 2.458, 2.508, 2.554, 2.594, 2.605, 2.605, 2.602,
    } },
};
static const struct AlscCal alsc_cb_std[] =
{
    { 3000, {
        3.221, 3.226, 3.231, 3.236, 3.239, 3.243, 3.245, 3.247, 3.249, 3.253, 3.255, 3.254, 3.253, 3.242, 3.235, 3.226,
        3.225, 3.231, 3.235, 3.238, 3.241, 3.244, 3.246, 3.247, 3.249, 3.254, 3.256, 3.255, 3.252, 3.248, 3.241, 3.232,
        3.226, 3.234, 3.239, 3.243, 3.243, 3.245, 3.247, 3.248, 3.251, 3.255, 3.256, 3.256, 3.254, 3.249, 3.244, 3.236,
        3.232, 3.238, 3.245, 3.245, 3.246, 3.247, 3.248, 3.251, 3.251, 3.256, 3.257, 3.257, 3.256, 3.254, 3.249, 3.239,
        3.232, 3.243, 3.246, 3.246, 3.246, 3.247, 3.248, 3.251, 3.253, 3.257, 3.258, 3.258, 3.257, 3.256, 3.254, 3.239,
        3.232, 3.242, 3.246, 3.247, 3.246, 3.246, 3.248, 3.251, 3.252, 3.253, 3.256, 3.255, 3.255, 3.254, 3.251, 3.239,
        3.233, 3.241, 3.244, 3.245, 3.244, 3.245, 3.246, 3.249, 3.251, 3.252, 3.253, 3.252, 3.252, 3.252, 3.249, 3.238,
        3.238, 3.241, 3.246, 3.246, 3.245, 3.245, 3.247, 3.249, 3.251, 3.252, 3.253, 3.253, 3.252, 3.252, 3.249, 3.239,
        3.235, 3.241, 3.245, 3.245, 3.245, 3.245, 3.246, 3.247, 3.251, 3.254, 3.253, 3.255, 3.256, 3.255, 3.251, 3.241,
        3.226, 3.235, 3.241, 3.241, 3.241, 3.241, 3.243, 3.245, 3.246, 3.252, 3.253, 3.254, 3.256, 3.254, 3.241, 3.237,
        3.205, 3.213, 3.213, 3.214, 3.214, 3.214, 3.214, 3.213, 3.213, 3.216, 3.218, 3.216, 3.214, 3.213, 3.211, 3.208,
        3.205, 3.205, 3.212, 3.212, 3.212, 3.213, 3.211, 3.211, 3.211, 3.213, 3.216, 3.214, 3.213, 3.211, 3.208, 3.196,
    } },
    { 5000, {
        1.645, 1.646, 1.649, 1.653, 1.654, 1.657, 1.659, 1.661, 1.663, 1.662, 1.661, 1.659, 1.656, 1.651, 1.645, 1.642,
        1.646, 1.649, 1.652, 1.654, 1.656, 1.659, 1.662, 1.663, 1.664, 1.664, 1.662, 1.661, 1.657, 1.653, 1.649, 1.644,
        1.648, 1.652, 1.654, 1.656, 1.658, 1.662, 1.665, 1.668, 1.668, 1.668, 1.665, 1.662, 1.658, 1.655, 1.652, 1.646,
        1.649, 1.653, 1.656, 1.658, 1.661, 1.665, 1.667, 1.671, 1.673, 1.671, 1.668, 1.663, 1.659, 1.656, 1.654, 1.647,
        1.649, 1.655, 1.657, 1.659, 1.661, 1.666, 1.671, 1.674, 1.675, 1.673, 1.671, 1.664, 1.659, 1.656, 1.654, 1.648,
        1.649, 1.654, 1.656, 1.659, 1.661, 1.666, 1.673, 1.676, 1.676, 1.675, 1.671, 1.664, 1.659, 1.656, 1.654, 1.648,
        1.649, 1.654, 1.656, 1.658, 1.659, 1.665, 1.672, 1.675, 1.675, 1.674, 1.668, 1.662, 1.658, 1.655, 1.654, 1.646,
        1.652, 1.655, 1.657, 1.659, 1.661, 1.665, 1.671, 1.673, 1.673, 1.672, 1.668, 1.662, 1.658, 1.655, 1.654, 1.647,
        1.652, 1.655, 1.657, 1.659, 1.661, 1.664, 1.667, 1.671, 1.672, 1.668, 1.666, 1.662, 1.659, 1.656, 1.654, 1.647,
        1.647, 1.652, 1.655, 1.656, 1.657, 1.661, 1.664, 1.665, 1.665, 1.665, 1.663, 1.661, 1.657, 1.655, 1.647, 1.647,
        1.639, 1.642, 1.644, 1.645, 1.646, 1.648, 1.648, 1.648, 1.649, 1.649, 1.649, 1.646, 1.645, 1.642, 1.639, 1.636,
        1.639, 1.641, 1.642, 1.644, 1.645, 1.646, 1.647, 1.647, 1.648, 1.648, 1.647, 1.645, 1.642, 1.639, 1.636, 1.633,
    } },
};

static const struct Tuning tuning_std =
{
    ct_r_std, ct_b_std, N(ct_r_std), 0.03148, 0.03061,
    ccms_std, sizeof(ccms_std) / sizeof(ccms_std[0]),
    10672, 1.12, 977, 8627,
    1.0, 0.25, 1.5, { 0.0, 445, 15.0, 925 },
    0.00178, 0.00217, alsc_lum_std, alsc_cr_std, alsc_cb_std
};
static const struct Tuning tuning_wide =
{
    ct_r_wide, ct_b_wide, N(ct_r_wide), 0.01165, 0.01601,
    ccms_wide, sizeof(ccms_wide) / sizeof(ccms_wide[0]),
    9989, 1.23, 980, 8345,
    2.0, 0.5, 3.0, { 0.0, 420, 35.0, 920 },
    0.00195, 0.00241, alsc_lum_wide, alsc_cr_wide, alsc_cb_wide
};

static double alsc_m[ALSC_CELLS][4];

/* The IMX708's pixels; a smaller mode is binned 2x2 and centred */
#define ALSC_SENSOR_W       4608
#define ALSC_SENSOR_H       2592

/* A whole-sensor table over the mode's window (resampleCalTable); flips are not applied */
static void alsc_window(const struct CamCtrlMode *m, const double *in, double *out)
{
    int X = ALSC_X, Y = ALSC_CELLS / ALSC_X, i, j, xlo[ALSC_X], xhi[ALSC_X];
    double bin = (m->width < ALSC_SENSOR_W) ? 2 : 1;
    double sx = ALSC_SENSOR_W / (m->width * bin), sy = ALSC_SENSOR_H / (m->height * bin);
    double x = 0.5 / sx + (ALSC_SENSOR_W - m->width * bin) / 2 / ALSC_SENSOR_W * X - 0.5;
    double y = 0.5 / sy + (ALSC_SENSOR_H - m->height * bin) / 2 / ALSC_SENSOR_H * Y - 0.5;
    double xf[ALSC_X];

    for (i = 0; i < X; i++, x += 1 / sx)
    {
        xlo[i] = floor(x);
        xf[i] = x - xlo[i];
        xhi[i] = MIN(xlo[i] + 1, X - 1);
        xlo[i] = MAX(xlo[i], 0);
    }
    for (j = 0; j < Y; j++, y += 1 / sy)
    {
        int ylo = floor(y), yhi;
        double yf = y - ylo;
        const double *above, *below;

        yhi = MIN(ylo + 1, Y - 1);
        ylo = MAX(ylo, 0);
        above = in + ylo * X;
        below = in + yhi * X;
        for (i = 0; i < X; i++)
        {
            double a = above[xlo[i]] * (1 - xf[i]) + above[xhi[i]] * xf[i];
            double b = below[xlo[i]] * (1 - xf[i]) + below[xhi[i]] * xf[i];

            *out++ = a * (1 - yf) + b * yf;
        }
    }
}

/* The calibrated table for a colour temperature, over the mode's window */
static void alsc_cal(const struct CamCtrlMode *m, const struct AlscCal *cal, double ct, double *out)
{
    static double full[ALSC_CELLS];
    double f = CLAMP((ct - cal[0].ct) / (cal[1].ct - cal[0].ct), 0.0, 1.0);
    int i;

    for (i = 0; i < ALSC_CELLS; i++)
        full[i] = cal[0].t[i] * (1 - f) + cal[1].t[i] * f;
    alsc_window(m, full, out);
}

/* Lambdas times calibration, smallest 1 */
static void alsc_compensate(const double *cal, const double *lambda, double *out)
{
    double lo = 1e30;
    int i;

    for (i = 0; i < ALSC_CELLS; i++)
    {
        out[i] = lambda[i] * cal[i];
        lo = MIN(lo, out[i]);
    }
    for (i = 0; i < ALSC_CELLS; i++)
        out[i] /= lo;
}

static void alsc_add_luminance(struct CamCtrl *c, const double *lr, const double *lb)
{
    static double full[ALSC_CELLS], win[ALSC_CELLS];
    int i;

    for (i = 0; i < ALSC_CELLS; i++)
        full[i] = tun->alsc_lum[i];
    alsc_window(&c->mode, full, win);
    for (i = 0; i < ALSC_CELLS; i++)
    {
        double lum = (win[i] - 1) * ALSC_STRENGTH + 1;

        c->alsc_sync[0][i] = lr[i] * lum;
        c->alsc_sync[1][i] = lum;
        c->alsc_sync[2][i] = lb[i] * lum;
    }
}

static double alsc_weight(double a, double b, double sigma)
{
    double d;

    if ((a == ALSC_NODATA) || (b == ALSC_NODATA))
        return 0;
    d = (a - b) / sigma;
    return exp(-d * d / 2);
}

/* M, such that M * lambdas = 0; neighbours above, right, below, left */
static void alsc_construct_m(const double *C, double sigma)
{
    int i, k;

    for (i = 0; i < ALSC_CELLS; i++)
    {
        int nb[4] = { i - ALSC_X, i + 1, i + ALSC_X, i - 1 };
        BOOL ok[4] = { i >= ALSC_X, i % ALSC_X < ALSC_X - 1, i < ALSC_CELLS - ALSC_X, i % ALSC_X != 0 };
        double w[4], diag = 0.001;
        int m = 0;

        for (k = 0; k < 4; k++)
        {
            w[k] = ok[k] ? alsc_weight(C[i], C[nb[k]], sigma) : 0;
            diag += w[k];
            m += ok[k];
        }
        diag *= C[i];
        for (k = 0; k < 4; k++)
            alsc_m[i][k] = ok[k] ? (w[k] * C[nb[k]] + 0.001 / m * C[i]) / diag : 0;
    }
}

static double alsc_lambda_at(int i, const double *lambda)
{
    double s = 0;

    if (i >= ALSC_X)
        s += alsc_m[i][0] * lambda[i - ALSC_X];
    if (i % ALSC_X < ALSC_X - 1)
        s += alsc_m[i][1] * lambda[i + 1];
    if (i < ALSC_CELLS - ALSC_X)
        s += alsc_m[i][2] * lambda[i + ALSC_X];
    if (i % ALSC_X)
        s += alsc_m[i][3] * lambda[i - 1];
    return CLAMP(s, 1 - ALSC_LAMBDA_BOUND, 1 + ALSC_LAMBDA_BOUND);
}

/* Gauss-Seidel up and down, with over-relaxation */
static double alsc_gauss_seidel(double *lambda)
{
    static double old[ALSC_CELLS];
    double max_diff = 0;
    int i;

    memcpy(old, lambda, sizeof(old));
    for (i = 0; i < ALSC_CELLS; i++)
        lambda[i] = alsc_lambda_at(i, lambda);
    for (i = ALSC_CELLS - 1; i >= 0; i--)
        lambda[i] = alsc_lambda_at(i, lambda);
    for (i = 0; i < ALSC_CELLS; i++)
    {
        lambda[i] = old[i] + (lambda[i] - old[i]) * ALSC_OMEGA;
        max_diff = MAX(max_diff, fabs(lambda[i] - old[i]));
    }
    return max_diff;
}

static void alsc_solve(const double *C, double sigma, double *lambda)
{
    int i;

    alsc_construct_m(C, sigma);
    for (i = 0; i < ALSC_ITER; i++)
        if (alsc_gauss_seidel(lambda) < ALSC_THRESHOLD)
            break;
}

/* Tables for the colour temperature alone, no adaptation */
static void alsc_reset(struct CamCtrl *c)
{
    static double cal[ALSC_CELLS], lr[ALSC_CELLS], lb[ALSC_CELLS];
    int i;

    for (i = 0; i < ALSC_CELLS; i++)
        c->alsc_lr[i] = c->alsc_lb[i] = 1;
    alsc_cal(&c->mode, tun->alsc_cr, c->wb_ct, cal);
    alsc_compensate(cal, c->alsc_lr, lr);
    alsc_cal(&c->mode, tun->alsc_cb, c->wb_ct, cal);
    alsc_compensate(cal, c->alsc_lb, lb);
    alsc_add_luminance(c, lr, lb);
    memcpy(c->alsc_prev, c->alsc_sync, sizeof(c->alsc_prev));
    c->alsc_phase = ALSC_PERIOD;
}

static void alsc_run(struct CamCtrl *c, const struct bcm2835_isp_stats *s)
{
    static double cr[ALSC_CELLS], cb[ALSC_CELLS], calr[ALSC_CELLS], calb[ALSC_CELLS];
    static double lr[ALSC_CELLS], lb[ALSC_CELLS];
    int i;

    /* colour ratios with the table the ISP applied divided out */
    for (i = 0; i < ALSC_CELLS; i++)
    {
        const struct bcm2835_isp_stats_region *z = &s->awb_stats[i];
        double r = (z->r_sum << STATS_SHIFT) / c->alsc_prev[0][i];
        double g = (z->g_sum << STATS_SHIFT) / c->alsc_prev[1][i];
        double b = (z->b_sum << STATS_SHIFT) / c->alsc_prev[2][i];

        if ((z->counted <= ALSC_MIN_COUNT) || (g / z->counted <= ALSC_MIN_G)
            || (r / z->counted <= ALSC_MIN_G) || (b / z->counted <= ALSC_MIN_G))
            cr[i] = cb[i] = ALSC_NODATA;
        else
        {
            cr[i] = r / g;
            cb[i] = b / g;
        }
    }
    alsc_cal(&c->mode, tun->alsc_cr, c->wb_ct, calr);
    alsc_cal(&c->mode, tun->alsc_cb, c->wb_ct, calb);
    for (i = 0; i < ALSC_CELLS; i++)
    {
        if (cr[i] != ALSC_NODATA)
        {
            cr[i] *= calr[i];
            cb[i] *= calb[i];
        }
    }
    alsc_solve(cr, tun->alsc_sigma_cr, c->alsc_lr);
    alsc_solve(cb, tun->alsc_sigma_cb, c->alsc_lb);
    alsc_compensate(calr, c->alsc_lr, lr);
    alsc_compensate(calb, c->alsc_lb, lb);
    alsc_add_luminance(c, lr, lb);
}

/* A 16 x 12 table to the ISP's corner-sampled u4.10 grid (vc4.cpp) */
static void alsc_resample(UWORD *dest, const double *src, int w, int h)
{
    int i, j, xlo[64], xhi[64];
    double xf[64], x = -0.5, y = -0.5;

    for (i = 0; i < w; i++, x += 16.0 / (w - 1))
    {
        xlo[i] = floor(x);
        xf[i] = x - xlo[i];
        xhi[i] = MIN(xlo[i] + 1, 15);
        xlo[i] = MAX(xlo[i], 0);
    }
    for (j = 0; j < h; j++, y += 12.0 / (h - 1))
    {
        int ylo = floor(y), yhi;
        double yf = y - ylo;
        const double *above, *below;

        yhi = MIN(ylo + 1, 11);
        ylo = MAX(ylo, 0);
        above = src + ylo * 16;
        below = src + yhi * 16;
        for (i = 0; i < w; i++)
        {
            double a = above[xlo[i]] * (1 - xf[i]) + above[xhi[i]] * xf[i];
            double b = below[xlo[i]] * (1 - xf[i]) + below[xhi[i]] * xf[i];
            int v = floor(1024 * (a * (1 - yf) + b * yf) + 0.5);

            *dest++ = MIN(v, 16383);
        }
    }
}

static void ls_out(struct CamCtrl *c, struct CamCtrlOut *o)
{
    static const ULONG cells[] = { 16, 32, 64, 128, 256 };
    ULONG i, w = 0, h = 0, n;

    /* the smallest cell giving at most 63 x 48 */
    for (i = 0; i < 5; i++)
    {
        w = (c->mode.width + cells[i] - 1) / cells[i];
        h = (c->mode.height + cells[i] - 1) / cells[i];
        if ((w < 64) && (h <= 48))
            break;
    }
    if (i == 5)
        return;
    w++, h++;
    n = w * h;
    o->ls.enabled = 1;
    o->ls.grid_cell_size = cells[i];
    o->ls.grid_width = o->ls.grid_stride = w;
    o->ls.grid_height = h;
    o->ls.ref_transform = 0;
    o->ls.corner_sampled = 1;
    o->ls.gain_format = GAIN_FORMAT_U4P10;
    o->ls.table = o->ls_table;
    alsc_resample(o->ls_table, c->alsc_prev[0], w, h);
    alsc_resample(o->ls_table + n, c->alsc_prev[1], w, h);
    memcpy(o->ls_table + 2 * n, o->ls_table + n, n * sizeof(UWORD));
    alsc_resample(o->ls_table + 3 * n, c->alsc_prev[2], w, h);
    o->ls_changed = TRUE;
}

/* --- The controller --- */

static void isp_out(struct CamCtrl *c, struct CamCtrlOut *o)
{
    double low = MIN(MIN(c->wb_r, c->wb_b), 1.0);

    o->isp_changed = TRUE;
    o->rgain = (LONG)(c->wb_r * 1000 + 0.5);
    o->bgain = (LONG)(c->wb_b * 1000 + 0.5);
    o->dgain = (LONG)(c->dgain / MAX(low, 0.1) * 1000 + 0.5);
    ccm_for(c->wb_ct, &o->ccm);
    o->ct = (LONG)c->wb_ct;
    o->lux = (LONG)c->lux;
}

void camctrl_init(struct CamCtrl *c, const struct CamCtrlMode *m, const char *model, BOOL af, struct CamCtrlOut *o)
{
    /* the NoIR modules get their lens's set */
    tun = (model && strstr(model, "wide")) ? &tuning_wide : &tuning_std;
    memset(c, 0, sizeof(*c));
    memset(o, 0, sizeof(*o));
    c->mode = *m;
    c->lux = 400;
    c->awb_ct = c->wb_ct = 4000;
    c->awb_r = c->wb_r = 1 / pwl(tun->ct_r, tun->nct, 4000);
    c->awb_b = c->wb_b = 1 / pwl(tun->ct_b, tun->nct, 4000);
    c->dgain = 1;
    alsc_reset(c);
    ls_out(c, o);

    /* 1 ms at the lowest gain to start */
    o->exposure = CLAMP((LONG)(1000 / m->line_us), m->exp_min, m->exp_max);
    o->again = AGAIN_MIN_CODE;
    o->sensor_changed = TRUE;
    c->exp_us = o->exposure * m->line_us;
    c->again = gain_of(o->again);
    isp_out(c, o);

    c->af = af;
    c->lens_sent = -1;
    if (af)
    {
        /* starts as libcamera's continuous mode: wait, then scan */
        c->ftarget = AF_DEFAULT;
        c->af_state = AF_PDAF;
        af_update_lens(c);
        o->lens = (LONG)pwl(tun->af_map, 2, c->fsmooth);
        o->lens_changed = TRUE;
        c->lens_sent = o->lens;
    }
}

void camctrl_set_mode(struct CamCtrl *c, const struct CamCtrlMode *m, struct CamCtrlOut *o)
{
    c->mode = *m;
    o->exposure = CLAMP((LONG)(c->exp_us / m->line_us + 0.5), m->exp_min, m->exp_max);
    c->exp_us = o->exposure * m->line_us;
    c->filtered_total = c->exp_us * c->again * c->dgain;
    o->sensor_changed = TRUE;
    /* converge fast again */
    c->agc_calls = 0;
    isp_out(c, o);
    ls_out(c, o);
    if (c->af)
    {
        o->lens = c->lens_sent;
        o->lens_changed = TRUE;
    }
}

void camctrl_hold_focus(struct CamCtrl *c, BOOL hold)
{
    c->af_hold = hold;
}

void camctrl_process(struct CamCtrl *c, const struct bcm2835_isp_stats *s, struct CamCtrlOut *o)
{
    double speed;
    int i, k;

    c->frame++;
    o->sensor_changed = o->isp_changed = o->lens_changed = o->ls_changed = FALSE;

    /* AGC and lux once the last settings are in the statistics */
    if (!(c->frame % AGC_PERIOD))
    {
        lux_run(c, s);
        agc_run(c, s, o);
    }

    /* AWB, filtered every frame */
    if ((c->frame <= AWB_STARTUP) || !(c->frame % AWB_PERIOD))
        awb_run(c, s);
    speed = (c->frame < AWB_STARTUP) ? 1.0 : AWB_SPEED;
    c->wb_ct = speed * c->awb_ct + (1 - speed) * c->wb_ct;
    c->wb_r = speed * c->awb_r + (1 - speed) * c->wb_r;
    c->wb_b = speed * c->awb_b + (1 - speed) * c->wb_b;

    /* Lens shading: adapt every ALSC_PERIOD frames, filter every frame */
    if (c->alsc_phase < ALSC_PERIOD)
        c->alsc_phase++;
    if ((c->alsc_phase >= ALSC_PERIOD) || (c->frame < ALSC_STARTUP))
    {
        alsc_run(c, s);
        c->alsc_phase = 0;
    }
    speed = (c->frame < ALSC_STARTUP) ? 1.0 : ALSC_SPEED;
    for (i = 0; i < ALSC_CELLS; i++)
        for (k = 0; k < 3; k++)
            c->alsc_prev[k][i] = speed * c->alsc_sync[k][i] + (1 - speed) * c->alsc_prev[k][i];

    if (!(c->frame % AGC_PERIOD))
    {
        isp_out(c, o);
        ls_out(c, o);
    }

    if (c->af && !c->af_hold)
    {
        af_stats(c, s);
        af_step(c, c->prev_contrast);
        af_update_lens(c);
        o->lens = (LONG)(pwl(tun->af_map, 2, c->fsmooth) + 0.5);
        if (o->lens != c->lens_sent)
        {
            o->lens_changed = TRUE;
            c->lens_sent = o->lens;
        }
    }
}
