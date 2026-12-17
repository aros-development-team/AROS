#ifndef _INTELHD_INTERN_H
#define _INTELHD_INTERN_H
/*
    Copyright (C) 2010-2026, The AROS Development Team. All rights reserved.
*/

#include <exec/semaphores.h>
#include <hidd/gfx.h>
#include <hidd/i2c.h>
#include <hidd/gallium.h>
#include <stdarg.h>

#include <intel_bufmgr.h>

#include LC_LIBDEFS_FILE

#define GTT_FB_ADDR 0xd0000000UL

#define CLID_Hidd_Gfx_IntelHD           "hidd.gfx.intelhd"
#define IID_Hidd_Gfx_IntelHD            "hidd.gfx.intelhd"

#define HiddGfxIntelHDAttrBase          __IHidd_Gfx_IntelHD

enum
{
    aoHidd_Gfx_IntelHD_CompositorClass,           /* [I..] Per-driver compositor class override */

    num_Hidd_Gfx_IntelHD_Attrs
};

#define aHidd_Gfx_IntelHD_CompositorClass    (HiddGfxIntelHDAttrBase + aoHidd_Gfx_IntelHD_CompositorClass)

#define IS_GFXINTEL_ATTR(attr, idx) \
    (((idx) = (attr) - HiddGfxIntelHDAttrBase) < num_Hidd_Gfx_IntelHD_Attrs)

#ifndef __OOP_NOATTRBASES__
extern OOP_AttrBase HiddGfxIntelHDAttrBase;
#endif

extern struct SignalSemaphore globalLock;

/*
 * Verbose driver tracing (mode-set register readbacks/dumps, per-op logs,
 * aux/DPLL chatter). KEPT in the source for future hardware debugging but
 * SILENT by default. Build with -DINTEL_TRACE=1 to re-enable everything.
 * Genuine error/one-shot messages stay as plain bug() (always printed).
 */
#ifndef INTEL_TRACE
#define INTEL_TRACE 0
#endif
/* 2D/3D present diagnostics (UpdateRect/Show/present rect logs).  Off in
 * release builds; enable with -DINTELHD_DIAG=1 when chasing display bugs. */
#ifndef INTELHD_DIAG
#define INTELHD_DIAG 0
#endif
/* Experimental asynchronous 3D submit: the batch submit returns without
 * waiting for its breadcrumb; present/readback and teardown wait on the last
 * seqno of every RCS logical context.  Off by default; build with
 * -DINTEL_ASYNC_SUBMIT=1. */
#ifndef INTEL_ASYNC_SUBMIT
#define INTEL_ASYNC_SUBMIT 0
#endif
#if INTEL_TRACE
#define IBUG(...)   bug(__VA_ARGS__)
#else
#define IBUG(...)   do {} while (0)
#endif

struct HIDDIntelHDData
{
    drm_intel_bo        *cursor;
    ULONG               selectedcrtcid;
    APTR                selectedmode;
    APTR                selectedconnector;
    OOP_Object          *compositor;
    OOP_Object          *framebuffer;           /* The screen framebuffer bitmap */
};

#define CLID_Hidd_BitMap_IntelHD        "hidd.bitmap.intelhd"
#define IID_Hidd_BitMap_IntelHD         "hidd.bitmap.intelhd"

#define CLID_Hidd_Display_IntelHD       "hidd.display.intelhd"
#define IID_Hidd_Display_IntelHD        "hidd.display.intelhd"

#define HiddBitMapIntelHDAttrBase __IHidd_BitMap_IntelHD

#ifndef __OOP_NOATTRBASES__
extern OOP_AttrBase HiddBitMapIntelHDAttrBase;
#endif

enum
{
    aoHidd_BitMap_IntelHD_CompositorHidd,       /* [I..] The compositor object that will be used by bitmap */
    
    num_Hidd_BitMap_IntelHD_Attrs
};

#define aHidd_BitMap_IntelHD_CompositorHidd    (HiddBitMapIntelHDAttrBase + aoHidd_BitMap_IntelHD_CompositorHidd)

