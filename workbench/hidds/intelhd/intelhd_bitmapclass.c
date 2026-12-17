/*
    Copyright (C) 2010-2026, The AROS Development Team. All rights reserved.
*/

#include "intelhd_intern.h"

#define DEBUG 0
#include <aros/debug.h>
#include <proto/oop.h>
#include <proto/utility.h>

#include <libdrm/arosdrmmode.h>
#include <libdrm/arosdrm.h>

#if defined(__SSE2__)
#include <emmintrin.h>
#endif

static inline unsigned long long intelhd_rdtsc(void)
{
    unsigned int lo, hi;
    __asm__ __volatile__("rdtsc" : "=a"(lo), "=d"(hi));
    return ((unsigned long long)hi << 32) | (unsigned long long)lo;
}

/*
 * Copy into the scanout buffer. With the WB scanout this is normal cached
 * memory that the display engine reads through the GTT, so use non-temporal
 * (streaming) stores: they go straight to memory (no stale cache line at the
 * just-drawn edge), at cache bandwidth, instead of the ~50 cyc/byte uncached
 * aperture path.
 */
void intelhd_fast_copy(APTR dst, const APTR src, ULONG n)
{
    unsigned char *d = (unsigned char *)dst;
    const unsigned char *s = (const unsigned char *)src;
    unsigned long i = 0;

    if (!n)
        return;

#if defined(__SSE2__)
    /*
     * Fast path: 16-byte aligned destination and length. Non-temporal stores
     * stream straight to memory so the display engine (which reads the WB
     * scanout through an uncached GTT PTE) sees every byte.
     */
    if (((IPTR)d & 15) == 0 && (n & 15) == 0)
    {
        for (; i + 16 <= n; i += 16)
            _mm_stream_si128((__m128i *)(d + i),
                             _mm_loadu_si128((const __m128i *)(s + i)));
        _mm_sfence();
        return;
    }
#endif

    /*
     * Unaligned or partial-block copy (arbitrary UpdateRect rectangles).
     * Ordinary stores alone are not visible to the display engine until they
     * are written back, and mixing them with non-temporal stores in the same
     * cache line can resurrect stale bytes. Use normal stores for the whole
     * copy, then explicitly flush every destination cache line.
     */
    for (i = 0; i < n; i++)
        d[i] = s[i];

    {
        IPTR start = (IPTR)d & ~(IPTR)63;
        IPTR end = ((IPTR)d + n - 1) & ~(IPTR)63;
        IPTR p;
        for (p = start; p <= end; p += 64)
            arosdrm_clflush_stream((APTR)p);
    }
    __asm__ __volatile__("sfence" ::: "memory");
    __asm__ __volatile__("mfence" ::: "memory");
}

#undef HiddBitMapAttrBase
#undef HiddPixFmtAttrBase
#undef HiddBitMapIntelHDAttrBase
#undef HiddSyncAttrBase
#undef HiddGfxAttrBase

#define HiddBitMapAttrBase          (SD(cl)->bitMapAttrBase)
#define HiddPixFmtAttrBase          (SD(cl)->pixFmtAttrBase)
#define HiddBitMapIntelHDAttrBase     (SD(cl)->bitMapIntelHDAttrBase)
#define HiddSyncAttrBase            (SD(cl)->syncAttrBase)
#define HiddGfxAttrBase             (SD(cl)->gfxAttrBase)

VOID HIDDIntelHDSetOffsets(OOP_Object *bm, LONG newxoffset, LONG newyoffset)
{
    OOP_Class *cl = OOP_OCLASS(bm);
    struct HIDDIntelHDBitMapData *bmdata = OOP_INST_DATA(cl, bm);
    bmdata->xoffset = newxoffset;
    bmdata->yoffset = newyoffset;
}

