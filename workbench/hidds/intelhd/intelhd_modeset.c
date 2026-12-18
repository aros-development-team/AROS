/*
    IntelHD display mode setting.

    Programs the pipe (transcoder) timing and primary-plane geometry registers
    so that a selected mode is actually displayed, rather than relying on the
    BIOS-configured mode.

    Generation-aware:
      - Gen 9+ (Skylake/Kabylake/...) use the PLANE_CTL pixel-format encoding.
      - Gen 5..7 (Sandy/Ivy/Haswell/Broadwell) use the DSPCNTR encoding.
    Both share the same pipe-timing and plane-geometry register addresses.

    NOTE (limitation): the pixel clock (CDCLK/DPLL) is NOT yet reprogrammed.
    Modes whose pixel clock differs significantly from the BIOS value will
    produce an incorrect refresh rate until clock management is added.

    Copyright (C) 2026, The AROS Development Team. All rights reserved.
*/

#include "intelhd_intern.h"

#ifndef INTELHD_EDP_STRETCH
#define INTELHD_EDP_STRETCH 0
#endif
#ifndef INTELHD_EDP_ASPECT
#define INTELHD_EDP_ASPECT 0
#endif

#include <libdrm/arosdrmmode.h>
#include <libdrm/arosdrm.h>
#include <proto/exec.h>
#include <string.h>

#define DEBUG 0
#include <aros/debug.h>

/*
 * Timing experiment for the SKL external-DP mode-change race: the verbose
 * INTEL_TRACE build works, the silent build sometimes leaves the post-AvP
 * 640x480 -> 1920x1080 restore half-programmed. Delay after the DP link
 * training, before the transcoder/pipe/plane are re-enabled. 0 = disabled.
 */
#ifndef INTEL_DP_SETTLE_MS
#define INTEL_DP_SETTLE_MS 50
#endif

/* Transcoder (pipe) A timing registers */
#define HTOTAL_A    0x60000
#define HBLANK_A    0x60004
#define HSYNC_A     0x60008
#define VTOTAL_A    0x6000c
#define VBLANK_A    0x60010
#define VSYNC_A     0x60014
#define PIPESRC_A   0x6001c

/* Transcoder EDP timing registers (laptop eDP). Linux's intelhd_set_pipe_timings
 * indexes HTOTAL/VTOTAL/... by cpu_transcoder (0x6f000 group for TRANSCODER_EDP),
 * while PIPESRC is indexed by pipe (0x6001c). The fixed eDP panel needs these
 * transcoder timings programmed to the panel's fixed mode. */
#define HTOTAL_EDP  0x6f000
#define HBLANK_EDP  0x6f004
#define HSYNC_EDP   0x6f008
#define VTOTAL_EDP  0x6f00c
#define VBLANK_EDP  0x6f010
#define VSYNC_EDP   0x6f014

/* Pipe A config */
#define PIPEACONF_A         0x70008
#define PIPEACONF_ENABLE    (1UL << 31)
/* PIPECONF for the eDP pipe (PIPE_EDP offset 0x7f000 -> PIPECONF 0x7f008). The
 * eDP laptop's active pipe is PIPE_EDP, NOT pipe A. */
#define PIPECONF_EDP        0x7f008

/* Pipe misc (bdw_set_pipemisc): bpc + dither for the eDP 6bpc panel */
#define PIPEMISC_A          0x70030
#define PIPEMISC_DITHER_6_BPC    (2UL << 5)
#define PIPEMISC_DITHER_ENABLE   (1UL << 4)

/* Primary plane A registers (Gen 5..9 share the addresses) */
#define PLANE_CTL_A         0x70180
#define PLANE_STRIDE_A      0x70188
#define PLANE_POS_A         0x7018c
#define PLANE_SIZE_A        0x70190
#define PLANE_SURF_A        0x7019c
#define PLANE_OFFSET_A      0x701a4

#define PLANE_CTL_ENABLE    (1UL << 31)
/* Gen 9+ PLANE_CTL pixel format (bits 27:24) */
#define PLANE_CTL_FORMAT_XRGB8888   (4UL << 24)
#define PLANE_CTL_FORMAT_RGB_565    (14UL << 24)
/* Gen 5..7 DSPCNTR pixel format (bits 29:26) */
/*
 * The BIOS-active ASUS plane is DSPCNTR=0x98000000 (6<<26); that is the
 * format the BIOS uses for the XRGB8888 framebuffer. 8<<26 (0xa0000000)
 * displays an image but swaps the colour channels. Use the BIOS value.
 */
#define DSPCNTR_FORMAT_XRGB8888     (6UL << 26)
#define DSPCNTR_FORMAT_RGB_565      (3UL << 26)   /* DISPPLANE_BGRX565 */

/* Skylake+ shared DPLL (pixel clock) registers */
#define DPLL_CTRL1              0x6C058
#define DPLL_CTRL2              0x6C05C
#define DPLL1_CFGCR1            0x6C040
#define DPLL1_CFGCR2            0x6C044

#define DPLL_CFGCR1_FREQ_ENABLE     (1UL << 31)
#define DPLL_CFGCR1_DCO_FRACTION(x) ((x) << 9)

#define DPLL_CFGCR2_QDIV_RATIO(x)   ((x) << 8)
#define DPLL_CFGCR2_QDIV_MODE(x)    ((x) << 7)
#define DPLL_CFGCR2_KDIV(x)         ((x) << 5)
#define DPLL_CFGCR2_PDIV(x)         ((x) << 2)

#define DPLL_CTRL1_OVERRIDE(id)     (1UL << ((id) * 6))
#define DPLL_CTRL1_HDMI_MODE(id)    (1UL << ((id) * 6 + 5))

#define DPLL_CTRL2_DDI_CLK_SEL(clk, port)   ((clk) << ((port) * 3 + 1))
#define DPLL_CTRL2_DDI_SEL_OVERRIDE(port)   (1UL << ((port) * 3))

/*
 * Haswell/Broadwell shared DPLLs (Linux hsw_pll_mgr). These generations do
 * NOT have the Skylake DPLL_CTRL/DPLL_STATUS registers used above: an HDMI
 * clock comes from a WRPLL and each DDI port selects its source through
 * PORT_CLK_SEL. Using the SKL registers on HSW reads back all zero and the
 * output never locks (the "DPLL1 no lock, ctl1=0 ctl2=0 status=0" reports).
 */
#define HSW_WRPLL1_CTL          0x46040
#define HSW_WRPLL2_CTL          0x46060
#define HSW_WRPLL_PLL_ENABLE    (1UL << 31)
#define HSW_WRPLL_REF_LCPLL     (3UL << 28)
#define HSW_WRPLL_DIVIDER_REFERENCE(x) ((x) & 0xff)
#define HSW_WRPLL_DIVIDER_POST(x)      (((x) & 0x3f) << 8)
#define HSW_WRPLL_DIVIDER_FEEDBACK(x)  (((x) & 0xff) << 16)
#define HSW_PORT_CLK_SEL(p)     (0x46100 + (p) * 4)
#define HSW_PORT_CLK_SEL_MASK   (7UL << 29)
#define HSW_PORT_CLK_SEL_WRPLL1 (4UL << 29)
#define HSW_PORT_CLK_SEL_WRPLL2 (5UL << 29)
/* WRPLL reference (LC) frequency and valid divider ranges (MHz). */
#define HSW_LC_FREQ             2700ULL
#define HSW_LC_FREQ_2K          (HSW_LC_FREQ * 2000ULL)
#define HSW_REF_MIN             48
#define HSW_REF_MAX             400
#define HSW_VCO_MIN             2400
#define HSW_VCO_MAX             4800

/* DP/eDP M/N (pixel clock derived from the link clock) */
#define PIPE_DATA_M1    0x60030
#define PIPE_DATA_N1    0x60034
#define PIPE_LINK_M1    0x60040
#define PIPE_LINK_N1    0x60044
#define TU_SIZE(x)      (((x) - 1) << 25)

/* DP link / DDI state */
#define TRANS_DDI_FUNC_CTL_A    0x60400
#define TRANS_DDI_FUNC_CTL_EDP  0x6f400
#define TRANS_DDI_FUNC_ENABLE   (1UL << 31)
#define TRANS_DDI_PHSYNC        (1UL << 16)
#define TRANS_DDI_PVSYNC        (1UL << 17)
/* TRANS_DDI_FUNC_CTL mode/bpc/EDP-input selects (i915_reg.h, HSW+ DDI).
 * The EDP_INPUT *_ONOFF value is what the BIOS uses while the panel fitter
 * is scaling a smaller source up to the fixed panel; when the fitter is off
 * (native resolution) Linux switches the eDP input to *_A_ON so the pipe
 * drives the panel directly. See intelhd_ddi_enable_transcoder_func. */
#define TRANS_DDI_MODE_SELECT_MASK      (7UL << 24)
#define TRANS_DDI_MODE_SELECT_DP_SST    (2UL << 24)
#define TRANS_DDI_EDP_INPUT_MASK        (7UL << 12)
#define TRANS_DDI_EDP_INPUT_A_ON        (0UL << 12)
#define TRANS_DDI_EDP_INPUT_A_ONOFF     (4UL << 12)
#define DDI_BUF_CTL_A           0x64000
#define DDI_BUF_CTL_E           0x64400
#define DP_TP_CTL_E             0x64440
#define DP_TP_STATUS_E          0x64448
/* DP_TP_CTL_E link-training field (bits 10:8) over the enabled+enhanced base.
 * Bit 7 = DP_TP_CTL_SCRAMBLE_DISABLE is set during training (Linux does this:
 * the training patterns are never scrambled). */
#define DP_TP_CTL_PAT1          0x80040080
#define DP_TP_CTL_PAT2          0x80040180
#define DP_TP_CTL_NORMAL        0x80040300
#define TRANS_MSA_MISC_A        0x60410
#define TRANS_CLK_SEL_A         0x46140
#define PIPEDSL_A               0x70000
#define PIPEFRAME_A             0x70040
#define DPLL_STATUS             0x6C060
#define LCPLL1_CTL              0x46010
#define LCPLL2_CTL              0x46014

/* DP AUX channel. The DP is on DDI port E, but on Skylake DDI E shares its
 * PHY/IO with DDI A, so its AUX channel is AUX A (probed: chan 0 = DPCD 0x11). */
#define DDI_AUX_CTL_A           0x64010
#define DDI_AUX_DATA_A          0x64014
#define DDI_AUX_CTL_E           0x64410
#define DDI_AUX_DATA_E          0x64414

/* Per-DDI-port register bases (Gen 9+). Ports A..E are spaced 0x100 apart.
 * The driver targets the port detected from the BIOS state
 * (carddata->display_port) instead of hardcoding port E, so it works on any
 * DDI port assignment (not just the Skylake desktop used during development). */
#define DDI_BUF_CTL_PORT(p)     (0x64000 + (p) * 0x100)
#define DP_TP_CTL_PORT(p)       (0x64040 + (p) * 0x100)
#define DP_TP_STATUS_PORT(p)    (0x64048 + (p) * 0x100)
#define DDI_AUX_CTL_PORT(p)     (0x64010 + (p) * 0x100)
#define DDI_AUX_DATA_PORT(p)    (0x64014 + (p) * 0x100)
/* DDI buffer vswing tables (SKL: port A 0x64E00, port B 0x64E60, +0x60/port;
 * entry i at base + i*8 lo / +i*8+4 hi). HDMI uses entry 9. See Linux
 * intelhd_prepare_hdmi_ddi_buffers / skl_ddi_translations_hdmi. */
#define DDI_BUF_TRANS_LO_PORT(p, i)  (0x64E00 + (p) * 0x60 + (i) * 8)
#define DDI_BUF_TRANS_HI_PORT(p, i)  (0x64E00 + (p) * 0x60 + (i) * 8 + 4)
#define DDI_BUF_CTL_ENABLE      (1UL << 31)
#define DDI_BUF_TRANS_SELECT(n) ((ULONG)(n) << 24)

/* Display power wells (Gen9). PW_2 (bit index 15) is the DDI/pipe well. */
#define HSW_PWR_WELL_CTL2       0x45404
#define HSW_PWR_WELL_REQ(idx)   (0x2UL << ((idx) * 2))
#define HSW_PWR_WELL_STATE(idx) (0x1UL << ((idx) * 2))
#define SKL_PW_CTL_IDX_PW_2     15

/* HSW/SKL per-transcoder Video Data Island Packet (infoframe) registers.
 * AVI InfoFrame is what an HDMI sink needs before it will display the stream. */
#define INTELHD_DIP_DATA_SIZE         32
#define HSW_TVIDEO_DIP_CTL(t)          (0x60200 + (t) * 0x1000)
#define HSW_TVIDEO_DIP_AVI_DATA(t, i)  (0x60220 + (t) * 0x1000 + (i) * 4)
#define HSW_TVIDEO_DIP_VS_DATA(t, i)   (0x60260 + (t) * 0x1000 + (i) * 4)
#define VIDEO_DIP_ENABLE               (1UL << 31)
#define VIDEO_DIP_ENABLE_AVI_HSW       (1UL << 12)
#define VIDEO_DIP_ENABLE_VS_HSW        (1UL << 8)
#define VIDEO_DIP_ENABLE_GCP_HSW       (1UL << 16)
#define VIDEO_DIP_FREQ_VSYNC           (1UL << 16)
#define DDI_PORT_WIDTH(x)       ((((ULONG)(x)) - 1) << 1)

/* Fall back to the historical Skylake desktop config (port E, AUX A) when the
 * topology could not be detected. */
#define ACTIVE_DDI_PORT(cd)     (((cd)->display_port != 0xFFFFFFFF) ? (cd)->display_port : 4)
#define ACTIVE_AUX_CH(cd)       (((cd)->display_aux  != 0xFFFFFFFF) ? (cd)->display_aux  : 0)

/* Per-transcoder / per-pipe register bases (Gen 4+ DDI platforms). The active
 * transcoder/pipe come from carddata->display_trans/display_pipe; they default
 * to transcoder/pipe A (0), which is the historical behaviour. */
#define TRANS_TIMING(t)         (0x60000 + (t) * 0x1000)  /* HTOTAL..VSYNC   */
#define TRANS_DDI_FUNC(t)       (0x60400 + (t) * 0x1000)  /* TRANS_DDI_FUNC  */
#define TRANS_MSA_MISC(t)       (0x60410 + (t) * 0x1000)  /* TRANS_MSA_MISC  */
#define TRANS_CLK_SEL(t)        (0x46140 + (t) * 4)       /* TRANS_CLK_SEL   */
/* TRANS_CLK_SEL value selecting a DDI port as the transcoder clock source
 * (i915 TRANS_CLK_SEL_PORT; port A = 1<<29 ... port E = 5<<29). */
#define TRANS_CLK_SEL_PORT(x)   (((x) + 1) << 29)
#define MN_BASE(t)              (0x60030 + (t) * 0x1000)  /* DATA_M1..LINK_N1 */
#define PIPESRC_REG(p)          (0x6001c + (p) * 0x1000)  /* PIPESRC (per-pipe) */
#define PIPE_CBASE(p)           (0x70000 + (p) * 0x1000)  /* PIPEDSL/FRAME/PCONF/MISC */
#define PLANE_CBASE(p)          (0x70180 + (p) * 0x1000)  /* PLANE_CTL..OFFSET */
#define PS_CTRL_REG(p)          (0x68180 + (p) * 0x800)   /* pipe scaler 0 */
#define PS_WIN_SZ_REG(p)        (0x68174 + (p) * 0x800)   /* scaler dest size */
#define PS_WIN_POS_REG(p)       (0x68170 + (p) * 0x800)   /* scaler dest pos  */
#define PS_HPHASE_REG(p)        (0x68194 + (p) * 0x800)   /* scaler h phase   */
#define PS_VPHASE_REG(p)        (0x68188 + (p) * 0x800)   /* scaler v phase   */
#define PS_PWR_GATE_REG(p)      (0x68160 + (p) * 0x800)   /* scaler pwr gate  */
/* Pre-Gen9 (HSW/BDW) panel fitter, per pipe (PFA 0x68080, PFB 0x68880) */
#define PF_CTL_REG(p)           (0x68080 + (p) * 0x800)
#define PF_WIN_SZ_REG(p)        (0x68074 + (p) * 0x800)
#define PF_WIN_POS_REG(p)       (0x68070 + (p) * 0x800)

/*
 * Gen 11+ (Ice Lake) / Gen 12+ (Tiger Lake) display differences (from Linux 5.4):
 *  - Combo PHY: PHY init is a block of ICL_PORT_COMP_DWxx / ICL_PORT_CL_DWxx
 *    writes (see drm/i915/display/intelhd_combo_phy.c). This driver currently
 *    relies on the BIOS to have set the active output's PHY up (as it does for
 *    Gen 9), so no combo-PHY programming is done yet.
 *  - Type-C (TC) ports: ICL/TGL add TC1..TC6 with their own DDI/AUX register
 *    space and clocking (DKL PLL); the DBUF/PHY power wells use
 *    TGL_PW_CTL_IDX_AUX_TCx / TGL_PW_CTL_IDX_DDI_TCx.
 *  - TRANS_DDI_FUNC_CTL DDI port field moved from [30:28] to [30:27] (+1 port
 *    value) on TGL+ - handled via carddata->is_tgl_plus below.
 *  - CDCLK/PLL selection differs (DKL vs the SKL shared DPLLs).
 * These need tester logs from Gen 10/11/12 hardware before being wired up; the
 * topology dump in the probe ("display topology: port=... icl+_display=...") is
 * the starting point.
 */
#define DP_AUX_CH_CTL_SEND_BUSY       (1UL << 31)
#define DP_AUX_CH_CTL_DONE            (1UL << 30)
#define DP_AUX_CH_CTL_TIME_OUT_ERROR  (1UL << 28)
#define DP_AUX_CH_CTL_RECEIVE_ERROR   (1UL << 25)
#define DP_AUX_NATIVE_WRITE     0x8
#define DP_AUX_NATIVE_READ      0x9
#define DP_AUX_I2C_WRITE        0x0
#define DP_AUX_I2C_READ         0x1
#define DP_AUX_I2C_MOT          0x4
#define DP_EDID_I2C_ADDR        0x50

/* DPCD registers (link training) */
#define DPCD_LINK_BW_SET        0x100
#define DPCD_LANE_COUNT_SET     0x101
#define DPCD_TRAINING_PATTERN   0x102
#define DPCD_TRAINING_LANE0     0x103
#define DPCD_LANE0_1_STATUS     0x202
#define DPCD_ADJUST_REQUEST_LANE0_1  0x206
#define DPCD_DOWNSPREAD_CTRL         0x107
#define DPCD_SET_POWER_STATE         0x600
#define DP_LINK_BW_2_7          0x0a
#define DP_LANE_COUNT_ENHANCED_FRAME_EN  (1 << 7)
#define DP_TRAINING_PATTERN_DISABLE      0
#define DP_TRAINING_PATTERN_1            1
#define DP_TRAINING_PATTERN_2            2
#define DP_LINK_SCRAMBLING_DISABLE       (1 << 5)

/* Panel fitter / pipe scaler (pipe A, scaler 0) */
#define PS_CTRL_A       0x68180
#define PS_WIN_SZ_A     0x68174
#define PS_WIN_POS_A    0x68170
#define PS_HPHASE_A     0x68194
#define PS_VPHASE_A     0x68188
#define PS_PWR_GATE_A   0x68160
#define PS_PWR_GATE_DIS_OVERRIDE    (1UL << 31)

#define PS_SCALER_EN            (1UL << 31)
#define SKL_PS_SCALER_MODE_HQ   (1UL << 28)
#define PS_PLANE_SEL(plane)     (((plane) + 1) << 25)
#define PS_Y_PHASE(x)           ((x) << 16)
#define PS_UV_RGB_PHASE(x)      ((x) << 0)
#define PS_PHASE_MASK           (0x7fffUL << 1)  /* u2.13 */
#define PS_PHASE_TRIP           (1UL << 0)
#define PS_FILTER_MEDIUM        (0UL << 23)
/* Matches the BIOS-programmed scaler control value (EN | HQ | bit23) */
#define PS_CTRL_ENABLE          0x90800000UL