#define IS_BITMAPINTEL_ATTR(attr, idx) \
    (((idx) = (attr) - HiddBitMapIntelHDAttrBase) < num_Hidd_BitMap_IntelHD_Attrs)

struct HIDDIntelHDBitMapData
{
    struct SignalSemaphore  semaphore;
    drm_intel_bo            *bo; /* Buffer object behind bitmap */

    ULONG   pitch;          /* Width of single data row in bytes */
    UBYTE   bytesperpixel;  /* In bytes, how many bytes to store a pixel */
    struct
    {
        ULONG height;           /* Height of bitmap in pixels */
        ULONG width;            /* Width of bitmap in pixels */
        UBYTE bitsPerPixel;     /* In bits, how many bits used to represent the color */
        UBYTE depth;            /* In bits, how many bits used to represent the color */
    } drawable;

    BOOL    displayable;    /* Can bitmap be displayed on screen */

    BOOL    is_framebuffer; /* Uses GTT aperture, not GEM buffer */

    /* Set by Show() when this bitmap has been presented at least once.  A
     * compositor's new display bitmap is filled region by region BEFORE it is
     * Show()n; mirroring those partial updates to the visible scanout caused
     * the "black screen with coloured squares" flash.  UpdateRect only mirrors
     * bitmaps that have already been shown. */
    BOOL    shown;
    APTR    gtt_ptr;        /* Direct GTT pointer for framebuffer */

    /* Information connected with display */
    OOP_Object  *compositor;   /* Compositor object used by bitmap */
    LONG        xoffset;        /* Offset to bitmap point that is displayed as (0,0) on screen */
    LONG        yoffset;        /* Offset to bitmap point that is displayed as (0,0) on screen */
    ULONG       fbid;           /* Contains ID under which bitmap 
                                          is registered as framebuffer or 
                                          0 otherwise */
};

#define CLID_Hidd_I2C_IntelHD           "hidd.i2c.intelhd"
#define IID_Hidd_I2C_IntelHD            "hidd.i2c.intelhd"

#define HiddI2CIntelHDAttrBase __IHidd_I2C_IntelHD

#ifndef __OOP_NOATTRBASES__
extern OOP_AttrBase HiddI2CIntelHDAttrBase;
#endif

/* Forward declaration */
struct IntelHDBatchState;

enum
{
    aoHidd_I2C_IntelHD_Adapter,     /* [I..] The i2c_adapter object */
    
    num_Hidd_I2C_IntelHD_Attrs
};

#define aHidd_I2C_IntelHD_Adapter          (HiddI2CIntelHDAttrBase + aoHidd_I2C_IntelHD_Adapter)

#define IS_I2CINTEL_ATTR(attr, idx) \
    (((idx) = (attr) - HiddI2CIntelHDAttrBase) < num_Hidd_I2C_IntelHD_Attrs)

struct HIDDIntelHDI2CData
{
    IPTR i2c_adapter;
};

#define CLID_Hidd_Gallium_IntelHD       "hidd.gallium.intelhd"
#define IID_Hidd_Gallium_IntelHD        "hidd.gallium.intelhd"

struct HIDDGalliumIntelHDData
{
    ULONG dummy;
};

struct IntelHDBatchState
{
    ULONG   batch_ptr[4096];
    ULONG   batch_used;
    ULONG   batch_emit_start;
    ULONG   batch_emitting;
    drm_intel_bo *batch_bo;
    drm_intel_bo *last_batch_bo[2];
    BOOL    in_batch_atomic;
    int     batch_atomic_limit;
    int     current_batch;
    int     chipset_gen;
    BOOL    force_fallback;
    LONG    currentRop;
};

struct IntelHDCardData
{
    /* Card controlling objects */
    ULONG                   Generation;
    BOOL                    IsPCIE;

    LONG                    currentRop;

    int                     fd;                     /* DRM file descriptor */
    drm_intel_bufmgr        *bufmgr;                 /* IntelHD buffer manager */

    struct IntelHDBatchState  batch;                   /* Batch buffer state */

    APTR                    mmio;                    /* Mapped MMIO registers */
    ULONG                   mmio_size;               /* MMIO region size */

