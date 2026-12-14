/*
    Copyright (C) 2020-2026, The AROS Development Team. All rights reserved.

    IntelHD GPU accelerated batch buffer operations.
    Ported from xf86-video-intel UXA batch buffer pattern.
*/

#include "intelhd_intern.h"
#include "intel_xf86.h"

#include <aros/debug.h>
#include <proto/exec.h>
#include <libdrm/arosdrm.h>

#define DEBUG 0

#define BATCH_RESERVED          64
#define BATCH_SIZE              (4 * 4096)

/*
 * ROP translation table for IntelHD BLT engine.
 * Maps the 16 X11 raster ops to IntelHD BLT ROP values.
 */
static const UBYTE IntelHDBLTROP[16] =
{
    0x00,  /* GXclear        -> ROP_0      */
    0x55,  /* GXand          -> ROP_DSa    */
    0x33,  /* GXandReverse   -> ROP_SDna   */
    0xCC,  /* GXcopy         -> ROP_S      */
    0x0F,  /* GXandInverted  -> ROP_DSna   */
    0xAA,  /* GXnoop         -> ROP_D      */
    0x5A,  /* GXxor          -> ROP_DSx    */
    0xEE,  /* GXor           -> ROP_DSo    */
    0x44,  /* GXnor          -> ROP_DSon   */
    0x75,  /* GXequiv        -> ROP_DSxn   */
    0x05,  /* GXinvert       -> ROP_Dn     */
    0x22,  /* GXorReverse    -> ROP_SDno   */
    0xBB,  /* GXcopyInverted -> ROP_Sn     */
    0x11,  /* GXorInverted   -> ROP_DSno   */
    0x88,  /* GXnand         -> ROP_DSan   */
    0xFF   /* GXset          -> ROP_1      */
};

/*
 * Pattern ROP table (xf86-video-intel I830PatternROP / sna rop.h). XY_COLOR_BLT
 * treats its color as the PATTERN (BR16), so a solid fill must use these ROPs
 * (GXcopy -> ROP_P = 0xF0), NOT the copy/source ROPs above (GXcopy -> 0xCC).
 * Using the copy ROP for fills produced a dirty/corrupt background.
 */
static const UBYTE IntelHDBLTPatternROP[16] =
{
    0x00,  /* GXclear        -> ROP_0    */
    0xA0,  /* GXand          -> ROP_DPa  */
    0x50,  /* GXandReverse   -> ROP_PDna */
    0xF0,  /* GXcopy         -> ROP_P    */
    0x0A,  /* GXandInverted  -> ROP_DPna */
    0xAA,  /* GXnoop         -> ROP_D    */
    0x5A,  /* GXxor          -> ROP_DPx  */
    0xFA,  /* GXor           -> ROP_DPo  */
    0x05,  /* GXnor          -> ROP_DPon */
    0xA5,  /* GXequiv        -> ROP_PDxn */
    0x55,  /* GXinvert       -> ROP_Dn   */
    0xF5,  /* GXorReverse    -> ROP_PDno */
    0x0F,  /* GXcopyInverted -> ROP_Pn   */
    0xAF,  /* GXorInverted   -> ROP_DPno */
    0x5F,  /* GXnand         -> ROP_DPan */
    0xFF   /* GXset          -> ROP_1    */
};