/*
 * EXPERIMENT (A/B, default off): on an HDMI/DVI output, drive the 1:1 native
 * mode with the pipe scaler DISABLED instead of armed at 1:1. Rationale: the
 * SKL pipe scaler re-latch on this DP++ adapter is non-deterministic (HANDOFF
 * sections 38b/38c), and the "startup 1920x1080 only fills part of the screen"
 * symptom is the scaler failing to re-latch cleanly at cold boot. Running the
 * native mode 1:1 with the scaler off sidesteps the scaler entirely. Build with
 * -DINTEL_HDMI_NATIVE_NO_SCALER=1 to test; the earlier single test of this
 * (out_pc_disport_31.log) predated the DPLL re-arm + infoframes work.
 */
#ifndef INTEL_HDMI_NATIVE_NO_SCALER
#define INTEL_HDMI_NATIVE_NO_SCALER 0
#endif

/*
 * EXPERIMENT (A/B, default off): before disarming the pipe scaler on an
 * HDMI/DVI output, first re-point PIPESRC at the requested (native) source
 * size. Rationale: at cold boot the BIOS-left scaler is scaling 1024x768 ->
 * 1080p; the disarm->re-arm to 1:1 from that source fails to latch cleanly
 * (startup partial screen), while a post-round-trip set (PIPESRC already at
 * the full mode) works. Writing PIPESRC first makes the entry state match the
 * known-good round-trip case. DEFAULT ENABLED (gives a full-screen startup
 * 1920x1080; applied ONLY to the 1:1 native case - the unconditional version
 * garbled 1024x768 in out_pc_disport_37.log). Build with
 * -DINTEL_HDMI_PIPESRC_EARLY=0 to disable.
 */
#ifndef INTEL_HDMI_PIPESRC_EARLY
#define INTEL_HDMI_PIPESRC_EARLY 1
#endif

/*
 * EXPERIMENT (A/B, default off): re-program the shared DPLL (WRPLL) a SECOND
 * time, AFTER the pipe scaler has been written and just before the DDI buffer
 * re-arm. Rationale: Linux orders the DDI/PHY bring-up around the pipe; on this
 * DP++ adapter the scaler latch may depend on the DDI being (re)clocked after
 * the scaler geometry is in place. Currently the DPLL is programmed once, early,
 * before the pipe-off. DEFAULT ENABLED (observed to help on the DP->HDMI
 * adapter). Build with -DINTEL_HDMI_DPLL_AFTER_SCALER=0 to disable.
 */
#ifndef INTEL_HDMI_DPLL_AFTER_SCALER
#define INTEL_HDMI_DPLL_AFTER_SCALER 1
#endif

/*
 * EXPERIMENT (A/B, default off): after a SCALED HDMI/DVI mode set, re-apply the
 * exact same mode a SECOND time (a genuine hardware re-program, bypassing the
 * same-mode early-return). Rationale: a full screen reopen (ScreenMode's TEST
 * button) makes a cut/mis-latched scaled mode come up correctly, which suggests
 * a second program pass re-latches the pipe/scaler. This emulates that reopen
 * from the driver, without reopening the Workbench screen. Build with
 * -DINTEL_HDMI_SCALED_REAPPLY=0 to disable.
 */
#ifndef INTEL_HDMI_SCALED_REAPPLY
#define INTEL_HDMI_SCALED_REAPPLY 1
#endif

/* HSW/Broadwell panel fitter (pre-SKL pipe scaler), pipe A base */
#define PF_CTL_A                0x68080
#define PF_WIN_SZ_A             0x68074
#define PF_WIN_POS_A            0x68070
#define PF_ENABLE               (1UL << 31)
#define PF_PIPE_SEL_IVB(pipe)   ((pipe) << 29)
#define PF_FILTER_MED_3x3       (1UL << 23)

/* SKL plane watermark/DDB registers (read-only here, for the STATE debug dump) */
#define PLANE_WM_1_A            0x70240
#define PLANE_WM_TRANS_1_A      0x70268
#define PLANE_BUF_CFG_1_A       0x7027c

static void intelhd_delay(struct IntelHDCardData *carddata, ULONG count);
static BOOL intelhd_wrpll_calc_cfgcr(UQUAD pixel_clock_hz, ULONG *cfgcr1, ULONG *cfgcr2);
static BOOL intelhd_program_ddi_dpll(struct IntelHDCardData *carddata, ULONG port,
                                   UQUAD clock_hz, BOOL is_hdmi);
static void intelhd_rearm_hdmi_ddi_buffer(struct IntelHDCardData *carddata, ULONG port);
static void intelhd_power_cycle_ddi_well(struct IntelHDCardData *carddata);
static void intelhd_hdmi_clone_update(struct IntelHDCardData *carddata,
                                    ULONG hdisplay, ULONG vdisplay,
                                    ULONG htotal, ULONG hsync_start, ULONG hsync_end,
                                    ULONG vtotal, ULONG vsync_start, ULONG vsync_end,
                                    ULONG pitch, ULONG bpp, ULONG clock_khz,
                                    ULONG flags);
static void intelhd_hdmi_write_infoframes(struct IntelHDCardData *carddata, ULONG trans,
                                        ULONG hdisplay, ULONG vdisplay)
{
    /*
     * HDMI AVI + vendor InfoFrames.
     *
     * Intel's DIP data registers expect the CEA-861 infoframe to be shifted:
     * an ECC/DP reserved "hole" sits at byte 3, and the HDMI checksum moves to
     * byte 4 (Linux: "The data we write to the DIP data buffer registers is 1
     * byte bigger than the HDMI infoframe size because of an ECC/reserved byte
     * at position 3").  The words are written little-endian.
     * Writing the infoframe without the hole/byte order leaves an HDMI sink
     * with no/corrupt video (white screen on the ASUS H81M-K).
     */
    UBYTE avi[17];
    UBYTE vs[9];
    ULONG i, sum;

    memset(avi, 0, sizeof(avi));
    memset(vs, 0, sizeof(vs));

    /* AVI InfoFrame (CEA-861-E), RGB, 8bpc, no underscan. */
    avi[0] = 0x82;   /* packet type 0x82 = AVI InfoFrame */
    avi[1] = 0x02;   /* version 2 */
    avi[2] = 0x0D;   /* payload length 13 */
    /* avi[3] = checksum */
    avi[4] = 0x00;   /* PB0: RGB, no scan, no bar info */
    avi[5] = 0x00;   /* PB1: active format aspect = picture */
    avi[6] = (hdisplay > vdisplay) ? 0x18 : 0x10;  /* PB2: picture aspect */
    avi[7] = 0x00;
    avi[8] = 0x00;

    sum = 0;
    for (i = 0; i < sizeof(avi); i++)
        if (i != 3) sum += avi[i];
    avi[3] = (UBYTE)(0x100 - (sum & 0xff));

    /* HDMI Vendor Specific InfoFrame: packet 0x81, ver 1, len 5, OUI 0x000C03 */
    vs[0] = 0x81;
    vs[1] = 0x01;
    vs[2] = 0x05;
    vs[4] = 0x03;
    vs[5] = 0x0C;
    vs[6] = 0x00;
    sum = 0;
    for (i = 0; i < sizeof(vs); i++)
        if (i != 3) sum += vs[i];
    vs[3] = (UBYTE)(0x100 - (sum & 0xff));

    /* Write with the DIP hole at byte 3 and little-endian word packing. */
    {
        UBYTE buf[INTELHD_DIP_DATA_SIZE];

        /* AVI */
        memset(buf, 0, sizeof(buf));
        for (i = 0; i < 3; i++) buf[i] = avi[i];
        buf[3] = 0;
        for (i = 3; i < sizeof(avi); i++) buf[i + 1] = avi[i];
        for (i = 0; i < INTELHD_DIP_DATA_SIZE; i += 4)
        {
            ULONG v = (ULONG)buf[i] | ((ULONG)buf[i + 1] << 8) |
                      ((ULONG)buf[i + 2] << 16) | ((ULONG)buf[i + 3] << 24);
            INTEL_WRITE(carddata, HSW_TVIDEO_DIP_AVI_DATA(trans, i / 4), v);
        }

        /* VS */
        memset(buf, 0, sizeof(buf));
        for (i = 0; i < 3; i++) buf[i] = vs[i];
        buf[3] = 0;
        for (i = 3; i < sizeof(vs); i++) buf[i + 1] = vs[i];
        for (i = 0; i < INTELHD_DIP_DATA_SIZE; i += 4)
        {
            ULONG v = (ULONG)buf[i] | ((ULONG)buf[i + 1] << 8) |
                      ((ULONG)buf[i + 2] << 16) | ((ULONG)buf[i + 3] << 24);
            INTEL_WRITE(carddata, HSW_TVIDEO_DIP_VS_DATA(trans, i / 4), v);
        }
    }

    /* HSW DIP CTL: enable AVI + VS. Do NOT set bit16 (GCP on HSW, not the
     * pre-HSW VIDEO_DIP_FREQ_VSYNC bit). */
    INTEL_WRITE(carddata, HSW_TVIDEO_DIP_CTL(trans),
                VIDEO_DIP_ENABLE | VIDEO_DIP_ENABLE_AVI_HSW |
                VIDEO_DIP_ENABLE_VS_HSW);

    bug("[IntelHD] hdmi infoframes: AVI=%02x%02x%02x%02x/%02x%02x%02x%02x "
        "DIP_CTL=0x%08lx\n",
        avi[0], avi[1], avi[2], avi[3], avi[4], avi[5], avi[6], avi[7],
        INTEL_READ(carddata, HSW_TVIDEO_DIP_CTL(trans)));
}

static void intelhd_dump_scaler_state(struct IntelHDCardData *carddata, const char *tag)
{
    IBUG("[IntelHD] STATE[%s] PS_CTRL=0x%08lx PS_WIN_SZ=0x%08lx PS_WIN_POS=0x%08lx "
         "PS_HPHASE=0x%08lx PS_VPHASE=0x%08lx PS_PWR_GATE=0x%08lx\n",
         tag, INTEL_READ(carddata, PS_CTRL_A),
         INTEL_READ(carddata, PS_WIN_SZ_A), INTEL_READ(carddata, PS_WIN_POS_A),
         INTEL_READ(carddata, PS_HPHASE_A), INTEL_READ(carddata, PS_VPHASE_A),
         INTEL_READ(carddata, PS_PWR_GATE_A));
    IBUG("[IntelHD] STATE[%s] PLANE_CTL=0x%08lx PLANE_SIZE=0x%08lx "
         "PLANE_STRIDE=0x%08lx PLANE_SURF=0x%08lx PIPESRC=0x%08lx PIPECONF=0x%08lx\n",
         tag, INTEL_READ(carddata, PLANE_CTL_A),
         INTEL_READ(carddata, PLANE_SIZE_A), INTEL_READ(carddata, PLANE_STRIDE_A),
         INTEL_READ(carddata, PLANE_SURF_A), INTEL_READ(carddata, PIPESRC_A),
         INTEL_READ(carddata, PIPEACONF_A));
    IBUG("[IntelHD] STATE[%s] PF_CTL=0x%08lx PF_WIN_SZ=0x%08lx PF_WIN_POS=0x%08lx\n",
         tag, INTEL_READ(carddata, PF_CTL_A), INTEL_READ(carddata, PF_WIN_SZ_A),
         INTEL_READ(carddata, PF_WIN_POS_A));
}

static ULONG intelhd_skl_scaler_phase(ULONG src, ULONG dst)
{
    /* Port of Linux skl_scaler_calc_phase(1, scale, false). */
    long phase = -0x8000;
    ULONG trip = 0;
    ULONG scale = dst ? (ULONG)(((UQUAD)src << 16) / dst) : 0x10000;

    phase += (long)(scale / 2);
    if (phase < 0)
        phase = 0x10000 + phase;
    else
        trip = 1;

    return ((ULONG)(phase >> 2) & (0x7fffUL << 1)) | trip;
}

void intelhd_dumpall(struct IntelHDCardData *carddata, const char *tag)
{
    IBUG("[IntelHD] DUMP[%s] PIPEACONF=0x%08lx PIPESRC=0x%08lx HTOTAL=0x%08lx "
         "VTOTAL=0x%08lx DSPCNTR=0x%08lx DSPSTRIDE=0x%08lx DSPSURF=0x%08lx "
         "PF_CTL=0x%08lx PF_WIN_SZ=0x%08lx\n",
         tag, INTEL_READ(carddata, PIPEACONF_A),
         INTEL_READ(carddata, PIPESRC_A),
         INTEL_READ(carddata, HTOTAL_A), INTEL_READ(carddata, VTOTAL_A),
         INTEL_READ(carddata, PLANE_CTL_A), INTEL_READ(carddata, PLANE_STRIDE_A),
         INTEL_READ(carddata, PLANE_SURF_A), INTEL_READ(carddata, PF_CTL_A),
         INTEL_READ(carddata, PF_WIN_SZ_A));
}

static void intelhd_compute_m_n(UQUAD m, UQUAD n, ULONG *ret_m, ULONG *ret_n)
{
    /* Match Linux compute_m_n(): N must be a power of two, capped at
     * DATA_LINK_N_MAX, and both M/N reduced to 24 bits. */
    UQUAD n2 = 1, m2;

    while (n2 < n)
        n2 <<= 1;
    if (n2 > 0x800000ULL)
        n2 = 0x800000ULL;

    m2 = (m * n2) / n;

    while (m2 > 0xffffffULL || n2 > 0xffffffULL)
    {
        m2 >>= 1;
        n2 >>= 1;
    }

    *ret_m = (ULONG)m2;
    *ret_n = (ULONG)n2;
}

static void intelhd_delay(struct IntelHDCardData *carddata, ULONG count)
{
    ULONG i;
    for (i = 0; i < count; i++)
        INTEL_READ(carddata, 0);
}

static BOOL intelhd_wait_pipe_off(struct IntelHDCardData *carddata, ULONG pc)
{
    ULONG tries;

    for (tries = 0; tries < 2000; tries++)
    {
        if (!(INTEL_READ(carddata, pc + 0x08) & (1UL << 30)))
            break;
        intelhd_delay(carddata, 100);
    }
    IBUG("[IntelHD] pipe off wait: tries=%lu PIPEACONF=0x%08lx\n",
        tries, INTEL_READ(carddata, pc + 0x08));
    return tries < 2000;
}

static BOOL intelhd_wait_pipe_moving(struct IntelHDCardData *carddata, ULONG pc)
{
    ULONG tries, prev, now;

    prev = INTEL_READ(carddata, pc) & 0x1fff;
    for (tries = 0; tries < 2000; tries++)
    {
        intelhd_delay(carddata, 100);
        now = INTEL_READ(carddata, pc) & 0x1fff;
        if (now != prev)
            break;
        prev = now;
    }
    IBUG("[IntelHD] pipe moving wait: tries=%lu PIPEDSL=0x%08lx\n",
        tries, INTEL_READ(carddata, pc) & 0x1fff);
    return tries < 2000;
}

static void intelhd_program_m_n(struct IntelHDCardData *carddata,
                                UQUAD pixel_clock_hz, ULONG bpp)
{
    ULONG trans = (carddata->display_trans != 0xFFFFFFFF) ?
                  carddata->display_trans : 0;
    ULONG mn_base = MN_BASE(trans);
    ULONG link_clk = 270000;      /* HBR 2.7 Gb/s, 2 lanes: 270 MHz */
    ULONG link_m, link_n, gmch_m, gmch_n;

    intelhd_compute_m_n(pixel_clock_hz, link_clk, &link_m, &link_n);
    intelhd_compute_m_n(pixel_clock_hz * 24, (UQUAD)link_clk * 2 * 8,
                        &gmch_m, &gmch_n);

    IBUG("[IntelHD] m_n: pix=%llu link=%lu lanes=2 fb_bpp=%lu out_bpp=24 "
         "gmch=%lu/%lu link=%lu/%lu\n",
         pixel_clock_hz, link_clk, bpp, gmch_m, gmch_n, link_m, link_n);

    INTEL_WRITE(carddata, mn_base + 0x00, TU_SIZE(64) | gmch_m);  /* DATA_M1 */
    INTEL_WRITE(carddata, mn_base + 0x04, gmch_n);                /* DATA_N1 */
    INTEL_WRITE(carddata, mn_base + 0x10, link_m);                /* LINK_M1 */
    INTEL_WRITE(carddata, mn_base + 0x14, link_n);                /* LINK_N1 */
}

static unsigned long long hsw_abs_diff(unsigned long long a, unsigned long long b)
{
    return (a > b) ? (a - b) : (b - a);
}

static unsigned int hsw_wrpll_budget(ULONG clock)
{
    switch (clock)
    {
    case 25175000: case 25200000: case 27000000: case 27027000:
    case 37762500: case 37800000: case 40500000: case 40541000:
    case 54000000: case 54054000: case 59341000: case 59400000:
    case 72000000: case 74176000: case 74250000: case 81000000:
    case 81081000: case 89012000: case 89100000: case 108000000:
    case 108108000: case 111264000: case 111375000: case 148352000:
    case 148500000: case 162000000: case 162162000: case 222525000:
    case 222750000: case 296703000: case 297000000:
        return 0;
    case 233500000: case 245250000: case 247750000: case 253250000:
    case 298000000:
        return 1500;
    case 169128000: case 169500000: case 179500000: case 202000000:
        return 2000;
    case 256250000: case 262500000: case 270000000: case 272500000:
    case 273750000: case 280750000: case 281250000: case 286000000:
    case 291750000:
        return 4000;
    case 267250000: case 268500000:
        return 5000;
    default:
        return 1000;
    }
}

struct hsw_wrpll_rnp
{
    unsigned int p, n2, r2;
};

static void hsw_wrpll_update_rnp(unsigned long long freq2k,
                                 unsigned int budget,
                                 unsigned int r2, unsigned int n2,
                                 unsigned int p,
                                 struct hsw_wrpll_rnp *best)
{
    unsigned long long a, b, c, d, diff, diff_best;

    if (best->p == 0)
    {
        best->p = p;
        best->n2 = n2;
        best->r2 = r2;
        return;
    }

    a = freq2k * budget * p * r2;
    b = freq2k * budget * best->p * best->r2;
    diff = hsw_abs_diff(freq2k * p * r2, HSW_LC_FREQ_2K * n2);
    diff_best = hsw_abs_diff(freq2k * best->p * best->r2,
                             HSW_LC_FREQ_2K * best->n2);
    c = 1000000ULL * diff;
    d = 1000000ULL * diff_best;

    if (a < c && b < d)
    {
        if (best->p * best->r2 * diff < p * r2 * diff_best)
        {
            best->p = p;
            best->n2 = n2;
            best->r2 = r2;
        }
    }
    else if (a >= c && b < d)
    {
        best->p = p;
        best->n2 = n2;
        best->r2 = r2;
    }
    else if (a >= c && b >= d)
    {
        if (n2 * best->r2 * best->r2 > best->n2 * r2 * r2)
        {
            best->p = p;
            best->n2 = n2;
            best->r2 = r2;
        }
    }
}

static BOOL hsw_ddi_calculate_wrpll(UQUAD clock_hz,
                                    unsigned int *r2_out,
                                    unsigned int *n2_out,
                                    unsigned int *p_out)
{
    unsigned long long freq2k = clock_hz / 100;
    unsigned int budget, r2, n2, p;
    struct hsw_wrpll_rnp best = { 0, 0, 0 };

    budget = hsw_wrpll_budget((ULONG)clock_hz);

    /* 540 MHz is passed straight through from the LC PLL. */
    if (freq2k == 5400000)
    {
        *n2_out = 2;
        *p_out = 1;
        *r2_out = 2;
        return TRUE;
    }

    for (r2 = (unsigned int)(HSW_LC_FREQ * 2 / HSW_REF_MAX + 1);
         r2 <= (unsigned int)(HSW_LC_FREQ * 2 / HSW_REF_MIN);
         r2++)
    {
        for (n2 = (unsigned int)(HSW_VCO_MIN * r2 / HSW_LC_FREQ + 1);
             n2 <= (unsigned int)(HSW_VCO_MAX * r2 / HSW_LC_FREQ);
             n2++)
        {
            for (p = 2; p <= 64; p += 2)
                hsw_wrpll_update_rnp(freq2k, budget, r2, n2, p, &best);
        }
    }

    if (best.p == 0)
        return FALSE;

    *r2_out = best.r2;
    *n2_out = best.n2;
    *p_out = best.p;
    return TRUE;
}