/* PUBLIC METHODS */
OOP_Object *METHOD(IntelHDBitMap, Root, New)
{
    IPTR width = 0, height = 0, depth = 0, displayable = 0, bytesperpixel = 0;
    OOP_Object *pf = NULL;
    struct HIDDIntelHDBitMapData *bmdata = NULL;
    HIDDT_StdPixFmt stdfmt = vHidd_StdPixFmt_Unknown;
    struct IntelHDCardData *carddata = &(SD(cl)->carddata);
    struct TagItem *tag, *tstate;

    /* Read attributes directly from the taglist chain */
    tstate = msg->attrList;
    while ((tag = NextTagItem(&tstate)))
    {
        ULONG tagval = tag->ti_Tag;

        if (tagval == aHidd_BitMap_Width)
            width = tag->ti_Data;
        else if (tagval == aHidd_BitMap_Height)
            height = tag->ti_Data;
        else if (tagval == aHidd_BitMap_PixFmt)
            pf = (OOP_Object *)tag->ti_Data;
        else if (tagval == aHidd_BitMap_Displayable)
            displayable = tag->ti_Data;
    }

    /* Get pixfmt info if pf is available */
    IBUG("[IntelHD] BitMap::New entered w=%lu h=%lu\n", (unsigned long)width, (unsigned long)height);
    if (pf)
    {
        OOP_GetAttr(pf, aHidd_PixFmt_StdPixFmt, &stdfmt);
        OOP_GetAttr(pf, aHidd_PixFmt_BytesPerPixel, &bytesperpixel);
        OOP_GetAttr(pf, aHidd_PixFmt_Depth, &depth);
    }

    /* If width/height not in tags, try to get from ModeID's sync */
    if (width == 0 || height == 0)
    {
        tstate = msg->attrList;
        HIDDT_ModeID modeid = vHidd_ModeID_Invalid;
        OOP_Object *gfx = NULL;

        while ((tag = NextTagItem(&tstate)))
        {
            if (tag->ti_Tag == aHidd_BitMap_ModeID)
                modeid = (HIDDT_ModeID)tag->ti_Data;
            else if (tag->ti_Tag == aHidd_BitMap_Display)
                gfx = (OOP_Object *)tag->ti_Data;
        }

        if (modeid != vHidd_ModeID_Invalid && gfx)
        {
            OOP_Object *sync = NULL, *pf_temp = NULL, *dmenum = NULL;
            struct pHidd_DMEnum_GetMode gm;
            OOP_GetAttr(gfx, aHidd_Display_DMEnumerator, (IPTR *)&dmenum);
            gm.mID = OOP_GetMethodID(IID_Hidd_DMEnum, moHidd_DMEnum_GetMode);
            gm.modeID = modeid;
            gm.syncPtr = &sync;
            gm.pixFmtPtr = &pf_temp;
            if (dmenum)
                OOP_DoMethod(dmenum, (OOP_Msg)&gm);
            if (sync)
            {
                OOP_GetAttr(sync, aHidd_Sync_HDisp, &width);
                OOP_GetAttr(sync, aHidd_Sync_VDisp, &height);
            }
        }
    }

    o = (OOP_Object *)OOP_DoSuperMethod(cl, o, (OOP_Msg)msg);

    if (!o)
        goto exit_fail;

    bmdata = OOP_INST_DATA(cl, o);

    bmdata->fbid = 0;
    bmdata->xoffset = 0;
    bmdata->yoffset = 0;
    bmdata->bo = NULL;
    
    D(bug("[IntelHD] BitMap New: %ld x %ld x %ld\n", width, height, depth));

    if (width > 4096 || height > 4096)
        goto exit_fail;

    if (stdfmt != vHidd_StdPixFmt_Unknown &&
        stdfmt != vHidd_StdPixFmt_BGR032 &&
        stdfmt != vHidd_StdPixFmt_BGRA32 &&
        stdfmt != vHidd_StdPixFmt_ARGB32 &&
        stdfmt != vHidd_StdPixFmt_RGBA32 &&
        stdfmt != vHidd_StdPixFmt_ABGR32 &&
        stdfmt != vHidd_StdPixFmt_RGB16 &&
        stdfmt != vHidd_StdPixFmt_RGB16_LE &&
        stdfmt != vHidd_StdPixFmt_BGR16 &&
        stdfmt != vHidd_StdPixFmt_BGR16_LE)
        goto exit_fail;

    bmdata->drawable.width = width;
    bmdata->drawable.height = height;
    bmdata->drawable.depth = bmdata->drawable.bitsPerPixel = depth;
    bmdata->bytesperpixel = bytesperpixel ? bytesperpixel : 4;

    bmdata->displayable = (displayable) ? TRUE : FALSE;
    bmdata->is_framebuffer = GetTagData(aHidd_BitMap_FrameBuffer, 0, msg->attrList) ? TRUE : FALSE;
    bmdata->shown = FALSE;
    InitSemaphore(&bmdata->semaphore);

    BOOL need_fb_mode_set = FALSE;

    LOCK_ENGINE

    if (width == 0 || height == 0)
    {
        bmdata->pitch = 64;
        bmdata->bo = NULL;
        bmdata->gtt_ptr = NULL;
    }
    else if (bmdata->is_framebuffer)
    {
        /* Framebuffer uses GTT aperture directly, no GEM buffer */
        bmdata->pitch = bmdata->drawable.width * bmdata->bytesperpixel;
        bmdata->pitch = (bmdata->pitch + 63) & ~63;
        bmdata->bo = NULL;
        bmdata->gtt_ptr = carddata->gtt_fb;

        IBUG("[IntelHD] framebuffer created: %lux%lu pitch=%lu gtt_fb_pitch=%lu\n",
            bmdata->drawable.width, bmdata->drawable.height, bmdata->pitch,
            carddata->gtt_fb_pitch);

        /* Deferred: do the mode set OUTSIDE the engine lock. intelhd_set_mode can
         * block on the same lock path the compositor's Show/UpdateRect use; a
         * mode set performed while holding LOCK_ENGINE during a resolution
         * change deadlocks against an in-flight compositor redraw. */
        need_fb_mode_set = TRUE;
    }
    else
    {
        /* Allocate buffer object using libdrm_intel */
        bmdata->pitch = bmdata->drawable.width * bmdata->bytesperpixel;
        /* Align pitch to 64 bytes as required by IntelHD hardware */
        bmdata->pitch = (bmdata->pitch + 63) & ~63;

        bmdata->bo = drm_intel_bo_alloc(carddata->bufmgr, "bitmap",
            bmdata->pitch * bmdata->drawable.height, 4096);
        bmdata->gtt_ptr = NULL;
    }

    UNLOCK_ENGINE


    if (need_fb_mode_set)
    {
        IBUG("[IntelHD] BitMap::New: set_mode_by_resolution %lux%lu pitch=%lu bpp=%lu\n",
            (unsigned long)bmdata->drawable.width, (unsigned long)bmdata->drawable.height,
            (unsigned long)bmdata->pitch, (unsigned long)bmdata->drawable.bitsPerPixel);
        intelhd_set_mode_by_resolution(carddata, carddata->selected_connector,
            bmdata->drawable.width, bmdata->drawable.height, bmdata->pitch,
            bmdata->bytesperpixel * 8);
    }

    if (width > 0 && height > 0 &&
        !bmdata->is_framebuffer && bmdata->bo == NULL)
        goto exit_fail;

    /*
     * In ABIv1 the display owns the compositor and graphics.library drives it
     * (HIDD_Display_UpdateRect / ComposeViewPorts). The bitmap class must NOT
     * notify the compositor itself: doing so recurses through the compositor's
     * passthrough path back into this UpdateRect and overflows the stack.
     */
    bmdata->compositor = NULL;

    return o;

exit_fail:

    D(bug("[IntelHD]: Failed to create bitmap %ldx%ld %ld %d\n", width, height, depth, stdfmt));

    if (o)
    {
        OOP_MethodID disp_mid = OOP_GetMethodID(IID_Root, moRoot_Dispose);
        OOP_CoerceMethod(cl, o, (OOP_Msg) &disp_mid);
    }

    return NULL;
}

