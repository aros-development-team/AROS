/*
    Copyright (C) 2010-2026, The AROS Development Team. All rights reserved.
*/

#include "intelhd_intern.h"



#include <graphics/displayinfo.h>
#include <proto/utility.h>
#include <string.h>

#define DEBUG 0
#include <aros/debug.h>
#include <proto/oop.h>

#include <libdrm/arosdrmmode.h>
#include <libdrm/arosdrm.h>
#include <uapi/drm/i915_drm.h>

#undef HiddAttrBase
#undef HiddPixFmtAttrBase
#undef HiddGfxAttrBase
#undef HiddGfxIntelHDAttrBase
#undef HiddSyncAttrBase
#undef HiddBitMapAttrBase
#undef HiddCompositorAttrBase
#undef HiddBitMapIntelHDAttrBase

#define HiddAttrBase          (SD(cl)->hiddAttrBase)
#define HiddPixFmtAttrBase          (SD(cl)->pixFmtAttrBase)
#define HiddGfxAttrBase             (SD(cl)->gfxAttrBase)
#define HiddGfxIntelHDAttrBase        (SD(cl)->gfxIntelHDAttrBase)
#define HiddSyncAttrBase            (SD(cl)->syncAttrBase)
#define HiddBitMapAttrBase          (SD(cl)->bitMapAttrBase)
#define HiddCompositorAttrBase      (SD(cl)->compositorAttrBase)
#define HiddBitMapIntelHDAttrBase     (SD(cl)->bitMapIntelHDAttrBase)

#define MAX_BITMAP_WIDTH    4096
#define MAX_BITMAP_HEIGHT   4096

/* A display object is a thin face; the card state lives in the gfx object. */
static OOP_Object *IntelHDDisplayGfx(OOP_Object *display)
{
    OOP_Class *cl;
    OOP_Object *gfx = NULL;

    if (!display)
        return NULL;

    cl = OOP_OCLASS(display);
    OOP_GetAttr(display, aHidd_Display_GfxHidd, (IPTR *)&gfx);
    (void)cl;

    return gfx;
}

static struct HIDDIntelHDData *IntelHDDisplayGfxData(OOP_Object *display)
{
    OOP_Object *gfx = IntelHDDisplayGfx(display);

    return gfx ? OOP_INST_DATA(OOP_OCLASS(gfx), gfx) : NULL;
}

/* HELPER FUNCTIONS */
VOID HIDDIntelHDShowCursor(OOP_Object *gfx, BOOL visible)
{
    OOP_Class *cl = OOP_OCLASS(gfx);
    struct HIDDIntelHDData *gfxdata = OOP_INST_DATA(cl, gfx);
    struct IntelHDCardData *carddata = &(SD(cl)->carddata);

    LOCK_ENGINE

    IBUG("[IntelHD] ShowCursor visible=%d bo=%p crtc=%lu\n",
        (int)visible, (APTR)gfxdata->cursor, (unsigned long)gfxdata->selectedcrtcid);

    if (visible && gfxdata->cursor)
    {
        drmModeSetCursor(carddata->fd, gfxdata->selectedcrtcid,
            gfxdata->cursor->handle, 64, 64);
    }
    else
    {
        drmModeSetCursor(carddata->fd, gfxdata->selectedcrtcid,
            0, 64, 64);
    }

    IBUG("[IntelHD] ShowCursor: drmModeSetCursor done\n");

    UNLOCK_ENGINE
}

static BOOL HIDDIntelHDSelectConnectorCrtc(LONG fd, drmModeConnectorPtr *selectedconnector,
    drmModeCrtcPtr *selectedcrtc)
{
    *selectedconnector = NULL;
    *selectedcrtc = NULL;
    drmModeResPtr drmmode = NULL;
    LONG i; ULONG crtc_id;

    IBUG("[IntelHD] SelectConnectorCrtc\n");

    drmmode = drmModeGetResources(fd);
    IBUG("[IntelHD] drmModeGetResources(fd=%ld) = %p\n", (long)fd, (APTR)drmmode);
    if (!drmmode)
    {
        intellog("[IntelHD] Not able to get resources information\n");
        return FALSE;
    }

    IBUG("[IntelHD] resources: connectors=%d crtcs=%d\n",
        drmmode->count_connectors, drmmode->count_crtcs);

    for (i = 0; i < drmmode->count_connectors; i++)
    {
        IBUG("[IntelHD] connector[%ld] id=%u\n", (long)i, (unsigned)drmmode->connectors[i]);
        drmModeConnectorPtr connector = drmModeGetConnector(fd, drmmode->connectors[i]);
        IBUG("[IntelHD] connector[%ld] = %p\n", (long)i, (APTR)connector);

        if (connector)
        {
            IBUG("[IntelHD] connector[%ld] connection=%d modes=%d\n",
                (long)i, connector->connection, connector->count_modes);
            if (connector->connection == DRM_MODE_CONNECTED)
            {
                *selectedconnector = connector;
                break;
            }
            
            drmModeFreeConnector(connector);
        }
    }
    
    if (!(*selectedconnector))
    {
        intellog("[IntelHD] No connected connector\n");
        drmModeFreeResources(drmmode);
        return FALSE;
    }

    IBUG("[IntelHD] selected connector=%p\n", (APTR)*selectedconnector);

    if (drmmode->count_crtcs > 0)
        crtc_id = drmmode->crtcs[0];
    else
        crtc_id = 0;

    IBUG("[IntelHD] drmModeGetCrtc(fd=%ld, crtc=%u)\n", (long)fd, (unsigned)crtc_id);
    *selectedcrtc = drmModeGetCrtc(fd, crtc_id);
    IBUG("[IntelHD] drmModeGetCrtc = %p\n", (APTR)*selectedcrtc);
    if (!(*selectedcrtc))
    {
        intellog("[IntelHD] Not able to get crtc information\n");
        drmModeFreeConnector(*selectedconnector);
        *selectedconnector = NULL;
        drmModeFreeResources(drmmode);
        return FALSE;
    }
    
    drmModeFreeResources(drmmode);
    return TRUE;
}