/* Batch buffer management */
VOID HIDDIntelHDBatchInit(struct IntelHDCardData *carddata)
{
    struct IntelHDBatchState *batch = &carddata->batch;

    batch->batch_used = 0;
    batch->batch_emit_start = 0;
    batch->batch_emitting = 0;
    batch->in_batch_atomic = FALSE;
    batch->current_batch = 0;
    /*
     * Default to the CPU 2D path for EVERY bitmap op (Clear/FillRect/CopyBox/
     * PutImage/GetImage/...). The GPU batch path measured ~77M cyc (~31 ms) per
     * call on this software-emulated DRM/engine (handoff sec 91), while the CPU
     * path copies WB memory directly and is orders of magnitude faster; 2D
     * coherency is also simpler on the CPU path. Set FALSE to re-enable the
     * batch for A/B testing.
     */
    batch->force_fallback = TRUE;
    batch->currentRop = -1;
    batch->chipset_gen = carddata->Generation;

    /* Keep the interpreter's address width in lockstep with the emitter:
     * Gen 10+ (and the force-wide validation lever) use two-dword 64-bit
     * addresses in the batch; everything else single 32-bit dwords. */
    arosdrm_set_batch_wide(carddata->Generation >= 100 || INTEL_FORCE_WIDE_BATCH);

    /* Allocate batch buffer objects */
    batch->last_batch_bo[0] = NULL;
    batch->last_batch_bo[1] = NULL;

    batch->batch_bo = drm_intel_bo_alloc(carddata->bufmgr, "batch",
        BATCH_SIZE, 4096);
    if (!batch->batch_bo)
    {
        bug("[IntelHD] Failed to allocate batch buffer\n");
    }

    D(bug("[IntelHD] Batch init complete\n"));
}

VOID HIDDIntelHDBatchTeardown(struct IntelHDCardData *carddata)
{
    struct IntelHDBatchState *batch = &carddata->batch;
    int i;

    for (i = 0; i < 2; i++)
    {
        if (batch->last_batch_bo[i])
        {
            drm_intel_bo_unreference(batch->last_batch_bo[i]);
            batch->last_batch_bo[i] = NULL;
        }
    }

    if (batch->batch_bo)
    {
        drm_intel_bo_unreference(batch->batch_bo);
        batch->batch_bo = NULL;
    }
}

static int HIDDIntelHDBatchSpace(struct IntelHDCardData *carddata)
{
    struct IntelHDBatchState *batch = &carddata->batch;
    return (BATCH_SIZE / 4 - BATCH_RESERVED) - batch->batch_used;
}

static void HIDDIntelHDNextBatch(struct IntelHDCardData *carddata)
{
    struct IntelHDBatchState *batch = &carddata->batch;
    drm_intel_bo *tmp;
    int idx = batch->current_batch == I915_EXEC_BLT ? 1 : 0;

    drm_intel_gem_bo_clear_relocs(batch->batch_bo, 0);

    tmp = batch->last_batch_bo[idx];
    batch->last_batch_bo[idx] = batch->batch_bo;

    /* On the first submit the spare slot is still NULL: allocate a fresh
     * batch buffer so the next submit doesn't run with batch_bo == NULL
     * (drm_intel_bo_subdata(NULL) would fail and permanently force the
     * CPU fallback). */
    if (!tmp)
        tmp = drm_intel_bo_alloc(carddata->bufmgr, "batch",
            BATCH_SIZE, 4096);

    batch->batch_bo = tmp;
    batch->batch_used = 0;
}

VOID HIDDIntelHDBatchEmitFlush(struct IntelHDCardData *carddata)
{
    struct IntelHDBatchState *batch = &carddata->batch;

    if (carddata->Generation >= 50)
    {
        /* Gen6+ BLT flush (Sandy Bridge and later) */
        batch->batch_ptr[batch->batch_used++] = MI_FLUSH_DW | 2;
        batch->batch_ptr[batch->batch_used++] = 0;
        batch->batch_ptr[batch->batch_used++] = 0;
        batch->batch_ptr[batch->batch_used++] = 0;
    }
    else if (carddata->Generation >= 40)
    {
        /* Gen4 flush */
        batch->batch_ptr[batch->batch_used++] = MI_FLUSH;
    }
    else
    {
        /* Gen2/3 flush */
        batch->batch_ptr[batch->batch_used++] = MI_FLUSH | MI_WRITE_DIRTY_STATE | MI_INVALIDATE_MAP_CACHE;
    }
}