VOID IntelHDBitMap__Root__Dispose(OOP_Class *cl, OOP_Object *o, OOP_Msg msg)
{
    struct HIDDIntelHDBitMapData *bmdata = OOP_INST_DATA(cl, o);

    D(bug("[IntelHD] Dispose %p\n", o));

    LOCK_ENGINE
    LOCK_BITMAP

    if (!bmdata->is_framebuffer && bmdata->fbid != 0)
    {
        struct IntelHDCardData *carddata = &(SD(cl)->carddata);
        drmModeRmFB(carddata->fd, bmdata->fbid);
        bmdata->fbid = 0;
    }

    if (bmdata->bo)
    {
        drm_intel_bo_unreference(bmdata->bo);
        bmdata->bo = NULL;
    }

    UNLOCK_BITMAP
    UNLOCK_ENGINE

    OOP_DoSuperMethod(cl, o, msg);
}

VOID METHOD(IntelHDBitMap, Root, Get)
{
    struct HIDDIntelHDBitMapData *bmdata = OOP_INST_DATA(cl, o);
    ULONG idx;

    if (IS_BITMAP_ATTR(msg->attrID, idx))
    {
        switch (idx)
        {
        case aoHidd_BitMap_Width:
            *msg->storage = bmdata->drawable.width;
            return;
        case aoHidd_BitMap_Height:
            *msg->storage = bmdata->drawable.height;
            return;
        case aoHidd_BitMap_Depth:
            *msg->storage = bmdata->drawable.depth;
            return;
        case aoHidd_BitMap_BytesPerRow:
            *msg->storage = bmdata->pitch;
            return;
        case aoHidd_BitMap_Displayable:
            *msg->storage = bmdata->displayable;
            return;
        case aoHidd_BitMap_Visible:
            *msg->storage = bmdata->shown;
            return;
        case aoHidd_BitMap_LeftEdge:
            *msg->storage = bmdata->xoffset;
            return;
        case aoHidd_BitMap_TopEdge:
            *msg->storage = bmdata->yoffset;
            return;
        }
    }

    OOP_DoSuperMethod(cl, o, (OOP_Msg)msg);
}

VOID METHOD(IntelHDBitMap, Root, Set)
{
    struct TagItem  *tag, *tstate;
    struct HIDDIntelHDBitMapData *bmdata = OOP_INST_DATA(cl, o);
    ULONG idx;
    LONG newxoffset = bmdata->xoffset;
    LONG newyoffset = bmdata->yoffset;
    HIDDT_ModeID newmodeid = vHidd_ModeID_Invalid;
    BOOL newvisible = bmdata->shown;

    tstate = msg->attrList;
    while((tag = NextTagItem(&tstate)))
    {
        if(IS_BITMAP_ATTR(tag->ti_Tag, idx))
        {
            switch(idx)
            {
            case aoHidd_BitMap_LeftEdge:
                newxoffset = tag->ti_Data;
                break;
            case aoHidd_BitMap_TopEdge:
                newyoffset = tag->ti_Data;
                break;
            case aoHidd_BitMap_ModeID:
                newmodeid = tag->ti_Data;
                break;
            case aoHidd_BitMap_Visible:
                newvisible = tag->ti_Data ? TRUE : FALSE;
                break;
            }
        }
    }

    bmdata->shown = newvisible;

    if (bmdata->is_framebuffer && newmodeid != vHidd_ModeID_Invalid)
    {
        struct IntelHDCardData *carddata = &(SD(cl)->carddata);
        ULONG w, h, p;

        if (intelhd_mode_lookup_and_set(carddata, carddata->selected_connector,
                newmodeid, bmdata->bytesperpixel, &w, &h, &p))
        {
            bmdata->drawable.width = w;
            bmdata->drawable.height = h;
            bmdata->pitch = p;
        }
    }

    if ((newxoffset != bmdata->xoffset) || (newyoffset != bmdata->yoffset))
    {
        D(bug("[IntelHD] BitMap Set offset %ld,%ld -> %ld,%ld (displayable=%d)\n",
              bmdata->xoffset, bmdata->yoffset, newxoffset, newyoffset, bmdata->displayable));

        /*
         * The display's compositor validates screen positions through
         * HIDD_Display_ViewPortPositionChange(); the bitmap only records the
         * offsets used when mirroring pixels to the scanout.
         */
        HIDDIntelHDSetOffsets(o, newxoffset, newyoffset);
    }

    OOP_DoSuperMethod(cl, o, (OOP_Msg)msg);
}

VOID METHOD(IntelHDBitMap, Hidd_BitMap, PutPixel)
{
    struct HIDDIntelHDBitMapData *bmdata = OOP_INST_DATA(cl, o);
    IPTR addr = (msg->x * bmdata->bytesperpixel) + (bmdata->pitch * msg->y);

    IPTR map = (IPTR)(BM_VIRTUAL(bmdata));
    
    if (map == (IPTR)NULL)
    {
        LOCK_BITMAP
        MAP_BUFFER
        addr += (IPTR)(BM_VIRTUAL(bmdata));
    }
    else
        addr += map;
    
    switch(bmdata->bytesperpixel)
    {
    case(1):
        break;
    case(2):
        writew(msg->pixel, (APTR)addr);
        break;
    case(4):
        writel(msg->pixel, (APTR)addr);
        break;
    }

    if (map == (IPTR)NULL)
    UNLOCK_BITMAP
}