static BOOL intelhd_program_hsw_wrpll(struct IntelHDCardData *carddata,
                                      ULONG port, UQUAD clock_hz,
                                      BOOL is_hdmi)
{
    unsigned int r2, n2, p;
    ULONG val, sel;
    BOOL use_wrpll2;
    ULONG ctl_reg, clk_sel;

    (void)is_hdmi;      /* same WRPLL setup for HDMI and DVI */

    if (!hsw_ddi_calculate_wrpll(clock_hz, &r2, &n2, &p))
    {
        bug("[IntelHD] hsw dpll: no WRPLL divider for %llu Hz\n", clock_hz);
        return FALSE;
    }

    sel = INTEL_READ(carddata, HSW_PORT_CLK_SEL(port));
    use_wrpll2 = ((sel & HSW_PORT_CLK_SEL_MASK) == HSW_PORT_CLK_SEL_WRPLL1);
    ctl_reg = use_wrpll2 ? HSW_WRPLL2_CTL : HSW_WRPLL1_CTL;
    clk_sel = use_wrpll2 ? HSW_PORT_CLK_SEL_WRPLL2 : HSW_PORT_CLK_SEL_WRPLL1;

    val = HSW_WRPLL_PLL_ENABLE | HSW_WRPLL_REF_LCPLL |
          HSW_WRPLL_DIVIDER_REFERENCE(r2) |
          HSW_WRPLL_DIVIDER_FEEDBACK(n2) |
          HSW_WRPLL_DIVIDER_POST(p);
    INTEL_WRITE(carddata, ctl_reg, val);
    (void)INTEL_READ(carddata, ctl_reg);          /* posting read */

    sel &= ~HSW_PORT_CLK_SEL_MASK;
    sel |= clk_sel;
    INTEL_WRITE(carddata, HSW_PORT_CLK_SEL(port), sel);

    bug("[IntelHD] hsw dpll: %s port=%lu clk=%llu r2=%u n2=%u p=%u "
         "CTL=0x%08lx CLK_SEL=0x%08lx\n",
         use_wrpll2 ? "WRPLL2" : "WRPLL1", port, clock_hz, r2, n2, p,
         INTEL_READ(carddata, ctl_reg),
         INTEL_READ(carddata, HSW_PORT_CLK_SEL(port)));
    return TRUE;
}

static BOOL intelhd_program_ddi_dpll(struct IntelHDCardData *carddata, ULONG port,
                                   UQUAD clock_hz, BOOL is_hdmi)
{
    const ULONG clk_sel = 1;    /* use DPLL1 */
    ULONG cfgcr1, cfgcr2;
    ULONG ctl2, shift = port * 3;
    int try;

    /* Haswell (Gen 7.5) / Broadwell (Gen 8) have no SKL DPLL_CTRL block. */
    if (carddata->Generation == 70 || carddata->Generation == 75)
        return intelhd_program_hsw_wrpll(carddata, port, clock_hz, is_hdmi);

    if (!intelhd_wrpll_calc_cfgcr(clock_hz, &cfgcr1, &cfgcr2))
    {
        bug("[IntelHD] dpll: no WRPLL divider for %llu Hz\n", clock_hz);
        return FALSE;
    }

    INTEL_WRITE(carddata, DPLL1_CFGCR1, cfgcr1);
    INTEL_WRITE(carddata, DPLL1_CFGCR2, cfgcr2);

    {
        ULONG ctl1 = DPLL_CTRL1_OVERRIDE(clk_sel);
        if (is_hdmi)
            ctl1 |= DPLL_CTRL1_HDMI_MODE(clk_sel);
        INTEL_WRITE(carddata, DPLL_CTRL1, ctl1);
    }

    /* Map the requested port to DPLL1: DDI_SEL_OVERRIDE + DDI_CLK_SEL. */
    ctl2 = INTEL_READ(carddata, DPLL_CTRL2);
    ctl2 &= ~(7UL << (shift + 1));
    ctl2 &= ~(1UL << shift);
    ctl2 |= (1UL << shift);
    ctl2 |= (ULONG)clk_sel << (shift + 1);
    INTEL_WRITE(carddata, DPLL_CTRL2, ctl2);

    /* Enable DPLL1 (LCPLL2_CTL bit31) and wait for lock. */
    INTEL_WRITE(carddata, LCPLL2_CTL, INTEL_READ(carddata, LCPLL2_CTL) | 0x80000000UL);
    for (try = 0; try < 50; try++)
    {
        if (INTEL_READ(carddata, DPLL_STATUS) & (1UL << 8))
            return TRUE;
        intelhd_delay(carddata, 1000);
    }

    bug("[IntelHD] dpll: DPLL1 no lock for port %lu clk=%llu (ctl1=0x%08lx ctl2=0x%08lx status=0x%08lx)\n",
        port, clock_hz, INTEL_READ(carddata, DPLL_CTRL1),
        INTEL_READ(carddata, DPLL_CTRL2), INTEL_READ(carddata, DPLL_STATUS));
    return FALSE;
}

static void intelhd_power_cycle_ddi_well(struct IntelHDCardData *carddata)
{
    ULONG v;
    int t;

    v = INTEL_READ(carddata, HSW_PWR_WELL_CTL2);
    INTEL_WRITE(carddata, HSW_PWR_WELL_CTL2,
                v & ~HSW_PWR_WELL_REQ(SKL_PW_CTL_IDX_PW_2));

    for (t = 0; t < 50; t++)
    {
        if (!(INTEL_READ(carddata, HSW_PWR_WELL_CTL2) &
              HSW_PWR_WELL_STATE(SKL_PW_CTL_IDX_PW_2)))
            break;
        intelhd_delay(carddata, 1000);
    }
    intelhd_delay(carddata, 10000);

    v = INTEL_READ(carddata, HSW_PWR_WELL_CTL2);
    INTEL_WRITE(carddata, HSW_PWR_WELL_CTL2,
                v | HSW_PWR_WELL_REQ(SKL_PW_CTL_IDX_PW_2));

    for (t = 0; t < 50; t++)
    {
        if (INTEL_READ(carddata, HSW_PWR_WELL_CTL2) &
            HSW_PWR_WELL_STATE(SKL_PW_CTL_IDX_PW_2))
            break;
        intelhd_delay(carddata, 1000);
    }
    IBUG("[IntelHD] power cycle DDI well: CTL2=0x%08lx\n",
         INTEL_READ(carddata, HSW_PWR_WELL_CTL2));
}

static void intelhd_rearm_hdmi_ddi_buffer(struct IntelHDCardData *carddata, ULONG port)
{
    ULONG ctl = DDI_BUF_CTL_PORT(port);
    ULONG trans_lo, trans_hi;
    int try;

    if (carddata->Generation == 75)          /* Broadwell */
    {
        trans_lo = 0x00FFFFFF;
        trans_hi = 0x00140006;
    }
    else if (carddata->Generation < 90)      /* Haswell */
    {
        trans_lo = 0x00FFFFFF;
        trans_hi = 0x00040006;
    }
    else                                     /* Skylake and later */
    {
        trans_lo = 0x80003015;
        trans_hi = 0x000000C0;
    }

    INTEL_WRITE(carddata, DDI_BUF_TRANS_LO_PORT(port, 9), trans_lo);
    INTEL_WRITE(carddata, DDI_BUF_TRANS_HI_PORT(port, 9), trans_hi);

    INTEL_WRITE(carddata, ctl, INTEL_READ(carddata, ctl) & ~DDI_BUF_CTL_ENABLE);
    for (try = 0; try < 16; try++)
    {
        if (INTEL_READ(carddata, ctl) & (1UL << 7))
            break;
        intelhd_delay(carddata, 1);
    }

    INTEL_WRITE(carddata, ctl,
                DDI_BUF_CTL_ENABLE | DDI_BUF_TRANS_SELECT(9) | DDI_PORT_WIDTH(4));

    bug("[IntelHD] hdmi ddi buf re-arm: port=%lu TRANS_LO=0x%08lx TRANS_HI=0x%08lx CTL=0x%08lx\n",
        port,
        INTEL_READ(carddata, DDI_BUF_TRANS_LO_PORT(port, 9)),
        INTEL_READ(carddata, DDI_BUF_TRANS_HI_PORT(port, 9)),
        INTEL_READ(carddata, ctl));
}


/*
 * SKL HDMI shared-DPLL (WRPLL) math, port of Linux skl_ddi_calculate_wrpll /
 * skl_wrpll_params_populate. Fills the DPLL_CFGCR1/CFGCR2 values for the given
 * pixel clock (the AFE clock = 5x pixel clock matches the DDI oscillator).
 */
static BOOL intelhd_wrpll_calc_cfgcr(UQUAD pixel_clock_hz, ULONG *cfgcr1, ULONG *cfgcr2)
{
    static const ULONG even_div[] = {
        4, 6, 8, 10, 12, 14, 16, 18, 20, 24, 28, 30, 32, 36, 40, 42, 44,
        48, 52, 54, 56, 60, 64, 66, 68, 70, 72, 76, 78, 80, 84, 88, 90, 92, 96, 98
    };
    static const ULONG odd_div[] = { 3, 5, 7, 9, 15, 21, 35 };
    UQUAD central[3] = { 8400000000ULL, 9000000000ULL, 9600000000ULL };
    UQUAD afe_clock = pixel_clock_hz * 5;
    UQUAD best_dev = ~0ULL, best_central = 0;
    ULONG best_p = 0, p0 = 0, p1 = 0, p2 = 0;
    ULONG pdiv, kdiv, qdiv_ratio, qdiv_mode, central_code;
    UQUAD dco_freq;
    ULONG dco_integer, dco_fraction;
    int d, i, c;

    for (d = 0; d < 2; d++)
    {
        const ULONG *div = d ? odd_div : even_div;
        ULONG n = d ? (sizeof(odd_div) / sizeof(odd_div[0]))
                    : (sizeof(even_div) / sizeof(even_div[0]));

        for (i = 0; i < (int)n; i++)
        {
            UQUAD df = (UQUAD)div[i] * afe_clock;

            for (c = 0; c < 3; c++)
            {
                UQUAD dev = (df >= central[c])
                    ? (df - central[c]) * 10000 / central[c]
                    : (central[c] - df) * 10000 / central[c];

                if (dev < best_dev)
                {
                    best_dev = dev;
                    best_central = central[c];
                    best_p = div[i];
                }
            }
        }
    }

    if (!best_p)
        return FALSE;

    /* Factor best_p = p0 * p1 * p2, with p0 in {2,3,7}, p2 in {1,2,3,5} */
    if (best_p % 2 == 0)
    {
        ULONG half = best_p / 2;

        p0 = 2; p2 = 2;
        if (half == 1 || half == 2 || half == 3 || half == 5)
        {
            p1 = 1; p2 = half;
        }
        else if (half % 2 == 0)
        {
            p1 = half / 2;
        }
        else if (half % 3 == 0)
        {
            p0 = 3; p1 = half / 3;
        }
        else if (half % 7 == 0)
        {
            p0 = 7; p1 = half / 7;
        }
    }
    else
    {
        p1 = 1;
        switch (best_p)
        {
        case 3: case 9: p0 = 3; p2 = best_p / 3; break;
        case 5: case 7: p0 = best_p; p2 = 1; break;
        case 15: p0 = 3; p2 = 5; break;
        case 21: p0 = 7; p2 = 3; break;
        case 35: p0 = 7; p2 = 5; break;
        default: return FALSE;
        }
    }

    switch (p0)
    {
    case 1: pdiv = 0; break;
    case 2: pdiv = 1; break;
    case 3: pdiv = 2; break;
    case 7: pdiv = 4; break;
    default: return FALSE;
    }

    switch (p2)
    {
    case 5: kdiv = 0; break;
    case 2: kdiv = 1; break;
    case 3: kdiv = 2; break;
    case 1: kdiv = 3; break;
    default: return FALSE;
    }

    qdiv_ratio = p1;
    qdiv_mode = (qdiv_ratio == 1) ? 0 : 1;

    switch (best_central)
    {
    case 9600000000ULL: central_code = 0; break;
    case 9000000000ULL: central_code = 1; break;
    case 8400000000ULL: central_code = 3; break;
    default: central_code = 0;
    }

    dco_freq = (UQUAD)best_p * afe_clock;
    dco_integer = (ULONG)(dco_freq / (24ULL * 1000000ULL));
    dco_fraction = (ULONG)(((dco_freq / 24ULL) -
        (UQUAD)dco_integer * 1000000ULL) * 0x8000ULL / 1000000ULL);

    D(bug("[IntelHD] wrpll: clk=%llu p=%lu p0/p1/p2=%lu/%lu/%lu dco=%lu.%lu central=%u\n",
        pixel_clock_hz, best_p, p0, p1, p2, dco_integer, dco_fraction, central_code));

    *cfgcr1 = DPLL_CFGCR1_FREQ_ENABLE | DPLL_CFGCR1_DCO_FRACTION(dco_fraction) | dco_integer;
    *cfgcr2 = DPLL_CFGCR2_QDIV_RATIO(qdiv_ratio) | DPLL_CFGCR2_QDIV_MODE(qdiv_mode) |
              DPLL_CFGCR2_KDIV(kdiv) | DPLL_CFGCR2_PDIV(pdiv) | central_code;
    return TRUE;
}

/*********************************************************************************************/

static int intelhd_dp_aux_transfer(struct IntelHDCardData *carddata, ULONG aux_ctl,
                                 ULONG aux_data, int request, ULONG address,
                                 UBYTE *data, int size)
{
    UBYTE txbuf[20];
    ULONG status, v;
    int txsize, i, j, n, try;

    /* DP AUX request header: request | addr[19:16], addr[15:8], addr[7:0],
     * then for a payload message the data length (size-1).
     *
     * A BARE-ADDRESS packet (size 0) sends only the 3 header bytes, WITHOUT
     * the length byte (Linux BARE_ADDRESS_SIZE=3). Sending the length byte
     * with size-1=0xFF makes the sink behave as if it must return a large
     * payload, which misaligns the following reads (this broke EDID reading). */
    txbuf[0] = (request << 4) | ((address >> 16) & 0xf);
    txbuf[1] = (address >> 8) & 0xff;
    txbuf[2] = address & 0xff;

    if (size > 0)
    {
        /* Payload messages: 4-byte header + payload. The payload is carried by
         * every WRITE request (even request values: NATIVE_WRITE 0x8, I2C_WRITE
         * 0x0, I2C_WRITE|MOT 0x4, STATUS_UPDATE 0x2); reads have none. */
        txbuf[3] = size - 1;
        txsize = 4 + size;
        if ((request & 0x1) == 0)
        {
            for (i = 0; i < size; i++)
                txbuf[4 + i] = data[i];
        }
    }
    else
        txsize = 3;   /* bare address: no length byte, no payload */

    /*
     * Send the command. Skylake derives the AUX bit clock from CDCLK and only
     * needs the sync-pulse fields (0x3FF); Haswell/Broadwell (like Gen6/7)
     * require an explicit precharge, timeout and bit-clock divider, and read
     * the divider from CDCLK (AUX A) or the raw clock (PCH AUX). Writing the
     * SKL value there makes every AUX transfer time out (seen as
     * "aux: transfer timeout" / failed EDID on Haswell laptops).
     *
     * The exact CDCLK (and thus divider) depends on the HSW ULT/non-ULT SKU,
     * so try the CPU's plausible divider values in turn and keep the first
     * that completes without a timeout/error.
     */
    {
        ULONG sc[4];
        int nsc = 0, si;

        if (carddata->Generation >= 90)
        {
            sc[nsc++] = 0xFE0003FFUL | ((ULONG)txsize << 20);
        }
        else
        {
            ULONG aux_ch = (aux_ctl >= DDI_AUX_CTL_A) ?
                           (aux_ctl - DDI_AUX_CTL_A) / 0x100 : 0;
            ULONG timeout = (carddata->Generation >= 75) ? (1UL << 26) : 0;
            ULONG base = (1UL << 31) | (1UL << 30) | (1UL << 29) |
                         (1UL << 28) | timeout | (1UL << 25) |
                         (5UL << 16);          /* precharge (Gen6+) */
            ULONG divs[4];
            int ndiv = 0;

            if (aux_ch == 0)
            {
                /* AUX A is clocked from CDCLK/2000. Derive CDCLK like Linux
                 * hsw_get_cdclk(): LCPLL_CTL CD frequency select. */
                ULONG lcpll = INTEL_READ(carddata, 0x130040);
                ULONG fsel = lcpll & (3UL << 26);
                ULONG cdclk_khz;

                if (lcpll & (1UL << 21))            /* CD source = Fclk */
                    cdclk_khz = 800000;
                else if (fsel == 0)
                    cdclk_khz = 450000;
                else if (fsel == (1UL << 26))
                    cdclk_khz = 540000;
                else if (fsel == (2UL << 26))
                    cdclk_khz = 337500;
                else
                    cdclk_khz = 675000;

                divs[ndiv++] = (cdclk_khz + 1000) / 2000;
                /* Cover the other SKU possibilities (ULT 337.5, non-ULT 540). */
                divs[ndiv++] = 169;
                divs[ndiv++] = 225;
                divs[ndiv++] = 270;
            }
            else
            {
                /* PCH AUX: 125 MHz raw clock / 2000 ~= 63 (HSW WA first try),
                 * then the second value Linux's workaround uses. */
                divs[ndiv++] = 63;
                divs[ndiv++] = 72;
            }

            for (si = 0; si < ndiv; si++)
            {
                int d, dup = 0;
                ULONG dv = divs[si] & 0x7ff;

                for (d = 0; d < nsc; d++)
                    if ((sc[d] & 0x7ff) == dv)
                        dup = 1;
                if (!dup)
                    sc[nsc++] = base | dv | ((ULONG)txsize << 20);
            }
        }

        for (si = 0; si < nsc; si++)
        {
            /* Load the send data into the 5 AUX data registers (big-endian). */
            for (i = 0; i < txsize; i += 4)
            {
                v = 0;
                n = txsize - i;
                if (n > 4)
                    n = 4;
                for (j = 0; j < n; j++)
                    v |= ((ULONG)txbuf[i + j]) << ((3 - j) * 8);
                INTEL_WRITE(carddata, aux_data + (i & ~3), v);
            }

            INTEL_WRITE(carddata, aux_ctl, sc[si]);

            /* Wait for the busy bit to clear */
            status = 0;
            for (try = 0; try < 200; try++)
            {
                status = INTEL_READ(carddata, aux_ctl);
                if (!(status & DP_AUX_CH_CTL_SEND_BUSY))
                    break;
                intelhd_delay(carddata, 100);
            }

            if (!(status & (DP_AUX_CH_CTL_TIME_OUT_ERROR |
                            DP_AUX_CH_CTL_RECEIVE_ERROR)))
                break;      /* success (or a valid non-ACK reply below) */
        }

        if (si == nsc)
        {
            bug("[IntelHD] aux: transfer timeout/receive error (ctl=0x%08lx)\n",
                status);
            return -1;
        }
    }

    /* First received byte is the reply; its high nibble must be 0 (ACK) */
    v = INTEL_READ(carddata, aux_data);
    if (((v >> 28) & 0xf) != 0)
    {
        bug("[IntelHD] aux: non-ACK reply 0x%02lx (data reg=0x%08lx)\n",
            (v >> 24) & 0xff, v);
        return -1;
    }
    IBUG("[IntelHD] aux: xfer ok ctl=0x%08lx datareg0=0x%08lx req=%d\n", status, v, request);

    /* Copy the received payload for every READ request (odd values:
     * NATIVE_READ 0x9, I2C_READ 0x1, I2C_READ|MOT 0x5). The first byte is the
     * reply, then the payload (up to 16 bytes over the 5 data registers). */
    if ((request & 0x1) == 1)
    {
        for (i = 0; i < size; i++)
        {
            int byte = i + 1;           /* skip the reply byte */
            int reg = byte >> 2;
            int off = byte & 3;
            ULONG rv = INTEL_READ(carddata, aux_data + reg * 4);
            data[i] = (rv >> ((3 - off) * 8)) & 0xff;
        }
    }

    return 0;
}