#include <stdio.h>

static struct TagItem *HIDDIntelHDCreateSyncTagsFromConnector(OOP_Class *cl, drmModeConnectorPtr connector)
{
    struct TagItem *syncs = NULL;
    ULONG modescount = connector->count_modes;
    ULONG i;
    
    if (modescount == 0)
        return NULL;
        
    syncs = HIDDIntelHDAlloc(sizeof(struct TagItem) * (modescount + 1));
    
    for (i = 0; i < modescount; i++)
    {
        struct TagItem *sync = HIDDIntelHDAlloc(sizeof(struct TagItem) * 15);
        LONG j = 0;
        
        drmModeModeInfoPtr mode = &connector->modes[i];

        sync[j].ti_Tag = aHidd_Sync_PixelClock;     sync[j++].ti_Data = mode->clock;
        sync[j].ti_Tag = aHidd_Sync_HDisp;          sync[j++].ti_Data = mode->hdisplay;
        sync[j].ti_Tag = aHidd_Sync_HSyncStart;     sync[j++].ti_Data = mode->hsync_start;
        sync[j].ti_Tag = aHidd_Sync_HSyncEnd;       sync[j++].ti_Data = mode->hsync_end;
        sync[j].ti_Tag = aHidd_Sync_HTotal;         sync[j++].ti_Data = mode->htotal;
        sync[j].ti_Tag = aHidd_Sync_HMin;           sync[j++].ti_Data = mode->hdisplay;
        sync[j].ti_Tag = aHidd_Sync_HMax;           sync[j++].ti_Data = MAX_BITMAP_WIDTH;

        sync[j].ti_Tag = aHidd_Sync_VDisp;          sync[j++].ti_Data = mode->vdisplay;
        sync[j].ti_Tag = aHidd_Sync_VSyncStart;     sync[j++].ti_Data = mode->vsync_start;
        sync[j].ti_Tag = aHidd_Sync_VSyncEnd;       sync[j++].ti_Data = mode->vsync_end;
        sync[j].ti_Tag = aHidd_Sync_VTotal;         sync[j++].ti_Data = mode->vtotal;
        sync[j].ti_Tag = aHidd_Sync_VMin;           sync[j++].ti_Data = mode->vdisplay;
        sync[j].ti_Tag = aHidd_Sync_VMax;           sync[j++].ti_Data = MAX_BITMAP_HEIGHT;
        
        STRPTR syncname = HIDDIntelHDAlloc(32);
        sprintf(syncname, "IG:%dx%d@%d", mode->hdisplay, mode->vdisplay, mode->vrefresh);
        
        sync[j].ti_Tag = aHidd_Sync_Description;    sync[j++].ti_Data = (IPTR)syncname;
        sync[j].ti_Tag = TAG_DONE;                  sync[j++].ti_Data = 0UL;
        
        syncs[i].ti_Tag = aHidd_DMEnum_SyncTags;
        syncs[i].ti_Data = (IPTR)sync;
    }
    
    syncs[modescount].ti_Tag = TAG_DONE;
    syncs[modescount].ti_Data = 0UL;
    
    return syncs;
}