HIDDT_Pixel METHOD(IntelHDBitMap, Hidd_BitMap, GetPixel)
{
    struct HIDDIntelHDBitMapData *bmdata = OOP_INST_DATA(cl, o);
    IPTR addr = (msg->x * bmdata->bytesperpixel) + (bmdata->pitch * msg->y);
    HIDDT_Pixel pixel = 0;

    IPTR map = (IPTR)(BM_VIRTUAL(bmdata));

    if (map == (IPTR)NULL)
    {
        LOCK_BITMAP
        MAP_BUFFER
        addr += (IPTR)(BM_VIRTUAL(bmdata));
    }
    else
        addr += map;
    
    switch(bmdata->bytesperpixel)
    {
    case(1):
        break;
    case(2):
        pixel = readw((APTR)addr);
        break;
    case(4):
        pixel = readl((APTR)addr);
        break;
    }
    
    if (map == (IPTR)NULL)
        UNLOCK_BITMAP
    
    return pixel;
}

VOID METHOD(IntelHDBitMap, Hidd_BitMap, PutImage)
{
    struct HIDDIntelHDBitMapData *bmdata = OOP_INST_DATA(cl, o);
    struct IntelHDCardData *carddata = &(SD(cl)->carddata);
    BOOL ret = FALSE;

    LOCK_ENGINE
    LOCK_BITMAP

    /* Try GPU accelerated upload for same-bpp source */
    #if !defined(INTEL_NO_PUTGET_BATCH)
    if (!carddata->batch.force_fallback)
#else
    if (FALSE)
#endif
    {
        LONG srcbpp = 0;

        switch (msg->pixFmt)
        {
        case vHidd_StdPixFmt_BGR032:
        case vHidd_StdPixFmt_RGB032:
        case vHidd_StdPixFmt_ARGB32:
        case vHidd_StdPixFmt_BGRA32:
        case vHidd_StdPixFmt_RGBA32:
        case vHidd_StdPixFmt_ABGR32:
        case vHidd_StdPixFmt_0RGB32:
        case vHidd_StdPixFmt_0BGR32:
            srcbpp = 4;
            break;
        case vHidd_StdPixFmt_RGB16:
        case vHidd_StdPixFmt_RGB16_LE:
        case vHidd_StdPixFmt_BGR16:
        case vHidd_StdPixFmt_BGR16_LE:
        case vHidd_StdPixFmt_RGB15:
        case vHidd_StdPixFmt_RGB15_LE:
        case vHidd_StdPixFmt_BGR15:
        case vHidd_StdPixFmt_BGR15_LE:
            srcbpp = 2;
            break;
        }

        /*
         * Batch upload is only equivalent to the CPU path when the source is
         * tightly packed (modulo == width * bpp) AND in the bitmap's native
         * byte order. Any other 32-bit format (ARGB32/BGRA32/RGB032/...) is
         * channel-converted by the CPU ConvertPixels path; a raw byte copy
         * would scramble the channels (menu highlight/icon showed fuchsia
         * instead of light blue). Non-native formats go to the CPU path.
         */
        if (srcbpp == bmdata->bytesperpixel &&
            msg->modulo == (ULONG)msg->width * (ULONG)srcbpp &&
            (msg->pixFmt == vHidd_StdPixFmt_BGR032 ||
             msg->pixFmt == vHidd_StdPixFmt_RGB16_LE))
        {
            ULONG src_size = msg->height * msg->modulo;
            drm_intel_bo *tmp_bo = drm_intel_bo_alloc(carddata->bufmgr,
                "putimage", src_size, 4096);
            if (tmp_bo)
            {
                drm_intel_gem_bo_map_gtt(tmp_bo);
                CopyMem(msg->pixels, tmp_bo->virtual, src_size);
                drm_intel_bo_unmap(tmp_bo);

                {
                    struct HIDDIntelHDBitMapData tmp_bmdata;
                    tmp_bmdata.bo = tmp_bo;
                    tmp_bmdata.pitch = msg->modulo;
                    tmp_bmdata.bytesperpixel = (UBYTE)srcbpp;
                    tmp_bmdata.drawable.width = msg->width;
                    tmp_bmdata.drawable.height = msg->height;

                    ret = HIDDIntelHDBatchCopySameFormat(carddata,
                        &tmp_bmdata, bmdata,
                        0, 0, msg->x, msg->y, msg->width, msg->height,
                        vHidd_GC_DrawMode_Copy);
                }

                drm_intel_bo_unreference(tmp_bo);

                if (ret)
                {
                    HIDDIntelHDBatchSubmit(carddata);
                    if (carddata->batch.force_fallback)
                    {
                        /* Batch execution failed; fall back to CPU upload */
                        bug("[IntelHD] PutImage batch failed, using CPU fallback\n");
                        ret = FALSE;
                    }
                    else
                    {
                        drm_intel_bo_wait_rendering(bmdata->bo);
                    }
                }
            }
        }
    }

    if (!ret)
    {
        MAP_BUFFER

        APTR dstBuff = (APTR)((IPTR)(BM_VIRTUAL(bmdata)) + (msg->y * bmdata->pitch)
            + (msg->x * bmdata->bytesperpixel));

        HiddIntelHDWriteFromRAM(
            msg->pixels, msg->modulo, msg->pixFmt,
            dstBuff, bmdata->pitch,
            msg->width, msg->height,
            cl, o);
    }


    UNLOCK_BITMAP
    UNLOCK_ENGINE
}