static int intelhd_dp_dpcd_write(struct IntelHDCardData *carddata, ULONG aux_ctl,
                               ULONG aux_data, ULONG address, UBYTE *data, int size)
{
    return intelhd_dp_aux_transfer(carddata, aux_ctl, aux_data, DP_AUX_NATIVE_WRITE,
                                 address, data, size);
}

static int intelhd_dp_dpcd_read(struct IntelHDCardData *carddata, ULONG aux_ctl,
                              ULONG aux_data, ULONG address, UBYTE *data, int size)
{
    return intelhd_dp_aux_transfer(carddata, aux_ctl, aux_data, DP_AUX_NATIVE_READ,
                                 address, data, size);
}

/*
 * Read the 128-byte EDID base block over the DP AUX channel using the
 * I2C-over-AUX protocol (the DDC/EDID address is 0x50). Mirrors Linux
 * drm_dp_i2c_xfer()/drm_do_probe_ddc_edid() for the base block:
 *   - bare address packet (size 0) to open the write,
 *   - write the offset (0) with MOT set,
 *   - bare address packet (size 0) to switch to read mode,
 *   - read 128 bytes in 16-byte chunks, all with MOT set,
 *   - closing bare address packet with MOT cleared.
 * Note: every chunk keeps MOT; only the final close packet clears it.
 */
static BOOL intelhd_dp_edid_read(struct IntelHDCardData *carddata, ULONG aux_ctl,
                               ULONG aux_data, UBYTE *edid)
{
    UBYTE offset = 0;
    int i;
    static const ULONG edid_addr = 0x50;

    if (intelhd_dp_aux_transfer(carddata, aux_ctl, aux_data,
                              DP_AUX_I2C_WRITE | DP_AUX_I2C_MOT,
                              edid_addr, NULL, 0) != 0)
    {
        bug("[IntelHD] aux: EDID write-bare failed\n");
        return FALSE;
    }
    if (intelhd_dp_aux_transfer(carddata, aux_ctl, aux_data,
                              DP_AUX_I2C_WRITE | DP_AUX_I2C_MOT,
                              edid_addr, &offset, 1) != 0)
    {
        bug("[IntelHD] aux: EDID offset write failed\n");
        return FALSE;
    }
    if (intelhd_dp_aux_transfer(carddata, aux_ctl, aux_data,
                              DP_AUX_I2C_READ | DP_AUX_I2C_MOT,
                              edid_addr, NULL, 0) != 0)
    {
        bug("[IntelHD] aux: EDID read-bare failed\n");
        return FALSE;
    }
    for (i = 0; i < 128; i += 16)
    {
        if (intelhd_dp_aux_transfer(carddata, aux_ctl, aux_data,
                                  DP_AUX_I2C_READ | DP_AUX_I2C_MOT,
                                  edid_addr, &edid[i], 16) != 0)
        {
            bug("[IntelHD] aux: EDID read at %d failed\n", i);
            return FALSE;
        }
    }
    /* close the I2C transaction */
    if (intelhd_dp_aux_transfer(carddata, aux_ctl, aux_data,
                              DP_AUX_I2C_READ, edid_addr, NULL, 0) != 0)
    {
        bug("[IntelHD] aux: EDID close failed\n");
        return FALSE;
    }

    return TRUE;
}

/*
 * Decode one 18-byte Detailed Timing Descriptor into an AROS drmModeModeInfo.
 * Mirrors Linux's drm_mode_detailed() byte decode. Returns FALSE for a monitor
 * descriptor (pixel clock 0) or an unusable timing.
 */
static BOOL intelhd_edid_parse_dtd(const UBYTE *dtd, drmModeModeInfoPtr mode)
{
    ULONG pixel_clock = dtd[0] | (dtd[1] << 8);
    ULONG hactive, vactive, hblank, vblank;
    ULONG hsync_offset, hsync_pw, vsync_offset, vsync_pw;

    if (pixel_clock == 0)
        return FALSE;   /* not a detailed pixel timing (monitor descriptor) */

    hactive = ((dtd[4] & 0xf0) << 4) | dtd[2];
    vactive = ((dtd[7] & 0xf0) << 4) | dtd[5];
    hblank  = ((dtd[4] & 0x0f) << 8) | dtd[3];
    vblank  = ((dtd[7] & 0x0f) << 8) | dtd[6];
    hsync_offset = ((dtd[11] & 0xc0) << 2) | dtd[8];
    hsync_pw     = ((dtd[11] & 0x30) << 4) | dtd[9];
    vsync_offset = ((dtd[11] & 0x0c) << 2) | (dtd[10] >> 4);
    vsync_pw     = ((dtd[11] & 0x03) << 4) | (dtd[10] & 0x0f);

    if (hactive < 64 || vactive < 64 || !hsync_pw || !vsync_pw)
        return FALSE;

    mode->clock       = pixel_clock * 10;               /* kHz */
    mode->hdisplay    = hactive;
    mode->hsync_start = hactive + hsync_offset;
    mode->hsync_end   = mode->hsync_start + hsync_pw;
    mode->htotal      = hactive + hblank;
    mode->hskew       = 0;
    mode->vdisplay    = vactive;
    mode->vsync_start = vactive + vsync_offset;
    mode->vsync_end   = mode->vsync_start + vsync_pw;
    mode->vtotal      = vactive + vblank;
    mode->vscan       = 0;
    if (mode->hsync_end > mode->htotal)
        mode->htotal = mode->hsync_end + 1;
    if (mode->vsync_end > mode->vtotal)
        mode->vtotal = mode->vsync_end + 1;
    mode->vrefresh = (mode->clock * 1000) /
        ((ULONG)mode->htotal * mode->vtotal);
    /* Sync polarity: misc byte (dtd[17]) bits 1/2 = positive H/V sync */
    mode->flags = 0;
    if (dtd[17] & 0x02)
        mode->flags |= DRM_MODE_FLAG_PHSYNC;
    if (dtd[17] & 0x04)
        mode->flags |= DRM_MODE_FLAG_PVSYNC;
    mode->type = DRM_MODE_TYPE_DRIVER;
    mode->name[0] = '\0';
    return TRUE;
}

/*
 * Parse ALL pixel-format Detailed Timing Descriptors from the EDID base block
 * (up to 4, at 0x36 + i*18) into the given array. Returns the count. This gives
 * the connector the monitor's REAL supported modes instead of only the
 * preferred one, so users aren't offered modes the sink would reject.
 * (Standard Timing Identifiers are not decoded: they carry no pixel clock and
 * would need a full DMT table.)
 */
static int intelhd_edid_parse_modes(const UBYTE *edid, drmModeModeInfoPtr modes,
    int max)
{
    int i, count = 0;

    for (i = 0; i < 4 && count < max; i++)
    {
        if (intelhd_edid_parse_dtd(edid + 0x36 + i * 18, &modes[count]))
        {
            IBUG("[IntelHD] EDID mode %d: %ux%u@%u clk=%u flags=0x%x\n",
                count, modes[count].hdisplay, modes[count].vdisplay,
                modes[count].vrefresh, modes[count].clock,
                modes[count].flags);
            count++;
        }
    }
    return count;
}

/*
 * Parse the first pixel-format Detailed Timing Descriptor (DTD) from the EDID
 * base block (offset 0x36, 18 bytes each) into an AROS drmModeModeInfo.
 * Mirrors Linux's drm_mode_detailed() byte decode.
 */
static BOOL intelhd_edid_parse_preferred(const UBYTE *edid, drmModeModeInfoPtr mode)
{
    int i;

    for (i = 0; i < 4; i++)
    {
        if (intelhd_edid_parse_dtd(edid + 0x36 + i * 18, mode))
            return TRUE;
    }

    return FALSE;
}

/*
 * Minimal EDID base-block validation: header magic + 8-bit checksum. Avoids
 * pulling the kernel drm_edid.h into the HIDD compile context.
 */
static BOOL intelhd_edid_is_valid(const UBYTE *edid)
{
    static const UBYTE hdr[8] = { 0x00, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0x00 };
    ULONG sum = 0;
    int i;

    for (i = 0; i < 8; i++)
        if (edid[i] != hdr[i])
            return FALSE;
    for (i = 0; i < 128; i++)
        sum += edid[i];
    return (sum & 0xff) == 0;
}

/*
 * Read + validate the EDID and return the preferred (native) mode. Called from
 * the probe so the connector mode list can be seeded with the monitor's real
 * native mode. Safe to fail: the caller keeps the static DMT list.
 */
BOOL intelhd_read_edid_preferred(struct IntelHDCardData *carddata, APTR mode_arg)
{
    UBYTE edid[128];
    drmModeModeInfoPtr mode = (drmModeModeInfoPtr)mode_arg;
    ULONG aux, aux_ctl, aux_data;

    if (!carddata || !carddata->mmio || !mode)
        return FALSE;

    aux = ACTIVE_AUX_CH(carddata);
    aux_ctl = DDI_AUX_CTL_PORT(aux);
    aux_data = DDI_AUX_DATA_PORT(aux);

    if (!intelhd_dp_edid_read(carddata, aux_ctl, aux_data, edid))
        return FALSE;

    if (!intelhd_edid_is_valid(edid))
    {
        bug("[IntelHD] aux: EDID invalid, first bytes: %02x %02x %02x %02x %02x %02x %02x %02x / %02x %02x %02x %02x %02x %02x %02x %02x\n",
            edid[0], edid[1], edid[2], edid[3], edid[4], edid[5], edid[6], edid[7],
            edid[8], edid[9], edid[10], edid[11], edid[12], edid[13], edid[14], edid[15]);
        return FALSE;
    }

    if (!intelhd_edid_parse_preferred(edid, mode))
    {
        bug("[IntelHD] aux: EDID has no usable DTD\n");
        return FALSE;
    }

    return TRUE;
}

/*
 * Read the EDID and return ALL of the monitor's detailed modes (up to max).
 * Used to seed the connector mode list with the sink's real modes. Returns the
 * number of modes found (0 on failure - caller keeps the static DMT list).
 */
int intelhd_read_edid_modes(struct IntelHDCardData *carddata, APTR modes_arg, int max)
{
    UBYTE edid[128];
    drmModeModeInfoPtr modes = (drmModeModeInfoPtr)modes_arg;
    ULONG aux, aux_ctl, aux_data;
    int count;

    if (!carddata || !carddata->mmio || !modes || max < 1)
        return 0;

    aux = ACTIVE_AUX_CH(carddata);
    aux_ctl = DDI_AUX_CTL_PORT(aux);
    aux_data = DDI_AUX_DATA_PORT(aux);

    if (!intelhd_dp_edid_read(carddata, aux_ctl, aux_data, edid))
        return 0;
    if (!intelhd_edid_is_valid(edid))
    {
        bug("[IntelHD] aux: EDID invalid\n");
        return 0;
    }

    count = intelhd_edid_parse_modes(edid, modes, max);
    if (count < 1)
        bug("[IntelHD] aux: EDID has no usable DTD\n");
    return count;
}

static BOOL intelhd_dp_link_train(struct IntelHDCardData *carddata)
{
    UBYTE buf[8];
    UBYTE status[6];
    ULONG port = ACTIVE_DDI_PORT(carddata);
    ULONG aux = ACTIVE_AUX_CH(carddata);
    ULONG aux_ctl = DDI_AUX_CTL_PORT(aux);
    ULONG aux_data = DDI_AUX_DATA_PORT(aux);
    ULONG dp_tp_ctl = DP_TP_CTL_PORT(port);
    int tries;

    /* Probe the AUX channels to find which one the sink is on. On Skylake DDI
     * E shares its PHY/IO with DDI A, so the AUX channel != port. Start with
     * the topology's channel (display_aux) and stop at the first real DPCD rev:
     * probing the unused channels makes each mode set pay several AUX transfer
     * timeouts (the "aux: chan N read failed" lines) for no benefit. */
    {
        static const ULONG chans[5] = { 0x64010, 0x64110, 0x64210, 0x64310, 0x64410 };
        int c, k, found = -1;
        int start = (aux <= 4) ? (int)aux : 0;

        for (k = 0; k < 5; k++)
        {
            UBYTE r = 0;

            c = (start + k) % 5;
            if (intelhd_dp_dpcd_read(carddata, chans[c], chans[c] + 4, 0x000, &r, 1) == 0)
            {
                bug("[IntelHD] aux: chan %d (0x%lx) DPCD rev = 0x%02x\n", c, chans[c], r);
                if (r != 0 && r != 0xFF)
                {
                    found = c;
                    break;
                }
            }
            else
                bug("[IntelHD] aux: chan %d (0x%lx) read failed\n", c, chans[c]);
        }
        if (found >= 0)
        {
            aux = (ULONG)found;
            carddata->display_aux = aux;
            aux_ctl = DDI_AUX_CTL_PORT(aux);
            aux_data = DDI_AUX_DATA_PORT(aux);
            bug("[IntelHD] aux: using AUX channel %lu (ctl=0x%lx)\n", aux, aux_ctl);
        }
    }

    /* Read DPCD revision to confirm the AUX channel works at all */
    if (intelhd_dp_dpcd_read(carddata, aux_ctl, aux_data, 0x000, buf, 1) < 0)
    {
        bug("[IntelHD] aux: DPCD rev read failed\n");
        return FALSE;
    }
    bug("[IntelHD] aux: DPCD rev = 0x%02x\n", buf[0]);

    /* Link config: HBR (2.7 Gb/s) + 2 lanes (enhanced frame) */
    buf[0] = DP_LINK_BW_2_7;
    if (intelhd_dp_dpcd_write(carddata, aux_ctl, aux_data, DPCD_LINK_BW_SET, buf, 1) < 0)
    {
        bug("[IntelHD] aux: LINK_BW_SET write failed\n");
        return FALSE;
    }
    buf[0] = 2 | DP_LANE_COUNT_ENHANCED_FRAME_EN;
    if (intelhd_dp_dpcd_write(carddata, aux_ctl, aux_data, DPCD_LANE_COUNT_SET, buf, 1) < 0)
    {
        bug("[IntelHD] aux: LANE_COUNT_SET write failed\n");
        return FALSE;
    }

    /* Downspread off + ANSI 8b/10b (Linux intelhd_dp_link_training_clock_recovery) */
    buf[0] = 0;
    buf[1] = 0x01;  /* DP_SET_ANSI_8B10B */
    intelhd_dp_dpcd_write(carddata, aux_ctl, aux_data, DPCD_DOWNSPREAD_CTRL, buf, 2);

    /* Clock recovery: training pattern 1, default lane drive settings.
     * Set the LOCAL DP_TP_CTL pattern first (as Linux does), then write the
     * sink's training pattern + lane drive registers in one AUX burst. */
    INTEL_WRITE(carddata, dp_tp_ctl, DP_TP_CTL_PAT1);
    buf[0] = DP_TRAINING_PATTERN_1 | DP_LINK_SCRAMBLING_DISABLE;
    buf[1] = 0;  /* lane 0 voltage swing/pre-emphasis */
    buf[2] = 0;  /* lane 1 voltage swing/pre-emphasis */
    if (intelhd_dp_dpcd_write(carddata, aux_ctl, aux_data, DPCD_TRAINING_PATTERN, buf, 3) < 0)
    {
        bug("[IntelHD] aux: PAT1 write failed\n");
        return FALSE;
    }
    intelhd_delay(carddata, 100000);
    IBUG("[IntelHD] aux: DP_TP_CTL after PAT1 = 0x%08lx\n", INTEL_READ(carddata, dp_tp_ctl));

    for (tries = 0; tries < 10; tries++)
    {
        intelhd_delay(carddata, 20000);
        if (intelhd_dp_dpcd_read(carddata, aux_ctl, aux_data, DPCD_LANE0_1_STATUS, status, 6) < 0)
            continue;
        if ((status[0] & 0x11) == 0x11)     /* lane0 + lane1 CR done */
            break;
    }
    if (tries == 10)
    {
        bug("[IntelHD] aux: clock recovery failed (status 0x%02x)\n", status[0]);
        return FALSE;
    }

    /* Channel equalization: read the sink's ADJUST_REQUEST (voltage swing /
     * pre-emphasis) and apply it, then send training pattern 2 */
    buf[0] = 0; buf[1] = 0;
    if (intelhd_dp_dpcd_read(carddata, aux_ctl, aux_data,
                           DPCD_ADJUST_REQUEST_LANE0_1, buf, 1) == 0)
    {
        UBYTE adj = buf[0];
        UBYTE vswing0 = adj & 0x3;
        UBYTE preemp0 = (adj >> 2) & 0x3;
        UBYTE vswing1 = (adj >> 4) & 0x3;
        UBYTE preemp1 = (adj >> 6) & 0x3;
        buf[0] = vswing0 | (preemp0 << 2);
        buf[1] = vswing1 | (preemp1 << 2);
        intelhd_dp_dpcd_write(carddata, aux_ctl, aux_data, DPCD_TRAINING_LANE0, buf, 2);
        bug("[IntelHD] aux: adjust req 0x%02x -> lane0=0x%02x lane1=0x%02x\n",
            adj, buf[0], buf[1]);
    }

    /* Channel equalization: local PAT2 first, then the sink's pattern register */
    INTEL_WRITE(carddata, dp_tp_ctl, DP_TP_CTL_PAT2);
    buf[0] = DP_TRAINING_PATTERN_2 | DP_LINK_SCRAMBLING_DISABLE;
    if (intelhd_dp_dpcd_write(carddata, aux_ctl, aux_data, DPCD_TRAINING_PATTERN, buf, 1) < 0)
    {
        bug("[IntelHD] aux: PAT2 write failed\n");
        return FALSE;
    }
    intelhd_delay(carddata, 100000);

    for (tries = 0; tries < 10; tries++)
    {
        intelhd_delay(carddata, 20000);
        if (intelhd_dp_dpcd_read(carddata, aux_ctl, aux_data, DPCD_LANE0_1_STATUS, status, 6) < 0)
            continue;
        if ((status[0] & 0x77) == 0x77)     /* lane0 + lane1 EQ done + locked */
            break;
    }
    if (tries == 10)
    {
        bug("[IntelHD] aux: channel equalization failed (status 0x%02x)\n", status[0]);
        return FALSE;
    }

    /* Training complete: stop training (NORMAL + disable pattern + D0 power),
     * as Linux intelhd_dp_stop_link_train does at the end of pre_enable. */
    {
        UBYTE b = DP_TRAINING_PATTERN_DISABLE;
        INTEL_WRITE(carddata, dp_tp_ctl, DP_TP_CTL_NORMAL);  /* send video */
        intelhd_dp_dpcd_write(carddata, aux_ctl, aux_data, DPCD_TRAINING_PATTERN, &b, 1);
        b = 0x01;  /* D0 */
        intelhd_dp_dpcd_write(carddata, aux_ctl, aux_data, DPCD_SET_POWER_STATE, &b, 1);
    }

    IBUG("[IntelHD] aux: link training OK (CR + EQ done)\n");
    return TRUE;
}

