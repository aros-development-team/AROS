/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    camctrl: exposure, white balance, colour and focus control for an
    IMX708 behind the VideoCore ISP, run on the ISP's statistics.
*/

#ifndef CAMCTRL_H
#define CAMCTRL_H

#include <exec/types.h>
#include <hardware/bcm2835isp.h>

struct CamCtrlMode
{
    double line_us;         /* time of one line */
    LONG exp_min;           /* exposure limits in lines */
    LONG exp_max;
    ULONG width, height;    /* the sensor mode */
};

/* The largest lens shading grid: 64 x 49 points, four channels */
#define CAMCTRL_LS_MAX      (64 * 49 * 4)

/* What to program; the *_changed flags say what is new */
struct CamCtrlOut
{
    BOOL sensor_changed;
    LONG exposure;          /* lines */
    LONG again;             /* IMX708 gain code */
    BOOL isp_changed;
    LONG dgain;             /* ISP gains x1000 */
    LONG rgain, bgain;
    struct bcm2835_isp_custom_ccm ccm;
    BOOL lens_changed;
    LONG lens;              /* lens driver code */
    BOOL ls_changed;
    struct bcm2835_isp_lens_shading ls;     /* table points to ls_table */
    UWORD ls_table[CAMCTRL_LS_MAX];
    LONG ct, lux;           /* for show */
};

struct CamCtrl
{
    struct CamCtrlMode mode;
    ULONG frame;
    double lux;
    /* AWB */
    double awb_ct, awb_r, awb_b;            /* latest result */
    double wb_ct, wb_r, wb_b;               /* filtered */
    /* AGC */
    ULONG agc_calls;
    double exp_us, again;                   /* what the sensor has */
    double filtered_total;
    double dgain;
    /* AF */
    BOOL af, af_hold;
    int af_state;
    BOOL af_initted;
    double ftarget, fsmooth, scan_step;
    double prev_contrast, old_scene_contrast, scan_max, scan_min;
    double prev_avg[3], old_scene_avg[3];
    LONG skip_count, step_count, drop_count, scene_count;
    ULONG scan_n, scan_max_index;
    double scan_focus[32], scan_contrast[32];
    LONG lens_sent;
    /* ALSC: 16 x 12 tables */
    double alsc_lr[AWB_REGIONS], alsc_lb[AWB_REGIONS];      /* lambdas */
    double alsc_sync[3][AWB_REGIONS];                       /* latest R, G, B */
    double alsc_prev[3][AWB_REGIONS];                       /* filtered, applied */
    ULONG alsc_phase;
};

/* model: the sensor's, "imx708" or "imx708_wide", for the tuning */
void camctrl_init(struct CamCtrl *c, const struct CamCtrlMode *m, const char *model, BOOL af, struct CamCtrlOut *o);
/* A new sensor mode: exposure, white balance and focus carry over */
void camctrl_set_mode(struct CamCtrl *c, const struct CamCtrlMode *m, struct CamCtrlOut *o);
/* Hold the lens where it is, or let focus run again */
void camctrl_hold_focus(struct CamCtrl *c, BOOL hold);
void camctrl_process(struct CamCtrl *c, const struct bcm2835_isp_stats *s, struct CamCtrlOut *o);

#endif