VOID METHOD(IntelHDBitMap, Hidd_BitMap, GetImage)
{
    struct HIDDIntelHDBitMapData *bmdata = OOP_INST_DATA(cl, o);
    struct IntelHDCardData *carddata = &(SD(cl)->carddata);
    BOOL ret = FALSE;

    LOCK_ENGINE
    LOCK_BITMAP

    /* Try GPU accelerated readback for same-bpp destination */
#if !defined(INTEL_NO_PUTGET_BATCH)
    if (!carddata->batch.force_fallback)
#else
    if (FALSE)
#endif
    {
        LONG dstbpp = 0;

        switch (msg->pixFmt)
        {
        case vHidd_StdPixFmt_BGR032:
        case vHidd_StdPixFmt_RGB032:
        case vHidd_StdPixFmt_ARGB32:
        case vHidd_StdPixFmt_BGRA32:
        case vHidd_StdPixFmt_RGBA32:
        case vHidd_StdPixFmt_ABGR32:
        case vHidd_StdPixFmt_0RGB32:
        case vHidd_StdPixFmt_0BGR32:
            dstbpp = 4;
            break;
        case vHidd_StdPixFmt_RGB16:
        case vHidd_StdPixFmt_RGB16_LE:
        case vHidd_StdPixFmt_BGR16:
        case vHidd_StdPixFmt_BGR16_LE:
        case vHidd_StdPixFmt_RGB15:
        case vHidd_StdPixFmt_RGB15_LE:
        case vHidd_StdPixFmt_BGR15:
        case vHidd_StdPixFmt_BGR15_LE:
            dstbpp = 2;
            break;
        }

        /* Same rules as PutImage: only accelerate byte-identical native formats. */
        if (dstbpp == bmdata->bytesperpixel &&
            msg->modulo == (ULONG)msg->width * (ULONG)dstbpp &&
            (msg->pixFmt == vHidd_StdPixFmt_BGR032 ||
             msg->pixFmt == vHidd_StdPixFmt_RGB16_LE))
        {
            ULONG dst_size = msg->height * msg->modulo;
            drm_intel_bo *tmp_bo = drm_intel_bo_alloc(carddata->bufmgr,
                "getimage", dst_size, 4096);
            if (tmp_bo)
            {
                {
                    struct HIDDIntelHDBitMapData tmp_bmdata;
                    tmp_bmdata.bo = tmp_bo;
                    tmp_bmdata.pitch = msg->modulo;
                    tmp_bmdata.bytesperpixel = (UBYTE)dstbpp;
                    tmp_bmdata.drawable.width = msg->width;
                    tmp_bmdata.drawable.height = msg->height;

                    ret = HIDDIntelHDBatchCopySameFormat(carddata,
                        bmdata, &tmp_bmdata,
                        msg->x, msg->y, 0, 0, msg->width, msg->height,
                        vHidd_GC_DrawMode_Copy);
                }

                if (ret)
                {
                    HIDDIntelHDBatchSubmit(carddata);
                    if (carddata->batch.force_fallback)
                    {
                        /* Batch execution failed; fall back to CPU readback */
                        bug("[IntelHD] GetImage batch failed, using CPU fallback\n");
                        ret = FALSE;
                    }
                    else
                    {
                        drm_intel_bo_wait_rendering(tmp_bo);

                        drm_intel_gem_bo_map_gtt(tmp_bo);
                        CopyMem(tmp_bo->virtual, msg->pixels, dst_size);
                        drm_intel_bo_unmap(tmp_bo);
                    }
                }

                drm_intel_bo_unreference(tmp_bo);
            }
        }
    }

    if (!ret)
    {
        MAP_BUFFER

        APTR srcBuff = (APTR)((IPTR)(BM_VIRTUAL(bmdata)) + (msg->y * bmdata->pitch)
            + (msg->x * bmdata->bytesperpixel));

        HiddIntelHDReadIntoRAM(
            srcBuff, bmdata->pitch,
            msg->pixels, msg->modulo, msg->pixFmt,
            msg->width, msg->height,
            cl, o);
    }

    UNLOCK_BITMAP
    UNLOCK_ENGINE
}

ULONG METHOD(IntelHDBitMap, Hidd_BitMap, BytesPerLine)
{
    struct HIDDIntelHDBitMapData *bmdata = OOP_INST_DATA(cl, o);
    
    return (bmdata->pitch);
}

BOOL METHOD(IntelHDBitMap, Hidd_BitMap, ObtainDirectAccess)
{
    struct HIDDIntelHDBitMapData *bmdata = OOP_INST_DATA(cl, o);
    struct IntelHDCardData *carddata = &(SD(cl)->carddata);
    
    LOCK_ENGINE
    LOCK_BITMAP
    MAP_BUFFER

    *msg->addressReturn = (UBYTE*)(BM_VIRTUAL(bmdata));
    *msg->widthReturn = bmdata->pitch / bmdata->bytesperpixel;
    *msg->heightReturn = bmdata->drawable.height;
    *msg->bankSizeReturn = *msg->memSizeReturn = bmdata->pitch * bmdata->drawable.height;

    return TRUE;
}

VOID METHOD(IntelHDBitMap, Hidd_BitMap, ReleaseDirectAccess)
{
    struct HIDDIntelHDBitMapData *bmdata = OOP_INST_DATA(cl, o);

    UNLOCK_BITMAP
    UNLOCK_ENGINE
}