VOID HIDDIntelHDBatchSubmit(struct IntelHDCardData *carddata)
{
    struct IntelHDBatchState *batch = &carddata->batch;
    int ret;

    if (batch->batch_used == 0)
        return;

    /* Mark end of batch */
    batch->batch_ptr[batch->batch_used++] = MI_BATCH_BUFFER_END;
    if (batch->batch_used & 1)
        batch->batch_ptr[batch->batch_used++] = MI_NOOP;

    /* Upload batch buffer */
    ret = drm_intel_bo_subdata(batch->batch_bo, 0,
        batch->batch_used * 4, batch->batch_ptr);
    if (ret == 0)
    {
        /* Execute */
        ret = drm_intel_bo_mrb_exec(batch->batch_bo,
            batch->batch_used * 4,
            NULL, 0, 0xffffffff,
            HAS_BLT(carddata) ?
                (batch->current_batch == I915_EXEC_BLT ?
                 I915_EXEC_BLT : I915_EXEC_RENDER) :
                I915_EXEC_DEFAULT);
    }

    if (ret != 0)
    {
        batch->force_fallback = TRUE;
        bug("[IntelHD] Batch submit failed: %d\n", ret);
    }

    HIDDIntelHDNextBatch(carddata);
    batch->current_batch = 0;
}

static void HIDDIntelHDBatchEmitReloc(struct IntelHDCardData *carddata,
    drm_intel_bo *target_bo, uint32_t read_domains,
    uint32_t write_domains, uint32_t delta)
{
    struct IntelHDBatchState *batch = &carddata->batch;
    uint64_t offset;

    drm_intel_bo_emit_reloc(batch->batch_bo,
        batch->batch_used * 4,
        target_bo, delta,
        read_domains, write_domains);

    offset = target_bo->offset64 + delta;

    batch->batch_ptr[batch->batch_used++] = (uint32_t)(offset & 0xFFFFFFFF);
    /* Gen 10+ (generation >= 100) may address surfaces with a 64-bit
     * (PPGTT) base; every earlier generation uses a single 32-bit dword.
     * NOTE: this must stay DECIMAL 100 - the octal literal 0100 (== 64)
     * was a bug that made SKL/KBL (Gen 9 == generation 90) emit an extra
     * high dword after each address, shifting the whole command layout and
     * breaking batch decoding. The interpreter must be told the same width
     * (arosdrm_set_batch_wide, called from HIDDIntelHDBatchInit). */
    if (carddata->Generation >= 100 || INTEL_FORCE_WIDE_BATCH)
        batch->batch_ptr[batch->batch_used++] = (uint32_t)(offset >> 32);
}

/*
 * XY_COLOR_BLT - Solid color fill using BLT engine.
 * Available on all generations from Gen2 onwards.
 */