static BOOL HIDDIntelHDShowBitmapForSelectedMode(OOP_Object *bm)
{
    OOP_Class *cl = OOP_OCLASS(bm);
    struct HIDDIntelHDData *gfxdata = NULL;
    struct HIDDIntelHDBitMapData *bmdata = OOP_INST_DATA(cl, bm);
    struct IntelHDCardData *carddata = &(SD(cl)->carddata);
    uint32_t output_ids[] = {0};
    uint32_t output_count = 1;
    IPTR e = (IPTR)NULL;
    OOP_Object *gfx = NULL;
    LONG ret;

    IBUG("[IntelHD] ShowBitmapForSelectedMode: bm=%lux%lu pitch=%lu bpp=%d\n",
        bmdata->drawable.width, bmdata->drawable.height,
        bmdata->pitch, bmdata->drawable.bitsPerPixel);

    LOCK_ENGINE
    LOCK_BITMAP
    
    if (bmdata->fbid == 0)
    {
        UNLOCK_BITMAP
        UNLOCK_ENGINE
        return FALSE;
    }
    
    OOP_GetAttr(bm, aHidd_BitMap_Display, &e);
    OOP_GetAttr((OOP_Object *)e, aHidd_Display_GfxHidd, &e);
    gfx = (OOP_Object *)e;
    gfxdata = OOP_INST_DATA(OOP_OCLASS(gfx), gfx);
    output_ids[0] = ((drmModeConnectorPtr)gfxdata->selectedconnector)->connector_id;

    ret = drmModeSetCrtc(carddata->fd, gfxdata->selectedcrtcid,
            bmdata->fbid, -bmdata->xoffset, -bmdata->yoffset, output_ids,
            output_count, gfxdata->selectedmode);

    if (!ret)
        intelhd_set_mode(carddata, gfxdata->selectedmode, bmdata->pitch,
                       bmdata->drawable.bitsPerPixel);

    UNLOCK_BITMAP
    UNLOCK_ENGINE

    if (ret) return FALSE; else return TRUE;
}

BOOL HIDDIntelHDSwitchToVideoMode(OOP_Object *bm)
{
    OOP_Class *cl = OOP_OCLASS(bm);
    struct HIDDIntelHDBitMapData *bmdata = OOP_INST_DATA(cl, bm);
    OOP_Object *gfx = NULL;
    struct HIDDIntelHDData *gfxdata = NULL;
    struct IntelHDCardData *carddata = &(SD(cl)->carddata);
    LONG i;
    drmModeConnectorPtr selectedconnector = NULL;
    HIDDT_ModeID modeid;

    IBUG("[IntelHD] SwitchToVideoMode: bm=%lux%lu fb=%d\n",
        bmdata->drawable.width, bmdata->drawable.height, bmdata->is_framebuffer);

    if (bmdata->is_framebuffer)
    {
        /* Framebuffer bitmap: display is already active via BIOS mode. */
        return TRUE;
    }

    if (!bmdata->bo || !bmdata->compositor)
        return FALSE;
    OOP_Object *sync;
    OOP_Object *pf;
    IPTR pixel, e;
    IPTR hdisp, vdisp, hstart, hend, htotal, vstart, vend, vtotal;
    LONG ret;

    LOCK_ENGINE

    OOP_GetAttr(bm, aHidd_BitMap_Display, &e);
    OOP_GetAttr((OOP_Object *)e, aHidd_Display_GfxHidd, &e);
    gfx = (OOP_Object *)e;
    gfxdata = OOP_INST_DATA(OOP_OCLASS(gfx), gfx);
    selectedconnector = (drmModeConnectorPtr)gfxdata->selectedconnector;

    if (!selectedconnector)
    {
        UNLOCK_ENGINE
        return FALSE;
    }

    printk(KERN_DEBUG "[IntelHD] HIDDIntelHDSwitchToVideoMode, bm: 0x%p\n", bm);
    
    OOP_GetAttr(bm, aHidd_BitMap_ModeID, &modeid);

    if (modeid == vHidd_ModeID_Invalid)
    {
        printk(KERN_DEBUG "[IntelHD] Invalid ModeID\n");
        UNLOCK_ENGINE
        return FALSE;
    }

    struct pHidd_DMEnum_GetMode __getmodemsg =
    {
        modeID:     modeid,
        syncPtr:    &sync,
        pixFmtPtr:  &pf,
    }, *getmodemsg = &__getmodemsg;

    getmodemsg->mID = OOP_GetMethodID(IID_Hidd_DMEnum, moHidd_DMEnum_GetMode);
    if (SD(cl)->dmenum)
        OOP_DoMethod(SD(cl)->dmenum, (OOP_Msg)getmodemsg);

    OOP_GetAttr(sync, aHidd_Sync_PixelClock,    &pixel);
    OOP_GetAttr(sync, aHidd_Sync_HDisp,         &hdisp);
    OOP_GetAttr(sync, aHidd_Sync_VDisp,         &vdisp);
    OOP_GetAttr(sync, aHidd_Sync_HSyncStart,    &hstart);
    OOP_GetAttr(sync, aHidd_Sync_VSyncStart,    &vstart);
    OOP_GetAttr(sync, aHidd_Sync_HSyncEnd,      &hend);
    OOP_GetAttr(sync, aHidd_Sync_VSyncEnd,      &vend);
    OOP_GetAttr(sync, aHidd_Sync_HTotal,        &htotal);
    OOP_GetAttr(sync, aHidd_Sync_VTotal,        &vtotal);
    
    printk(KERN_DEBUG "[IntelHD] Sync: %ld, %ld, %ld, %ld, %ld, %ld, %ld, %ld, %ld\n",
        pixel, hdisp, hstart, hend, htotal, vdisp, vstart, vend, vtotal);

    printk(KERN_DEBUG "[IntelHD] Connector %d, CRTC %d\n",
        selectedconnector->connector_id, gfxdata->selectedcrtcid);

    gfxdata->selectedmode = NULL;
    for (i = 0; i < selectedconnector->count_modes; i++)
    {
        drmModeModeInfoPtr mode = &selectedconnector->modes[i];
        
        if ((mode->hdisplay == hdisp) && (mode->vdisplay == vdisp) &&
            (mode->hsync_start == hstart) && (mode->vsync_start == vstart) &&
            (mode->hsync_end == hend) && (mode->vsync_end == vend))
        {
            gfxdata->selectedmode = mode;
            break;
        }
    }
    
    if (!gfxdata->selectedmode)
    {
        printk(KERN_DEBUG "[IntelHD] Not able to select mode\n");
        UNLOCK_ENGINE
        return FALSE;
    }

    if (bmdata->fbid == 0)
    {
        ret = drmModeAddFB(carddata->fd, bmdata->drawable.width, bmdata->drawable.height,
                    bmdata->drawable.depth, bmdata->bytesperpixel * 8,
                    bmdata->pitch, bmdata->bo->handle, &bmdata->fbid);
        if (ret)
        {
            printk(KERN_DEBUG "[IntelHD] Not able to add framebuffer\n");
            UNLOCK_ENGINE
            return FALSE;
        }
    }

    if (!HIDDIntelHDShowBitmapForSelectedMode(bm))
    {
        printk(KERN_DEBUG "[IntelHD] Not able to set crtc\n");
        UNLOCK_ENGINE
        return FALSE;        
    }

    HIDDIntelHDShowCursor(gfx, TRUE);

    UNLOCK_ENGINE
    return TRUE;
}