    APTR                    gtt_fb;                  /* GTT aperture framebuffer address */
    drm_intel_bo           *scanout_bo;              /* GEM backing for gtt_fb (Iris 2D) */
    ULONG                   gtt_fb_pitch;            /* Framebuffer stride */
    ULONG                   gtt_fb_offset;           /* GTT offset used by the primary plane */
    APTR                    gtt_fb_front;            /* displayed front buffer (double buffer) */
    ULONG                   gtt_fb_front_offset;     /* front buffer GTT offset */
    BOOL                    gtt_fb_double;           /* HSW eDP double buffering active */
    ULONG                   scanout_x;               /* letterbox destination X in gtt_fb */
    ULONG                   scanout_y;               /* letterbox destination Y in gtt_fb */
    ULONG                   scanout_w;               /* aspect-fit destination width */
    ULONG                   scanout_h;               /* aspect-fit destination height */
    ULONG                   pf_x, pf_y, pf_w, pf_h;  /* HSW panel-fitter target */

    ULONG                   mode_width;              /* Currently displayed mode */
    ULONG                   mode_height;             /* Currently displayed mode */
    ULONG                   mode_bpp;                /* Currently displayed bit depth (16/24/32) */
    APTR                    selected_connector;      /* Selected drmModeConnector */

    ULONG                   panel_width;             /* Panel native width (scaler output) */
    ULONG                   panel_height;            /* Panel native height (scaler output) */
    BOOL                    is_edp;                  /* TRUE if internal eDP panel (TRANSCODER_EDP) */
    BOOL                    sink_no_dpcd;            /* DP AUX answered, but no valid DPCD */
    BOOL                    fixed_panel;             /* fixed internal DP panel: keep BIOS link */
    BOOL                    fixed_panel_mode_done;   /* one pipe restart, then live mode changes */

    /* Display topology detected from the BIOS state. Used to make the DP path
     * target the actual active port/transcoder/pipe instead of hardcoding
     * port E + transcoder A + pipe A (which only works on that one config). */
    ULONG                   display_port;            /* Active DDI port 0=A..4=E, or 0xFFFFFFFF */
    ULONG                   display_trans;           /* Active transcoder 0=A..3=D, or 0xFFFFFFFF */
    ULONG                   display_pipe;            /* Active pipe 0=A..2=C, or 0xFFFFFFFF */
    ULONG                   display_aux;             /* Active DP AUX channel 0=A..4=E, or 0xFFFFFFFF */
    BOOL                    is_icl_plus;             /* TRUE for Gen 11+ (Ice Lake/Tiger Lake) */
    BOOL                    is_tgl_plus;             /* TRUE for Gen 12+ (Tiger Lake): DDI port field moved */

    /* Active output type, decoded at probe from the TRANS_DDI_FUNC_CTL mode
     * select. Drives which enable sequence set_mode uses. */
    enum
    {
        INTEL_OUTPUT_UNKNOWN = 0,
        INTEL_OUTPUT_DP      = 1,
        INTEL_OUTPUT_EDP     = 2,
        INTEL_OUTPUT_HDMI    = 3,
        INTEL_OUTPUT_DVI     = 4,
        INTEL_OUTPUT_LEGACY  = 5,   /* pre-DDI (Sandy/Ivy): FDI/PCH, re-show only */
    }                       output_type;

    /* HDMI clone (laptop DDI B): bring up a second output mirroring the active
     * mode on the internal panel. Used as the laptop-HDMI bring-up path. */
    BOOL                    hdmi_clone_enable;
    BOOL                    hdmi_clone_done;
    ULONG                   hdmi_clone_clock;    /* hz programmed into DPLL1 */

    /* Shared-DPLL (WRPLL) state for the ACTIVE output. Lets the main HDMI/DP
     * branch reprogram the DDI clock for a mode whose pixel clock differs from
     * the BIOS mode (otherwise the monitor sees "out of range"). */
    ULONG                   dpll_port;           /* DDI port the DPLL feeds, or 0xFFFFFFFF */
    UQUAD                   dpll_clock;          /* Hz programmed into DPLL1 */

    /* BIOS output (transcoder) timing for an external output with no EDID.
     * Used as the fixed sink timing the HDMI mode-set scales other modes up to. */
    ULONG                   bios_hdisplay;
    ULONG                   bios_vdisplay;

