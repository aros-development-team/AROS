/*
    Copyright (C) 1995-2026, The AROS Development Team. All rights reserved.
*/

#include <aros/debug.h>
#include <cybergraphx/cybergraphics.h>
#include <hidd/gfx.h>
#include <hidd/hidd.h>
#include <graphics/driver.h>
#include <graphics/sprite.h>
#include <intuition/intuition.h>
#include <intuition/intuitionbase.h>
#include <intuition/classes.h>
#include <intuition/classusr.h>
#include <intuition/monitorclass.h>

#include <proto/alib.h>
#include <proto/exec.h>
#include <proto/intuition.h>
#include <proto/graphics.h>
#include <proto/oop.h>
#include <proto/utility.h>

#include <stddef.h>

#include "intuition_intern.h"
#include "monitorclass_intern.h"
#include "monitorclass_private.h"

/*
 * The slot of IMonitorNode.neighbour[] that belongs to one of the attributes
 * MA_TopLeftMonitor ... MA_BottomRightMonitor. Each named member has to be
 * the slot of its attribute.
 */
#define NEIGHBOUR(attr)     neighbour[(attr) - MA_TopLeftMonitor]

#define CHECK_NEIGHBOUR(attr, member)                                       \
    _Static_assert(offsetof(struct IMonitorNode, member) ==                 \
                   offsetof(struct IMonitorNode, NEIGHBOUR(attr)), #attr)

CHECK_NEIGHBOUR(MA_TopLeftMonitor,      topleft);
CHECK_NEIGHBOUR(MA_TopMiddleMonitor,    topmiddle);
CHECK_NEIGHBOUR(MA_TopRightMonitor,     topright);
CHECK_NEIGHBOUR(MA_MiddleLeftMonitor,   middleleft);
CHECK_NEIGHBOUR(MA_MiddleRightMonitor,  middleright);
CHECK_NEIGHBOUR(MA_BottomLeftMonitor,   bottomleft);
CHECK_NEIGHBOUR(MA_BottomMiddleMonitor, bottommiddle);
CHECK_NEIGHBOUR(MA_BottomRightMonitor,  bottomright);

/*i***************************************************************************

    NAME
        --background_monitorclass--

    LOCATION
        MONITORCLASS

    NOTES
        In AROS display drivers have associated BOOPSI objects of MONITORCLASS
        class. This class provides information about relative physical
        placement of monitors in user's workspace as well as some additional
        properties.

        MONITORCLASS is a pseudo-name. This class is in fact private to the
        system and does not have a public ID. The user can't create objects of
        this class manually.

        This class is fully compatible with MorphOS starting from v2.6.

*****************************************************************************/

Object *DisplayDriverNotify(APTR obj, BOOL add, struct IntuitionBase *IntuitionBase)
{
    D(bug("[Monitor] %s()\n", __func__));
    if (add)
    {
        Object *mon = NewObject(GetPrivIBase(IntuitionBase)->monitorclass, NULL, MA_MonitorHandle, obj, TAG_DONE);

        D(bug("[Monitor] %s: Monitor object 0x%p\n", __func__, mon));
        if (mon) {
            /* Install default mouse pointer on the new monitor */
            Object *ptr = GetPrivIBase(IntuitionBase)->DefaultPointer;

            if (ptr) {
                struct msSetPointerShape pmsg;
                pmsg.MethodID = MM_SetPointerShape;
                GetAttr(POINTERA_SharedPointer, ptr, (IPTR *)&pmsg.pointer);
                DoMethodA(mon, &pmsg);
            }
        }

        return mon;
    }
    else
    {
        DisposeObject(obj);
        return NULL;
    }
}

/*i**************************************************************************/

static void SetPointerPos(struct IMonitorNode *data, struct IntuitionBase *IntuitionBase)
{
    OOP_MethodID HiddGfxBase = GetPrivIBase(IntuitionBase)->ib_HiddGfxBase;
    OOP_MethodID HiddDisplayBase = GetPrivIBase(IntuitionBase)->ib_HiddDisplayBase;
    OOP_MethodID HiddDMEnumBase = GetPrivIBase(IntuitionBase)->ib_HiddDMEnumBase;
    ULONG x = data->mouseX;
    ULONG y = data->mouseY;

    DEBUG_POINTER(
      bug("[Monitor] %s(%d, %d)\n", __func__, x, y);
      bug("[Monitor] %s: pointer @ 0x%p\n", __func__, data->pointer);
     )
    if (data->pointer)
    {
        /* Update sprite position, just for backwards compatibility */
        data->pointer->sprite->es_SimpleSprite.x = x;
        data->pointer->sprite->es_SimpleSprite.y = y;
    }

    DEBUG_POINTER(bug("[Monitor] %s: Physical co-ordinates %d,%d\n", __func__, x, y);)

    HIDD_Display_SetCursorPos(data->handle->display, x, y);
}

/*i**************************************************************************/

static void ActivationHandler(Object *mon, OOP_Object *bitmap)
{
    Class *cl = OCLASS(mon);
    struct IntuitionBase *IntuitionBase = (struct IntuitionBase *)cl->cl_UserData;
    struct Library *OOPBase = GetPrivIBase(IntuitionBase)->OOPBase;
    OOP_AttrBase HiddBitMapAttrBase = GetPrivIBase(IntuitionBase)->HiddBitMapAttrBase;
    struct TagItem tags[] =
    {
        {aHidd_BitMap_Focus,    TRUE                   },
        {TAG_DONE,              0                      }
    };

    DEBUG_ACTIVATESCREEN(
      bug("[Monitor] %s()\n", __func__);
      bug("[Monitor] %s: IntuitionBase @ 0x%p\n", __func__, IntuitionBase);
      bug("[Monitor] %s: OOPBase @ 0x%p\n", __func__, OOPBase);
      bug("[Monitor] %s: bitmap @ 0x%p\n", __func__, bitmap);
      bug("[Monitor] %s: HiddBitMapAttrBase = %d\n", __func__, HiddBitMapAttrBase);
     )

    /* NewMonitor will be picked up by input handler when the next event arrives, so no signals etc */
    GetPrivIBase(IntuitionBase)->NewMonitor = mon;
    if (bitmap)
        OOP_SetAttrs(bitmap, tags);
}

static void DisplayChangeHandler(Object *mon, IPTR changetype, void *changedata)
{
    Class *cl = OCLASS(mon);
    struct IMonitorNode *data = INST_DATA(cl, mon);

    D(bug("[Monitor] %s()\n", __func__);)

    switch (changetype)
    {
        case vHidd_Gfx_DisplayChange_State:
            {
                struct HIDD_DisplayStateData *dstate = (struct HIDD_DisplayStateData *)changedata;
                D(bug("[Monitor] %s: state data @ 0x%p\n", __func__, dstate);)
            }
            break;
        case vHidd_Gfx_DisplayChange_Characteristics:
            {
                struct HIDD_DisplayCharacteristicData *dchardata = (struct HIDD_DisplayCharacteristicData *)changedata;
                D(bug("[Monitor] %s: characteristic data @ 0x%p\n", __func__, dchardata);)
                if ((data->FBBounds.MinX != dchardata->dBounds.MinX) ||
                    (data->FBBounds.MaxX != dchardata->dBounds.MaxX) ||
                    (data->FBBounds.MinY != dchardata->dBounds.MinY) ||
                    (data->FBBounds.MaxY != dchardata->dBounds.MaxY))
                {
                    data->FBBounds.MinX = dchardata->dBounds.MinX;
                    data->FBBounds.MaxX = dchardata->dBounds.MaxX;
                    data->FBBounds.MinY = dchardata->dBounds.MinY;
                    data->FBBounds.MaxY = dchardata->dBounds.MaxY;
                    D(bug("[Monitor] %s: display bounds adjusted\n", __func__);)
                }
            }
            break;
    }
}

/*i**************************************************************************/

static void ResetGamma(struct IMonitorNode *data)
{
    data->active_r = &data->gamma[GAMMA_R];
    data->active_g = &data->gamma[GAMMA_G];
    data->active_b = &data->gamma[GAMMA_B];
}

Object *MonitorClass__OM_NEW(Class *cl, Object *o, struct opSet *msg)
{
    struct IntuitionBase *IntuitionBase = (struct IntuitionBase *)cl->cl_UserData;
    struct Library *UtilityBase = GetPrivIBase(IntuitionBase)->UtilityBase;
    struct Library *OOPBase = GetPrivIBase(IntuitionBase)->OOPBase;
    OOP_AttrBase HiddAttrBase = GetPrivIBase(IntuitionBase)->HiddAttrBase;
    OOP_MethodID HiddGfxBase = GetPrivIBase(IntuitionBase)->ib_HiddGfxBase;
    OOP_MethodID HiddDisplayBase = GetPrivIBase(IntuitionBase)->ib_HiddDisplayBase;
    OOP_MethodID HiddDMEnumBase = GetPrivIBase(IntuitionBase)->ib_HiddDMEnumBase;
    OOP_AttrBase HiddGfxAttrBase = GetPrivIBase(IntuitionBase)->HiddGfxAttrBase;
    OOP_AttrBase HiddDisplayAttrBase = GetPrivIBase(IntuitionBase)->HiddDisplayAttrBase;
    OOP_AttrBase HiddDMEnumAttrBase = GetPrivIBase(IntuitionBase)->HiddDMEnumAttrBase;
    OOP_AttrBase HiddPixFmtAttrBase = GetPrivIBase(IntuitionBase)->HiddPixFmtAttrBase;
    struct MonitorHandle *handle = (struct MonitorHandle *)GetTagData(MA_MonitorHandle, 0, msg->ops_AttrList);
    HIDDT_ModeID mode = vHidd_ModeID_Invalid;
    struct IMonitorNode *data;
    OOP_Object *sync, *pixfmt, *dmenum;
    /* Tags order is important because CallBackData needs to be set before
       function pointer. Otherwise the function can be called with a wrong
       pointer. */
    struct TagItem tags[] =
    {
        {aHidd_Gfx_ActiveCallBackData,          0                           },
        {aHidd_Gfx_ActiveCallBack,              (IPTR)ActivationHandler     },
        {aHidd_Gfx_DisplayChangeCallBackData,   0                           },
        {aHidd_Gfx_DisplayChangeCallBack,       (IPTR)DisplayChangeHandler  },
        {TAG_DONE,                              0                           }
    };

    D(bug("[Monitor] %s()\n", __func__));

    if (!handle)
        return NULL;

    o = (Object *)DoSuperMethodA(cl, o, (Msg)msg);
    if (!o)
        return NULL;

    data = INST_DATA(cl, o);

    data->handle = handle;

    OOP_GetAttr(handle->display, aHidd_Display_DMEnumerator, (IPTR *)&dmenum);

#if USE_FAST_DISPLAYTOBMCOORDS
    data->displaytobmcoords = OOP_GetMethod(handle->display, HiddDisplayBase + moHidd_Display_DisplayToBMCoords, &data->displaytobmcoords_Class);
#endif
#if USE_FAST_BMTODISPLAYCOORDS
    data->bmtodisplaycoords = OOP_GetMethod(handle->display, HiddDisplayBase + moHidd_Display_BMToDisplayCoords, &data->bmtodisplaycoords_Class);
#endif

    /* We can't list driver's pixelformats, we can list only modes. This does not harm however,
       just some pixelformats will be processed more than once */
    while ((mode = HIDD_DMEnum_NextModeID(dmenum, mode, &sync, &pixfmt)) != vHidd_ModeID_Invalid)
    {
        IPTR cgxpf;

        OOP_GetAttr(pixfmt, aHidd_PixFmt_CgxPixFmt, &cgxpf);
        D(bug("[Monitor] %s: Mode 0x%08lX, CGX pixfmt %ld\n", __func__, mode, cgxpf));

        if (cgxpf != -1)
        {
            data->pfobjects[cgxpf] = pixfmt;
            data->pixelformats[cgxpf] = TRUE;
        }
    }

    if (OOP_GET(data->handle->display, aHidd_Display_SupportsGamma))
    {
        UWORD i;

        D(bug("[Monitor] %s: Creating gamma table\n", __func__));

        data->gamma = AllocMem(256 * 3, MEMF_ANY);
        if (!data->gamma)
        {
            DoSuperMethod(cl, o, OM_DISPOSE);
            return NULL;
        }

        /* Create default gamma table */
        for (i = 0; i < 256; i++)
        {
            data->gamma[i + GAMMA_R] = i;
            data->gamma[i + GAMMA_G] = i;
            data->gamma[i + GAMMA_B] = i;
        }
        ResetGamma(data);
    }

    OOP_GetAttr(handle->display, aHidd_Name, (IPTR *)&data->MonitorName);
    OOP_GetAttr(handle->display, aHidd_Display_SpriteTypes, (IPTR *)&data->SpriteType);
    D(bug("[Monitor] %s: SpriteType = %08x\n", __func__, data->SpriteType));
    OOP_GetAttr(handle->gfxhidd, aHidd_Gfx_FrameBufferType, (IPTR *)&data->FrameBufferType);
    D(bug("[Monitor] %s: FrameBufferType = %08x\n", __func__, data->FrameBufferType));
    if (OOP_GET(handle->gfxhidd, aHidd_Gfx_SupportsDisplayChange))
        data->dcsupported = TRUE;
    else
        data->dcsupported = FALSE;

    tags[0].ti_Data = (IPTR)o;
    tags[2].ti_Data = (IPTR)o;
    OOP_SetAttrs(handle->gfxhidd, tags);

    ObtainSemaphore(&GetPrivIBase(IntuitionBase)->MonitorListSem);
    AddTail((struct List *)&GetPrivIBase(IntuitionBase)->MonitorList, (struct Node *)data);
    ReleaseSemaphore(&GetPrivIBase(IntuitionBase)->MonitorListSem);

    return o;
}

/*i***************************************************************************

    NAME
        MA_MonitorName

    SYNOPSIS
        [..G], STRPTR

    LOCATION
        MONITORCLASS

    FUNCTION
        Query monitor driver name.

    NOTES

    EXAMPLE

    BUGS

    SEE ALSO

    INTERNALS

*****************************************************************************/

/*i***************************************************************************

    NAME
        MA_Manufacturer

    SYNOPSIS
        [..G], STRPTR

    LOCATION
        MONITORCLASS

    FUNCTION
        Query video card hardware manufacturer name

    NOTES
        Not all drivers may specify manufacturer string. NULL is a valid
        return value.

    EXAMPLE

    BUGS

    SEE ALSO

    INTERNALS

*****************************************************************************/

/*i***************************************************************************

    NAME
        MA_ManufacturerID

    SYNOPSIS
        [..G], ULONG

    LOCATION
        MONITORCLASS

    FUNCTION
        Query video card hardware's numeric manufacturer ID (which may come
        from PCI, Zorro, etc).

    NOTES
        Not all drivers may have assigned IDs. For example VGA driver and
        virtual hosted drivers do not associate themselves with any IDs.

    EXAMPLE

    BUGS

    SEE ALSO
        MA_ProductID

    INTERNALS

*****************************************************************************/

/*i***************************************************************************

    NAME
        MA_ProductID

    SYNOPSIS
        [..G], ULONG

    LOCATION
        MONITORCLASS

    FUNCTION
        Query video card hardware's numeric product ID (which may come from
        PCI, Zorro, etc).

    NOTES
        Not all drivers may have assigned IDs. For example VGA driver and
        virtual hosted drivers do not associate themselves with any IDs.

    EXAMPLE

    BUGS

    SEE ALSO
        MA_ManufacturerID

    INTERNALS

*****************************************************************************/

/*i***************************************************************************

    NAME
        MA_MemorySize

    SYNOPSIS
        [..G], ULONG

    LOCATION
        MONITORCLASS

    FUNCTION
        Query total size of video card memory in bytes.

    NOTES

    EXAMPLE

    BUGS

    SEE ALSO
        MA_MemoryClock

    INTERNALS

*****************************************************************************/

/*i***************************************************************************

    NAME
        MA_PixelFormats

    SYNOPSIS
        [..G], ULONG *

    LOCATION
        MONITORCLASS

    FUNCTION
        Query table of supported pixelformats.

        A returned value is a pointer to static array of ULONGs, one ULONG per
        CyberGraphX pixelformat. Values of these ULONGs are actually booleans.
        A TRUE value in the array says that the pixelformat is supported,
        FALSE means it is not.

    NOTES

    EXAMPLE
        ULONG *pfs;

        GetAttr(MA_PixelFormats, monitor, (IPTR *)&pfs);
        if (pfs[PUXFMT_LUT8])
            printf("The display driver supports LUT8 format\n");

    BUGS

    SEE ALSO
        MA_ManufacturerID

    INTERNALS

*****************************************************************************/

/*i***************************************************************************

    NAME
        MA_TopLeftMonitor

    SYNOPSIS
        [.SG], Object *

    LOCATION
        MONITORCLASS

    FUNCTION
        Get a pointer to a monitor placed in top-left diagonal direction
        relative tothe current one.

        This attribute is used to describe relative placement of monitors in
        user's physical environment.

    NOTES

    EXAMPLE

    BUGS
        In MorphOS up to v2.5 this attribute returns monitor ID, not a pointer to a
        monitor object.

    SEE ALSO
        MA_TopMiddleMonitor, MA_TopRightMonior, MA_MiddleLeftMonitor,
        MA_MiddleRightMonitor, MA_BottomLeftMonitor, MA_BottomMiddleMonitor,
        MA_BottomRightMonitor

    INTERNALS

*****************************************************************************/

/*i***************************************************************************

    NAME
        MA_TopMiddleMonitor

    SYNOPSIS
        [.SG], Object *

    LOCATION
        MONITORCLASS

    FUNCTION
        Get a pointer to a monitor placed in top direction relative to the
        current one.

        This attribute is used to describe relative placement of monitors in
        the user's physical environment.

    NOTES

    EXAMPLE

    BUGS
        In MorphOS up to v2.5 this attribute returns a monitor ID, not a
        pointer to a monitor object.

    SEE ALSO
        MA_TopLeftMonitor, MA_TopRightMonior, MA_MiddleLeftMonitor,
        MA_MiddleRightMonitor, MA_BottomLeftMonitor, MA_BottomMiddleMonitor,
        MA_BottomRightMonitor

    INTERNALS

*****************************************************************************/

/*i***************************************************************************

    NAME
        MA_TopRightMonitor

    SYNOPSIS
        [.SG], Object *

    LOCATION
        MONITORCLASS

    FUNCTION
        Get a pointer to a monitor placed in top-right diagonal direction
        relative to the current one.

        This attribute is used to describe relative placement of monitors in
        the user's physical environment.

    NOTES

    EXAMPLE

    BUGS
        In MorphOS up to v2.5 this attribute returns a monitor ID, not a
        pointer to a monitor object.

    SEE ALSO
        MA_TopLeftMonitor, MA_TopRightMonior, MA_MiddleLeftMonitor,
        MA_MiddleRightMonitor, MA_BottomLeftMonitor, MA_BottomMiddleMonitor,
        MA_BottomRightMonitor

    INTERNALS

*****************************************************************************/

/*i***************************************************************************

    NAME
        MA_MiddleLeftMonitor

    SYNOPSIS
        [.SG], Object *

    LOCATION
        MONITORCLASS

    FUNCTION
        Get a pointer to a monitor placed in left direction relative to
        the current one.

        This attribute is used to describe relative placement of monitors in
        the user's physical environment.

    NOTES

    EXAMPLE

    BUGS
        In MorphOS up to v2.5 this attribute returns a monitor ID, not a
        pointer to a monitor object.

    SEE ALSO
        MA_TopLeftMonitor, MA_TopMiddleMonitor, MA_TopRightMonior,
        MA_MiddleRightMonitor, MA_BottomLeftMonitor, MA_BottomMiddleMonitor,
        MA_BottomRightMonitor

    INTERNALS

*****************************************************************************/

/*i***************************************************************************

    NAME
        MA_MiddleRightMonitor

    SYNOPSIS
        [.SG], Object *

    LOCATION
        MONITORCLASS

    FUNCTION
        Get a pointer to a monitor placed in right direction relative to
        the current one.

        This attribute is used to describe relative placement of monitors in
        the user's physical environment.

    NOTES

    EXAMPLE

    BUGS
        In MorphOS up to v2.5 this attribute returns a monitor ID, not a
        pointer to a monitor object.

    SEE ALSO
        MA_TopLeftMonitor, MA_TopMiddleMonitor, MA_TopRightMonior,
        MA_MiddleLeftMonitor, MA_BottomLeftMonitor, MA_BottomMiddleMonitor,
        MA_BottomRightMonitor

    INTERNALS

*****************************************************************************/

/*i***************************************************************************

    NAME
        MA_BottomLeftMonitor

    SYNOPSIS
        [.SG], Object *

    LOCATION
        MONITORCLASS

    FUNCTION
        Get a pointer to a monitor placed in bottom-left diagonal direction
        relative to the current one.

        This attribute is used to describe relative placement of monitors in
        the user's physical environment.

    NOTES

    EXAMPLE

    BUGS
        In MorphOS up to v2.5 this attribute returns a monitor ID, not a
        pointer to a monitor object.

    SEE ALSO
        MA_TopLeftMonitor, MA_TopMiddleMonitor, MA_TopRightMonior,
        MA_MiddleLeftMonitor, MA_MiddleRightMonitor, MA_BottomMiddleMonitor,
        MA_BottomRightMonitor

    INTERNALS

*****************************************************************************/

/*i***************************************************************************

    NAME
        MA_BottomMiddleMonitor

    SYNOPSIS
        [.SG], Object *

    LOCATION
        MONITORCLASS

    FUNCTION
        Get a pointer to a monitor placed in bottom direction relative to the
        current one.

        This attribute is used to describe relative placement of monitors in
        the user's physical environment.

    NOTES

    EXAMPLE

    BUGS
        In MorphOS up to v2.5 this attribute returns a monitor ID, not a
        pointer to a monitor object.

    SEE ALSO
        MA_TopLeftMonitor, MA_TopMiddleMonitor, MA_TopRightMonior,
        MA_MiddleLeftMonitor, MA_MiddleRightMonitor, MA_BottomLeftMonitor,
        MA_BottomRightMonitor

    INTERNALS

*****************************************************************************/

/*i***************************************************************************

    NAME
        MA_BottomRightMonitor

    SYNOPSIS
        [.SG], Object *

    LOCATION
        MONITORCLASS

    FUNCTION
        Get a pointer to a monitor placed in bottom-right diagonal direction
        relative to the current one.

        This attribute is used to describe relative placement of monitors in
        the user's physical environment.

    NOTES

    EXAMPLE

    BUGS
        In MorphOS up to v2.5 this attribute returns a monitor ID, not a
        pointer to a monitor object.

    SEE ALSO
        MA_TopLeftMonitor, MA_TopMiddleMonitor, MA_TopRightMonior,
        MA_MiddleLeftMonitor, MA_MiddleRightMonitor, MA_BottomLeftMonitor,
        MA_BottomMiddleMonitor

    INTERNALS

*****************************************************************************/

/*i***************************************************************************

    NAME
        MA_GammaControl

    SYNOPSIS
        [..G], BOOL

    LOCATION
        MONITORCLASS

    FUNCTION
        Query if the display driver supports gamma control.

    NOTES

    EXAMPLE

    BUGS

    SEE ALSO
        MM_GetDefaultGammaTables, MM_SetDefaultGammaTables

    INTERNALS

*****************************************************************************/

/*i***************************************************************************

    NAME
        MA_PointerType

    SYNOPSIS
        [..G], ULONG

    LOCATION
        MONITORCLASS

    FUNCTION
        Query supported mouse pointer sprite formats.

        The returned value is a combination of the following bit flags:
          PointerType_3Plus1 - color 0 transparent, 1-3 visible (Amiga(tm)
                               chipset sprite)
          PointerType_2Plus1 - color 0 transparent, 1 undefined (can be for
                               example clear or inverse), 2-3 visible
          PointerType_ARGB   - Direct color bitmap (hi-color or truecolor,
                               possibly with alpha channel

    NOTES

    EXAMPLE

    BUGS

    SEE ALSO
        MM_GetPointerBounds

    INTERNALS

*****************************************************************************/

/*i***************************************************************************

    NAME
        MA_DriverName

    SYNOPSIS
        [..G], STRPTR

    LOCATION
        MONITORCLASS

    FUNCTION
        Query CyberGraphX driver name. It is the name which can be given to
        cybergraphics.library/BestCModeIDTagList() as CYBRBIDTG_BoardName
        value.

    NOTES

    EXAMPLE

    BUGS

    SEE ALSO
        MM_GetPointerBounds

    INTERNALS

*****************************************************************************/

/*i***************************************************************************

    NAME
        MA_MemoryClock

    SYNOPSIS
        [..G], ULONG

    LOCATION
        MONITORCLASS

    FUNCTION
        Query the video card's memory clock in Hertz. 0 is a valid value
        meaning 'unknown'.

    NOTES

    EXAMPLE

    BUGS

    SEE ALSO
        MA_MemorySize

    INTERNALS

*****************************************************************************/

/*i***************************************************************************

    NAME
        MA_Windowed

    SYNOPSIS
        [..G], BOOL

    LOCATION
        MONITORCLASS

    FUNCTION
        Check if this monitor is a window on hosted OS desktop.

        This means that the host OS is responsible for handling mouse input
        and display activation. Monitors with this attribute set to TRUE
        should be ignored by multi-display desktop configuration software.

        These monitors should have no spatial links to other monitors.
        Activation of these monitors is done by clicking on their windows on
        the host's desktop and is handled by the driver itself.

    NOTES
        This attribute is AROS-specific; it does not exist in MorphOS.

    EXAMPLE

    BUGS

    SEE ALSO

    INTERNALS

*****************************************************************************/

/*i**************************************************************************/

IPTR MonitorClass__OM_GET(Class *cl, Object *o, struct opGet *msg)
{
    struct IntuitionBase *IntuitionBase = (struct IntuitionBase *)cl->cl_UserData;
    struct Library *OOPBase = GetPrivIBase(IntuitionBase)->OOPBase;
    OOP_AttrBase HiddAttrBase = GetPrivIBase(IntuitionBase)->HiddAttrBase;
    OOP_AttrBase HiddGfxAttrBase = GetPrivIBase(IntuitionBase)->HiddGfxAttrBase;
    OOP_AttrBase HiddDisplayAttrBase = GetPrivIBase(IntuitionBase)->HiddDisplayAttrBase;
    OOP_AttrBase HiddDMEnumAttrBase = GetPrivIBase(IntuitionBase)->HiddDMEnumAttrBase;
    struct IMonitorNode *data = INST_DATA(cl, o);
    struct TagItem memTags[2] = {{ 0, 0 }, { TAG_DONE, 0 }};

    D(bug("[Monitor] %s()\n", __func__));

    switch (msg->opg_AttrID)
    {
    case MA_MonitorName:
        *msg->opg_Storage = (IPTR)data->MonitorName;
        break;

    case MA_Manufacturer:
        OOP_GetAttr(data->handle->display, aHidd_ProducerName, msg->opg_Storage);
        break;

    case MA_ManufacturerID:
        OOP_GetAttr(data->handle->display, aHidd_Producer, msg->opg_Storage);
        break;

    case MA_ProductID:
        OOP_GetAttr(data->handle->display, aHidd_Product, msg->opg_Storage);
        break;

    case MA_MemorySize:
        memTags[0].ti_Tag = tHidd_Gfx_MemTotal;
        OOP_GetAttr(data->handle->gfxhidd, aHidd_Gfx_MemoryAttribs, (IPTR *)memTags);
        *msg->opg_Storage = memTags[0].ti_Data;
        break;

    case MA_PixelFormats:
        *msg->opg_Storage = (IPTR)data->pixelformats;
        break;

    case MA_TopLeftMonitor:
    case MA_TopMiddleMonitor:
    case MA_TopRightMonitor:
    case MA_MiddleLeftMonitor:
    case MA_MiddleRightMonitor:
    case MA_BottomLeftMonitor:
    case MA_BottomMiddleMonitor:
    case MA_BottomRightMonitor:
        *msg->opg_Storage = (IPTR)data->NEIGHBOUR(msg->opg_AttrID);
        break;

    case MA_GammaControl:
        *msg->opg_Storage = data->gamma ? TRUE : FALSE;
        break;

    case MA_PointerType:
        OOP_GetAttr(data->handle->display, aHidd_Display_SpriteTypes, msg->opg_Storage);
        break;

    case MA_DriverName:
        OOP_GetAttr(data->handle->gfxhidd, aHidd_Gfx_DriverName, msg->opg_Storage);
        break;

    case MA_MemoryClock:
        memTags[0].ti_Tag = tHidd_Gfx_MemClock;
        OOP_GetAttr(data->handle->gfxhidd, aHidd_Gfx_MemoryAttribs, (IPTR *)memTags);
        *msg->opg_Storage = memTags[0].ti_Data;
        break;

    case MA_Windowed:
        OOP_GetAttr(data->handle->gfxhidd, aHidd_Gfx_IsWindowed, msg->opg_Storage);
        break;

    case MA_MonitorID:
        *msg->opg_Storage = data->handle->id;
        break;

    default:
        return DoSuperMethodA(cl, o, (Msg)msg);
    }

    return TRUE;
}

/*i**************************************************************************/

IPTR MonitorClass__OM_SET(Class *cl, Object *o, struct opSet *msg)
{
    struct IntuitionBase *IntuitionBase = (struct IntuitionBase *)cl->cl_UserData;
    struct Library *UtilityBase = GetPrivIBase(IntuitionBase)->UtilityBase;
    OOP_MethodID HiddGfxBase = GetPrivIBase(IntuitionBase)->ib_HiddGfxBase;
    OOP_MethodID HiddDisplayBase = GetPrivIBase(IntuitionBase)->ib_HiddDisplayBase;
    OOP_MethodID HiddDMEnumBase = GetPrivIBase(IntuitionBase)->ib_HiddDMEnumBase;
    struct IMonitorNode *data = INST_DATA(cl, o);
    struct TagItem  *tag, *tstate;

    tstate = msg->ops_AttrList;
    while((tag = NextTagItem(&tstate))) {
        switch (tag->ti_Tag) {
        case MA_TopLeftMonitor:
        case MA_TopMiddleMonitor:
        case MA_TopRightMonitor:
        case MA_MiddleLeftMonitor:
        case MA_MiddleRightMonitor:
        case MA_BottomLeftMonitor:
        case MA_BottomMiddleMonitor:
        case MA_BottomRightMonitor:
            data->NEIGHBOUR(tag->ti_Tag) = (Object *)tag->ti_Data;
            break;

        case MA_PointerVisible:
            HIDD_Display_SetCursorVisible(data->handle->display, tag->ti_Data);
            break;
        }
    }
    return DoSuperMethodA(cl, o, (Msg)msg);
}

/*i**************************************************************************/

/*
 * Link the two monitors on opposite sides of a monitor that goes away with
 * each other. Both links are read from the instance data at the moment they
 * are used.
 */
static void Relink(ULONG nextAttr, Object **prev, ULONG prevAttr, Object **next,
                   struct IntuitionBase *IntuitionBase)
{
    if (*prev)
        SetAttrs(*prev, nextAttr, *next, TAG_DONE);
    if (*next)
        SetAttrs(*next, prevAttr, *prev, TAG_DONE);
}

IPTR MonitorClass__OM_DISPOSE(Class *cl, Object *o, Msg msg)
{
    struct IntuitionBase *IntuitionBase = (struct IntuitionBase *)cl->cl_UserData;
    struct Library *OOPBase = GetPrivIBase(IntuitionBase)->OOPBase;
    OOP_AttrBase HiddGfxAttrBase = GetPrivIBase(IntuitionBase)->HiddGfxAttrBase;
    OOP_AttrBase HiddDisplayAttrBase = GetPrivIBase(IntuitionBase)->HiddDisplayAttrBase;
    OOP_AttrBase HiddDMEnumAttrBase = GetPrivIBase(IntuitionBase)->HiddDMEnumAttrBase;
    struct IMonitorNode *data = INST_DATA(cl, o);
    struct SharedPointer *oldpointer;
    struct TagItem tags[] =
    {
        {aHidd_Gfx_ActiveCallBack, 0},
        {TAG_DONE                , 0}
    };

    D(bug("[Monitor] %s()\n", __func__));

    /* Disable activation callback */
    OOP_SetAttrs(data->handle->gfxhidd, tags);

    ObtainSemaphore(&GetPrivIBase(IntuitionBase)->MonitorListSem);
    Remove((struct Node *)data);

    /* Remove this monitor from spatial links */
    Relink(MA_BottomRightMonitor, &data->topleft, MA_TopLeftMonitor, &data->bottomright, IntuitionBase);
    Relink(MA_BottomMiddleMonitor, &data->topmiddle, MA_TopMiddleMonitor, &data->bottommiddle, IntuitionBase);
    Relink(MA_BottomLeftMonitor, &data->topright, MA_TopRightMonitor, &data->bottomleft, IntuitionBase);
    Relink(MA_MiddleLeftMonitor, &data->middleright, MA_MiddleRightMonitor, &data->middleleft, IntuitionBase);

    /* If this was the active monitor, try to activate another one */
    if (GetPrivIBase(IntuitionBase)->ActiveMonitor == o)
    {
        ActivateMonitor((Object *)GetHead(&GetPrivIBase(IntuitionBase)->MonitorList), -1, -1, IntuitionBase);
    }

    ReleaseSemaphore(&GetPrivIBase(IntuitionBase)->MonitorListSem);

    /* The pointer it showed, released off the list: ReleaseSharedPointer()
       takes the IBase lock, which is always taken before MonitorListSem
       (int_RethinkDisplay()). */
    oldpointer = data->pointer;
    data->pointer = NULL;
    if (oldpointer)
        ReleaseSharedPointer(oldpointer, IntuitionBase);

    if (data->gamma)
        FreeMem(data->gamma, 256 * 3);

    return DoSuperMethodA(cl, o, msg);
}

/*i***************************************************************************

    NAME
        MM_GetDisplayBounds

    SYNOPSIS
        DoMethod(Object *obj, ULONG MethodID, struct Rectangle *Bounds);

        DoMethodA(Object *obj, struct msGetDisplayBounds *msg);

    LOCATION

    FUNCTION
        This method returns the bounds for the display on the monitor.

    INPUTS
        obj         - A monitor object
        MethodID    - MM_GetDisplayBounds
        Bounds      - A struct Rectangle where the bounds will be stored.

    RESULT
        Undefined.

    NOTES

    EXAMPLE

    BUGS

    SEE ALSO

    INTERNALS

*****************************************************************************/

void MonitorClass__MM_GetDisplayBounds(Class *cl, Object *obj, struct msGetDisplayBounds *msg)
{
    struct IntuitionBase *IntuitionBase = (struct IntuitionBase *)cl->cl_UserData;
    struct IMonitorNode *data = INST_DATA(cl, obj);

    D(bug("[Monitor] %s()\n", __func__));

    if (!data->dcsupported)
    {
        struct Screen *scr;

        D(bug("[Monitor] %s: FrameBuffer type %08x\n", __func__, data->FrameBufferType));

        scr = FindFirstScreen(obj, IntuitionBase);
        if (scr)
        {
            D(bug("[Monitor] %s: first Screen @ 0x%p\n", __func__, scr));
            data->FBBounds.MinX = scr->ViewPort.ColorMap->cm_vpe->DisplayClip.MinX;
            data->FBBounds.MaxX = scr->ViewPort.ColorMap->cm_vpe->DisplayClip.MaxX;
            data->FBBounds.MinY = scr->ViewPort.ColorMap->cm_vpe->DisplayClip.MinY;
            data->FBBounds.MaxY = scr->ViewPort.ColorMap->cm_vpe->DisplayClip.MaxY;

            /* The clip is in the screen's pixels, which a scaling driver
             * fits to a display of another mode. */
            if (GetPrivScreen(scr)->SpecialFlags & SF_ScaledCoords)
            {
                UWORD w, h;
                struct msScreenToDisplayCoords coordmsg =
                {
                    .MethodID   = MM_ScreenToDisplayCoords,
                    .Screen     = scr,
                    .ScrX       = data->FBBounds.MaxX - data->FBBounds.MinX + 1,
                    .ScrY       = data->FBBounds.MaxY - data->FBBounds.MinY + 1,
                    .DispX      = &w,
                    .DispY      = &h
                };

                DoMethodA(obj, (Msg)&coordmsg);
                data->FBBounds.MaxX = data->FBBounds.MinX + w - 1;
                data->FBBounds.MaxY = data->FBBounds.MinY + h - 1;
            }
        }
        else if (GetPrivIBase(IntuitionBase)->ScreenModePrefs)
        {
            D(bug("[Monitor] %s: no visible screens - using pref fallback bounds.\n", __func__));
            data->FBBounds.MinX = data->FBBounds.MinY = 0;
            data->FBBounds.MaxX = GetPrivIBase(IntuitionBase)->ScreenModePrefs->smp_Width - 1;
            data->FBBounds.MaxY = GetPrivIBase(IntuitionBase)->ScreenModePrefs->smp_Height - 1;
        }
        else
        {
            D(bug("[Monitor] %s: no visible screens - or pref fallback bounds.\n", __func__);)
            data->FBBounds.MinX = data->FBBounds.MinY = 0;
            data->FBBounds.MaxX = data->FBBounds.MaxY = 1;
        }
    }

    msg->Bounds->MinX = data->FBBounds.MinX;
    msg->Bounds->MinY = data->FBBounds.MinY;
    msg->Bounds->MaxX = data->FBBounds.MaxX;
    msg->Bounds->MaxY = data->FBBounds.MaxY;

#ifdef __mc68000__
    {
        struct Screen *scr = FindFirstScreen(obj, IntuitionBase);
        UWORD sx = int_MouseScaleX(scr);
        UWORD sy = int_MouseScaleY(scr);

        msg->Bounds->MinX *= sx;
        msg->Bounds->MinY *= sy;
        msg->Bounds->MaxX = (msg->Bounds->MaxX + 1) * sx - 1;
        msg->Bounds->MaxY = (msg->Bounds->MaxY + 1) * sy - 1;
    }
#endif

    D(bug("[Monitor] %s:   bounds %d,%d -> %d,%d\n", __func__, msg->Bounds->MinX, msg->Bounds->MinY, msg->Bounds->MaxX, msg->Bounds->MaxY));
}


/*i***************************************************************************

    NAME
        DisplayToScreenCoords

    SYNOPSIS
        DoMethod(Object *obj, ULONG MethodID, struct Screen *Screen, UWORD DispX, UWORD DispY, UWORD *ScrX, UWORD *ScrY);

        DoMethodA(Object *obj, struct msDisplayToScreenCoords *msg);

    LOCATION

    FUNCTION
        This method translates the co-ords from the monitors display, to a screens space.

    INPUTS
        obj                   - A monitor object
        MethodID      - MM_DisplayToScreenCoords
        Screen            - The screen to have the co-ords transformed to.
        DispX,DispY - The co-ords in display space.
        ScrX,ScrY      - Storage for the transformed co-ords.

    RESULT
        Undefined.

    NOTES

    EXAMPLE

    BUGS

    SEE ALSO

    INTERNALS

*****************************************************************************/

void MonitorClass__MM_DisplayToScreenCoords(Class *cl, Object *obj, struct msDisplayToScreenCoords *msg)
{
    struct IMonitorNode *data = INST_DATA(cl, obj);
    D(bug("[Monitor] %s(0x%p, %d, %d)\n", __func__, msg->Screen, msg->DispX, msg->DispY);)

    /* A driver scaling screens of other modes converts here too. */
    if ((data->dcsupported || (GetPrivScreen(msg->Screen)->SpecialFlags & SF_ScaledCoords))
        && IS_HIDD_BM(msg->Screen->RastPort.BitMap))
    {
        struct IntuitionBase *IntuitionBase = (struct IntuitionBase *)cl->cl_UserData;
        OOP_MethodID HiddDisplayBase = GetPrivIBase(IntuitionBase)->ib_HiddDisplayBase;
        struct pHidd_Display_DisplayToBMCoords dtbmcmsg =
        {
            .mID        = HiddDisplayBase + moHidd_Display_DisplayToBMCoords,
            .Target     = HIDD_BM_OBJ(msg->Screen->RastPort.BitMap),
            .DispX      = msg->DispX,
            .DispY      = msg->DispY,
            .TargetX    = msg->ScrX,
            .TargetY    = msg->ScrY
        };
        /* call the display to transform the co-ords */
#if USE_FAST_DISPLAYTOBMCOORDS
        data->displaytobmcoords(data->displaytobmcoords_Class, data->handle->display, (OOP_Msg)&dtbmcmsg.mID);
#else
        OOP_DoMethod(data->handle->display, (OOP_Msg)&dtbmcmsg.mID);
#endif
    }
    else
    {
        *msg->ScrX = msg->DispX / int_MouseScaleX(msg->Screen);
        *msg->ScrY = msg->DispY / int_MouseScaleY(msg->Screen);
    }
    D(bug("[Monitor] %s: %d,%d -> %d,%d\n", __func__, msg->DispX, msg->DispY, *msg->ScrX, *msg->ScrY);)
}

/*i***************************************************************************

    NAME
        ScreenToDisplayCoords

    SYNOPSIS
        DoMethod(Object *obj, ULONG MethodID, struct Screen *Screen, UWORD ScrX, UWORD ScrY, UWORD *DispX, UWORD *DispY);

        DoMethodA(Object *obj, struct msScreenToDisplayCoords *msg);

    LOCATION

    FUNCTION
        This method translates the co-ords from the monitors display, to a screens space.

    INPUTS
        obj                   - A monitor object
        MethodID      - MM_ScreenToDisplayCoords
        Screen            - The screen to have the co-ords transformed from.
        ScrX,ScrY      - The co-ords in screen space.
        DispX,DispY - Storage for the transformed co-ords.

    RESULT
        Undefined.

    NOTES

    EXAMPLE

    BUGS

    SEE ALSO

    INTERNALS

*****************************************************************************/

void MonitorClass__MM_ScreenToDisplayCoords(Class *cl, Object *obj, struct msScreenToDisplayCoords *msg)
{
    struct IMonitorNode *data = INST_DATA(cl, obj);
    D(bug("[Monitor] %s(0x%p, %d, %d)\n", __func__, msg->Screen, msg->DispX, msg->DispY);)

    if ((data->dcsupported || (GetPrivScreen(msg->Screen)->SpecialFlags & SF_ScaledCoords))
        && IS_HIDD_BM(msg->Screen->RastPort.BitMap))
    {
        struct IntuitionBase *IntuitionBase = (struct IntuitionBase *)cl->cl_UserData;
        OOP_MethodID HiddDisplayBase = GetPrivIBase(IntuitionBase)->ib_HiddDisplayBase;
        struct pHidd_Display_BMToDisplayCoords bmtdcmsg =
        {
            .mID        = HiddDisplayBase + moHidd_Display_BMToDisplayCoords,
            .Target     = HIDD_BM_OBJ(msg->Screen->RastPort.BitMap),
            .TargetX    = msg->ScrX,
            .TargetY    = msg->ScrY,
            .DispX      = msg->DispX,
            .DispY      = msg->DispY
        };
        /* call the display to transform the co-ords */
#if USE_FAST_BMTODISPLAYCOORDS
        data->bmtodisplaycoords(data->bmtodisplaycoords_Class, data->handle->display, (OOP_Msg)&bmtdcmsg.mID);
#else
        OOP_DoMethod(data->handle->display, (OOP_Msg)&bmtdcmsg.mID);
#endif
    }
    else
    {
        *msg->DispX = msg->ScrX * int_MouseScaleX(msg->Screen);
        *msg->DispY = msg->ScrY * int_MouseScaleY(msg->Screen);
    }
    D(bug("[Monitor] %s: %d,%d -> %d,%d\n", __func__, msg->ScrX, msg->ScrY, *msg->DispX, *msg->DispY);)
}

/*i***************************************************************************

    NAME
        MM_GetRootBitMap

    SYNOPSIS
        DoMethod(Object *obj, ULONG MethodID, ULONG PixelFormat,
            struct BitMap **Store);

        DoMethodA(Object *obj, struct msGetRootBitMap *msg);

    LOCATION

    FUNCTION
        This method is provided only for source code compatibility with the
        MorphOS operating system.

        Under MorphOS this method returns a pointer to internal root bitmap of
        the display driver corresponding to the specified pixelformat.
        Displayable bitmaps are supposed to be created as friends of the root
        bitmap.

        In AROS displayable bitmaps need complete display mode information and
        not only pixelformat. So this method will never be implemented and will
        always return a NULL pointer. In order to create a displayable RTG
        bitmap on AROS the user needs to supply a taglist with
        BMATags_DisplayID specification to the AllocBitMap() function.

    INPUTS
        obj         - A monitor object
        MethodID    - MM_GetRootBitMap
        PixelFormat - A CyberGraphX pixelformat code to get root bitmap for
        Store       - A storage where root bitmap pointer will be placed.

    RESULT
        Undefined.

    NOTES

    EXAMPLE

    BUGS

    SEE ALSO
        graphics.library/AllocBitMap()

    INTERNALS

*****************************************************************************/

IPTR MonitorClass__MM_GetRootBitMap(Class *cl, Object *obj, struct msGetRootBitMap *msg)
{
    *msg->Store = NULL;

    return 0;
}

/*i***************************************************************************

    NAME
        MM_Query3DSupport

    SYNOPSIS
        DoMethod(Object *obj, ULONG MethodID, ULONG PixelFormat, ULONG *Store);

        DoMethodA(Object *obj, struct msQuery3DSupport *msg);

    LOCATION

    FUNCTION
        Ask the display driver for type of 3D support for the given
        pixelformat.

        Supplied storage will be filled with one of:
            MSQUERY3D_UNKNOWN  - Unsupported pixelformat or some internal error
            MSQUERY3D_NODRIVER - There is no 3D support for the given
                                 pixelformat
            MSQUERY3D_SWDRIVER - A software 3D support is available for the
                                 given pixelformat
            MSQUERY3D_HWDRIVER - A hardware 3D support is available for the
                                 given pixelformat

    INPUTS
        obj         - A monitor object to query
        MethodID    - MM_Query3DSupport
        PixelFormat - A CyberGraphX pixelformat code
        Store       - A pointer to a storage where return value will be placed

    RESULT
        Undefined.

    NOTES

    EXAMPLE

    BUGS

    SEE ALSO

    INTERNALS

*****************************************************************************/

IPTR MonitorClass__MM_Query3DSupport(Class *cl, Object *obj, struct msQuery3DSupport *msg)
{
    struct IntuitionBase *IntuitionBase = (struct IntuitionBase *)cl->cl_UserData;
    struct Library *OOPBase = GetPrivIBase(IntuitionBase)->OOPBase;
    OOP_AttrBase HiddPixFmtAttrBase = GetPrivIBase(IntuitionBase)->HiddPixFmtAttrBase;
    struct IMonitorNode *data = INST_DATA(cl, obj);
    OOP_Object *pf = data->pfobjects[msg->PixelFormat];

    if (pf) {
        IPTR depth;

        /* Hardware 3D is not supported on AROS; fall back to software. */
        OOP_GetAttr(pf, aHidd_PixFmt_Depth, &depth);
        if (depth > 8)
            *msg->Store = MSQUERY3D_SWDRIVER;
        else
            *msg->Store = MSQUERY3D_NODRIVER;
    } else
        *msg->Store = MSQUERY3D_UNKNOWN;

    return *msg->Store;
}

/*i***************************************************************************

    NAME
        MM_GetDefaultGammaTables

    SYNOPSIS
        DoMethod(Object *obj, ULONG MethodID, UBYTE *Red, UBYTE *Green,
            UBYTE *Blue);

        DoMethodA(Object *obj, struct msGetDefaultGammaTables *msg);

    LOCATION

    FUNCTION
        Get default gamma correction tables for the monitor.

    INPUTS
        obj      - A monitor object to query
        MethodID - MM_GetDefaultGammaTables
        Red      - A pointer to an array of 256 bytes where gamma correction
                   data for the red component will be placed. You may specify
                   a NULL pointer in order to ignore this component.
        Green    - A pointer to an array of 256 bytes where gamma correction
                   data for the green component will be placed. You may
                   specify a NULL pointer in order to ignore this component.
        Blue     - A pointer to an array of 256 bytes where gamma correction
                   data for the blue component will be placed. You may specify
                   a NULL pointer in order to ignore this component.

    RESULT
        Undefined.

    NOTES

    EXAMPLE

    BUGS

    SEE ALSO
        MM_SetDefaultGammaTables

    INTERNALS

*****************************************************************************/

/*
 * Copy the gamma tables of a monitor to (set == FALSE) or from (set == TRUE)
 * the red, green and blue tables given. A NULL table is left out.
 */
static void CopyGammaTables(UBYTE *gamma, UBYTE *red, UBYTE *green, UBYTE *blue, BOOL set)
{
    UBYTE *tables[3];
    WORD i;

    _Static_assert(GAMMA_R == 0 && GAMMA_G == 256 && GAMMA_B == 512, "gamma tables follow each other");

    tables[0] = red;
    tables[1] = green;
    tables[2] = blue;

    for (i = 0; i < 3; i++, gamma += 256)
    {
        if (tables[i])
        {
            if (set)
                CopyMem(tables[i], gamma, 256);
            else
                CopyMem(gamma, tables[i], 256);
        }
    }
}

void MonitorClass__MM_GetDefaultGammaTables(Class *cl, Object *obj, struct msGetDefaultGammaTables *msg)
{
    struct IMonitorNode *data = INST_DATA(cl, obj);

    if (data->gamma)
    {
        CopyGammaTables(data->gamma, msg->Red, msg->Green, msg->Blue, FALSE);
    }
}

/*i***************************************************************************

    NAME
        MM_GetDefaultPixelFormat

    SYNOPSIS
        DoMethod(Object *obj, ULONG MethodID, ULONG Depth, ULONG *Store);

        DoMethodA(Object *obj, struct msGetDefaultPixelFormat *msg);

    LOCATION

    FUNCTION
        Get the driver's preferred pixelformat for the specified bitmap depth.

    INPUTS
        obj      - A monitor object
        MethodID - MM_GetDefaultPixelFormat
        Depth    - Depth to ask about
        Store    - A pointer to an ULONG location where CyberGraphX
                   pixelformat number will be placed. -1 means unsupported
                   depth.

    RESULT
        Undefined.

    NOTES

    EXAMPLE

    BUGS

    SEE ALSO

    INTERNALS

*****************************************************************************/

IPTR MonitorClass__MM_GetDefaultPixelFormat(Class *cl, Object *obj, struct msGetDefaultPixelFormat *msg)
{
    struct IntuitionBase *IntuitionBase = (struct IntuitionBase *)cl->cl_UserData;
    struct Library *OOPBase = GetPrivIBase(IntuitionBase)->OOPBase;
    OOP_AttrBase HiddPixFmtAttrBase = GetPrivIBase(IntuitionBase)->HiddPixFmtAttrBase;
    struct IMonitorNode *data = INST_DATA(cl, obj);
    ULONG i;

    for (i = 0; i < MONITOR_MAXPIXELFORMATS; i++) {
        if (data->pfobjects[i]) {
            IPTR depth;

            OOP_GetAttr(data->pfobjects[i], aHidd_PixFmt_Depth, &depth);
            if (depth == msg->Depth) {
                *msg->Store = i;
                break;
            }
        }
    }

    if (i == MONITOR_MAXPIXELFORMATS)
        *msg->Store = -1;

    return *msg->Store;
}

/*i***************************************************************************

    NAME
        MM_GetPointerBounds

    SYNOPSIS
        DoMethod(Object *obj, ULONG MethodID, ULONG PointerType, ULONG *Width,
            ULONG *Height);

        DoMethodA(Object *obj, struct msGetPointerBounds *msg);

    LOCATION
        monitorclass

    FUNCTION
        Get the maximum allowed size of a mouse pointer sprite.

    INPUTS
        obj         - A monitor object
        MethodID    - MM_GetPointerBounds
        PointerType - Pointer type (one of PointerType_...)
        Width       - A pointer to an ULONG location where width will be
                      placed.
        Height      - A pointer to an ULONG location where height will be
                      placed.

    RESULT
        FALSE is given pointer type is not supported, TRUE otherwise.

    NOTES
        Width and Height are considered undefined if the method returns FALSE.

    EXAMPLE

    BUGS

    SEE ALSO
        MA_PointerType

    INTERNALS

*****************************************************************************/

IPTR MonitorClass__MM_GetPointerBounds(Class *cl, Object *obj, struct msGetPointerBounds *msg)
{
    struct IntuitionBase *IntuitionBase = (struct IntuitionBase *)cl->cl_UserData;
    OOP_MethodID HiddGfxBase = GetPrivIBase(IntuitionBase)->ib_HiddGfxBase;
    OOP_MethodID HiddDisplayBase = GetPrivIBase(IntuitionBase)->ib_HiddDisplayBase;
    OOP_MethodID HiddDMEnumBase = GetPrivIBase(IntuitionBase)->ib_HiddDMEnumBase;
    struct IMonitorNode *data = INST_DATA(cl, obj);

    return HIDD_Display_GetMaxSpriteSize(data->handle->display, msg->PointerType, msg->Width, msg->Height);
}

/*i***************************************************************************

    NAME
        MM_RunBlanker

    SYNOPSIS
        DoMethod(Object *obj, ULONG MethodID);

        DoMethodA(Object *obj, Msg *msg);

    LOCATION

    FUNCTION
        Starts screensaver on the monitor.

        At the moment AROS has no integrated screensaver support. The method
        is considered reserved and not implemented.

    INPUTS
        obj         - A monitor object
        MethodID    - MM_RunBlanker

    RESULT
        Undefined.

    NOTES

    EXAMPLE

    BUGS

    SEE ALSO
        MM_EnterPowerSaveMode, MM_ExitBlanker

    INTERNALS

*****************************************************************************/

IPTR MonitorClass__MM_RunBlanker(Class *cl, Object *obj, Msg *msg)
{
    /* We have no integrated screensaver support */

    return FALSE;
}

/*i***************************************************************************

    NAME
        MM_EnterPowerSaveMode

    SYNOPSIS
        DoMethod(Object *obj, ULONG MethodID);

        DoMethodA(Object *obj, Msg *msg);

    LOCATION

    FUNCTION
        Starts power saving mode on the monitor.

    INPUTS
        obj         - A monitor object
        MethodID    - MM_EnterPowerSaveMode

    RESULT
        Undefined.

    NOTES

    EXAMPLE

    BUGS

    SEE ALSO
        MM_RunBlanker, MM_ExitBlanker

    INTERNALS
        Current implementation just immediately sets DMPS level to "Off" for
        the monitor.

*****************************************************************************/

/* Switch the display of a monitor to a DPMS level */
static IPTR SetDPMSLevel(Class *cl, Object *obj, IPTR level)
{
    struct IntuitionBase *IntuitionBase = (struct IntuitionBase *)cl->cl_UserData;
    struct Library *OOPBase = GetPrivIBase(IntuitionBase)->OOPBase;
    OOP_AttrBase HiddDisplayAttrBase = GetPrivIBase(IntuitionBase)->HiddDisplayAttrBase;
    struct IMonitorNode *data = INST_DATA(cl, obj);
    struct TagItem tags[] =
    {
        {aHidd_Display_DPMSLevel, level},
        {TAG_DONE               , 0    }
    };

    return OOP_SetAttrs(data->handle->display, tags);
}

IPTR MonitorClass__MM_EnterPowerSaveMode(Class *cl, Object *obj, Msg *msg)
{
    return SetDPMSLevel(cl, obj, vHidd_Gfx_DPMSLevel_Off);
}

/*i***************************************************************************

    NAME
        MM_ExitBlanker

    SYNOPSIS
        DoMethod(Object *obj, ULONG MethodID);

        DoMethodA(Object *obj, Msg *msg);

    LOCATION

    FUNCTION
        Stops screensaver and/or power saving mode on the monitor.

    INPUTS
        obj      - A monitor object
        MethodID - MM_ExitBlanker

    RESULT
        Undefined.

    NOTES

    EXAMPLE

    BUGS

    SEE ALSO
        MM_EnterPowerSaveMode, MM_RunBlanker

    INTERNALS

*****************************************************************************/

IPTR MonitorClass__MM_ExitBlanker(Class *cl, Object *obj, Msg *msg)
{
    return SetDPMSLevel(cl, obj, vHidd_Gfx_DPMSLevel_On);
}

/*i***************************************************************************

    NAME
        MM_SetDefaultGammaTables

    SYNOPSIS
        DoMethod(Object *obj, ULONG MethodID, UBYTE *Red, UBYTE *Green,
            UBYTE *Blue);

        DoMethodA(Object *obj, struct msSetDefaultGammaTables *msg);

    LOCATION

    FUNCTION
        Set default gamma correction tables for the monitor.

    INPUTS
        obj      - A monitor object to query
        MethodID - MM_GetDefaultGammaTables
        Red      - A pointer to an array of 256 bytes where gamma correction
                   data for the red component is placed. You may specify a
                   NULL pointer in order to ignore this component.
        Green    - A pointer to an array of 256 bytes where gamma correction
                   data for the green component is placed. You may specify a
                   NULL pointer in order to ignore this component.
        Blue     - A pointer to an array of 256 bytes where gamma correction
                   data for the blue component is placed. You may specify a
                   NULL pointer in order to ignore this component.

    RESULT
        Undefined.

    NOTES
        This method is AROS-specific.

    EXAMPLE

    BUGS

    SEE ALSO
        MM_GetDefaultGammaTables

    INTERNALS

*****************************************************************************/

IPTR MonitorClass__MM_SetDefaultGammaTables(Class *cl, Object *obj, struct msSetDefaultGammaTables *msg)
{
    struct IntuitionBase *IntuitionBase = (struct IntuitionBase *)cl->cl_UserData;
    struct IMonitorNode *data = INST_DATA(cl, obj);

    if (data->gamma)
    {
        IPTR ret;

        CopyGammaTables(data->gamma, msg->Red, msg->Green, msg->Blue, TRUE);

        ObtainSemaphore(&GetPrivIBase(IntuitionBase)->ViewLordLock);

        if (data->screenGamma == 3)
        {
            /*
             * All three components are determined by screen.
             * Do not disturb.
             */
            ret = TRUE;
        }
        else
        {
            /*
             * This monitor currently uses default gamma table.
             * Update it.
             */
            OOP_MethodID HiddGfxBase = GetPrivIBase(IntuitionBase)->ib_HiddGfxBase;
            OOP_MethodID HiddDisplayBase = GetPrivIBase(IntuitionBase)->ib_HiddDisplayBase;
            OOP_MethodID HiddDMEnumBase = GetPrivIBase(IntuitionBase)->ib_HiddDMEnumBase;

            ret = HIDD_Display_SetGamma(data->handle->display, data->active_r, data->active_g, data->active_b);
        }

        ReleaseSemaphore(&GetPrivIBase(IntuitionBase)->ViewLordLock);
        return ret;
    }

    return FALSE;
}

/*i**************************************************************************/

ULONG MonitorClass__MM_GetCompositionFlags(Class *cl, Object *obj, struct msGetCompositionFlags *msg)
{
    struct IntuitionBase *IntuitionBase = (struct IntuitionBase *)cl->cl_UserData;
    OOP_MethodID HiddGfxBase = GetPrivIBase(IntuitionBase)->ib_HiddGfxBase;
    OOP_MethodID HiddDisplayBase = GetPrivIBase(IntuitionBase)->ib_HiddDisplayBase;
    OOP_MethodID HiddDMEnumBase = GetPrivIBase(IntuitionBase)->ib_HiddDMEnumBase;
    struct IMonitorNode *data = INST_DATA(cl, obj);
    struct HIDD_ModeProperties modeprops;

    HIDD_Display_ModeProperties(data->handle->display, msg->ModeID & ~data->handle->mask,
                            &modeprops, sizeof(modeprops));
    return modeprops.CompositionFlags;
}

/*i**************************************************************************/

void MonitorClass__MM_SetPointerPos(Class *cl, Object *obj, struct msSetPointerPos *msg)
{
    struct IntuitionBase *IntuitionBase = (struct IntuitionBase *)cl->cl_UserData;
    struct IMonitorNode *data = INST_DATA(cl, obj);
    struct Screen *scr = FindFirstScreen(obj, IntuitionBase);

    data->mouseX = msg->x / int_MouseScaleX(scr);
    data->mouseY = msg->y / int_MouseScaleY(scr);
    SetPointerPos(data, IntuitionBase);
}

/*i**************************************************************************/

IPTR MonitorClass__MM_CheckID(Class *cl, Object *obj, struct msGetCompositionFlags *msg)
{
    struct IMonitorNode *data = INST_DATA(cl, obj);

    return ((msg->ModeID & data->handle->mask) == data->handle->id);
}

/*i**************************************************************************/

IPTR MonitorClass__MM_SetPointerShape(Class *cl, Object *obj, struct msSetPointerShape *msg)
{
    struct IntuitionBase *IntuitionBase = (struct IntuitionBase *)cl->cl_UserData;
    struct GfxBase *GfxBase = GetPrivIBase(IntuitionBase)->GfxBase;
    OOP_MethodID HiddGfxBase = GetPrivIBase(IntuitionBase)->ib_HiddGfxBase;
    OOP_MethodID HiddDisplayBase = GetPrivIBase(IntuitionBase)->ib_HiddDisplayBase;
    OOP_MethodID HiddDMEnumBase = GetPrivIBase(IntuitionBase)->ib_HiddDMEnumBase;
    struct IMonitorNode *data = INST_DATA(cl, obj);
    struct BitMap *bm;
    BOOL res;

    DEBUG_POINTER(
      bug("[Monitor] %s(0x%p)\n", __func__, msg->pointer);
      bug("[Monitor] %s: old pointer 0x%p\n", __func__, data->pointer);
     )
    /* Don't do anything if already set */
    if (data->pointer == msg->pointer)
        return TRUE;

    DEBUG_POINTER(bug("[Monitor] %s: Display SpriteType = %08x\n", __func__, data->SpriteType);)

    bm = msg->pointer->sprite->es_BitMap;
    if (!IS_HIDD_BM(bm))
    {
        ULONG bmwid, bmhigh;

        /* Create a temporary hidd bitmap to use */
        if (data->tmpPtr)
            FreeBitMap(data->tmpPtr);
        bmwid = GetBitMapAttr(bm, BMA_WIDTH);
        bmhigh = GetBitMapAttr(bm, BMA_HEIGHT);
        DEBUG_POINTER(bug("[Monitor] %s: %dx%d\n", __func__, bmwid, bmhigh);)
        data->tmpPtr = AllocBitMap(bmwid, bmhigh,
                                                GetBitMapAttr(bm, BMA_DEPTH), BMF_DISPLAYABLE, NULL);
        BltBitMap(bm, 0, 0, data->tmpPtr, 0, 0, bmwid, bmhigh, 0xC0, ~0L, NULL);
        bm = data->tmpPtr;
    }

    res = SetDisplayPointerShape(data->handle->display, msg->pointer, bm, IntuitionBase);
    DEBUG_POINTER(bug("[Monitor] %s: SetCursorShape() returned %d\n", __func__, res));
    if (res) {
        /* The monitor shows this pointer from now on, also to the input
           handler (SetPointerPos()): it keeps it while it does - whoever set
           it (a screen, a window, the default pointer) may release it before
           the next one comes. The old one is released last: this may free
           it, and the input handler, which takes no lock, can preempt us at
           any point and must not find it in data->pointer any more. */
        struct SharedPointer *oldpointer = data->pointer;

        ObtainSharedPointer(msg->pointer, IntuitionBase);
        data->pointer = msg->pointer;
        if (oldpointer)
            ReleaseSharedPointer(oldpointer, IntuitionBase);
        /* Fix up sprite position incase the hotspot changed */
        SetPointerPos(data, IntuitionBase);
    }

    return res;
}

void MonitorClass__MM_SetScreenGamma(Class *cl, Object *obj, struct msSetScreenGamma *msg)
{
    struct IMonitorNode *data = INST_DATA(cl, obj);

    if (data->gamma)
    {
        struct IntuitionBase *IntuitionBase = (struct IntuitionBase *)cl->cl_UserData;
        OOP_MethodID HiddGfxBase = GetPrivIBase(IntuitionBase)->ib_HiddGfxBase;
        OOP_MethodID HiddDisplayBase = GetPrivIBase(IntuitionBase)->ib_HiddDisplayBase;
        OOP_MethodID HiddDMEnumBase = GetPrivIBase(IntuitionBase)->ib_HiddDMEnumBase;
        struct GammaControl *gamma = msg->gamma;

        ObtainSemaphore(&GetPrivIBase(IntuitionBase)->ViewLordLock);

        if (gamma->Active)
        {
            UBYTE screengamma = 0;

            ResetGamma(data);
            if (gamma->UseGammaControl)
            {
                if (gamma->GammaTableR)
                {
                    data->active_r = gamma->GammaTableR;
                    screengamma++;
                }
                if (gamma->GammaTableB)
                {
                    data->active_b = gamma->GammaTableB;
                    screengamma++;
                }
                if (gamma->GammaTableG)
                {
                    data->active_g = gamma->GammaTableG;
                    screengamma++;
                }
            }

            /*
             * The condition here reflects the following variants:
             * 1. We used default gamma and switched to custom one.
             * 2. We used custom gamma and switched to default one.
             * 3. We changed custom gamma.
             */
            if (data->screenGamma || screengamma || msg->force)
            {
                data->screenGamma = screengamma;
                HIDD_Display_SetGamma(data->handle->display, data->active_r, data->active_g, data->active_b);
            }
        }

        ReleaseSemaphore(&GetPrivIBase(IntuitionBase)->ViewLordLock);
    }
}

/*
 * Find the best (closest to the given) depth with 3D support.
 * This method will give the priority to hardware 3D.
 */
ULONG MonitorClass__MM_FindBest3dDepth(Class *cl, Object *obj, struct msFindBest3dDepth *msg)
{
    struct IntuitionBase *IntuitionBase = (struct IntuitionBase *)cl->cl_UserData;
    struct Library *OOPBase = GetPrivIBase(IntuitionBase)->OOPBase;
    OOP_MethodID HiddGfxBase = GetPrivIBase(IntuitionBase)->ib_HiddGfxBase;
    OOP_MethodID HiddDisplayBase = GetPrivIBase(IntuitionBase)->ib_HiddDisplayBase;
    OOP_MethodID HiddDMEnumBase = GetPrivIBase(IntuitionBase)->ib_HiddDMEnumBase;
    OOP_AttrBase HiddPixFmtAttrBase = GetPrivIBase(IntuitionBase)->HiddPixFmtAttrBase;
    struct IMonitorNode *data = INST_DATA(cl, obj);
    ULONG swdepth = -1;
    ULONG i;

    for (i = 0; i < MONITOR_MAXPIXELFORMATS; i++)
    {
        if (data->pfobjects[i])
        {
            IPTR depth;

            OOP_GetAttr(data->pfobjects[i], aHidd_PixFmt_Depth, &depth);

            if (depth < msg->depth)
            {
                /* Skip all pixelformats with depth less than requested */
                continue;
            }

            if ((depth > 8) && (swdepth == -1))
            {
                /* This remembers the first depth suitable for software 3D */
                swdepth = depth;
            }
        }
    }

    return swdepth;
}

/*
 * Calculate 3D capability index.
 * Used for finding the best 3D monitor.
 */
ULONG MonitorClass__MM_Calc3dCapability(Class *cl, Object *obj, Msg msg)
{
    struct IntuitionBase *IntuitionBase = (struct IntuitionBase *)cl->cl_UserData;
    struct Library *OOPBase = GetPrivIBase(IntuitionBase)->OOPBase;
    OOP_MethodID HiddGfxBase = GetPrivIBase(IntuitionBase)->ib_HiddGfxBase;
    OOP_MethodID HiddDisplayBase = GetPrivIBase(IntuitionBase)->ib_HiddDisplayBase;
    OOP_MethodID HiddDMEnumBase = GetPrivIBase(IntuitionBase)->ib_HiddDMEnumBase;
    OOP_AttrBase HiddPixFmtAttrBase = GetPrivIBase(IntuitionBase)->HiddPixFmtAttrBase;
    struct IMonitorNode *data = INST_DATA(cl, obj);
    ULONG idx = 0;
    ULONG i;

    for (i = 0; i < MONITOR_MAXPIXELFORMATS; i++)
    {
        if (data->pfobjects[i])
        {
            if (OOP_GET(data->pfobjects[i], aHidd_PixFmt_Depth) > 8)
            {
                /* Any number of SW 3D modes scores 1 (no HW 3D on AROS) */
                idx |= 1;
            }
        }
    }

    return idx;
}