static BOOL intelhd_set_mode_impl(struct IntelHDCardData *carddata, APTR mode_arg,
                                ULONG pitch, ULONG bpp)
{
    drmModeModeInfoPtr mode = (drmModeModeInfoPtr)mode_arg;
    ULONG hdisplay, hsync_start, hsync_end, htotal;
    ULONG vdisplay, vsync_start, vsync_end, vtotal;
    ULONG plane_ctl_format, plane_stride;
    ULONG dport, daux, ddi_buf_ctl, dp_tp_ctl, dp_tp_status, aux_ctl, aux_data;
    ULONG trans, pipe, tb, pc, pl, ps;

    if (!carddata || !carddata->mmio || !mode)
        return FALSE;

    /*
     * Select the primary-plane pixel format + stride to match the framebuffer
     * depth, generation aware:
     *   Gen 9+  : PLANE_CTL at 0x70180.., format bits [27:24] (XRGB8888 4<<24,
     *             RGB565 14<<24), PLANE_STRIDE = pitch/64.
     *   Pre-Gen9 (Gen 4..8): DSPCNTR at the SAME offsets, format bits [29:26]
     *             (BGRX888 6<<26, BGRX565 5<<26), DSPSTRIDE = pitch IN BYTES.
     * This MUST match the framebuffer bytes-per-pixel: a 16bpp buffer fed with
     * a 32bpp format makes the plane fetch half a line per display line
     * (-> doubled/mirrored image) with wrong colors.
     */
    if (carddata->Generation >= 90)
    {
        switch (bpp)
        {
        case 16: plane_ctl_format = PLANE_CTL_FORMAT_RGB_565;   break;
        default: plane_ctl_format = PLANE_CTL_FORMAT_XRGB8888;  break;
        }
        plane_stride = pitch / 64;
    }
    else
    {
        switch (bpp)
        {
        case 16: plane_ctl_format = DSPCNTR_FORMAT_RGB_565;     break;   /* 5<<26 */
        default: plane_ctl_format = DSPCNTR_FORMAT_XRGB8888;    break;   /* 6<<26 */
        }
        plane_stride = pitch;
    }

    hdisplay    = mode->hdisplay;
    hsync_start = mode->hsync_start;
    hsync_end   = mode->hsync_end;
    htotal      = mode->htotal;
    vdisplay    = mode->vdisplay;
    vsync_start = mode->vsync_start;
    vsync_end   = mode->vsync_end;
    vtotal      = mode->vtotal;

    D(bug("[IntelHD] set_mode: %ux%u@%u clk=%u h=%u-%u/%u v=%u-%u/%u pitch=%lu bpp=%lu\n",
        (unsigned)hdisplay, (unsigned)vdisplay, (unsigned)mode->vrefresh,
        (unsigned)mode->clock,
        (unsigned)hsync_start, (unsigned)hsync_end, (unsigned)htotal,
        (unsigned)vsync_start, (unsigned)vsync_end, (unsigned)vtotal, pitch, bpp));
    IBUG("[IntelHD] set_mode: %ux%u@%u clk=%u pitch=%lu bpp=%lu plane_fmt=0x%08lx\n",
        (unsigned)hdisplay, (unsigned)vdisplay, (unsigned)mode->vrefresh,
        (unsigned)mode->clock, pitch, bpp, (unsigned long)plane_ctl_format);

    if (!carddata->force_mode_set &&
        carddata->mode_width == hdisplay && carddata->mode_height == vdisplay &&
        carddata->mode_bpp == bpp && carddata->gtt_fb_pitch == pitch)
        return TRUE;

    IBUG("[IntelHD] mode set: %lux%lu bpp=%lu out_type=%d is_edp=%d fixed=%d "
        "port=%ld trans=%ld pipe=%ld bios_sink=%lux%lu\n",
        hdisplay, vdisplay, bpp, carddata->output_type, carddata->is_edp,
        carddata->fixed_panel, (LONG)carddata->display_port,
        (LONG)carddata->display_trans, (LONG)carddata->display_pipe,
        (unsigned long)carddata->bios_hdisplay,
        (unsigned long)carddata->bios_vdisplay);

    /* Reset each run; the HDMI branch re-sets it if this is a scaled set. */
    carddata->last_set_reapply = FALSE;

    carddata->mode_width = hdisplay;
    carddata->mode_height = vdisplay;
    carddata->mode_bpp = bpp;
    carddata->gtt_fb_pitch = pitch;
    carddata->scanout_x = 0;
    carddata->scanout_y = 0;
    carddata->scanout_w = hdisplay;
    carddata->scanout_h = vdisplay;
    carddata->pf_x = carddata->pf_y = carddata->pf_w = carddata->pf_h = 0;

    /*
     * HSW eDP cannot change the source width below the native panel width
     * (PIPESRC width is ignored; only the height/stride latch). Linux shows
     * 1024 unscaled; implement that as a 1920x1080 backbuffer with the
     * desktop letterboxed at the top-left. Keep the hardware scanout at the
     * panel native size and make Show/UpdateRect write at gtt_fb_pitch.
     */
    if (carddata->is_edp && carddata->Generation < 90 &&
        carddata->panel_width >= 64 && carddata->panel_height >= 64 &&
        hdisplay <= carddata->panel_width && vdisplay <= carddata->panel_height &&
        (hdisplay != carddata->panel_width || vdisplay != carddata->panel_height))
    {
        ULONG sw = carddata->mode_width, sh = carddata->mode_height;
        ULONG pw = carddata->panel_width, ph = carddata->panel_height;

        if (intelhd_edp_experiment(carddata))
        {
            /*
             * HSW panel-fitter experiment (allowlisted machines only).
             * Keep the real source (PIPESRC/plane/stride = requested mode)
             * and let the display engine's PF scale it. No CPU scaling.
             */
            ULONG dw, dh, dx, dy;
#if INTELHD_EDP_STRETCH
            dw = pw; dh = ph; dx = 0; dy = 0;
#elif INTELHD_EDP_ASPECT
            if (sw * ph <= sh * pw) { dh = ph; dw = (sw * ph) / sh; }
            else                    { dw = pw; dh = (sh * pw) / sw; }
            dx = (pw - dw) / 2;
            dy = (ph - dh) / 2;
#else
            dw = sw; dh = sh; dx = (pw - dw) / 2; dy = (ph - dh) / 2;
#endif
            carddata->pf_x = dx;
            carddata->pf_y = dy;
            carddata->pf_w = dw;
            carddata->pf_h = dh;
            carddata->scanout_x = 0;
            carddata->scanout_y = 0;
            carddata->scanout_w = sw;
            carddata->scanout_h = sh;
            bug("[IntelHD] eDP PF experiment: source %lux%lu -> target "
                "%lux%lu at %lu,%lu\n", sw, sh, dw, dh, dx, dy);
        }
        else
        {
            /* Stable default for other HSW eDP: 1:1 centered. */
            ULONG native_pitch = pw * 4;
            carddata->scanout_x = (pw - sw) / 2;
            carddata->scanout_y = (ph - sh) / 2;
            carddata->scanout_w = sw;
            carddata->scanout_h = sh;
            hdisplay = pw;
            vdisplay = ph;
            plane_stride = native_pitch;
            carddata->gtt_fb_pitch = native_pitch;
            if (carddata->gtt_fb)
            {
                ULONG off;
                ULONG size = native_pitch * vdisplay;
                memset(carddata->gtt_fb, 0, size);
                for (off = 0; off < size; off += 64)
                    arosdrm_clflush((APTR)((IPTR)carddata->gtt_fb + off));
                __asm__ __volatile__("mfence" ::: "memory");
            }
            bug("[IntelHD] eDP letterbox: desktop %lux%lu -> native %lux%lu "
                "pitch=%lu\n", sw, sh, pw, ph, (unsigned long)native_pitch);
        }
    }

    /*
     * LEGACY (pre-DDI: Sandy Bridge / Ivy Bridge): no DDI, no DP/HDMI
     * transcoder-func, no shared DPLL. External outputs route through FDI to
     * the PCH (HDMI/DVI/VGA); laptops drive the panel through the CPU DP port A
     * (eDP) using one of the regular CPU pipes. All of that (FDI link, PCH
     * transcoder/port, panel timing) was established by the BIOS and this
     * driver does not reprogram it.
     *
     * Therefore NEVER rewrite the pipe/transcoder timing here when the BIOS
     * left a valid one: changing it would desynchronise the PCH side and blank
     * the display. Instead keep the BIOS output timing and use the CPU panel
     * fitter (PF_*) to scale the requested desktop mode up/down to it. This is
     * the same model as the Haswell/Broadwell eDP path. The plane itself uses
     * the pre-SKL DSPCNTR encoding + stride-in-bytes (computed above).
     */
    if (carddata->output_type == INTEL_OUTPUT_LEGACY)
    {
        ULONG htot, hsyn, vtot, vsyn;
        ULONG out_w, out_h, pconf, cur_src, cur_w, cur_h;
        BOOL have_bios_timing, scale;

        pipe = (carddata->display_pipe != 0xFFFFFFFF) ? carddata->display_pipe : 0;
        /*
         * SNB/IVB have no TRANSCODER_EDP/PIPE_EDP block (0x6f000/0x7f000).
         * Both the CPU DP-A eDP panel and the FDI/PCH external path use the
         * regular CPU pipe timing/config registers. The pipe comes from the
         * probe (DP_A pipe-select for eDP, active plane for FDI/PCH).
         */
        tb = TRANS_TIMING(pipe);
        pc = PIPE_CBASE(pipe);
        pl = PLANE_CBASE(pipe);           /* 0x70180 + pipe*0x1000 (DSPCNTR etc.) */

        /* Decode the BIOS-programmed output timing. HTOTAL/VTOTAL: display in
         * [15:0], total in [31:16] (Linux intel_get_pipe_timings). */
        htot = INTEL_READ(carddata, tb + 0x00);
        hsyn = INTEL_READ(carddata, tb + 0x08);
        vtot = INTEL_READ(carddata, tb + 0x0c);
        vsyn = INTEL_READ(carddata, tb + 0x14);
        out_w = (htot & 0xffff) + 1;
        out_h = (vtot & 0xffff) + 1;

        have_bios_timing = (out_w >= 64 && out_w <= 8192 &&
                            out_h >= 64 && out_h <= 8192);
        if (!have_bios_timing)
        {
            /* Nothing valid to preserve: program the requested mode directly
             * (this is the old behaviour, only used when the BIOS left the
             * timing block empty/1x1). */
            out_w = hdisplay;
            out_h = vdisplay;
        }
        scale = (out_w != hdisplay || out_h != vdisplay);

        /* What the pipe is scanning out right now (PIPESRC: [31:16]=w-1,
         * [15:0]=h-1). On IVB the BIOS often boots a 1024x768 source scaled
         * by the panel fitter to a 1920x1080 output timing. */
        cur_src = INTEL_READ(carddata, PIPESRC_REG(pipe));
        cur_w = ((cur_src >> 16) & 0xffff) + 1;
        cur_h = (cur_src & 0xffff) + 1;

        bug("[IntelHD] legacy mode set: %lux%lu (source was %lux%lu) -> output "
            "%lux%lu pipe=%lu pitch=%lu bpp=%lu pfit=%d (%s)\n",
            hdisplay, vdisplay, cur_w, cur_h, out_w, out_h, pipe, pitch, bpp,
            (int)scale, carddata->is_edp ? "eDP" : "FDI/PCH");

        /*
         * Already scanning out exactly this source size: only the plane
         * surface/stride can be stale. Do NOT stop the pipe and do NOT touch
         * PIPESRC or the panel fitter. This is the cold-boot path (the
         * preferred mode is the BIOS pipe source), and keeping the already
         * valid pipe/FDI/PCH programming is what preserves the signal.
         */
        if (have_bios_timing && cur_w == hdisplay && cur_h == vdisplay)
        {
            INTEL_WRITE(carddata, pl + 0x04, 0);      /* PRI_LINOFF */
            INTEL_WRITE(carddata, pl + 0x08, plane_stride);
            /* SNB/IVB have no PRI_POS/PRI_SIZE registers (those offsets are
             * reserved); the primary plane always covers the pipe source. */
            INTEL_WRITE(carddata, pl + 0x1c, carddata->gtt_fb_offset); /* PRI_SURF */
            INTEL_WRITE(carddata, pl + 0x24, 0);      /* PRI_TILEOFF */
            INTEL_WRITE(carddata, pl, 0x80000000UL | plane_ctl_format);
            bug("[IntelHD] legacy set (same source %lux%lu): PIPESRC=0x%08lx "
                "DSPCNTR=0x%08lx STRIDE=0x%08lx PF_CTL=0x%08lx PF_WIN_SZ=0x%08lx\n",
                hdisplay, vdisplay, INTEL_READ(carddata, PIPESRC_REG(pipe)),
                INTEL_READ(carddata, pl), INTEL_READ(carddata, pl + 0x08),
                INTEL_READ(carddata, PF_CTL_REG(pipe)),
                INTEL_READ(carddata, PF_WIN_SZ_REG(pipe)));
            return TRUE;
        }

        /*
         * Different source size. Keep the pipe RUNNING (stopping it drops the
         * BIOS-trained FDI link and leaves the PCH output without signal) and
         * reprogram source/fitter/plane live. PIPESRC and the panel fitter are
         * double-buffered and latch at the next vblank.
         */
        pconf = INTEL_READ(carddata, pc + 0x08);
        INTEL_WRITE(carddata, pl, 0);                    /* plane off */
        intelhd_delay(carddata, 1000);

        if (!have_bios_timing)
        {
            /* No valid BIOS timing to preserve: the pipe must be restarted to
             * latch a brand-new timing block. */
            INTEL_WRITE(carddata, pc + 0x08, pconf & ~0x80000000UL);
            intelhd_delay(carddata, 50000);
            INTEL_WRITE(carddata, tb + 0x00, (hdisplay - 1) | ((htotal - 1) << 16));
            INTEL_WRITE(carddata, tb + 0x04, (hdisplay - 1) | ((htotal - 1) << 16));
            INTEL_WRITE(carddata, tb + 0x08, (hsync_start - 1) | ((hsync_end - 1) << 16));
            INTEL_WRITE(carddata, tb + 0x0c, (vdisplay - 1) | ((vtotal - 1) << 16));
            INTEL_WRITE(carddata, tb + 0x10, (vdisplay - 1) | ((vtotal - 1) << 16));
            INTEL_WRITE(carddata, tb + 0x14, (vsync_start - 1) | ((vsync_end - 1) << 16));
        }
        /* else: preserve the BIOS timing registers untouched. */

        /* Scaler SOURCE = requested desktop mode. */
        INTEL_WRITE(carddata, PIPESRC_REG(pipe), ((hdisplay - 1) << 16) | (vdisplay - 1));

        /* Panel fitter DESTINATION = BIOS output (FDI/PCH timing or panel).
         * Keep the fitter armed even at 1:1: the BIOS is usually running it
         * to scale the desktop to the sink timing, and leaving the block
         * untouched avoids another live state change. IVB/HSW additionally
         * select the pipe in PF_CTL. */
        {
            ULONG pf_ctl = PF_ENABLE | PF_FILTER_MED_3x3;

            if (carddata->Generation == 60 || carddata->Generation == 70)
                pf_ctl |= PF_PIPE_SEL_IVB(pipe);

            INTEL_WRITE(carddata, PF_WIN_POS_REG(pipe), 0);
            INTEL_WRITE(carddata, PF_WIN_SZ_REG(pipe), (out_w << 16) | out_h);
            INTEL_WRITE(carddata, PF_CTL_REG(pipe), pf_ctl);
        }

        /* Plane geometry: PRI_LINOFF/PRI_STRIDE(bytes)/PRI_SURF/PRI_TILEOFF.
         * SNB/IVB have no PRI_POS/PRI_SIZE registers (0x7018c/0x70190 are
         * reserved; the primary plane always covers the pipe source, see IVB
         * PRM Vol3 Pt3 "Pipe source size can be changed on the fly when panel
         * fitting is enabled"). */
        INTEL_WRITE(carddata, pl + 0x04, 0);
        INTEL_WRITE(carddata, pl + 0x08, plane_stride);
        INTEL_WRITE(carddata, pl + 0x1c, carddata->gtt_fb_offset); /* PRI_SURF */
        INTEL_WRITE(carddata, pl + 0x24, 0);      /* PRI_TILEOFF */

        if (!have_bios_timing)
        {
            INTEL_WRITE(carddata, pc + 0x08, pconf | 0x80000000UL);
            intelhd_delay(carddata, 50000);
        }
        INTEL_WRITE(carddata, pl, 0x80000000UL | plane_ctl_format);  /* DSPCNTR on */

        bug("[IntelHD] legacy set (new source %lux%lu): HTOTAL=0x%08lx "
            "PIPESRC=0x%08lx PIPECONF=0x%08lx DSPCNTR=0x%08lx PF_CTL=0x%08lx "
            "PF_WIN_SZ=0x%08lx\n",
            hdisplay, vdisplay, INTEL_READ(carddata, tb + 0x00),
            INTEL_READ(carddata, PIPESRC_REG(pipe)),
            INTEL_READ(carddata, pc + 0x08),
            INTEL_READ(carddata, pl),
            INTEL_READ(carddata, PF_CTL_REG(pipe)),
            INTEL_READ(carddata, PF_WIN_SZ_REG(pipe)));
        return TRUE;
    }

    /*
     * Fixed internal DP panel (no EDID/DPCD; the BIOS already trained the
     * DDI link). Keep the DDI buffer, DP transport, clock select and the
     * transcoder timing exactly as the BIOS left them; only reprogram the
     * pipe source, the panel fitter and the plane. Re-training such a link
     * fails (the bridge/sink does not answer DPCD) and leaves a black screen.
     */
    if (carddata->fixed_panel)
    {
        ULONG ft = (carddata->display_trans != 0xFFFFFFFF) ?
                   carddata->display_trans : 0;
        ULONG fp = (carddata->display_pipe != 0xFFFFFFFF) ?
                   carddata->display_pipe : 0;
        ULONG fpc = PIPE_CBASE(fp);
        ULONG fpl = PLANE_CBASE(fp);
        ULONG out_w = carddata->bios_hdisplay;
        ULONG out_h = carddata->bios_vdisplay;
        ULONG pconf;
        /*
         * fix11 restarts the pipe unconditionally on the fixed-panel path
         * (plane off, PIPECONF off, reprogram PIPESRC/plane, PIPECONF on).
         * This is required to latch the new DSPCNTR format/stride/size.
         * For the internal DP panel, restarting the pipe on every
         * resolution change eventually loses the BIOS-trained DP link
         * (1920 -> 1024 works, back to 1920 white). Do the initial restart
         * only, then update PIPESRC/fitter/plane live.
         */
        BOOL scaled = (hdisplay != out_w || vdisplay != out_h);
        BOOL restart_pipe = TRUE;
        /*
         * DP fixed panel: restart the pipe on the first set and on every
         * scaled mode (1024 needs the restart to latch PIPESRC/PF), but do
         * NOT restart when returning to the native 1920 mode. Three
         * restarts in a row (initial, 1024, back to 1920) lost the DP link
         * and left a white screen; the native return can update live.
         */
        if (carddata->output_type == INTEL_OUTPUT_DP ||
            carddata->output_type == INTEL_OUTPUT_EDP)
            restart_pipe = (!carddata->fixed_panel_mode_done || scaled);
        int t;

        if (out_w < 8 || out_h < 8)
        {
            out_w = hdisplay;
            out_h = vdisplay;
        }

        bug("[IntelHD] fixed panel (type %d): mode %lux%lu, sink %lux%lu, "
            "trans=%lu pipe=%lu (BIOS link kept)\n",
            carddata->output_type,
            hdisplay, vdisplay, out_w, out_h, ft, fp);

        /*
         * Plane off. For a DP fixed panel, stop the pipe so the scaler/PIPESRC
         * relatches. For HDMI/DVI, keep the pipe running: PIPESRC and the
         * panel fitter are double-buffered, and stopping the pipe disturbed the
         * BIOS-established DVI stream on the ASUS (intermittent white screen).
         */
        /*
         * Always blank the plane so a DSPCNTR format/stride change latches;
         * only DP/eDP also stop the pipe itself. Keeping the pipe running
         * preserves the BIOS DVI stream.
         */
        if (restart_pipe)
        {
            INTEL_WRITE(carddata, fpl, 0);
            pconf = INTEL_READ(carddata, fpc + 0x08);
            INTEL_WRITE(carddata, fpc + 0x08, pconf & ~0x80000000UL);
            for (t = 0; t < 100; t++)
            {
                if (!(INTEL_READ(carddata, fpc + 0x08) & (1UL << 30)))
                    break;
                intelhd_delay(carddata, 1000);
            }
        }

        /* Scaler source = requested desktop mode. */
        INTEL_WRITE(carddata, PIPESRC_REG(fp),
                    ((hdisplay - 1) << 16) | (vdisplay - 1));

        /* Panel fitter destination = the BIOS sink/transcoder timing.
         * fix11: enable it only when scaling; at 1:1 leave PF_CTL/WIN_SZ 0. */
        if (hdisplay != out_w || vdisplay != out_h)
        {
            ULONG pf_ctl = PF_ENABLE | PF_FILTER_MED_3x3;

            if (carddata->Generation == 60 || carddata->Generation == 70)
                pf_ctl |= PF_PIPE_SEL_IVB(fp);

            INTEL_WRITE(carddata, PF_WIN_SZ_REG(fp), (out_w << 16) | out_h);
            INTEL_WRITE(carddata, PF_WIN_POS_REG(fp), 0);
            INTEL_WRITE(carddata, PF_CTL_REG(fp), pf_ctl);
        }
        else
        {
            INTEL_WRITE(carddata, PF_WIN_SZ_REG(fp), 0);
            INTEL_WRITE(carddata, PF_WIN_POS_REG(fp), 0);
            INTEL_WRITE(carddata, PF_CTL_REG(fp), 0);
        }

        /* Plane geometry (DSPCNTR is on; stride is pitch in bytes). */
        INTEL_WRITE(carddata, fpl + 0x08, plane_stride);
        INTEL_WRITE(carddata, fpl + 0x0c, 0);
        INTEL_WRITE(carddata, fpl + 0x10,
                    (hdisplay - 1) | ((vdisplay - 1) << 16));
        /* Gen 50/60 use the second WB window (16 MB); Haswell stays at 0. */
        INTEL_WRITE(carddata, fpl + 0x1c, carddata->gtt_fb_offset);
        INTEL_WRITE(carddata, fpl + 0x24, 0);

        /* Pipe on (DP fixed panel only), then plane on. Do NOT touch
         * TRANS_DDI_FUNC_CTL/DDI/clock. */
        if (restart_pipe)
        {
            INTEL_WRITE(carddata, fpc + 0x08, pconf | 0x80000000UL);
            intelhd_delay(carddata, 50000);
        }
        INTEL_WRITE(carddata, fpl, 0x80000000UL | plane_ctl_format);
        carddata->fixed_panel_mode_done = TRUE;

        IBUG("[IntelHD] fixed panel readback: HTOTAL=0x%08lx PIPESRC=0x%08lx "
            "PIPECONF=0x%08lx DSPCNTR=0x%08lx STRIDE=0x%08lx SURF=0x%08lx "
            "PF_CTL=0x%08lx TRANS_DDI=0x%08lx\n",
            INTEL_READ(carddata, TRANS_TIMING(ft) + 0x00),
            INTEL_READ(carddata, PIPESRC_REG(fp)),
            INTEL_READ(carddata, fpc + 0x08),
            INTEL_READ(carddata, fpl),
            INTEL_READ(carddata, fpl + 0x08),
            INTEL_READ(carddata, fpl + 0x1c),
            INTEL_READ(carddata, PF_CTL_REG(fp)),
            INTEL_READ(carddata, TRANS_DDI_FUNC(ft)));
        return TRUE;
    }

    if (carddata->is_edp)
    {
        /*
         * eDP fixed panel (laptop). The panel fitter (SKL pipe scaler) drives
         * the fixed-timing panel: the scaler SOURCE is PIPESRC (= the selected
         * user mode) and the DESTINATION is PS_WIN_SZ (= panel native), exactly
         * as the BIOS leaves it at boot.
         *
         * KEY: the scaler re-latches its source size only when the pipe is
         * disabled while the SCALER + PIPESRC are reprogrammed, then the pipe
         * is re-enabled last (Linux haswell_crtc_enable order: pipe OFF ->
         * set_pipe_src_size + skylake_pfit_enable -> intelhd_enable_pipe ->
         * intelhd_enable_plane). Writes made while the pipe is RUNNING are
         * silently ignored by the hardware, which is why the previous code
         * "changed PIPESRC but nothing rescales" and why smaller
         * planes-than-source modes rendered as garbage.
         *
         * The EDP transcoder timing is left EXACTLY as the BIOS left it (this
         * panel's BIOS never programs HTOTAL_EDP/VTOTAL_EDP, the fitter drives
         * the fixed timing) and the scaler is KEPT ARMED in every mode - the
         * native mode is a 1:1 fitter passthrough. Disarming the fitter needs a
         * standalone transcoder timing this panel does not have.
         */
        ULONG pw = carddata->panel_width;
        ULONG ph = carddata->panel_height;
        ULONG hscale, vscale, i, max_dsl, f0, f1;

        intelhd_dump_scaler_state(carddata, "edp-entry");
        IBUG("[IntelHD] edp PIPE_EDP regs: CTL=0x%08lx STRIDE=0x%08lx "
             "POS=0x%08lx SIZE=0x%08lx SURF=0x%08lx OFF=0x%08lx "
             "PIPESRC_EDP=0x%08lx PIPEMISC_EDP=0x%08lx\n",
             INTEL_READ(carddata, 0x7f180),
             INTEL_READ(carddata, 0x7f188),
             INTEL_READ(carddata, 0x7f18c),
             INTEL_READ(carddata, 0x7f190),
             INTEL_READ(carddata, 0x7f19c),
             INTEL_READ(carddata, 0x7f1a4),
             INTEL_READ(carddata, 0x7f01c),
             INTEL_READ(carddata, 0x7f030));

        if (pw < 8 || ph < 8)
        {
            pw = 1366;
            ph = 768;
        }

        hscale = (hdisplay << 16) / pw;
        vscale = (vdisplay << 16) / ph;

        IBUG("[IntelHD] edp scaler: %lux%lu -> %lux%lu hscale=0x%lx vscale=0x%lx\n",
            hdisplay, vdisplay, pw, ph, hscale, vscale);

        /* Disable: plane -> pipe -> scaler/fitter (haswell_crtc_disable order) */
        INTEL_WRITE(carddata, PLANE_CTL_A, 0);
        INTEL_WRITE(carddata, PIPECONF_EDP, 0x00000000);      /* pipe off */
        intelhd_delay(carddata, 20000);
        if (carddata->Generation >= 90)
        {
            INTEL_WRITE(carddata, PS_CTRL_A, 0);              /* SKL scaler off */
            INTEL_WRITE(carddata, PS_WIN_SZ_A, 0);
            INTEL_WRITE(carddata, PS_WIN_POS_A, 0);
        }
        else
        {
            INTEL_WRITE(carddata, PF_CTL_A, 0);               /* HSW/BDW fitter off */
            INTEL_WRITE(carddata, PF_WIN_SZ_A, 0);
            INTEL_WRITE(carddata, PF_WIN_POS_A, 0);
        }

        /* Scaler SOURCE = user mode. PIPE_SRCSZ is double-buffered at the
         * start of vertical blank; only pipe A/B/C have this register (HSW
         * PRM), and the eDP transcoder is fed from pipe A. Do NOT write
         * DSP_SIZE (0x70190): the HSW primary plane has no PRI_SIZE and
         * Linux i9xx_plane_update() does not program it. */
        INTEL_WRITE(carddata, PIPESRC_A, ((hdisplay - 1) << 16) | (vdisplay - 1));
        INTEL_WRITE(carddata, PIPEMISC_A, PIPEMISC_DITHER_6_BPC | PIPEMISC_DITHER_ENABLE);

        /* Plane geometry: stride/position/offset only. */
        INTEL_WRITE(carddata, PLANE_STRIDE_A, plane_stride);
        INTEL_WRITE(carddata, PLANE_POS_A, 0);
        INTEL_WRITE(carddata, PLANE_OFFSET_A, 0);

        /*
         * TRANS_DDI_FUNC_CTL_EDP - eDP DDI function. Keep the BIOS-trained
         * link and only switch the EDP_INPUT field according to the fitter.
         */
        /*
         * Linux leaves the HSW eDP panel fitter disabled for 1024x768 and
         * shows it unscaled (not stretched). Do the same: always select
         * EDP_INPUT_A_ON and never use PF scaling on HSW/BDW eDP. The panel
         * keeps its BIOS 1920x1080 timing; the smaller source is displayed
         * 1:1 with the unused area black.
         */
        if (carddata->Generation < 90)
        {
            ULONG edp_func = INTEL_READ(carddata, TRANS_DDI_FUNC_CTL_EDP);
            edp_func |= TRANS_DDI_FUNC_ENABLE;
            edp_func &= ~TRANS_DDI_EDP_INPUT_MASK;
            /*
             * The HSW panel fitter on pipe A requires EDP_INPUT_A_ONOFF.
             * A_ON is only for a 1:1 pipe->panel path. Do not change this
             * while the transcoder is live; the eDP path disables the pipe
             * first and re-enables it after the PF is programmed.
             */
            if (carddata->pf_w && carddata->pf_h)
                edp_func |= TRANS_DDI_EDP_INPUT_A_ONOFF;
            else
                edp_func |= TRANS_DDI_EDP_INPUT_A_ON;
            INTEL_WRITE(carddata, TRANS_DDI_FUNC_CTL_EDP, edp_func);
            IBUG("[IntelHD] edp ddi_func %s: 0x%08lx\n",
                (carddata->pf_w && carddata->pf_h) ? "A_ONOFF" : "A_ON",
                INTEL_READ(carddata, TRANS_DDI_FUNC_CTL_EDP));
        }

        /* Panel fitter destination = panel native. HSW/BDW use PF_*; only
         * enable it when scaling (Linux leaves it off at native 1:1). */
        if (carddata->Generation >= 90)
        {
            INTEL_WRITE(carddata, PS_WIN_SZ_A, (pw << 16) | ph);
            INTEL_WRITE(carddata, PS_WIN_POS_A, 0);
            INTEL_WRITE(carddata, PS_HPHASE_A, 0);
            INTEL_WRITE(carddata, PS_VPHASE_A, 0);
            INTEL_WRITE(carddata, PS_PWR_GATE_A, PS_PWR_GATE_DIS_OVERRIDE);
            INTEL_WRITE(carddata, PS_CTRL_A, 0x90800000);
        }
        else
        {
            if (carddata->pf_w && carddata->pf_h)
            {
                ULONG pf_ctl = PF_ENABLE | PF_FILTER_MED_3x3;
                /* Make sure the display power well request is asserted. */
                INTEL_WRITE(carddata, 0x45404, 0xc0000000);
                if (carddata->Generation == 70)
                    pf_ctl |= PF_PIPE_SEL_IVB(0);
                INTEL_WRITE(carddata, PF_WIN_SZ_A,
                            (carddata->pf_w << 16) | carddata->pf_h);
                INTEL_WRITE(carddata, PF_WIN_POS_A,
                            (carddata->pf_y << 16) | carddata->pf_x);
                INTEL_WRITE(carddata, PF_CTL_A, pf_ctl);
                IBUG("[IntelHD] edp HSW PF: src=%lux%lu dst=%lux%lu at %lu,%lu "
                     "PF_CTL=0x%08lx PF_WIN_SZ=0x%08lx\n",
                     carddata->mode_width, carddata->mode_height,
                     carddata->pf_w, carddata->pf_h,
                     carddata->pf_x, carddata->pf_y,
                     INTEL_READ(carddata, PF_CTL_A),
                     INTEL_READ(carddata, PF_WIN_SZ_A));
            }
            else
            {
                /* No hardware scaling: 1:1 centered, PF off. */
                INTEL_WRITE(carddata, PF_CTL_A, 0);
                INTEL_WRITE(carddata, PF_WIN_SZ_A, 0);
                INTEL_WRITE(carddata, PF_WIN_POS_A, 0);
            }
        }

        IBUG("[IntelHD] edp readback: PIPESRC=0x%08lx PS_CTRL=0x%08lx PS_WIN_SZ=0x%08lx PIPEMISC=0x%08lx\n",
            INTEL_READ(carddata, PIPESRC_A),
            INTEL_READ(carddata, PS_CTRL_A),
            INTEL_READ(carddata, PS_WIN_SZ_A),
            INTEL_READ(carddata, PIPEMISC_A));
        IBUG("[IntelHD] edp readback2: HPHASE=0x%08lx VPHASE=0x%08lx WIN_POS=0x%08lx PWR_GATE=0x%08lx PLANE_CTL=0x%08lx PLANE_SIZE=0x%08lx STRIDE=0x%08lx\n",
            INTEL_READ(carddata, PS_HPHASE_A),
            INTEL_READ(carddata, PS_VPHASE_A),
            INTEL_READ(carddata, PS_WIN_POS_A),
            INTEL_READ(carddata, PS_PWR_GATE_A),
            INTEL_READ(carddata, PLANE_CTL_A),
            INTEL_READ(carddata, PLANE_SIZE_A),
            INTEL_READ(carddata, PLANE_STRIDE_A));

        /* Re-enable the pipe (latches PIPESRC + scaler), verify the pipe is
         * generating frames, then enable the plane in Linux order:
         * stride/offset -> DSPCNTR -> DSPSURF. */
        INTEL_WRITE(carddata, PIPECONF_EDP, 0xc0000000);      /* pipe on */
        /*
         * The HSW panel fitter is connected to pipe A (PF_CTRL pipe select
         * 00). The BIOS leaves PIPEACONF_A=0xc0000010 on; the eDP path only
         * enabled PIPECONF_EDP, so pipe A stayed off and the PF had no
         * source. Keep pipe A enabled for the eDP/PF path.
         */
        INTEL_WRITE(carddata, PIPEACONF_A, 0xc0000010);
        intelhd_delay(carddata, 20000);

        max_dsl = 0;
        f0 = INTEL_READ(carddata, PIPEFRAME_A);
        for (i = 0; i < 60000; i++)
        {
            ULONG d = INTEL_READ(carddata, PIPEDSL_A) & 0x1fff;
            if (d > max_dsl)
                max_dsl = d;
            intelhd_delay(carddata, 1);
        }
        f1 = INTEL_READ(carddata, PIPEFRAME_A);
        IBUG("[IntelHD] edp pipe: dsl max 0x%08lx (vtotal ~= %lu), frames: %lu->%lu\n",
            max_dsl, max_dsl + 1, f0, f1);

        INTEL_WRITE(carddata, PLANE_STRIDE_A, plane_stride);
        INTEL_WRITE(carddata, PLANE_POS_A, 0);
        INTEL_WRITE(carddata, PLANE_OFFSET_A, 0);
        /*
         * Gen9+ (Skylake/Kaby Lake) DO have a PLANE_SIZE register and
         * require it; the BIOS left it at 1024x768 on the KBL eDP, so the
         * 1366x768 desktop only covered part of the screen. HSW has no
         * primary-plane size register (PIPE_SRCSZ is the source size).
         */
        if (carddata->Generation >= 90)
            INTEL_WRITE(carddata, PLANE_SIZE_A,
                        (hdisplay - 1) | ((vdisplay - 1) << 16));
        INTEL_WRITE(carddata, PLANE_CTL_A, 0x80000000UL | plane_ctl_format);
        INTEL_WRITE(carddata, PLANE_SURF_A, carddata->gtt_fb_front_offset);
        IBUG("[IntelHD] edp post-plane: PLANE_CTL=0x%08lx SIZE=0x%08lx "
             "STRIDE=0x%08lx SURF=0x%08lx\n",
             INTEL_READ(carddata, PLANE_CTL_A),
             INTEL_READ(carddata, PLANE_SIZE_A),
             INTEL_READ(carddata, PLANE_STRIDE_A),
             INTEL_READ(carddata, PLANE_SURF_A));

        /* Probe the panel's actual framebuffer/content into the GTT is the plane's job;
         * here we want the eDP LINK state that could drop (blank) on a mode
         * change: transcoder function, M/N, and the pipe conf. */
        IBUG("[IntelHD] edp link: TRANS_DDI_FUNC_EDP=0x%08lx DATA_M1=0x%08lx LINK_M1=0x%08lx PIPECONF_EDP=0x%08lx\n",
            INTEL_READ(carddata, 0x6f400),
            INTEL_READ(carddata, 0x6f030),   /* eDP transcoder DATA_M1 */
            INTEL_READ(carddata, 0x6f040),   /* eDP transcoder LINK_M1 */
            INTEL_READ(carddata, PIPECONF_EDP));

        /*
         * Pre-Gen9 (Haswell/Broadwell) eDP: the display engine is driven by
         * the BIOS-established DDI/PHY/PLL. Dump the remaining Haswell-only
         * state (power wells, DDI buffer, eDP transcoder timing) so a failing
         * mode switch on HSW can be diffed against the working BIOS boot.
         */
        if (carddata->Generation < 90)
        {
            IBUG("[IntelHD] edp hsw: PWR_WELL1=0x%08lx PWR_WELL2=0x%08lx DDI_BUF_A=0x%08lx DP_TP_A=0x%08lx\n",
                INTEL_READ(carddata, 0x45400),
                INTEL_READ(carddata, 0x45404),
                INTEL_READ(carddata, 0x64000),
                INTEL_READ(carddata, 0x64040));
            IBUG("[IntelHD] edp hsw: HTOTAL_EDP=0x%08lx VTOTAL_EDP=0x%08lx HBLANK_EDP=0x%08lx VBLANK_EDP=0x%08lx\n",
                INTEL_READ(carddata, HTOTAL_EDP),
                INTEL_READ(carddata, VTOTAL_EDP),
                INTEL_READ(carddata, HBLANK_EDP),
                INTEL_READ(carddata, VBLANK_EDP));
        }
        intelhd_dump_scaler_state(carddata, "edp-exit");
        IBUG("[IntelHD] edp PIPE_EDP regs: CTL=0x%08lx STRIDE=0x%08lx "
             "POS=0x%08lx SIZE=0x%08lx SURF=0x%08lx OFF=0x%08lx "
             "PIPESRC_EDP=0x%08lx PIPEMISC_EDP=0x%08lx\n",
             INTEL_READ(carddata, 0x7f180),
             INTEL_READ(carddata, 0x7f188),
             INTEL_READ(carddata, 0x7f18c),
             INTEL_READ(carddata, 0x7f190),
             INTEL_READ(carddata, 0x7f19c),
             INTEL_READ(carddata, 0x7f1a4),
             INTEL_READ(carddata, 0x7f01c),
             INTEL_READ(carddata, 0x7f030));

        /* Laptop HDMI clone: also drive an HDMI monitor on DDI B mirroring
         * this mode (full bring-up; the BIOS leaves that DDI unpowered). */
        if (carddata->hdmi_clone_enable)
            intelhd_hdmi_clone_update(carddata,
                                    hdisplay, vdisplay, htotal,
                                    hsync_start, hsync_end,
                                    vtotal, vsync_start, vsync_end,
                                    pitch, bpp, mode->clock, mode->flags);

        return TRUE;
    }

    /* HDMI / DVI over DDI.
     *
     * Unlike DP there is no M/N and no AUX link training. The HDMI TMDS clock
     * comes from a shared DPLL, so - unlike the DP link clock, which is fixed
     * by the link rate - it MUST be reprogrammed whenever the pixel clock
     * changes. Without this, a mode whose clock differs from the BIOS HDMI
     * mode runs the DDI at the old clock and the monitor reports "out of
     * range" (the classic DP->HDMI-cable failure).
     *
     * So: reprogram the shared DPLL (DPLL1/WRPLL) for the mode pixel clock,
     * select it on this DDI port, feed it to the transcoder (TRANS_CLK_SEL),
     * then toggle the plane/pipe and re-issue the transcoder function in HDMI
     * mode. The DDI buffer keeps running (no re-trainable PHY link on HDMI).
     */
    if (carddata->output_type == INTEL_OUTPUT_HDMI ||
        carddata->output_type == INTEL_OUTPUT_DVI)
    {
        ULONG ddi_func, ps;
        ULONG is_hdmi = (carddata->output_type == INTEL_OUTPUT_HDMI);
        UQUAD want_clock;
        ULONG out_h, out_v, out_clock;
        BOOL scaled = FALSE;

        dport = ACTIVE_DDI_PORT(carddata);
        trans = (carddata->display_trans != 0xFFFFFFFF) ? carddata->display_trans : 0;
        pipe  = (carddata->display_pipe  != 0xFFFFFFFF) ? carddata->display_pipe  : 0;
        tb = TRANS_TIMING(trans);
        pc = PIPE_CBASE(pipe);
        pl = PLANE_CBASE(pipe);
        ps = PS_CTRL_REG(pipe);

        /*
         * Fixed-panel-like outputs with no EDID (e.g. a passive DP->HDMI
         * adapter): the BIOS established the sink timing and scaled the source
         * to it. Keep that output timing fixed and scale the requested mode up
         * to it with the pipe scaler, so any mode works and the sink keeps the
         * single timing it accepts. For a normal EDID output (or when the
         * requested mode equals the BIOS timing) we drive the mode 1:1.
         */
        out_h = hdisplay;
        out_v = vdisplay;
        out_clock = mode->clock;
        if (!carddata->is_edp &&
            carddata->bios_hdisplay >= 640 && carddata->bios_vdisplay >= 480 &&
            (carddata->bios_hdisplay != hdisplay || carddata->bios_vdisplay != vdisplay))
        {
            out_h = carddata->bios_hdisplay;
            out_v = carddata->bios_vdisplay;
            out_clock = (out_h == 1920 && out_v == 1080) ? 148500 :
                        (out_h == 1280 && out_v == 720)  ? 74250  : mode->clock;
            scaled = TRUE;
        }

#if INTEL_HDMI_SCALED_REAPPLY
        if (scaled)
            carddata->last_set_reapply = TRUE;
#endif

        bug("[IntelHD] HDMI/DVI mode set: %lux%lu (out %lux%lu%s) port=%lu trans=%lu pipe=%lu pitch=%lu bpp=%lu\n",
            hdisplay, vdisplay, out_h, out_v, scaled ? " scaled" : "",
            dport, trans, pipe, pitch, bpp);

        /* Shared DPLL for the HDMI TMDS/pixel clock (of the OUTPUT timing). */
        want_clock = (UQUAD)out_clock * 1000;
        if (carddata->dpll_port != dport || carddata->dpll_clock != want_clock)
        {
            if (intelhd_program_ddi_dpll(carddata, dport, want_clock, is_hdmi))
            {
                carddata->dpll_port  = dport;
                carddata->dpll_clock = want_clock;
                bug("[IntelHD] HDMI: DPLL1 programmed for port %lu at %llu Hz\n",
                    dport, want_clock);
            }
            else
                bug("[IntelHD] HDMI: DPLL1 did not lock for %llu Hz - expecting no sync\n",
                    want_clock);
        }

        /* Feed the transcoder clock from the active DDI port's DPLL. */
        INTEL_WRITE(carddata, TRANS_CLK_SEL(trans), TRANS_CLK_SEL_PORT(dport));

        /* Entry state (helps diagnose the cold-boot first mode set). */
        IBUG("[IntelHD] hdmi pre: PIPEACONF=0x%08lx PS_CTRL=0x%08lx PS_WIN_SZ=0x%08lx PIPESRC=0x%08lx HTOTAL=0x%08lx DPLL_CTRL2=0x%08lx\n",
            INTEL_READ(carddata, pc + 0x08),
            INTEL_READ(carddata, ps),
            INTEL_READ(carddata, PS_WIN_SZ_REG(pipe)),
            INTEL_READ(carddata, PIPESRC_REG(pipe)),
            INTEL_READ(carddata, tb + 0x00),
            INTEL_READ(carddata, DPLL_CTRL2));

        /*
         * Disarm the pipe scaler / panel fitter FIRST (while the pipe is still
         * running), then stop the pipe and wait. Disabling the scaler before the
         * pipe-off makes it drop its state cleanly; a BIOS-left scaler that is
         * only cleared after the pipe-off can leave stale geometry latched
         * (the "startup 1920x1080 only fills part of the screen, full only
         * after a resolution round-trip" symptom).
         */
        if (!scaled && INTEL_HDMI_PIPESRC_EARLY)
        {
            /* Match the known-good round-trip entry: scaler source = the mode.
             * ONLY for the 1:1 native case: applying it on scaled transitions
             * perturbs the scaler latch (1024x768 came up garbled in
             * out_pc_disport_37.log when this was unconditional). */
            INTEL_WRITE(carddata, PIPESRC_REG(pipe),
                        ((hdisplay - 1) << 16) | (vdisplay - 1));
            IBUG("[IntelHD] hdmi scaler: early PIPESRC=%lux%lu (native 1:1) before disarm\n",
                hdisplay, vdisplay);
        }

        if (carddata->Generation >= 90)
        {
            INTEL_WRITE(carddata, ps, 0);
            INTEL_WRITE(carddata, PS_WIN_SZ_REG(pipe), 0);
            INTEL_WRITE(carddata, PS_WIN_POS_REG(pipe), 0);
        }
        else
        {
            INTEL_WRITE(carddata, PF_CTL_REG(pipe), 0);
            INTEL_WRITE(carddata, PF_WIN_SZ_REG(pipe), 0);
            INTEL_WRITE(carddata, PF_WIN_POS_REG(pipe), 0);
        }

        /* Disable: plane -> transcoder func -> pipe (DDI buf + clock stay on). */
        INTEL_WRITE(carddata, pl, 0);
        ddi_func = INTEL_READ(carddata, TRANS_DDI_FUNC(trans));
        INTEL_WRITE(carddata, TRANS_DDI_FUNC(trans), ddi_func & ~TRANS_DDI_FUNC_ENABLE);
        INTEL_WRITE(carddata, pc + 0x08, 0x00000000);            /* pipe off */

        /*
         * Wait for the pipe to actually stop (I965_PIPECONF_ACTIVE, bit 30).
         * The scaler/PIPESRC only re-latch cleanly with the pipe fully off.
         */
        {
            int t;
            for (t = 0; t < 100; t++)
            {
                if (!(INTEL_READ(carddata, pc + 0x08) & (1UL << 30)))
                    break;
                intelhd_delay(carddata, 1000);
            }
        }

        /*
         * EXPERIMENTAL: for a SCALED mode change, drop/re-raise the DDI+pipe
         * power well to force a clean scaler slate (the latch is otherwise
         * non-deterministic - §38b). The pipe/plane/DDI are already off here.
         *
         * EXPERIMENT: skip the power-cycle for 1280x720 and 1280x800, which
         * correlated with a hang / 3-screen after the cycle was added. If those
         * two behave WITH the cycle omitted, the cycle is the trigger for them.
         */
        if (scaled &&
            !(hdisplay == 1280 && vdisplay == 720) &&
            !(hdisplay == 1280 && vdisplay == 800))
            intelhd_power_cycle_ddi_well(carddata);

        /*
         * Transcoder timing = the OUTPUT (sink) timing. The plane/PIPESRC =
         * the requested mode (the scaler source). When scaled, the pipe scaler
         * maps source (mode) -> dest (out timing); at 1:1 the scaler is left
         * armed (it sits in the pixel path on this adapter, proven by the
         * 1920x1080 test).
         */
        {
            ULONG oht, ovt, ohs, ohe, ovs, ove;
            if (scaled)
            {
                /* Derive output timing from a standard 1920x1080 or 1280x720. */
                oht = (out_h == 1280 && out_v == 720) ? 1650 : 2200;
                ohs = (out_h == 1280 && out_v == 720) ? 1390 : 2008;
                ohe = (out_h == 1280 && out_v == 720) ? 1430 : 2052;
                ovt = (out_h == 1280 && out_v == 720) ? 750  : 1125;
                ovs = (out_h == 1280 && out_v == 720) ? 725  : 1084;
                ove = (out_h == 1280 && out_v == 720) ? 730  : 1089;
            }
            else
            {
                oht = htotal; ohs = hsync_start; ohe = hsync_end;
                ovt = vtotal; ovs = vsync_start; ove = vsync_end;
            }

            INTEL_WRITE(carddata, tb + 0x00, (out_h - 1) | ((oht - 1) << 16));
            INTEL_WRITE(carddata, tb + 0x04, (out_h - 1) | ((oht - 1) << 16));
            INTEL_WRITE(carddata, tb + 0x08, (ohs - 1) | ((ohe - 1) << 16));
            INTEL_WRITE(carddata, tb + 0x0c, (out_v - 1) | ((ovt - 1) << 16));
            INTEL_WRITE(carddata, tb + 0x10, (out_v - 1) | ((ovt - 1) << 16));
            INTEL_WRITE(carddata, tb + 0x14, (ovs - 1) | ((ove - 1) << 16));
        }
        INTEL_WRITE(carddata, PIPESRC_REG(pipe), ((hdisplay - 1) << 16) | (vdisplay - 1));

        if (carddata->Generation >= 90)
        {
            /*
             * This DP++/HDMI adapter requires the pipe scaler ARMED even at 1:1:
             * the option-1 test (scaler DISABLED at 1:1, like Linux) brought the
             * "sliver" back (out_pc_disport_31.log). So arm it ALWAYS, with
             * dest = out timing. PS_CTRL = BIOS-proven 0x90800000 (EN | HQ |
             * filter, no PS_PLANE_SEL); phase is computed from the scale ratio
             * (1:1 yields the trip bit).
             */
            if (!scaled && INTEL_HDMI_NATIVE_NO_SCALER)
            {
                /* Experiment: 1:1 native driven with NO pipe scaler. */
                INTEL_WRITE(carddata, ps, 0);
                INTEL_WRITE(carddata, PS_WIN_SZ_REG(pipe), 0);
                INTEL_WRITE(carddata, PS_WIN_POS_REG(pipe), 0);
                IBUG("[IntelHD] hdmi scaler: native 1:1 scaler DISABLED (no-scaler experiment)\n");
            }
            else
            {
                ULONG hphase = intelhd_skl_scaler_phase(hdisplay, out_h);
                ULONG vphase = intelhd_skl_scaler_phase(vdisplay, out_v);

                INTEL_WRITE(carddata, ps, 0x90800000UL);
                INTEL_WRITE(carddata, PS_WIN_SZ_REG(pipe), (out_h << 16) | out_v);
                INTEL_WRITE(carddata, PS_WIN_POS_REG(pipe), 0);
                INTEL_WRITE(carddata, PS_HPHASE_REG(pipe),
                            PS_Y_PHASE(0) | PS_UV_RGB_PHASE(hphase));
                INTEL_WRITE(carddata, PS_VPHASE_REG(pipe),
                            PS_Y_PHASE(0) | PS_UV_RGB_PHASE(vphase));
            }
        }
        else if (scaled)
        {
            /*
             * Pre-Gen9 scaled external output (Haswell/Broadwell) uses the
             * per-pipe panel fitter instead of the SKL pipe scaler. Without
             * this the 1024x768 EDID-less boot source is shown 1:1 in the
             * top-left of a 1080p sink instead of being scaled up like the
             * BIOS did (Linux ironlake_pfit_enable).
             */
            ULONG pf_ctl = PF_ENABLE | PF_FILTER_MED_3x3;
            if (carddata->Generation == 70)      /* HSW needs the pipe select */
                pf_ctl |= PF_PIPE_SEL_IVB(pipe);

            INTEL_WRITE(carddata, PF_WIN_SZ_REG(pipe), (out_h << 16) | out_v);
            INTEL_WRITE(carddata, PF_WIN_POS_REG(pipe), 0);
            INTEL_WRITE(carddata, PF_CTL_REG(pipe), pf_ctl);
            IBUG("[IntelHD] hdmi pfit: src=%lux%lu dst=%lux%lu PF_CTL=0x%08lx\n",
                hdisplay, vdisplay, out_h, out_v,
                INTEL_READ(carddata, PF_CTL_REG(pipe)));
        }

        /* Plane geometry (PLANE_SURF is written last, after PLANE_CTL, so the
         * double-buffered plane state is committed as a unit at the next vblank). */
        INTEL_WRITE(carddata, pl + 0x08, plane_stride);   /* PLANE_STRIDE */
        INTEL_WRITE(carddata, pl + 0x0c, 0);               /* PLANE_POS */
        INTEL_WRITE(carddata, pl + 0x10, (hdisplay - 1) | ((vdisplay - 1) << 16)); /* PLANE_SIZE */
        INTEL_WRITE(carddata, pl + 0x24, 0);               /* PLANE_OFFSET */

        /* Transcoder function in HDMI mode:
         * ENABLE | port | (HDMI(0)/DVI(1) << 24) | BPC_8 | sync polarity */
        ddi_func = TRANS_DDI_FUNC_ENABLE;
        if (carddata->is_tgl_plus)
            ddi_func |= ((dport + 1) & 0xF) << 27;
        else
            ddi_func |= (dport & 0x7) << 28;
        ddi_func |= (is_hdmi ? 0x0UL : 0x1UL) << 24;      /* HDMI / DVI mode select */
        ddi_func |= 0x0UL << 20;                          /* TRANS_DDI_BPC_8 */
        if (mode->flags & 1)  ddi_func |= (1UL << 16);    /* PHSYNC */
        if (mode->flags & 4)  ddi_func |= (1UL << 17);    /* PVSYNC */

        IBUG("[IntelHD] hdmi ddi_func=0x%08lx (%s)\n", ddi_func, is_hdmi ? "HDMI" : "DVI");
        INTEL_WRITE(carddata, TRANS_DDI_FUNC(trans), ddi_func);

        if (INTEL_HDMI_DPLL_AFTER_SCALER)
        {
            /*
             * Experiment: re-program the shared DPLL now (after the scaler is
             * programmed, before the DDI re-arm) so the DDI is clocked after the
             * scaler geometry is latched. Re-issue TRANS_CLK_SEL too.
             */
            if (intelhd_program_ddi_dpll(carddata, dport, want_clock, is_hdmi))
                IBUG("[IntelHD] hdmi DPLL re-program after scaler: port %lu at %llu Hz\n",
                    dport, want_clock);
            else
                bug("[IntelHD] hdmi DPLL after-scaler: no lock for %llu Hz\n", want_clock);
            INTEL_WRITE(carddata, TRANS_CLK_SEL(trans), TRANS_CLK_SEL_PORT(dport));
        }

        /*
         * Re-arm the HDMI DDI buffer for the (possibly new) clock. The BIOS
         * programmed the PHY for its own mode; after reprogramming the shared
         * DPLL the buffer must be re-selected/re-enabled or the port transmits
         * a corrupt/idle signal. Linux does this in
         * intelhd_prepare_hdmi_ddi_buffers + intelhd_ddi_pre_enable_hdmi.
         */
        if (is_hdmi)
            intelhd_rearm_hdmi_ddi_buffer(carddata, dport);

        INTEL_WRITE(carddata, pc + 0x08, 0x80000000);      /* pipe on */
        intelhd_delay(carddata, 100000);

        /* An HDMI sink needs the AVI/vendor InfoFrames to display the stream. */
        if (is_hdmi)
            intelhd_hdmi_write_infoframes(carddata, trans, hdisplay, vdisplay);

        INTEL_WRITE(carddata, pl, 0x80000000UL | plane_ctl_format); /* plane on */
        INTEL_WRITE(carddata, pl + 0x1c, 0);              /* PLANE_SURF: commit plane state */

        bug("[IntelHD] hdmi readback: HTOTAL=0x%08lx VTOTAL=0x%08lx PIPESRC=0x%08lx FUNC=0x%08lx PIPEACONF=0x%08lx\n",
            INTEL_READ(carddata, tb + 0x00),
            INTEL_READ(carddata, tb + 0x0c),
            INTEL_READ(carddata, PIPESRC_REG(pipe)),
            INTEL_READ(carddata, TRANS_DDI_FUNC(trans)),
            INTEL_READ(carddata, pc + 0x08));
        bug("[IntelHD] hdmi readback2: PS_CTRL=0x%08lx PS_WIN_SZ=0x%08lx PS_HPHASE=0x%08lx PS_VPHASE=0x%08lx PLANE_CTL=0x%08lx STRIDE=0x%08lx SIZE=0x%08lx SURF=0x%08lx OFFSET=0x%08lx DDI_BUF=0x%08lx\n",
            INTEL_READ(carddata, ps),
            INTEL_READ(carddata, PS_WIN_SZ_REG(pipe)),
            INTEL_READ(carddata, PS_HPHASE_REG(pipe)),
            INTEL_READ(carddata, PS_VPHASE_REG(pipe)),
            INTEL_READ(carddata, pl + 0x00),
            INTEL_READ(carddata, pl + 0x08),
            INTEL_READ(carddata, pl + 0x10),
            INTEL_READ(carddata, pl + 0x1c),
            INTEL_READ(carddata, pl + 0x24),
            INTEL_READ(carddata, DDI_BUF_CTL_PORT(dport)));
        bug("[IntelHD] hdmi readback3: CLK_SEL=0x%08lx PLANE_SURFLIVE=0x%08lx PIPEDSL=0x%08lx PIPESTAT=0x%08lx WM0=0x%08lx WM_TRANS=0x%08lx BUF_CFG=0x%08lx DPLOCK=0x%08lx\n",
            INTEL_READ(carddata, TRANS_CLK_SEL(trans)),
            INTEL_READ(carddata, pl + 0x2c),          /* PLANE_SURFLIVE */
            INTEL_READ(carddata, pc),                 /* PIPEDSL */
            INTEL_READ(carddata, pc + 0x24),          /* PIPESTAT */
            INTEL_READ(carddata, pl + 0xc0),          /* PLANE_WM_1 */
            INTEL_READ(carddata, pl + 0xe8),          /* PLANE_WM_TRANS_1 */
            INTEL_READ(carddata, pl + 0xfc),          /* PLANE_BUF_CFG_1 */
            INTEL_READ(carddata, DPLL_STATUS));
        IBUG("[IntelHD] hdmi readback4: DPLL_CTRL1=0x%08lx DPLL_CTRL2=0x%08lx LCPLL2=0x%08lx CFGCR1=0x%08lx CFGCR2=0x%08lx PWR_WELL2=0x%08lx DIP_CTL=0x%08lx\n",
            INTEL_READ(carddata, DPLL_CTRL1),
            INTEL_READ(carddata, DPLL_CTRL2),
            INTEL_READ(carddata, LCPLL2_CTL),
            INTEL_READ(carddata, DPLL1_CFGCR1),
            INTEL_READ(carddata, DPLL1_CFGCR2),
            INTEL_READ(carddata, 0x45404),            /* HSW_PWR_WELL_CTL2 */
            INTEL_READ(carddata, HSW_TVIDEO_DIP_CTL(trans)));

        /* Full register dump after our set, to diff against the BIOS dump. */
        intelhd_dumpall(carddata, "ours");

        return TRUE;
    }

    /*
     * DP mode set (Linux haswell_crtc_enable/disable order): the pipe TIMING
     * latches on pipe re-enable, the M/N latches when the DDI buffer is
     * toggled, and the PHY link must be re-trained over AUX after the DDI
     * buffer is re-enabled. So: disable plane/transcoder/pipe/DDI/clock, then
     * re-enable clock+DDI, retrain the link, write M/N+timing, and re-enable
     * transcoder/pipe/plane.
     *
     * The DDI port and AUX channel come from the topology detected at probe time
     * (carddata->display_port/display_aux), falling back to the historical
     * Skylake desktop (port E, AUX A). This makes the path work on any DDI
     * assignment instead of only that one board.
     */
    dport = ACTIVE_DDI_PORT(carddata);
    daux  = ACTIVE_AUX_CH(carddata);
    ddi_buf_ctl  = DDI_BUF_CTL_PORT(dport);
    dp_tp_ctl    = DP_TP_CTL_PORT(dport);
    dp_tp_status = DP_TP_STATUS_PORT(dport);
    aux_ctl      = DDI_AUX_CTL_PORT(daux);
    aux_data     = DDI_AUX_DATA_PORT(daux);

    /* Active transcoder + pipe (default A == 0). This is what makes the driver
     * work when the monitor is not on transcoder/pipe A. */
    trans = (carddata->display_trans != 0xFFFFFFFF) ? carddata->display_trans : 0;
    pipe  = (carddata->display_pipe  != 0xFFFFFFFF) ? carddata->display_pipe  : 0;
    tb = TRANS_TIMING(trans);
    pc = PIPE_CBASE(pipe);
    pl = PLANE_CBASE(pipe);
    ps = PS_CTRL_REG(pipe);

    IBUG("[IntelHD] DP port=%lu aux=%lu trans=%lu pipe=%lu (DDI_BUF=0x%lx DP_TP=0x%lx AUX=0x%lx)\n",
        dport, daux, trans, pipe, ddi_buf_ctl, dp_tp_ctl, aux_ctl);

    IBUG("[IntelHD] link before: DDI_BUF=0x%08lx DP_TP=0x%08lx DP_TP_STATUS=0x%08lx CLK_SEL=0x%08lx AUX_CTL=0x%08lx\n",
        INTEL_READ(carddata, ddi_buf_ctl),
        INTEL_READ(carddata, dp_tp_ctl),
        INTEL_READ(carddata, dp_tp_status),
        INTEL_READ(carddata, TRANS_CLK_SEL(trans)),
        INTEL_READ(carddata, aux_ctl));

    /* Disable: plane -> transcoder -> pipe -> DDI buffer -> DP transport -> clock */
    INTEL_WRITE(carddata, pl, 0);
    INTEL_WRITE(carddata, TRANS_DDI_FUNC(trans), 0x42030002);   /* transcoder off */
    {
        /* Clear only PIPE_ENABLE; keep PIPECONF_ACTIVE (bit 30) set so
         * intelhd_wait_pipe_off() can actually wait for the pipe to stop. */
        ULONG pconf = INTEL_READ(carddata, pc + 0x08);
        INTEL_WRITE(carddata, pc + 0x08, pconf & ~0x80000000UL);
    }
    intelhd_wait_pipe_off(carddata, pc);
    INTEL_WRITE(carddata, ddi_buf_ctl, 0x00000002);            /* DDI buffer off */
    INTEL_WRITE(carddata, dp_tp_ctl, 0x00000000);              /* DP transport off */
    INTEL_WRITE(carddata, TRANS_CLK_SEL(trans), 0x00000000);   /* clock off */
    intelhd_delay(carddata, 100000);

    /* Re-enable the clock, then write M/N BEFORE the DDI-buffer enable (so the
     * M/N latches on that enable) and the timing AFTER the link training but
     * before the transcoder enable (so the timing latches on that enable). */
    INTEL_WRITE(carddata, TRANS_CLK_SEL(trans), TRANS_CLK_SEL_PORT(dport)); /* clock = active port */

    /* Reprogram M/N (latches on the DDI-buffer enable below) */
    intelhd_program_m_n(carddata, (UQUAD)mode->clock, bpp);

    /* Enable the DDI buffer (latches M/N), then retrain the DP link over AUX */
    INTEL_WRITE(carddata, ddi_buf_ctl, 0x80000002);            /* DDI buffer on */
    intelhd_dp_link_train(carddata);

#if INTEL_DP_SETTLE_MS
    intelhd_delay(carddata, (ULONG)INTEL_DP_SETTLE_MS * 1000);
#endif

    /* Reprogram the pipe timing (latches on the transcoder enable below) */
    INTEL_WRITE(carddata, tb + 0x00, (hdisplay - 1) | ((htotal - 1) << 16));
    INTEL_WRITE(carddata, tb + 0x04, (hdisplay - 1) | ((htotal - 1) << 16));
    INTEL_WRITE(carddata, tb + 0x08, (hsync_start - 1) | ((hsync_end - 1) << 16));
    INTEL_WRITE(carddata, tb + 0x0c, (vdisplay - 1) | ((vtotal - 1) << 16));
    INTEL_WRITE(carddata, tb + 0x10, (vdisplay - 1) | ((vtotal - 1) << 16));
    INTEL_WRITE(carddata, tb + 0x14, (vsync_start - 1) | ((vsync_end - 1) << 16));
    INTEL_WRITE(carddata, PIPESRC_REG(pipe), ((hdisplay - 1) << 16) | (vdisplay - 1));
    INTEL_WRITE(carddata, TRANS_MSA_MISC(trans), 0x00000021);

    /* Plane geometry (PLANE_SURF is written last, after PLANE_CTL, so the
     * double-buffered plane state is committed as a unit at the next vblank). */
    INTEL_WRITE(carddata, pl + 0x08, plane_stride);   /* PLANE_STRIDE */
    INTEL_WRITE(carddata, pl + 0x0c, 0);               /* PLANE_POS */
    INTEL_WRITE(carddata, pl + 0x10, (hdisplay - 1) | ((vdisplay - 1) << 16)); /* PLANE_SIZE */
    INTEL_WRITE(carddata, pl + 0x24, 0);               /* PLANE_OFFSET */

    /* Panel fitter off (no GPU scaler for DP; the monitor scales itself) */
    if (carddata->Generation >= 90)
        INTEL_WRITE(carddata, ps, 0);

    IBUG("[IntelHD] dp readback: HTOTAL=0x%08lx VTOTAL=0x%08lx PIPESRC=0x%08lx MSA=0x%08lx\n",
        INTEL_READ(carddata, tb + 0x00),
        INTEL_READ(carddata, tb + 0x0c),
        INTEL_READ(carddata, PIPESRC_REG(pipe)),
        INTEL_READ(carddata, TRANS_MSA_MISC(trans)));

    /* Enable: transcoder -> pipe -> plane. Sync polarity is derived from the
     * mode flags; the AROS mode table leaves flags=0, which means negative
     * hsync/vsync (Linux's intelhd_ddi_enable_transcoder_func also defaults to
     * negative when PHSYNC/PVSYNC are absent).
     *
     * DDI port field: bits [30:28] = port on SKL/ICL, but Gen 12+ (Tiger Lake)
     * moved it to bits [30:27] with the port value offset by +1
     * (TGL_TRANS_DDI_PORT_SHIFT / TGL_TRANS_DDI_SELECT_PORT in Linux i915). */
    {
        ULONG ddi_func = 0x82000002;  /* ENABLE + DP SST + 8bpc + 2 lanes + bit1 */
        ULONG port_sel;
        if (carddata->is_tgl_plus)
            port_sel = ((dport + 1) & 0xF) << 27;
        else
            port_sel = (dport & 0x7) << 28;
        ddi_func |= port_sel;
        if (mode->flags & 1)  ddi_func |= (1UL << 16);  /* PHSYNC */
        if (mode->flags & 4)  ddi_func |= (1UL << 17);  /* PVSYNC */
        IBUG("[IntelHD] ddi_func=0x%08lx (flags=0x%x port=%lu)\n", ddi_func, mode->flags, dport);
        INTEL_WRITE(carddata, TRANS_DDI_FUNC(trans), ddi_func);
    }
    INTEL_WRITE(carddata, pc + 0x08, 0x80000000);            /* pipe on (no double-wide) */
    intelhd_wait_pipe_moving(carddata, pc);
    intelhd_delay(carddata, 100000);
    INTEL_WRITE(carddata, pl, 0x80000000UL | plane_ctl_format); /* plane on */
    INTEL_WRITE(carddata, pl + 0x1c, 0);              /* PLANE_SURF: commit plane state */

    /* Verify the link is still up (sink side) after the video is enabled */
    {
        UBYTE st[6] = {0,0,0,0,0,0};
        intelhd_dp_dpcd_read(carddata, aux_ctl, aux_data,
                           DPCD_LANE0_1_STATUS, st, 6);
        IBUG("[IntelHD] post link status: lane0_1=0x%02x align=0x%02x\n", st[0], st[2]);
    }

    /* Sample the scanline to find the actual vtotal (timing latch) */
    {
        ULONG max_dsl = 0, i, f0, f1;
        f0 = INTEL_READ(carddata, pc + 0x40);
        for (i = 0; i < 60000; i++)
        {
            ULONG d = INTEL_READ(carddata, pc) & 0x1fff;
            if (d > max_dsl)
                max_dsl = d;
            intelhd_delay(carddata, 1);
        }
        f1 = INTEL_READ(carddata, pc + 0x40);
        IBUG("[IntelHD] dsl max: 0x%08lx (vtotal ~= %lu), frames: %lu->%lu\n",
            max_dsl, max_dsl + 1, f0, f1);
    }

    IBUG("[IntelHD] post readback: DDI_BUF=0x%08lx DP_TP=0x%08lx DP_TP_STATUS=0x%08lx CLK_SEL=0x%08lx PIPEDSL=0x%08lx PIPEACONF=0x%08lx\n",
        INTEL_READ(carddata, ddi_buf_ctl),
        INTEL_READ(carddata, dp_tp_ctl),
        INTEL_READ(carddata, dp_tp_status),
        INTEL_READ(carddata, TRANS_CLK_SEL(trans)),
        INTEL_READ(carddata, pc),
        INTEL_READ(carddata, pc + 0x08));
    IBUG("[IntelHD] xcoder readback: TRANS_DDI_FUNC=0x%08lx DATA_M1=0x%08lx LINK_M1=0x%08lx PIPEMISC=0x%08lx PIPE_MULT=0x%08lx\n",
        INTEL_READ(carddata, TRANS_DDI_FUNC(trans)),
        INTEL_READ(carddata, MN_BASE(trans) + 0x00),
        INTEL_READ(carddata, MN_BASE(trans) + 0x10),
        INTEL_READ(carddata, pc + 0x28),
        INTEL_READ(carddata, tb + 0x2c));
    IBUG("[IntelHD] plane readback: CTL=0x%08lx STRIDE=0x%08lx SIZE=0x%08lx SURF=0x%08lx OFFSET=0x%08lx\n",
        INTEL_READ(carddata, pl + 0x00),
        INTEL_READ(carddata, pl + 0x08),
        INTEL_READ(carddata, pl + 0x10),
        INTEL_READ(carddata, pl + 0x1c),
        INTEL_READ(carddata, pl + 0x24));

    return TRUE;
}