    /* Re-entrancy guard: a mode set must not nest (the compositor can issue a
     * Show/redraw that re-enters intelhd_set_mode while one is in progress). */
    BOOL                    in_mode_set;

    /* Re-apply workaround (INTEL_HDMI_SCALED_REAPPLY / INTEL_DP_REAPPLY):
     * force a second, identical hardware program after a mode set to work
     * around the Skylake display pipe latch non-determinism. */
    BOOL                    force_mode_set;        /* bypass same-mode early-return */
    BOOL                    last_set_reapply;      /* previous impl run needs a re-apply */

    struct pci_dev           *pdev;                   /* PCI device for config access */
};

struct staticdata
{
    OOP_Class       *basegc;            /* baseclass for CreateObject */
    OOP_Class       *basebm;            /* baseclass for CreateObject */
    OOP_Class       *basedisplay;       /* baseclass for the display */
    OOP_Class       *basedmenum;        /* base display mode enumerator */
    OOP_Class       *basegallium;       /* baseclass for CreateObject */
    OOP_Class       *basei2c;

    OOP_Class       *gfxclass;
    OOP_Class       *bmclass;
    OOP_Class       *displayclass;
    OOP_Class       *i2cclass;
    OOP_Class       *galliumclass;

    OOP_Object      *display;           /* the display object we expose */
    OOP_Object      *dmenum;            /* its mode enumerator */
    OOP_Object      *shownbm;           /* bitmap currently shown (Visible=TRUE) */

    OOP_AttrBase    hiddAttrBase;    
    OOP_AttrBase    pixFmtAttrBase;
    OOP_AttrBase    gfxAttrBase;
    OOP_AttrBase    gfxIntelHDAttrBase;
    OOP_AttrBase    syncAttrBase;
    OOP_AttrBase    bitMapAttrBase;
    OOP_AttrBase    planarAttrBase;
    OOP_AttrBase    i2cIntelHDAttrBase;
    OOP_AttrBase    galliumAttrBase;
    OOP_AttrBase    gcAttrBase;
    OOP_AttrBase    compositorAttrBase;
    OOP_AttrBase    displayAttrBase;
    OOP_AttrBase    dmenumAttrBase;
    OOP_AttrBase    bitMapIntelHDAttrBase;
    
    OOP_MethodID    mid_CopyMemBox16;
    OOP_MethodID    mid_CopyMemBox32;
    OOP_MethodID    mid_PutMem32Image16;
    OOP_MethodID    mid_GetMem32Image16;
    OOP_MethodID    mid_PutMemTemplate16;
    OOP_MethodID    mid_PutMemTemplate32;
    OOP_MethodID    mid_PutMemPattern16;
    OOP_MethodID    mid_PutMemPattern32;
    OOP_MethodID    mid_ConvertPixels;
    OOP_MethodID    mid_GetPixFmt;
    
    OOP_MethodID    mid_BitMapPositionChange;
    OOP_MethodID    mid_BitMapRectChanged;
    OOP_MethodID    mid_BitMapStackChanged;

    struct IntelHDCardData carddata;
    
    struct SignalSemaphore multibitmapsemaphore;
};

LIBBASETYPE 
{
    struct Library      base;
    struct staticdata   sd;
};

#define METHOD(base, id, name) \
  base ## __ ## id ## __ ## name (OOP_Class *cl, OOP_Object *o, struct p ## id ## _ ## name *msg)

#define BASE(lib)                   ((LIBBASETYPEPTR)(lib))

#define SD(cl)                      (&BASE(cl->UserData)->sd)

/* Use the module-local attribute bases obtained in IntelHD_Init(), instead of
 * the external __IHidd_* symbols owned by gfx.hidd. */
#undef HiddDisplayAttrBase
#undef HiddDMEnumAttrBase
#define HiddDisplayAttrBase         (SD(cl)->displayAttrBase)
#define HiddDMEnumAttrBase          (SD(cl)->dmenumAttrBase)