BOOL HIDDIntelHDBatchFillSolidRect(struct IntelHDCardData *carddata,
    struct HIDDIntelHDBitMapData *bmdata, LONG minX, LONG minY, LONG maxX,
    LONG maxY, ULONG drawmode, ULONG color)
{
    struct IntelHDBatchState *batch = &carddata->batch;
    int w = maxX - minX + 1;
    int h = maxY - minY + 1;
    int pitch = bmdata->pitch;
    int bpp = bmdata->bytesperpixel;
    BOOL tiled = FALSE; /* FIXME: detect tiling */
    ULONG cmd;
    int need = 8; /* space needed in batch */
    int br00;
    ULONG br13;
    int fmt;

    if (batch->force_fallback)
        return FALSE;

    /* Framebuffer bitmaps have no GEM buffer (they scan out the GTT aperture
       directly) - they must go through the CPU path like before. */
    if (!bmdata->bo)
        return FALSE;

    /*
     * The XY_COLOR_BLT we emit carries no ROP (the AROS port computes the ROP
     * table index but never places it in the batch), so only a plain "copy"
     * fill is safe to accelerate. Every other drawmode falls through to the
     * CPU path, which honors the ROP.
     */
    if (drawmode != vHidd_GC_DrawMode_Copy)
        return FALSE;

    if (w <= 0 || h <= 0)
        return TRUE;

    /* Ensure we have enough batch space */
    if (HIDDIntelHDBatchSpace(carddata) < need)
        HIDDIntelHDBatchSubmit(carddata);

    if (batch->current_batch != I915_EXEC_BLT)
    {
        if (batch->current_batch)
            HIDDIntelHDBatchSubmit(carddata);
    }
    batch->current_batch = I915_EXEC_BLT;

    /*
     * Real hardware XY_COLOR_BLT (gen<10 = 6 dwords; xf86-video-intel
     * intel_uxa.c): cmd|len-2|depth-flags, BR13|pitch, (y1,x1), (y2,x2),
     * dest address, color. The command MUST carry the length field and the
     * pitch MUST be in BR13; the old layout matched our software interpreter
     * but the GPU misparsed it (fault/timeout).
     */
    cmd = XY_COLOR_BLT_CMD | (6 - 2);
    if (bpp == 4)
        cmd |= XY_COLOR_BLT_WRITE_ALPHA | XY_COLOR_BLT_WRITE_RGB;
    else if (bpp == 2)
        cmd |= XY_COLOR_BLT_WRITE_RGB;

    /* Depth field (bits 25:24): 8bpp=0, 16bpp=1, 32bpp=3. XY_COLOR_BLT uses
     * the PATTERN ROP (its color is BR16). */
    fmt = (bpp == 2) ? (1 << 24) : (bpp == 4) ? ((1 << 24) | (1 << 25)) : 0;
    br13 = ((ULONG)IntelHDBLTPatternROP[drawmode & 0x0F] << 16) | (ULONG)fmt;

    (void)tiled;
    (void)br00;

    batch->batch_ptr[batch->batch_used++] = cmd;
    batch->batch_ptr[batch->batch_used++] = br13 | (pitch & 0xFFFF);
    batch->batch_ptr[batch->batch_used++] = (minY << 16) | (minX & 0xFFFF);
    batch->batch_ptr[batch->batch_used++] = ((minY + h - 1) << 16) |
                                            ((minX + w - 1) & 0xFFFF);
    HIDDIntelHDBatchEmitReloc(carddata, bmdata->bo,
        I915_GEM_DOMAIN_RENDER, I915_GEM_DOMAIN_RENDER, 0);
    batch->batch_ptr[batch->batch_used++] = color;

    return TRUE;
}

/*
 * XY_SRC_COPY_BLT - Copy between bitmaps using BLT engine.
 * Available on all generations from Gen2 onwards.
 */