/* PUBLIC METHODS */
OOP_Object *METHOD(IntelHD, Root, New)
{
    IBUG("[IntelHD] Root::New\n");

    if (intelhd_init() < 0)
        return NULL;

    {
        struct TagItem *syncs = NULL;
        drmModeConnectorPtr selectedconnector = NULL;
        drmModeCrtcPtr selectedcrtc = NULL;
        struct IntelHDCardData *carddata = globalcarddataptr;

        BOOL havecrtc = HIDDIntelHDSelectConnectorCrtc(carddata->fd, &selectedconnector, &selectedcrtc);
        IBUG("[IntelHD] SelectConnectorCrtc result=%d connector=%p crtc=%p\n",
            havecrtc, (APTR)selectedconnector, (APTR)selectedcrtc);
        if (havecrtc)
        {
            syncs = HIDDIntelHDCreateSyncTagsFromConnector(cl, selectedconnector);
            IBUG("[IntelHD] CreateSyncTagsFromConnector -> %p\n", (APTR)syncs);
            if (selectedcrtc)
                drmModeFreeCrtc(selectedcrtc);
        }

        carddata->selected_connector = (APTR)selectedconnector;

        struct TagItem sync[] = {
            { aHidd_Sync_PixelClock,    65000 },
            { aHidd_Sync_HDisp,         1024 },
            { aHidd_Sync_HSyncStart,    1048 },
            { aHidd_Sync_HSyncEnd,      1184 },
            { aHidd_Sync_HTotal,        1344 },
            { aHidd_Sync_HMin,          1024 },
            { aHidd_Sync_HMax,          4096 },
            { aHidd_Sync_VDisp,         768 },
            { aHidd_Sync_VSyncStart,    771 },
            { aHidd_Sync_VSyncEnd,      777 },
            { aHidd_Sync_VTotal,        806 },
            { aHidd_Sync_VMin,          768 },
            { aHidd_Sync_VMax,          4096 },
            { aHidd_Sync_Description,   (IPTR)"IG:1024x768@60" },
            { TAG_DONE, 0UL }
        };

        struct TagItem pftags_24bpp[] = {
            { aHidd_PixFmt_RedShift,    8   },
            { aHidd_PixFmt_GreenShift,  16  },
            { aHidd_PixFmt_BlueShift,   24  },
            { aHidd_PixFmt_AlphaShift,  0   },
            { aHidd_PixFmt_RedMask,     0x00ff0000 },
            { aHidd_PixFmt_GreenMask,   0x0000ff00 },
            { aHidd_PixFmt_BlueMask,    0x000000ff },
            { aHidd_PixFmt_AlphaMask,   0x00000000 },
            { aHidd_PixFmt_ColorModel,  vHidd_ColorModel_TrueColor },
            { aHidd_PixFmt_Depth,       24  },
            { aHidd_PixFmt_BytesPerPixel, 4 },
            { aHidd_PixFmt_BitsPerPixel,24  },
            { aHidd_PixFmt_StdPixFmt,   vHidd_StdPixFmt_BGR032 },
            { aHidd_PixFmt_BitMapType,  vHidd_BitMapType_Chunky },
            { TAG_DONE, 0UL }
        };

        struct TagItem pftags_16bpp[] = {
            { aHidd_PixFmt_RedShift,    16  },
            { aHidd_PixFmt_GreenShift,  21  },
            { aHidd_PixFmt_BlueShift,   27  },
            { aHidd_PixFmt_AlphaShift,  0   },
            { aHidd_PixFmt_RedMask,     0x0000f800 },
            { aHidd_PixFmt_GreenMask,   0x000007e0 },
            { aHidd_PixFmt_BlueMask,    0x0000001f },
            { aHidd_PixFmt_AlphaMask,   0x00000000 },
            { aHidd_PixFmt_ColorModel,  vHidd_ColorModel_TrueColor },
            { aHidd_PixFmt_Depth,       16  },
            { aHidd_PixFmt_BytesPerPixel, 2 },
            { aHidd_PixFmt_BitsPerPixel,16  },
            { aHidd_PixFmt_StdPixFmt,   vHidd_StdPixFmt_RGB16_LE },
            { aHidd_PixFmt_BitMapType,  vHidd_BitMapType_Chunky },
            { TAG_DONE, 0UL }
        };

        struct TagItem modetags[] = {
            { aHidd_DMEnum_PixFmtTags, (IPTR)pftags_24bpp },
            { aHidd_DMEnum_PixFmtTags, (IPTR)pftags_16bpp },
            { aHidd_DMEnum_SyncTags,   (IPTR)sync },
            { TAG_DONE, 0UL }
        };

        if (syncs)
        {
            modetags[2].ti_Tag = TAG_MORE;
            modetags[2].ti_Data = (IPTR)syncs;
        }

        struct TagItem mytags[] = {
            { aHidd_Name,         (IPTR)"IntelHD" },
            { aHidd_HardwareName, (IPTR)"IntelHD Gfx" },
            { aHidd_ProducerName, (IPTR)"IntelHD" },
            { aHidd_Gfx_FrameBufferType, vHidd_FrameBuffer_Mirrored },
            { TAG_MORE, (IPTR)msg->attrList }
        };

        struct pRoot_New mymsg;

        mymsg.mID = msg->mID;
        mymsg.attrList = mytags;

        msg = &mymsg;

        IBUG("[IntelHD] calling Gfx super Root::New (displayclass=%p)\n",
            (APTR)SD(cl)->displayclass);
        o = (OOP_Object *)OOP_DoSuperMethod(cl, o, (OOP_Msg)msg);
        IBUG("[IntelHD] Gfx super Root::New -> o=%p\n", (APTR)o);

        if (o)
        {
            struct HIDDIntelHDData *gfxdata = OOP_INST_DATA(cl, o);

            /*
             * We do NOT create a per-driver compositor. Reporting zero
             * composition flags in ModeProperties() makes graphics.library
             * create the generic software compositor (DF_SoftCompose), which
             * handles screen stacking, drags and backdrop correctly (as the
             * VESA driver does). A second custom compositor would fight it.
             */
            gfxdata->compositor = NULL;

            gfxdata->selectedcrtcid = 1;
            gfxdata->selectedmode = NULL;
            gfxdata->selectedconnector = (APTR)selectedconnector;
            gfxdata->cursor = NULL;

            /* Expose the physical display through the ABIv1 Display class. */
            {
                struct TagItem displaytags[] =
                {
                    { aHidd_Display_GfxHidd,  (IPTR)o        },
                    { aHidd_Display_ModeTags, (IPTR)modetags },
                    { TAG_DONE,               0              }
                };

                IBUG("[IntelHD] creating Display object...\n");
                SD(cl)->display = OOP_NewObject(SD(cl)->displayclass, NULL, displaytags);
                IBUG("[IntelHD] Display object=%p\n", (APTR)SD(cl)->display);
                if (SD(cl)->display)
                {
                    OOP_GetAttr(SD(cl)->display, aHidd_Display_DMEnumerator, (IPTR *)&SD(cl)->dmenum);
                    IBUG("[IntelHD] dmenum=%p\n", (APTR)SD(cl)->dmenum);
                }
            }
        }

        IBUG("[IntelHD] Root::New returning %p\n", (APTR)o);
        return o;
    }
}