#define LOCK_ENGINE                 { ObtainSemaphore(&globalLock); }
#define UNLOCK_ENGINE               { ReleaseSemaphore(&globalLock); }

#define LOCK_BITMAP                 { ObtainSemaphore(&bmdata->semaphore); }
#define UNLOCK_BITMAP               { ReleaseSemaphore(&bmdata->semaphore); }

#define LOCK_BITMAP_BM(bmdata)      { ObtainSemaphore(&(bmdata)->semaphore); }
#define UNLOCK_BITMAP_BM(bmdata)    { ReleaseSemaphore(&(bmdata)->semaphore); }

#define LOCK_MULTI_BITMAP           { ObtainSemaphore(&(SD(cl))->multibitmapsemaphore); }
#define UNLOCK_MULTI_BITMAP         { ReleaseSemaphore(&(SD(cl))->multibitmapsemaphore); }

#define MAP_BUFFER                  { if (!bmdata->is_framebuffer && !bmdata->bo->virtual) { drm_intel_gem_bo_map_gtt(bmdata->bo); } }
#define BM_VIRTUAL(bmdata)          (bmdata->is_framebuffer ? bmdata->gtt_ptr : bmdata->bo->virtual)

#define IS_INTEL_BM_CLASS(x)        ((x) == SD(cl)->bmclass)

#define writel(val, addr)           (*(volatile ULONG*)(addr) = (val))
#define readl(addr)                 (*(volatile ULONG*)(addr))
#define writew(val, addr)           (*(volatile UWORD*)(addr) = (val))
#define readw(addr)                 (*(volatile UWORD*)(addr))

/* GPU MMIO register access helpers */
#define INTEL_READ(carddata, reg)   readl((APTR)((IPTR)(carddata)->mmio + (reg)))
#define INTEL_WRITE(carddata, reg, val) writel((val), (APTR)((IPTR)(carddata)->mmio + (reg)))

/* IntelHD Graphics Generations */
#define INTEL_GEN2      2
#define INTEL_GEN3      3
#define INTEL_GEN4      4
#define INTEL_GEN5      5
#define INTEL_GEN6      6
#define INTEL_GEN7      7
#define INTEL_GEN8      8
#define INTEL_GEN9      9
#define INTEL_GEN10     10
#define INTEL_GEN11     11
#define INTEL_GEN12     12

/* Generation check macros */
#define IS_GENx(intel, X) ((intel)->Generation >= 8*(X) && (intel)->Generation < 8*((X)+1))
#define IS_GEN2(intel)    IS_GENx(intel, 2)
#define IS_GEN3(intel)    IS_GENx(intel, 3)
#define IS_GEN4(intel)    IS_GENx(intel, 4)
#define IS_GEN5(intel)    IS_GENx(intel, 5)
#define IS_GEN6(intel)    IS_GENx(intel, 6)
#define IS_GEN7(intel)    IS_GENx(intel, 7)

/* Has BLT engine (BCS was introduced with Sandy Bridge / Gen6) */
#define HAS_BLT(intel)    ((intel)->Generation >= 50)

/*
 * Validation lever: force 64-bit (two-dword) batch addresses and the matching
 * interpreter layout on ANY generation. Default 0 = real behaviour (Gen 10+
 * only). Set to 1 to exercise the wide BLT decode path on a Gen 9 machine.
 */
#define INTEL_FORCE_WIDE_BATCH      0

/*
 * A/B debug switches for isolating the >4 GB heap corruptor: bitwise-disable
 * the driver's CPU write paths at compile time (0 = normal). Build variants:
 *   -DINTELHD_NOWRITE=1  skip the Show framebuffer copy (GTT write)
 *   -DINTELHD_NOWRITE=2  skip the 2D batch submit
 *   -DINTELHD_NOWRITE=4  skip cursor updates
 *   -DINTELHD_NOWRITE=8  skip bitmap CPU writes (UpdateRect/PutImage)
 * Combine bits (e.g. 3) to disable several. Default 0 = everything enabled.
 */
#define INTELHD_NW_SHOWCOPY  1
#define INTELHD_NW_BATCH     2
#define INTELHD_NW_CURSOR    4
#define INTELHD_NW_BITMAP    8
#define INTELHD_NW_SHOWREAD  16  /* Show copy: skip the source read (write-only) */