BOOL HIDDIntelHDBatchCopySameFormat(struct IntelHDCardData *carddata,
    struct HIDDIntelHDBitMapData *srcdata, struct HIDDIntelHDBitMapData *destdata,
    LONG srcX, LONG srcY, LONG destX, LONG destY, LONG width, LONG height,
    ULONG drawmode)
{
    struct IntelHDBatchState *batch = &carddata->batch;
    int dst_pitch = destdata->pitch;
    int src_pitch = srcdata->pitch;
    int bpp = destdata->bytesperpixel;
    ULONG cmd;
    ULONG br13;
    int fmt;
    int need = 12;

    if (batch->force_fallback)
        return FALSE;

    /* Framebuffer bitmaps have no GEM buffer (GTT scanout) - CPU path only. */
    if (!srcdata->bo || !destdata->bo)
        return FALSE;

    if (width <= 0 || height <= 0)
        return TRUE;

    /*
     * Clamp the rectangle to both bitmaps exactly like the CPU CopyBox
     * fallback (intelhd_hiddclass.c Hidd_Gfx_CopyBox). The CPU path clamps;
     * leaving the batch path unclamped wrote whole rectangles out of bounds
     * into small bitmaps (observed: a 32x32 copy into a 40-byte-pitch
     * bitmap), corrupting neighboring buffers.
     */
    {
        LONG sx = srcX, sy = srcY;
        LONG dx = destX, dy = destY;
        LONG w = width, h = height;

        if (dx < 0) { sx -= dx; w += dx; dx = 0; }
        if (dy < 0) { sy -= dy; h += dy; dy = 0; }
        if (dx + w > (LONG)destdata->drawable.width)
            w = destdata->drawable.width - dx;
        if (dy + h > (LONG)destdata->drawable.height)
            h = destdata->drawable.height - dy;

        if (sx < 0) { dx -= sx; w += sx; sx = 0; }
        if (sy < 0) { dy -= sy; h += sy; sy = 0; }
        if (sx + w > (LONG)srcdata->drawable.width)
            w = srcdata->drawable.width - sx;
        if (sy + h > (LONG)srcdata->drawable.height)
            h = srcdata->drawable.height - sy;

        if (w <= 0 || h <= 0)
        {
            D(bug("[IntelHD] CopySameFormat CLAMP->EMPTY: %dx%d src=(%ld,%ld) "
                "dst=(%ld,%ld) sbm=%lux%lu dbm=%lux%lu\n",
                width, height, (LONG)srcX, (LONG)srcY, (LONG)destX, (LONG)destY,
                srcdata->drawable.width, srcdata->drawable.height,
                destdata->drawable.width, destdata->drawable.height));
            return TRUE;
        }

        if (w != width || h != height || sx != srcX || sy != srcY ||
            dx != destX || dy != destY)
        {
            D(bug("[IntelHD] CopySameFormat CLAMP: %dx%d src=(%ld,%ld) "
                "dst=(%ld,%ld) -> %dx%d src=(%ld,%ld) dst=(%ld,%ld) "
                "sbm=%lux%lu dbm=%lux%lu\n",
                width, height, (LONG)srcX, (LONG)srcY, (LONG)destX, (LONG)destY,
                w, h, (LONG)sx, (LONG)sy, (LONG)dx, (LONG)dy,
                srcdata->drawable.width, srcdata->drawable.height,
                destdata->drawable.width, destdata->drawable.height));
        }

        srcX = sx; srcY = sy; destX = dx; destY = dy; width = w; height = h;
    }

    if (HIDDIntelHDBatchSpace(carddata) < need)
        HIDDIntelHDBatchSubmit(carddata);

    if (batch->current_batch != I915_EXEC_BLT)
    {
        if (batch->current_batch)
            HIDDIntelHDBatchSubmit(carddata);
    }
    batch->current_batch = I915_EXEC_BLT;

    /*
     * Real hardware XY_SRC_COPY_BLT (gen<10 = 8 dwords; xf86-video-intel):
     * cmd|len-2|depth-flags, BR13|dst_pitch, (dst_y1,dst_x1), (dst_y2,dst_x2),
     * dst address, (src_y1,src_x1), src_pitch, src address. Surface addresses
     * are the BO bases (the rects carry the position), so the deltas are 0.
     */
    cmd = XY_SRC_COPY_BLT_CMD | (8 - 2);
    if (bpp == 4)
        cmd |= XY_SRC_COPY_BLT_WRITE_ALPHA | XY_SRC_COPY_BLT_WRITE_RGB;
    else if (bpp == 2)
        cmd |= XY_SRC_COPY_BLT_WRITE_RGB;

    fmt = (bpp == 2) ? (1 << 24) : (bpp == 4) ? ((1 << 24) | (1 << 25)) : 0;
    br13 = ((ULONG)IntelHDBLTROP[drawmode & 0x0F] << 16) | (ULONG)fmt;

    batch->batch_ptr[batch->batch_used++] = cmd;
    batch->batch_ptr[batch->batch_used++] = br13 | (dst_pitch & 0xFFFF);
    batch->batch_ptr[batch->batch_used++] = (destY << 16) | (destX & 0xFFFF);
    batch->batch_ptr[batch->batch_used++] = ((destY + height - 1) << 16) |
                                            ((destX + width - 1) & 0xFFFF);

    /* Destination address (BO base) */
    HIDDIntelHDBatchEmitReloc(carddata, destdata->bo,
        I915_GEM_DOMAIN_RENDER, I915_GEM_DOMAIN_RENDER, 0);

    batch->batch_ptr[batch->batch_used++] = (srcY << 16) | (srcX & 0xFFFF);
    batch->batch_ptr[batch->batch_used++] = src_pitch & 0xFFFF;

    /* Source address (BO base) */
    HIDDIntelHDBatchEmitReloc(carddata, srcdata->bo,
        I915_GEM_DOMAIN_RENDER, 0, 0);

    return TRUE;
}