VOID METHOD(IntelHDBitMap, Hidd_BitMap, UpdateRect)
{
    struct HIDDIntelHDBitMapData *bmdata = OOP_INST_DATA(cl, o);

#if INTELHD_DIAG
    /* 2D corruption diagnostics: log the damage rectangle the compositor
     * hands us, plus the bitmap/scanout geometry.  Rate-limited: first 64
     * updates, every 2048 after that, and the first time each bitmap is seen. */
    {
        struct IntelHDCardData *cd = &(SD(cl)->carddata);
        static ULONG _ur;
        static OOP_Object *_seen[8];
        static int _seen_n;
        int i, known = 0;

        for (i = 0; i < _seen_n; i++)
            if (_seen[i] == o) { known = 1; break; }
        if (!known && _seen_n < 8)
        {
            _seen[_seen_n++] = o;
            bug("[IntelHD] UpdateRect first bm=0x%p %lux%lu pitch=%lu bpp=%u "
                "disp=%d fb=%d off=%ld,%ld comp=%d scan=%lux%lu soff=%ld,%ld "
                "fbpitch=%lu mode=%lux%lu\n",
                o, (unsigned long)bmdata->drawable.width,
                (unsigned long)bmdata->drawable.height,
                (unsigned long)bmdata->pitch, (unsigned)bmdata->bytesperpixel,
                (int)bmdata->displayable, (int)bmdata->is_framebuffer,
                (long)bmdata->xoffset, (long)bmdata->yoffset,
                bmdata->compositor ? 1 : 0,
                (unsigned long)cd->scanout_w, (unsigned long)cd->scanout_h,
                (long)cd->scanout_x, (long)cd->scanout_y,
                (unsigned long)cd->gtt_fb_pitch,
                (unsigned long)cd->mode_width, (unsigned long)cd->mode_height);
        }
        if (_ur < 64 || (_ur & 2047) == 0)
        {
            bug("[IntelHD] UpdateRect #%lu bm=0x%p rect=%ld,%ld %ldx%ld "
                "bm=%lux%lu comp=%d\n",
                (unsigned long)_ur, o,
                (long)msg->x, (long)msg->y,
                (long)msg->width, (long)msg->height,
                (unsigned long)bmdata->drawable.width,
                (unsigned long)bmdata->drawable.height,
                bmdata->compositor ? 1 : 0);
        }
        _ur++;
    }

#endif

    /*
     * Mirror the updated region to the GTT framebuffer. The generic software
     * compositor (created by graphics.library) mirrors screen bitmaps into its
     * display bitmap and calls UpdateRect on it; in passthrough mode it calls
     * UpdateRect on the screen bitmap itself. Either way the rect must reach
     * the GTT aperture that the CRTC scans out.
     */
    if (bmdata->displayable && !bmdata->is_framebuffer && bmdata->shown)
    {
        struct IntelHDCardData *carddata = &(SD(cl)->carddata);
        APTR srcbuf;
                IPTR dst = (IPTR)carddata->gtt_fb;
        ULONG y;

        /*
         * Take the same locks as Dispose() so a bitmap being disposed cannot
         * free bo->virtual out from under this copy (use-after-free).
         */
        LOCK_ENGINE
        LOCK_BITMAP

        if (!bmdata->bo)
        {
            UNLOCK_BITMAP
            UNLOCK_ENGINE
            return;
        }

        if (!carddata->gtt_fb)
        {
            UNLOCK_BITMAP
            UNLOCK_ENGINE
            return;
        }

        if (!bmdata->bo->virtual)
            drm_intel_gem_bo_map_gtt(bmdata->bo);
        srcbuf = BM_VIRTUAL(bmdata);

        /*
         * The screen bitmap may be dragged to a non-zero position on the
         * display. graphics.library still renders into it using local
         * coordinates, so the GTT destination must be offset by the bitmap's
         * LeftEdge/TopEdge to place the content at its real screen position.
         */
        {
            ULONG fbpitch = carddata->gtt_fb_pitch;
            ULONG dstpitch = fbpitch ? fbpitch : bmdata->pitch;

            if (srcbuf && dstpitch)
            {
                ULONG bpp = bmdata->bytesperpixel;
                /*
                 * Copy the changed rectangle only. The compositor passes the
                 * exact damage region in x/y/width/height. A zero or invalid
                 * rectangle falls back to the whole bitmap so callers that use
                 * 0,0,0,0 as "everything" still work.
                 *
                 * xoffset/yoffset are the bitmap's position on the screen, so
                 * they apply to the destination only; the source rectangle is
                 * in bitmap-local coordinates.
                 */
                LONG rx = msg->x;
                LONG ry = msg->y;
                LONG rw = msg->width;
                LONG rh = msg->height;
                LONG bw = (LONG)bmdata->drawable.width;
                LONG bh = (LONG)bmdata->drawable.height;
                LONG scrw = (LONG)(dstpitch / bpp);
                LONG scrh = (LONG)(0x1000000UL / dstpitch);

                if (rw <= 0 || rh <= 0 || rx >= bw || ry >= bh ||
                    rx + rw <= 0 || ry + rh <= 0)
                {
                    rx = 0; ry = 0; rw = bw; rh = bh;
                }

                /* Clip the source rectangle to the bitmap. */
                if (rx < 0) { rw += rx; rx = 0; }
                if (ry < 0) { rh += ry; ry = 0; }
                if (rw > bw - rx) rw = bw - rx;
                if (rh > bh - ry) rh = bh - ry;

                /* Destination = source rectangle + bitmap screen offset. */
                {
                    ULONG scan_w = carddata->scanout_w ?
                                   carddata->scanout_w : (ULONG)bw;
                    ULONG scan_h = carddata->scanout_h ?
                                   carddata->scanout_h : (ULONG)bh;

                    if (scan_w == (ULONG)bw && scan_h == (ULONG)bh)
                    {
                        LONG dx = rx + bmdata->xoffset + (LONG)carddata->scanout_x;
                        LONG dy = ry + bmdata->yoffset + (LONG)carddata->scanout_y;

                        if (dx < 0) { rw += dx; rx -= dx; dx = 0; }
                        if (dy < 0) { rh += dy; ry -= dy; dy = 0; }
                        if (dx + rw > scrw) rw = scrw - dx;
                        if (dy + rh > scrh) rh = scrh - dy;

                        for (y = 0; y < (ULONG)rh && rw > 0; y++)
                        {
                            intelhd_fast_copy(
                                (APTR)(dst + (ULONG)(dy + (LONG)y) * dstpitch +
                                       (ULONG)dx * bpp),
                                (APTR)((IPTR)srcbuf +
                                       (ULONG)(ry + (LONG)y) * bmdata->pitch +
                                       (ULONG)rx * bpp),
                                (ULONG)rw * bpp);
                        }
                    }
                    else
                    {
                        /*
                         * Scaled eDP letterbox. Dirty-rect scaling produced
                         * seams/left clipping; full-frame scaling on every
                         * dirty rect was very slow; skipping UpdateRect left
                         * a gray screen (Show is not called for every
                         * update). Compromise: full-frame scale, throttled
                         * to roughly one update per frame.
                         */
                        static unsigned long long last_scale;
                        unsigned long long now = intelhd_rdtsc();
                        if (now - last_scale >= 16000000ULL)
                        {
                            LONG dw = (LONG)scan_w;
                            LONG dh = (LONG)scan_h;
                            LONG dx = (LONG)carddata->scanout_x;
                            LONG dy = (LONG)carddata->scanout_y;

                            last_scale = now;
                            if (dx + dw > scrw) dw = scrw - dx;
                            if (dy + dh > scrh) dh = scrh - dy;
                            if (dw > 0 && dh > 0)
                                intelhd_scale_copy(
                                    (APTR)(dst + (ULONG)dy * dstpitch +
                                           (ULONG)dx * bpp),
                                    dstpitch,
                                    (APTR)srcbuf,
                                    bmdata->pitch,
                                    (ULONG)dw, (ULONG)dh,
                                    (ULONG)bw, (ULONG)bh, bpp);
                        }
                    }
                    }

                    /*
                     * Full fence after the mirror copy: the aligned fast path
                     * uses non-temporal stores, and the display engine must see
                     * every store before it scans the next frame (matches the
                     * V11 Show copy fence).
                     */
                    __asm__ __volatile__("mfence" ::: "memory");
                }

                /* Diagnostic: catch a GEM backing overrun originating here */
                arosdrm_gem_check_all("UpdateRect");
            }

        UNLOCK_BITMAP
        UNLOCK_ENGINE
    }
}