#ifndef INTELHD_NOWRITE
#define INTELHD_NOWRITE 0
#endif

/*
 * A/B size bisect: clamp the Show framebuffer copy to this many lines
 * (1080 = full 1920x1080 frame). Lower it to find the write size at which the
 * heap corruption starts.
 */
#ifndef INTELHD_SHOW_LINES
#define INTELHD_SHOW_LINES 1080
#endif

APTR HIDDIntelHDAlloc(ULONG size);
VOID HIDDIntelHDFree(APTR memory);

/* Non-temporal (SSE2 streaming-store) block copy, used for scanout mirrors.
 * Destination pages must be GPU-visible memory; flushes its stores. */
void intelhd_fast_copy(APTR dst, const APTR src, ULONG n);
void intelhd_scale_copy(APTR dst, ULONG dst_pitch, const APTR src, ULONG src_pitch,
                        ULONG dst_w, ULONG dst_h, ULONG src_w, ULONG src_h,
                        ULONG bpp);

/* Compile-time experiment allowlist: only the tested HSW eDP machines. */
BOOL intelhd_edp_experiment(struct IntelHDCardData *carddata);

/* intelhd_hiddclass.c functions */
VOID HIDDIntelHDShowCursor(OOP_Object *gfx, BOOL visible);
BOOL HIDDIntelHDSwitchToVideoMode(OOP_Object *bm);
VOID HIDDIntelHDSetOffsets(OOP_Object *bm, LONG newxoffset, LONG newyoffset);

/* intelhd_accel.c */
BOOL HiddIntelHDWriteFromRAM(
    APTR src, ULONG srcPitch, HIDDT_StdPixFmt srcPixFmt,
    APTR dst, ULONG dstPitch,
    ULONG width, ULONG height,
    OOP_Class *cl, OOP_Object *o);
BOOL HiddIntelHDReadIntoRAM(
    APTR src, ULONG srcPitch, 
    APTR dst, ULONG dstPitch, HIDDT_StdPixFmt dstPixFmt,
    ULONG width, ULONG height,
    OOP_Class *cl, OOP_Object *o);

/* Software rendering functions */
VOID HIDDIntelHDBitMapPutAlphaImage32(struct HIDDIntelHDBitMapData *bmdata,
    APTR srcbuff, ULONG srcpitch, LONG destX, LONG destY, LONG width, LONG height);
VOID HIDDIntelHDBitMapPutAlphaImage16(struct HIDDIntelHDBitMapData *bmdata,
    APTR srcbuff, ULONG srcpitch, LONG destX, LONG destY, LONG width, LONG height);
VOID HIDDIntelHDBitMapPutAlphaTemplate32(struct HIDDIntelHDBitMapData *bmdata,
    OOP_Object *gc, OOP_Object *bm, BOOL invertalpha,
    UBYTE *srcalpha, ULONG srcpitch, LONG destX, LONG destY, LONG width, LONG height);
VOID HIDDIntelHDBitMapPutAlphaTemplate16(struct HIDDIntelHDBitMapData *bmdata,
    OOP_Object *gc, OOP_Object *bm, BOOL invertalpha,
    UBYTE *srcalpha, ULONG srcpitch, LONG destX, LONG destY, LONG width, LONG height);
VOID HIDDIntelHDBitMapDrawSolidLine(struct HIDDIntelHDBitMapData *bmdata,
    OOP_Object *gc, LONG destX1, LONG destY1, LONG destX2, LONG destY2);

/* Accelerated batch buffer operations (ported from xf86-video-intel) */
/* intelhd_batch.c */
VOID HIDDIntelHDBatchInit(struct IntelHDCardData *carddata);
VOID HIDDIntelHDBatchTeardown(struct IntelHDCardData *carddata);
VOID HIDDIntelHDBatchEmitFlush(struct IntelHDCardData *carddata);
VOID HIDDIntelHDBatchSubmit(struct IntelHDCardData *carddata);
BOOL HIDDIntelHDBatchFillSolidRect(struct IntelHDCardData *carddata,
    struct HIDDIntelHDBitMapData *bmdata, LONG minX, LONG minY, LONG maxX,
    LONG maxY, ULONG drawmode, ULONG color);