OOP_Object *METHOD(IntelHDDisplay, Hidd_Display, CreateObject)
{
    struct HIDDIntelHDData *gfxdata = IntelHDDisplayGfxData(o);
    OOP_Object *object = NULL;

    IBUG("[IntelHD] Display::CreateObject cl=%p\n", (APTR)msg->cl);

    if (msg->cl == SD(cl)->basebm)
    {
        struct pHidd_Display_CreateObject mymsg;
        struct TagItem *tag, *tstate = msg->attrList;
        HIDDT_ModeID modeid = vHidd_ModeID_Invalid;
        HIDDT_StdPixFmt stdpf;

        struct TagItem mytags[] =
        {
            { TAG_IGNORE, TAG_IGNORE },  /* [0] Width from mode */
            { TAG_IGNORE, TAG_IGNORE },  /* [1] Height from mode */
            { TAG_IGNORE, TAG_IGNORE },  /* [2] ClassPtr */
            { TAG_IGNORE, TAG_IGNORE },  /* [3] Align for plane */
            { aHidd_BitMap_Display, (IPTR)o },  /* [4] the display this bitmap belongs to */
            { TAG_MORE, (IPTR)msg->attrList }  /* [5] */
        };

        while ((tag = NextTagItem(&tstate)))
        {
            if (tag->ti_Tag == aHidd_BitMap_ModeID)
            {
                modeid = (HIDDT_ModeID)tag->ti_Data;
                break;
            }
        }

        if (vHidd_ModeID_Invalid != modeid)
        {
            mytags[2].ti_Tag = aHidd_BitMap_ClassPtr;
            mytags[2].ti_Data = (IPTR)SD(cl)->bmclass;

            {
                OOP_Object *sync = NULL, *pf_temp = NULL;
                struct pHidd_DMEnum_GetMode gm;
                gm.mID = OOP_GetMethodID(IID_Hidd_DMEnum, moHidd_DMEnum_GetMode);
                gm.modeID = modeid;
                gm.syncPtr = &sync;
                gm.pixFmtPtr = &pf_temp;
                if (SD(cl)->dmenum)
                    OOP_DoMethod(SD(cl)->dmenum, (OOP_Msg)&gm);
                if (sync)
                {
                    mytags[0].ti_Tag = aHidd_BitMap_Width;
                    OOP_GetAttr(sync, aHidd_Sync_HDisp, &mytags[0].ti_Data);
                    mytags[1].ti_Tag = aHidd_BitMap_Height;
                    OOP_GetAttr(sync, aHidd_Sync_VDisp, &mytags[1].ti_Data);
                }
            }
        }

        tstate = msg->attrList;
        while ((tag = NextTagItem(&tstate)))
        {
            if (tag->ti_Tag == aHidd_BitMap_StdPixFmt)
            {
                stdpf = (HIDDT_StdPixFmt)tag->ti_Data;
                break;
            }
        }

        if (vHidd_StdPixFmt_Plane == stdpf)
        {
            mytags[3].ti_Tag = aHidd_BitMap_Align;
            mytags[3].ti_Data = 32;
        }
        
        mymsg.mID = msg->mID;
        mymsg.cl = msg->cl;
        mymsg.attrList = mytags;

        IBUG("[IntelHD] CreateObject modeid=%lu calling super...\n", (unsigned long)modeid);
        object = (OOP_Object *)OOP_DoSuperMethod(cl, o, (OOP_Msg)&mymsg);
        IBUG("[IntelHD] CreateObject super -> object=%p\n", (APTR)object);

        if (object)
        {
            tstate = msg->attrList;
            while ((tag = NextTagItem(&tstate)))
            {
                if (tag->ti_Tag == aHidd_BitMap_FrameBuffer && tag->ti_Data)
                {
                    gfxdata->framebuffer = object;
                    break;
                }
            }
        }
    }
    else if (msg->cl == SD(cl)->basei2c)
    {
        /* Expose the i2c bus object */
    }
    else if (SD(cl)->basegallium && (msg->cl == SD(cl)->basegallium))
    {
        /* Create the gallium 3D driver object */
        object = OOP_NewObject(NULL, CLID_Hidd_Gallium_IntelHD, msg->attrList);
    }
    else
        object = (OOP_Object *)OOP_DoSuperMethod(cl, o, (OOP_Msg)msg);

    return object;
}

