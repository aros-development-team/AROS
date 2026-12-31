/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    Host test of the mode selection in nvgfx.hidd. The driver's own code makes
    the sync descriptions from the connector's modes, and later finds the mode
    again from the sync object of a screen. Every mode offered has to come
    back with its own timing, also when others share its size and sync.
    Run with "make check", or "make check-sanitize" for ASan and UBSan.
*/

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* What the two functions use of AROS and libdrm */
typedef int32_t LONG;
typedef uint32_t ULONG;
typedef uintptr_t IPTR;
typedef int BOOL;
typedef void VOID, *APTR;
typedef char *STRPTR;
typedef IPTR HIDDT_ModeID;
typedef IPTR OOP_Object;
#define TRUE  1
#define FALSE 0

struct TagItem { IPTR ti_Tag, ti_Data; };
#define TAG_DONE 0

typedef struct
{
    uint32_t clock;
    uint16_t hdisplay, hsync_start, hsync_end, htotal, hskew;
    uint16_t vdisplay, vsync_start, vsync_end, vtotal, vscan;
    uint32_t vrefresh, flags, type;
    char name[32];
} drmModeModeInfo, *drmModeModeInfoPtr;
#define DRM_MODE_TYPE_PREFERRED (1 << 3)

typedef struct
{
    uint32_t connector_id;
    int count_modes;
    drmModeModeInfoPtr modes;
} drmModeConnector, *drmModeConnectorPtr;

enum
{
    aHidd_Sync_PixelClock = 1, aHidd_Sync_HDisp, aHidd_Sync_HSyncStart, aHidd_Sync_HSyncEnd, aHidd_Sync_HTotal,
    aHidd_Sync_HMin, aHidd_Sync_HMax, aHidd_Sync_VDisp, aHidd_Sync_VSyncStart, aHidd_Sync_VSyncEnd,
    aHidd_Sync_VTotal, aHidd_Sync_VMin, aHidd_Sync_VMax, aHidd_Sync_Description, aHidd_DMEnum_SyncTags,
    aHidd_BitMap_Display, aHidd_Display_GfxHidd, aHidd_BitMap_ModeID
};
#define vHidd_ModeID_Invalid ((HIDDT_ModeID)-1)
#define MAX_BITMAP_WIDTH  4096
#define MAX_BITMAP_HEIGHT 4096

struct nouveau_device { int dummy; };
struct CardData { struct nouveau_device *dev; };
struct HIDDNVGfxStaticData { struct CardData carddata; OOP_Object *dmenum; };
struct HIDDNVGfxBitMapData { int dummy; };
struct HIDDNVGfxData { APTR selectedconnector, selectedmode; ULONG selectedcrtcid; };
typedef struct HIDDNVGfxStaticData OOP_Class;

static OOP_Class class;
static struct HIDDNVGfxData gfxdata_store;
static struct TagItem *screen_sync;     /* the sync object of the screen */
static int nouveau_shutting_down, shown;

#define OOP_OCLASS(o)          (&class)
#define OOP_INST_DATA(cl, o)   ((void *)&gfxdata_store)
#define SD(cl)                 (cl)
#define LOCK_ENGINE
#define UNLOCK_ENGINE
#define D(x)
#define nvlog(...)             do { } while (0)

static APTR HIDDNVGfxAlloc(ULONG size)
{
    APTR memory = calloc(1, size);

    if (!memory)
        abort();
    return memory;
}

static void OOP_GetAttr(OOP_Object *o, IPTR attr, IPTR *storage)
{
    struct TagItem *tag;

    *storage = 0;
    if (o == (OOP_Object *)screen_sync)
        for (tag = screen_sync; tag->ti_Tag != TAG_DONE; tag++)
            if (tag->ti_Tag == attr)
                *storage = tag->ti_Data;
}

static void HIDD_DMEnum_GetMode(OOP_Object *dmenum, HIDDT_ModeID id, OOP_Object **sync, OOP_Object **pixfmt)
{
    *sync = (OOP_Object *)screen_sync;
    *pixfmt = NULL;
}

static BOOL HIDDNVGfxEnsureFB(OOP_Object *bm) { return TRUE; }
static BOOL HIDDNVGfxShowBitmapForSelectedMode(OOP_Object *bm) { shown++; return TRUE; }
static VOID HIDDNVGfxShowCursor(OOP_Object *gfx, BOOL visible) { }

BOOL HIDDNVGfxSwitchToVideoMode(OOP_Object *bm);
#include "modes.inc"
#include "switch.inc"