BOOL HIDDIntelHDBatchCopySameFormat(struct IntelHDCardData *carddata,
    struct HIDDIntelHDBitMapData *srcdata, struct HIDDIntelHDBitMapData *destdata,
    LONG srcX, LONG srcY, LONG destX, LONG destY, LONG width, LONG height,
    ULONG drawmode);
/* Declaration of intel initialization function */
extern int intelhd_init(void);

/* Heap-layout diagnostic (intelhd_init.c): dump the exec memory list. */
extern void intelhd_dump_memlist(const char *tag);

/* IntelHD display mode setting (intelhd_modeset.c) */
/* bpp = bit depth of the framebuffer (16, 24, 32) -> selects the PLANE pixel format */
BOOL intelhd_set_mode(struct IntelHDCardData *carddata, APTR mode, ULONG pitch, ULONG bpp);
BOOL intelhd_set_mode_by_resolution(struct IntelHDCardData *carddata, APTR connector, ULONG width, ULONG height, ULONG pitch, ULONG bpp);
BOOL intelhd_mode_lookup_and_set(struct IntelHDCardData *carddata, APTR connector, ULONG modeid, ULONG bytesperpixel, ULONG *width, ULONG *height, ULONG *pitch);

/* Comprehensive display-register dump (intelhd_modeset.c) for BIOS-vs-ours diff. */
void intelhd_dumpall(struct IntelHDCardData *carddata, const char *tag);

/* Read the monitor/panel EDID over AUX and return the preferred DTD (intelhd_modeset.c) */
BOOL intelhd_read_edid_preferred(struct IntelHDCardData *carddata, APTR mode);
/* Read the EDID and return ALL detailed modes (up to max); returns count. */
int intelhd_read_edid_modes(struct IntelHDCardData *carddata, APTR modes, int max);

/* Global carddata pointer for xf86-video-intel compatibility */
extern struct IntelHDCardData * globalcarddataptr;

/* PCI DRM initialization */
extern int intelhd_drm_pci_init(void);

/*
 * Native IntelHD GPU command rings (Point 4 / Option A2). One legacy-mode ring
 * per engine: RCS (render, for 3D/Mesa iris) and BCS (blitter, for the 2D
 * BLT batches). Bring up (intelhd_ring_init), submit a GEM batch BO or raw
 * dwords, wait, tear down. Building blocks for a real hardware execbuffer.
 */
enum
{
    INTEL_RING_RCS = 0,   /* render engine,  mmio base 0x2000  */
    INTEL_RING_BCS = 1,   /* blitter engine, mmio base 0x22000 */
    INTEL_RING_COUNT
};

/*
 * Real hardware EXECBUFFER2: route 2D BLT batches to the BCS ring. Opt-in
 * until validated; the software BLT interpreter stays as the fallback.
 */
#ifndef INTEL_GPU_EXECBUF
#define INTEL_GPU_EXECBUF 0
#endif

/* Experimental: Iris/RCS GPU 2D copy for Show (GEM-backed scanout). */
#ifndef INTEL_IRIS_2D_SHOW
#define INTEL_IRIS_2D_SHOW 0
#endif

/* Keep the scanout BO/GEM refcount change but skip the Iris copy (isolation). */
#ifndef INTEL_IRIS_2D_DISABLE
#define INTEL_IRIS_2D_DISABLE 0
#endif

/* Isolation: do not reset the shared PPGTT/RPS when creating the hidden screen. */
#ifndef INTEL_IRIS_2D_NO_RESET
#define INTEL_IRIS_2D_NO_RESET 0
#endif

/* Isolation: load mesa3dgl.library before creating the hidden iris screen. */
#ifndef INTEL_IRIS_2D_OPEN_MESA
#define INTEL_IRIS_2D_OPEN_MESA 0
#endif

/* Minimal glamor: GPU blit from the GL resource to the destination window
 * bitmap inside DisplayResource (GL task), with CPU fallback. */
#ifndef INTEL_IRIS_GLAMOR
#define INTEL_IRIS_GLAMOR 0
#endif