VOID METHOD(IntelHDBitMap, Hidd_BitMap, Clear)
{
    struct HIDDIntelHDBitMapData *bmdata = OOP_INST_DATA(cl, o);
    struct IntelHDCardData *carddata = &(SD(cl)->carddata);
    BOOL ret = FALSE;

    LOCK_ENGINE
    LOCK_BITMAP

    if (!carddata->batch.force_fallback)
    {
        ret = HIDDIntelHDBatchFillSolidRect(carddata, bmdata,
                0, 0, bmdata->drawable.width - 1, bmdata->drawable.height - 1,
                vHidd_GC_DrawMode_Copy, GC_BG(msg->gc));
        if (ret)
        {
            HIDDIntelHDBatchSubmit(carddata);
            if (carddata->batch.force_fallback)
            {
                bug("[IntelHD] Clear batch failed, using CPU fallback\n");
                ret = FALSE;
            }
            else
            {
                drm_intel_bo_wait_rendering(bmdata->bo);
            }
        }
    }

    if (!ret)
    {
        MAP_BUFFER

        {
            LONG x, y;
            ULONG bg = GC_BG(msg->gc);

            for (y = 0; y < (LONG)bmdata->drawable.height; y++)
            {
                if (bmdata->bytesperpixel == 2)
                {
                    UWORD *dest = (UWORD *)((IPTR)(BM_VIRTUAL(bmdata)) + y * bmdata->pitch);
                    for (x = 0; x < (LONG)bmdata->drawable.width; x++)
                        dest[x] = (UWORD)bg;
                }
                else
                {
                    ULONG *dest = (ULONG *)((IPTR)(BM_VIRTUAL(bmdata)) + y * bmdata->pitch);
                    for (x = 0; x < (LONG)bmdata->drawable.width; x++)
                        dest[x] = bg;
                }
            }
        }
    }


    UNLOCK_BITMAP
    UNLOCK_ENGINE
}

VOID METHOD(IntelHDBitMap, Hidd_BitMap, FillRect)
{
    struct HIDDIntelHDBitMapData *bmdata = OOP_INST_DATA(cl, o);
    struct IntelHDCardData *carddata = &(SD(cl)->carddata);
    BOOL ret = FALSE;

    LOCK_ENGINE
    LOCK_BITMAP

    /* Try hardware accelerated fill */
    if (!carddata->batch.force_fallback)
    {
        ULONG color = GC_FG(msg->gc);
        ret = HIDDIntelHDBatchFillSolidRect(carddata, bmdata,
                msg->minX, msg->minY, msg->maxX, msg->maxY,
                GC_DRMD(msg->gc), color);
        if (ret)
        {
            HIDDIntelHDBatchSubmit(carddata);
            if (carddata->batch.force_fallback)
            {
                bug("[IntelHD] FillRect batch failed, using CPU fallback\n");
                ret = FALSE;
            }
            else
            {
                drm_intel_bo_wait_rendering(bmdata->bo);
            }
        }
    }

    if (!ret)
    {
        /* Software fallback */
        MAP_BUFFER

        {
            LONG x, y;
            ULONG fg = GC_FG(msg->gc);
            ULONG dm = GC_DRMD(msg->gc);

            for (y = msg->minY; y <= msg->maxY; y++)
            {
                if (bmdata->bytesperpixel == 2)
                {
                    UWORD *dest = (UWORD *)((IPTR)(BM_VIRTUAL(bmdata)) + y * bmdata->pitch);
                    for (x = msg->minX; x <= msg->maxX; x++)
                    {
                        switch (dm)
                        {
                            case vHidd_GC_DrawMode_Xor:
                                dest[x] ^= (UWORD)fg;
                                break;
                            case vHidd_GC_DrawMode_Invert:
                                dest[x] = ~dest[x];
                                break;
                            case vHidd_GC_DrawMode_Or:
                                dest[x] |= (UWORD)fg;
                                break;
                            case vHidd_GC_DrawMode_And:
                                dest[x] &= (UWORD)fg;
                                break;
                            default:
                                dest[x] = (UWORD)fg;
                                break;
                        }
                    }
                }
                else
                {
                    ULONG *dest = (ULONG *)((IPTR)(BM_VIRTUAL(bmdata)) + y * bmdata->pitch);
                    for (x = msg->minX; x <= msg->maxX; x++)
                    {
                        switch (dm)
                        {
                            case vHidd_GC_DrawMode_Xor:
                                dest[x] ^= fg;
                                break;
                            case vHidd_GC_DrawMode_Invert:
                                dest[x] = ~dest[x];
                                break;
                            case vHidd_GC_DrawMode_Or:
                                dest[x] |= fg;
                                break;
                            case vHidd_GC_DrawMode_And:
                                dest[x] &= fg;
                                break;
                            default:
                                dest[x] = fg;
                                break;
                        }
                    }
                }
            }
        }
    }


    UNLOCK_BITMAP
    UNLOCK_ENGINE
}