/* clock, horizontal and vertical timing, rate, type; sorted as the kernel does */
static const drmModeModeInfo offered[] =
{
    { 594000, 3840, 4016, 4104, 4400, 0, 2160, 2168, 2178, 2250, 0, 60, 5, 0x40 },
    { 593407, 3840, 4016, 4104, 4400, 0, 2160, 2168, 2178, 2250, 0, 60, 5, 0x40 },  /* 59.94Hz */
    { 297000, 3840, 4016, 4104, 4400, 0, 2160, 2168, 2178, 2250, 0, 30, 5, 0x40 },
    { 296703, 3840, 4016, 4104, 4400, 0, 2160, 2168, 2178, 2250, 0, 30, 5, 0x40 },  /* 29.97Hz */
    { 148352, 1920, 2008, 2052, 2200, 0, 1080, 1084, 1089, 1125, 0, 60, 5, 0x40 },  /* 59.94Hz comes first */
    { 148500, 1920, 2008, 2052, 2200, 0, 1080, 1084, 1089, 1125, 0, 60, 5, 0x48 },
    { 148500, 1920, 2008, 2052, 2640, 0, 1080, 1084, 1089, 1125, 0, 50, 5, 0x40 },  /* only htotal */
    { 148500, 1920, 2008, 2052, 2200, 0, 1080, 1084, 1089, 1350, 0, 50, 5, 0x40 },  /* only vtotal */
    {  65000, 1024, 1048, 1184, 1344, 0,  768,  771,  777,  806, 0, 60, 10, 0x40 },
};
#define COUNT (int)(sizeof(offered) / sizeof(offered[0]))

static int checks, failed;

static void check(int ok, const char *what, const drmModeModeInfo *want)
{
    drmModeModeInfoPtr got = gfxdata_store.selectedmode;

    checks++;
    if (ok)
        return;
    failed++;
    printf("FAILED %s: want %ux%u %u kHz, totals %u %u", what, want->hdisplay, want->vdisplay, want->clock,
           want->htotal, want->vtotal);
    if (got)
        printf(", got %u kHz, totals %u %u", got->clock, got->htotal, got->vtotal);
    printf("\n");
}

static struct TagItem *tag(struct TagItem *sync, IPTR which)
{
    while (sync->ti_Tag != which)
        sync++;
    return sync;
}

int main(void)
{
    drmModeModeInfo modes[COUNT];
    drmModeConnector connector = { 1, COUNT, modes };
    struct TagItem *syncs;
    OOP_Object bm = 0;
    IPTR old;
    int i, j;

    memcpy(modes, offered, sizeof(modes));
    gfxdata_store.selectedconnector = &connector;
    syncs = HIDDNVGfxCreateSyncTagsFromConnector(&class, &connector);

    /* the list was put in order: it still holds every mode */
    for (i = 0; i < COUNT; i++)
    {
        for (j = 0; j < COUNT && memcmp(&modes[j], &offered[i], sizeof(modes[j])); j++)
            ;
        check(j < COUNT, "list", &offered[i]);
    }

    /* each entry sets the mode it was made from */
    for (i = 0; i < COUNT; i++)
    {
        screen_sync = (struct TagItem *)syncs[i].ti_Data;
        shown = 0;
        check(HIDDNVGfxSwitchToVideoMode(&bm) && shown == 1 && gfxdata_store.selectedmode == &modes[i],
              "selection", &modes[i]);
    }

    /* a clock no mode has: a mode of the same size and sync, as before */
    screen_sync = (struct TagItem *)syncs[0].ti_Data;
    old = tag(screen_sync, aHidd_Sync_PixelClock)->ti_Data;
    tag(screen_sync, aHidd_Sync_PixelClock)->ti_Data = old + 5000000;
    shown = 0;
    check(HIDDNVGfxSwitchToVideoMode(&bm) && shown == 1 && gfxdata_store.selectedmode == &modes[0],
          "changed clock", &modes[0]);
    tag(screen_sync, aHidd_Sync_PixelClock)->ti_Data = old;

    /* another sync: no mode, and nothing is shown */
    tag(screen_sync, aHidd_Sync_HSyncStart)->ti_Data++;
    shown = 0;
    check(!HIDDNVGfxSwitchToVideoMode(&bm) && shown == 0 && !gfxdata_store.selectedmode, "changed sync", &modes[0]);

    for (i = 0; i < COUNT; i++)
    {
        screen_sync = (struct TagItem *)syncs[i].ti_Data;
        free((void *)tag(screen_sync, aHidd_Sync_Description)->ti_Data);
        free(screen_sync);
    }
    free(syncs);

    printf("%d checks, %d failed\n", checks, failed);
    return failed != 0;
}