/* Iris screen/context in a dedicated pthread worker, driven by Show.
 * Default ON: 2D desktop via GPU worker; GL/3D retires it and keeps CPU Show. */
#ifndef INTEL_IRIS_WORKER_SHOW
#define INTEL_IRIS_WORKER_SHOW 1
#endif

/* Diagnostic: skip the actual RCS submit (pretend success) to isolate whether
 * the GPU batch is corrupting host memory. 0 = normal. */
#ifndef INTEL_NO_GPU_SUBMIT
#define INTEL_NO_GPU_SUBMIT 0
#endif

/* Diagnostic: disable the IntelHD gallium class so gallium.library falls back
 * to the software (softpipe) renderer. 0 = normal. */
#ifndef INTEL_NO_GALLIUM
#define INTEL_NO_GALLIUM 0
#endif

extern int intelhd_ring_init(struct IntelHDCardData *carddata, ULONG engine);
/* Execlists (logical ring context) mode - Gen8/9, the BLT/3D prerequisite. */
extern int intelhd_ring_init_execlists(struct IntelHDCardData *carddata, ULONG engine,
    ULONG ctx_id);
extern int intelhd_ring_submit_execlists(struct IntelHDCardData *carddata, ULONG engine);
extern int intelhd_ring_submit(struct IntelHDCardData *carddata, ULONG engine,
    drm_intel_bo *batch_bo, ULONG batch_bytes);
extern int intelhd_ring_submit_buf(struct IntelHDCardData *carddata, ULONG engine,
    const void *batch, ULONG batch_bytes);
extern int intelhd_ring_wait(struct IntelHDCardData *carddata, ULONG engine, ULONG timeout);
extern int intelhd_ring_fini(struct IntelHDCardData *carddata, ULONG engine);
/* Number of live iris pipe screens (windows/contexts) sharing the one ring and
 * PPGTT.  With more than one, the submit path forces a TLB/state-cache
 * invalidate per batch so aliased fixed addresses cannot leak between them. */
extern void intelhd_ring_set_pipe_screens(ULONG n);
#if INTEL_ASYNC_SUBMIT
extern void intelhd_ring_wait_3d(struct IntelHDCardData *carddata);
#endif

/* Opt-in diagnostic: init + submit a MI_STORE_DWORD batch on RCS and BCS. */
extern int intelhd_ring_selftest(struct IntelHDCardData *carddata, ULONG *out_value);

/* Register the EXECBUFFER2 GPU-submit hook with libdrm (real hardware exec). */
extern int intelhd_ring_register_gpu_submit(struct IntelHDCardData *carddata);

/* Gen9 GT frequency: request RP0 (max) once, since there is no PM IRQ handler
 * for the hardware RPS governor. Called when a Gallium (3D) screen starts. */
extern void intelhd_gt_rps_init(struct IntelHDCardData *carddata);
extern void intelhd_gt_rps_busy(struct IntelHDCardData *carddata);
extern void intelhd_gt_rps_idle(struct IntelHDCardData *carddata);
/* Serializes the whole EXECBUFFER2 path (PPGTT mapping + submit + completion
 * wait) between multiple GL contexts/threads in one process. */
extern void intelhd_exec_lock(void);
extern void intelhd_exec_unlock(void);

#if INTEL_IRIS_2D_SHOW
/* Experimental Iris/RCS 1:1 Show copy (window bitmap -> GEM-backed scanout). */
extern BOOL intelhd_iris_show_copy(struct IntelHDCardData *carddata,
    struct HIDDIntelHDBitMapData *bmdata, ULONG dstx, ULONG dsty);
#endif
#if INTEL_IRIS_WORKER_SHOW
/* Same copy, executed by a dedicated Iris pthread worker. */
extern BOOL intelhd_iris_worker_show(struct IntelHDCardData *carddata,
    struct HIDDIntelHDBitMapData *bmdata, ULONG dstx, ULONG dsty);
/* Keep 3D FPS: use the worker only when no GL screen is active. */
extern BOOL intelhd_iris_worker_allowed(void);
#endif

#endif /* _INTELHD_INTERN_H */