VOID METHOD(IntelHD, Hidd_Gfx, CopyBox)
{
    OOP_Class *srcclass = OOP_OCLASS(msg->src);
    OOP_Class *destclass = OOP_OCLASS(msg->dest);

    if (IS_INTEL_BM_CLASS(srcclass) && IS_INTEL_BM_CLASS(destclass))
    {
        struct HIDDIntelHDBitMapData *srcdata = OOP_INST_DATA(srcclass, msg->src);
        struct HIDDIntelHDBitMapData *destdata = OOP_INST_DATA(destclass, msg->dest);
        struct IntelHDCardData *carddata = &(SD(cl)->carddata);
        APTR srcbuf, destbuf;

        LOCK_ENGINE

        LOCK_MULTI_BITMAP
        LOCK_BITMAP_BM(srcdata)
        LOCK_BITMAP_BM(destdata)
        UNLOCK_MULTI_BITMAP

        if (!srcdata->is_framebuffer && !srcdata->bo->virtual)
            drm_intel_gem_bo_map_gtt(srcdata->bo);

        if (!destdata->is_framebuffer && !destdata->bo->virtual)
            drm_intel_gem_bo_map_gtt(destdata->bo);

        srcbuf = BM_VIRTUAL(srcdata);
        destbuf = BM_VIRTUAL(destdata);

        if (srcbuf && destbuf)
        {
            LONG sx = msg->srcX;
            LONG sy = msg->srcY;
            LONG dx = msg->destX;
            LONG dy = msg->destY;
            LONG w = msg->width;
            LONG h = msg->height;
            UBYTE srcbpp = srcdata->bytesperpixel;
            UBYTE dstbpp = destdata->bytesperpixel;

            if (destdata->is_framebuffer)
            {
                ULONG dstpitch = carddata->gtt_fb_pitch ?
                                 carddata->gtt_fb_pitch : destdata->pitch;
                ULONG scrw = dstpitch / dstbpp;
                if (carddata->scanout_w && carddata->scanout_h &&
                    (carddata->scanout_w != srcdata->drawable.width ||
                     carddata->scanout_h != srcdata->drawable.height))
                {
                    LONG ox = (LONG)carddata->scanout_x;
                    LONG oy = (LONG)carddata->scanout_y;
                    LONG dw = (LONG)carddata->scanout_w;
                    LONG dh = (LONG)carddata->scanout_h;

                    if (ox < 0) { dw += ox; ox = 0; }
                    if (oy < 0) { dh += oy; oy = 0; }
                    if (ox + dw > (LONG)scrw) dw = (LONG)scrw - ox;

                    if (dw > 0 && dh > 0)
                        intelhd_scale_copy(
                            (APTR)((IPTR)destbuf + oy * dstpitch + ox * dstbpp),
                            dstpitch, srcbuf, srcdata->pitch,
                            (ULONG)dw, (ULONG)dh,
                            srcdata->drawable.width, srcdata->drawable.height,
                            srcbpp);
                    __asm__ __volatile__("mfence" ::: "memory");
                }
                else
                {
                    LONG scrh = carddata->scanout_h ?
                                (LONG)carddata->scanout_h :
                                (LONG)srcdata->drawable.height;

                    dx += (LONG)carddata->scanout_x;
                    dy += (LONG)carddata->scanout_y;

                    if (dx < 0) { sx -= dx; w += dx; dx = 0; }
                    if (dy < 0) { sy -= dy; h += dy; dy = 0; }
                    if (dx + w > (LONG)scrw)
                        w = (LONG)scrw - dx;
                    if (dy + h > scrh)
                        h = scrh - dy;

                    if (sx < 0) { dx -= sx; w += sx; sx = 0; }
                    if (sy < 0) { dy -= sy; h += sy; sy = 0; }
                    if (sx + w > (LONG)srcdata->drawable.width)
                        w = (LONG)srcdata->drawable.width - sx;
                    if (sy + h > (LONG)srcdata->drawable.height)
                        h = (LONG)srcdata->drawable.height - sy;

                    if (w > 0 && h > 0)
                    {
                        LONG y;
                        for (y = 0; y < h; y++)
                        {
                            intelhd_fast_copy(
                                (APTR)((IPTR)destbuf +
                                       (IPTR)(dy + y) * dstpitch +
                                       (IPTR)dx * dstbpp),
                                (APTR)((IPTR)srcbuf +
                                       (IPTR)(sy + y) * srcdata->pitch +
                                       (IPTR)sx * srcbpp),
                                (ULONG)w * dstbpp);
                        }
                        __asm__ __volatile__("mfence" ::: "memory");
                    }
                }
            }
            else
            {
                LONG y, ystart, yend, ystep;
                BOOL overlap;

                /* Clamp to the destination bitmap. */
                if (dx < 0) { sx -= dx; w += dx; dx = 0; }
                if (dy < 0) { sy -= dy; h += dy; dy = 0; }
                if (dx + w > (LONG)destdata->drawable.width)
                    w = (LONG)destdata->drawable.width - dx;
                if (dy + h > (LONG)destdata->drawable.height)
                    h = (LONG)destdata->drawable.height - dy;

                /* Clamp to the source bitmap. */
                if (sx < 0) { dx -= sx; w += sx; sx = 0; }
                if (sy < 0) { dy -= sy; h += sy; sy = 0; }
                if (sx + w > (LONG)srcdata->drawable.width)
                    w = (LONG)srcdata->drawable.width - sx;
                if (sy + h > (LONG)srcdata->drawable.height)
                    h = (LONG)srcdata->drawable.height - sy;

                if (w > 0 && h > 0)
                {
                    overlap = (srcbuf == destbuf);

                    if (overlap && (sy < dy))
                    {
                        /* Content moves down: iterate rows bottom-to-top */
                        ystart = h - 1;
                        yend = -1;
                        ystep = -1;
                    }
                    else
                    {
                        ystart = 0;
                        yend = h;
                        ystep = 1;
                    }

                    for (y = ystart; y != yend; y += ystep)
                    {
                        APTR srcrow = (APTR)((IPTR)srcbuf +
                                             (IPTR)(sy + y) * srcdata->pitch +
                                             (IPTR)sx * srcbpp);
                        APTR dstrow = (APTR)((IPTR)destbuf +
                                             (IPTR)(dy + y) * destdata->pitch +
                                             (IPTR)dx * dstbpp);

                        if (overlap)
                            memmove(dstrow, srcrow, (size_t)w * dstbpp);
                        else
                            CopyMem(srcrow, dstrow, w * dstbpp);
                    }
                }
            }
        }

        UNLOCK_BITMAP_BM(destdata);
        UNLOCK_BITMAP_BM(srcdata);

        UNLOCK_ENGINE
        return;
    }

    OOP_DoSuperMethod(cl, o, (OOP_Msg)msg);
}