/*
 * HDMI clone bring-up on DDI port B (port index 1). Used on laptops (eDP on
 * DDI A) to drive an HDMI monitor on DDI B as a SECOND output mirroring the
 * active mode. This is the "full HDMI bring-up" path: the BIOS leaves the HDMI
 * DDI unpowered, so we program the shared DPLL (HDMI WRPLL), the DDI buffer,
 * the transcoder clock and a second pipe/plane from scratch.
 *
 * Registers (Skylake, port B, transcoder/pipe B):
 *   DPLL1 via LCPLL2_CTL (0x46014), DPLL_STATUS bit8 lock.
 *   DPLL_CTRL1 0x6C058, DPLL_CTRL2 0x6C05C (DDI B sel/override bits 3,4).
 *   TRANS_CLK_SEL_B 0x46144 = TRANS_CLK_SEL_PORT(1) = (1+1)<<29.
 *   DDI_BUF_CTL_B 0x64100 = enable | DDI_PORT_WIDTH(4) = 0x80000006.
 *   Transcoder/pipe B: timing 0x61000.., PIPECONF 0x71008, plane 0x71180,
 *   PIPESRC 0x6101c, TRANS_DDI_FUNC_CTL_B 0x61400.
 *
 * The plane B scans the SAME GTT framebuffer, so both displays show the same
 * content (clone). Only correct for the laptop's DDI-B HDMI mapping.
 */