VOID METHOD(IntelHDBitMap, Hidd_BitMap, DrawLine)
{
    struct HIDDIntelHDBitMapData *bmdata = OOP_INST_DATA(cl, o);

    LOCK_BITMAP

    if ((GC_DRMD(msg->gc) == vHidd_GC_DrawMode_Copy) && (GC_COLMASK(msg->gc) == ~0))
    {
        MAP_BUFFER

        HIDDIntelHDBitMapDrawSolidLine(bmdata, msg->gc, msg->x1, msg->y1, msg->x2, msg->y2);

        UNLOCK_BITMAP

        return;
    }

    UNLOCK_BITMAP

    OOP_DoSuperMethod(cl, o, (OOP_Msg)msg);
}

VOID METHOD(IntelHDBitMap, Hidd_BitMap, PutAlphaImage)
{
    struct HIDDIntelHDBitMapData *bmdata = OOP_INST_DATA(cl, o);

    LOCK_ENGINE
    LOCK_BITMAP

    switch(bmdata->bytesperpixel)
    {
    case 1:
        break;

    case 2:
        {
            MAP_BUFFER
            HIDDIntelHDBitMapPutAlphaImage16(bmdata, msg->pixels, msg->modulo, msg->x,
                msg->y, msg->width, msg->height);
        }
        break;

    case 4:
        {
            MAP_BUFFER
            HIDDIntelHDBitMapPutAlphaImage32(bmdata, msg->pixels, msg->modulo, msg->x,
                msg->y, msg->width, msg->height);
        }
        break;
    }

    UNLOCK_BITMAP
    UNLOCK_ENGINE
}

VOID METHOD(IntelHDBitMap, Hidd_BitMap, PutAlphaTemplate)
{
    struct HIDDIntelHDBitMapData *bmdata = OOP_INST_DATA(cl, o);

    LOCK_BITMAP
    MAP_BUFFER

    switch(bmdata->bytesperpixel)
    {
    case 1:
        break;

    case 2:
        {
            HIDDIntelHDBitMapPutAlphaTemplate16(bmdata, msg->gc, o, msg->invertalpha,
                msg->alpha, msg->modulo, msg->x, msg->y, msg->width, msg->height);
        }
        break;

    case 4:
        {
            HIDDIntelHDBitMapPutAlphaTemplate32(bmdata, msg->gc, o, msg->invertalpha,
                msg->alpha, msg->modulo, msg->x, msg->y, msg->width, msg->height);
        }
        break;
    }


    UNLOCK_BITMAP
}

VOID METHOD(IntelHDBitMap, Hidd_BitMap, PutTemplate)
{
    struct HIDDIntelHDBitMapData *bmdata = OOP_INST_DATA(cl, o);

    LOCK_BITMAP
    MAP_BUFFER

    switch(bmdata->bytesperpixel)
    {
    case 1:
        break;

    case 2:
        {
            struct pHidd_BitMap_PutMemTemplate16 __m =
            {
                SD(cl)->mid_PutMemTemplate16, msg->gc, msg->masktemplate, msg->modulo,
                msg->srcx, (BM_VIRTUAL(bmdata)), bmdata->pitch, msg->x, msg->y,
                msg->width, msg->height, msg->inverttemplate
            }, *m = &__m;
            OOP_DoMethod(o, (OOP_Msg)m);
        }
        break;

    case 4:
        {
            struct pHidd_BitMap_PutMemTemplate32 __m =
            {
                SD(cl)->mid_PutMemTemplate32, msg->gc, msg->masktemplate, msg->modulo,
                msg->srcx, (BM_VIRTUAL(bmdata)), bmdata->pitch, msg->x, msg->y,
                msg->width, msg->height, msg->inverttemplate
            }, *m = &__m;
            OOP_DoMethod(o, (OOP_Msg)m);
        }
        break;
    }


    UNLOCK_BITMAP
}

VOID METHOD(IntelHDBitMap, Hidd_BitMap, PutPattern)
{
    struct HIDDIntelHDBitMapData *bmdata = OOP_INST_DATA(cl, o);

    LOCK_BITMAP
    MAP_BUFFER

    switch(bmdata->bytesperpixel)
    {
    case 1:
        break;

    case 2:
        {
            struct pHidd_BitMap_PutMemPattern16 __m =
            {
                SD(cl)->mid_PutMemPattern16, msg->gc, msg->pattern, msg->patternsrcx,
                msg->patternsrcy, msg->patternheight, msg->patterndepth, msg->patternlut,
                msg->invertpattern, msg->mask, msg->maskmodulo, msg->masksrcx,
                (BM_VIRTUAL(bmdata)), bmdata->pitch, msg->x, msg->y, msg->width, msg->height
            }, *m = &__m;
            OOP_DoMethod(o, (OOP_Msg)m);
        }
        break;

    case 4:
        {
            struct pHidd_BitMap_PutMemPattern32 __m =
            {
                SD(cl)->mid_PutMemPattern32, msg->gc, msg->pattern, msg->patternsrcx,
                msg->patternsrcy, msg->patternheight, msg->patterndepth, msg->patternlut,
                msg->invertpattern, msg->mask, msg->maskmodulo, msg->masksrcx,
                (BM_VIRTUAL(bmdata)), bmdata->pitch, msg->x, msg->y, msg->width, msg->height
            }, *m = &__m;
            OOP_DoMethod(o, (OOP_Msg)m);
        }
        break;
    }

    UNLOCK_BITMAP
}