VOID METHOD(IntelHD, Root, Get)
{
    ULONG idx;

    if (IS_GFX_ATTR(msg->attrID, idx))
    {
        switch (idx)
        {
        case aoHidd_Gfx_FrameBufferType:
            *msg->storage = (IPTR)vHidd_FrameBuffer_Mirrored;
            return;
        case aoHidd_Gfx_SupportsHWCursor:
            *msg->storage = (IPTR)FALSE;
            return;
        case aoHidd_Gfx_DisplayDefault:
            *msg->storage = (IPTR)SD(cl)->display;
            return;
        case aoHidd_Gfx_DriverName:
            *msg->storage = (IPTR)"IntelHD";
            return;
        case aoHidd_Gfx_SupportsDisplayChange:
            *msg->storage = (IPTR)FALSE;
            return;
        case aoHidd_Gfx_MemoryAttribs:
            {
                struct IntelHDCardData *carddata = &(SD(cl)->carddata);
                struct TagItem *matstate = (struct TagItem *)msg->storage;
                if (matstate)
                {
                    struct TagItem *matag;
                    while ((matag = NextTagItem(&matstate)))
                    {
                        switch(matag->ti_Tag)
                        {
                            case tHidd_Gfx_MemTotal:
                                matag->ti_Data = carddata->gtt_aperture_size;
                                break;
                            case tHidd_Gfx_MemAddressableTotal:
                                matag->ti_Data = carddata->gtt_map_size ?
                                                  carddata->gtt_map_size :
                                                  carddata->gtt_aperture_size;
                                break;
                        }
                    }
                }
            }
            return;
        }
    }

    OOP_DoSuperMethod(cl, o, (OOP_Msg)msg);
}