static void intelhd_hdmi_clone_update(struct IntelHDCardData *carddata,
                                    ULONG hdisplay, ULONG vdisplay,
                                    ULONG htotal, ULONG hsync_start, ULONG hsync_end,
                                    ULONG vtotal, ULONG vsync_start, ULONG vsync_end,
                                    ULONG pitch, ULONG bpp, ULONG clock_khz,
                                    ULONG flags)
{
    static const ULONG trans_b = 1;     /* transcoder B */
    static const ULONG pipe_b = 1;      /* pipe B */
    ULONG tb, pc, pl;
    ULONG cfgcr1, cfgcr2;
    ULONG dpll_clock = (ULONG)clock_khz * 1000;
    int try;

    tb = TRANS_TIMING(trans_b);     /* 0x61000 */
    pc = PIPE_CBASE(pipe_b);        /* 0x71000 */
    pl = PLANE_CBASE(pipe_b);       /* 0x71180 */

    /* Only re-enable the DPLL if the clock changed. */
    if (!carddata->hdmi_clone_done || carddata->hdmi_clone_clock != dpll_clock)
    {
        if (!intelhd_wrpll_calc_cfgcr(dpll_clock, &cfgcr1, &cfgcr2))
        {
            IBUG("[IntelHD] hdmi clone: no WRPLL divider for %lu Hz\n", dpll_clock);
            return;
        }

        INTEL_WRITE(carddata, DPLL1_CFGCR1, cfgcr1);
        INTEL_WRITE(carddata, DPLL1_CFGCR2, cfgcr2);
        INTEL_WRITE(carddata, DPLL_CTRL1, DPLL_CTRL1_OVERRIDE(1) | DPLL_CTRL1_HDMI_MODE(1));
        /* DDI B <- DPLL1: DDI_SEL_OVERRIDE(1)=1<<3, DDI_CLK_SEL(1,1)=1<<4 */
        INTEL_WRITE(carddata, DPLL_CTRL2,
            (1UL << (1 * 3)) | (1UL << (1 * 3 + 1)));

        /* Enable DPLL1 (LCPLL2_CTL bit31) and wait for lock (bit8). */
        INTEL_WRITE(carddata, LCPLL2_CTL,
                    INTEL_READ(carddata, LCPLL2_CTL) | 0x80000000UL);
        for (try = 0; try < 50; try++)
        {
            if (INTEL_READ(carddata, DPLL_STATUS) & (1UL << 8))
                break;
            intelhd_delay(carddata, 1000);
        }
        IBUG("[IntelHD] hdmi clone: DPLL1 clk=%lu cfgcr1=0x%08lx cfgcr2=0x%08lx lock=%s\n",
            dpll_clock, cfgcr1, cfgcr2,
            (INTEL_READ(carddata, DPLL_STATUS) & (1UL << 8)) ? "YES" : "NO");

        /* Without a locked PLL there is no usable HDMI signal - do NOT enable
         * the DDI/pipe, to avoid a garbage output and interference with the
         * internal panel during mode switches. */
        if (!(INTEL_READ(carddata, DPLL_STATUS) & (1UL << 8)))
            return;

        carddata->hdmi_clone_clock = dpll_clock;
    }

    /* Disable transcoder func / pipe B first (DDI buf stays; no retrain). */
    INTEL_WRITE(carddata, pl, 0);                              /* plane B off */
    INTEL_WRITE(carddata, TRANS_DDI_FUNC(trans_b),
                INTEL_READ(carddata, TRANS_DDI_FUNC(trans_b)) & ~TRANS_DDI_FUNC_ENABLE);
    INTEL_WRITE(carddata, pc + 0x08, 0);                       /* pipe B off */
    intelhd_delay(carddata, 50000);

    /* Timing (latch on transcoder re-enable) */
    INTEL_WRITE(carddata, tb + 0x00, (hdisplay - 1) | ((htotal - 1) << 16));
    INTEL_WRITE(carddata, tb + 0x04, (hdisplay - 1) | ((htotal - 1) << 16));
    INTEL_WRITE(carddata, tb + 0x08, (hsync_start - 1) | ((hsync_end - 1) << 16));
    INTEL_WRITE(carddata, tb + 0x0c, (vdisplay - 1) | ((vtotal - 1) << 16));
    INTEL_WRITE(carddata, tb + 0x10, (vdisplay - 1) | ((vtotal - 1) << 16));
    INTEL_WRITE(carddata, tb + 0x14, (vsync_start - 1) | ((vsync_end - 1) << 16));
    INTEL_WRITE(carddata, PIPESRC_REG(pipe_b), ((hdisplay - 1) << 16) | (vdisplay - 1));

    /* Plane B geometry = mode */
    INTEL_WRITE(carddata, pl + 0x08, pitch / 64);
    INTEL_WRITE(carddata, pl + 0x0c, 0);
    INTEL_WRITE(carddata, pl + 0x10, (hdisplay - 1) | ((vdisplay - 1) << 16));
    INTEL_WRITE(carddata, pl + 0x1c, 0);
    INTEL_WRITE(carddata, pl + 0x24, 0);

    /* Transcoder B clock = port B */
    INTEL_WRITE(carddata, TRANS_CLK_SEL(trans_b), (1UL << 29));   /* TRANS_CLK_SEL_PORT(1) */

    /* DDI B buffer: enable + 4 lanes */
    INTEL_WRITE(carddata, 0x64100, 0x80000000UL | ((4 - 1) << 1));

    /* TRANS_DDI_FUNC_CTL_B: HDMI mode, port B, 8bpc, sync polarity */
    {
        ULONG ddi_func = 0x80000000UL | (1UL << 28);   /* ENABLE + port B */
        ddi_func |= 0x0UL << 24;                       /* HDMI mode select */
        ddi_func |= 0x0UL << 20;                       /* BPC_8 */
        if (flags & 1)  ddi_func |= (1UL << 16);       /* PHSYNC */
        if (flags & 4)  ddi_func |= (1UL << 17);       /* PVSYNC */
        INTEL_WRITE(carddata, TRANS_DDI_FUNC(trans_b), ddi_func);
    }

    INTEL_WRITE(carddata, pc + 0x08, 0x80000000UL);    /* pipe B on */
    intelhd_delay(carddata, 50000);
    INTEL_WRITE(carddata, pl, 0x80000000UL | (bpp == 16 ? (14UL << 24) : (4UL << 24))); /* plane B on */

    IBUG("[IntelHD] hdmi clone: %lux%lu DDI_BUF=0x%08lx FUNC=0x%08lx CLK_SEL=0x%08lx PIPEACONF=0x%08lx\n",
        hdisplay, vdisplay,
        INTEL_READ(carddata, 0x64100),
        INTEL_READ(carddata, TRANS_DDI_FUNC(trans_b)),
        INTEL_READ(carddata, TRANS_CLK_SEL(trans_b)),
        INTEL_READ(carddata, pc + 0x08));

    carddata->hdmi_clone_done = TRUE;
}