VOID METHOD(IntelHD, Root, Set)
{
    OOP_DoSuperMethod(cl, o, (OOP_Msg)msg);
}

ULONG METHOD(IntelHDDisplay, Hidd_Display, ShowViewPorts)
{
    /*
     * No hardware screen composition: return FALSE so graphics.library asks
     * the display's compositor (ComposeViewPorts), which drives Show() and
     * the bitmap UpdateRect() mirroring.
     */
    return (ULONG)OOP_DoSuperMethod(cl, o, (OOP_Msg)msg);
}

#if AROS_BIG_ENDIAN
#define Machine_ARGB32 vHidd_StdPixFmt_ARGB32
#else
#define Machine_ARGB32 vHidd_StdPixFmt_BGRA32
#endif

BOOL METHOD(IntelHDDisplay, Hidd_Display, SetCursorShape)
{
    /* No usable hardware cursor yet (DRM cursor ioctl is a stub): use the
       base Display class software pointer. */
    return (BOOL)OOP_DoSuperMethod(cl, o, (OOP_Msg)msg);
}

BOOL METHOD(IntelHDDisplay, Hidd_Display, SetCursorPos)
{
    return (BOOL)OOP_DoSuperMethod(cl, o, (OOP_Msg)msg);
}

VOID METHOD(IntelHDDisplay, Hidd_Display, SetCursorVisible)
{
    OOP_DoSuperMethod(cl, o, (OOP_Msg)msg);
}

static struct HIDD_ModeProperties modeprops =
{
    0,
    0,
    0
};

ULONG METHOD(IntelHDDisplay, Hidd_Display, ModeProperties)
{
    ULONG len = msg->propsLen;

    IBUG("[IntelHD] Display::ModeProperties id=%lu len=%lu\n",
        (unsigned long)msg->modeID, (unsigned long)len);

    if (len > sizeof(modeprops))
        len = sizeof(modeprops);
    CopyMem(&modeprops, msg->props, len);

    return len;
}

VOID METHOD(IntelHDDisplay, Hidd_Display, NominalDimensions)
{
    /*
     * graphics.library's BestModeIDA uses these as the "dream" resolution of
     * the display. Returning a hardcoded 1024x768 makes it pick 1024x768 even
     * when the connector's preferred mode is something else (e.g. a passive
     * DP->HDMI sink whose BIOS mode is 1920x1080). Report the actual preferred
     * mode (EDID, else the BIOS-timing override) so the default screen matches
     * what the sink supports.
     */
    ULONG w = 1024, h = 768;

    IBUG("[IntelHD] Display::NominalDimensions\n");

    if (arosdrm_get_preferred_mode(&w, &h))
    {
        if (w < 320) w = 1024;
        if (h < 200) h = 768;
    }

    if (msg->width)
        *(msg->width) = w;
    if (msg->height)
        *(msg->height) = h;
    if (msg->depth)
        *(msg->depth) = 24;
}