/*
 * Public mode-set entry point. Guards against nesting: the compositor can
 * re-enter the mode set (e.g. via Show/redraw while creating a new display
 * bitmap during a resolution change). Nesting the hardware sequence leaves the
 * pipe half-programmed and can hang, so the inner call is refused.
 */
BOOL intelhd_set_mode(struct IntelHDCardData *carddata, APTR mode_arg, ULONG pitch, ULONG bpp)
{
    BOOL ret;

    IBUG("[IntelHD] set_mode(mode=%p pitch=%lu bpp=%lu)\n",
        mode_arg, (unsigned long)pitch, (unsigned long)bpp);

    if (!carddata)
        return FALSE;

    if (carddata->in_mode_set)
    {
        bug("[IntelHD] set_mode: re-entered - skipping nested mode set\n");
        return TRUE;   /* report success so the caller does not retry/abort */
    }

    carddata->in_mode_set = TRUE;
    ret = intelhd_set_mode_impl(carddata, mode_arg, pitch, bpp);

    if (ret && carddata->last_set_reapply)
    {
        /*
         * Re-apply the exact same mode once more (genuine hardware re-program,
         * bypassing the same-mode early-return), emulating what a full screen
         * reopen (ScreenMode TEST) does. Works around the Skylake pipe/link
         * latch non-determinism.
         */
        IBUG("[IntelHD] set_mode: re-applying mode once (reapply workaround)\n");
        carddata->force_mode_set = TRUE;
        intelhd_set_mode_impl(carddata, mode_arg, pitch, bpp);
        carddata->force_mode_set = FALSE;
    }

    carddata->in_mode_set = FALSE;

    return ret;
}

BOOL intelhd_set_mode_by_resolution(struct IntelHDCardData *carddata, APTR connector_arg,
    ULONG width, ULONG height, ULONG pitch, ULONG bpp)
{
    drmModeConnectorPtr connector = (drmModeConnectorPtr)connector_arg;
    int i;

    if (!connector)
        return FALSE;

    for (i = 0; i < connector->count_modes; i++)
    {
        drmModeModeInfoPtr mode = &connector->modes[i];

        if (mode->hdisplay == width && mode->vdisplay == height)
            return intelhd_set_mode(carddata, mode, pitch, bpp);
    }

    return FALSE;
}

BOOL intelhd_mode_lookup_and_set(struct IntelHDCardData *carddata, APTR connector_arg,
    ULONG modeid, ULONG bytesperpixel, ULONG *width, ULONG *height, ULONG *pitch)
{
    drmModeConnectorPtr connector = (drmModeConnectorPtr)connector_arg;
    ULONG syncidx = (modeid >> 8) & 0xFF;
    ULONG p;
    drmModeModeInfoPtr mode;

    IBUG("[IntelHD] mode_lookup_and_set: modeid=0x%lx sync=%lu bpp=%lu\n",
        modeid, syncidx, bytesperpixel * 8);

    if (!connector || syncidx >= (ULONG)connector->count_modes)
        return FALSE;

    mode = &connector->modes[syncidx];
    p = mode->hdisplay * bytesperpixel;
    p = (p + 63) & ~63;

    if (width)  *width  = mode->hdisplay;
    if (height) *height = mode->vdisplay;
    if (pitch)  *pitch  = p;

    return intelhd_set_mode(carddata, mode, p, bytesperpixel * 8);
}
