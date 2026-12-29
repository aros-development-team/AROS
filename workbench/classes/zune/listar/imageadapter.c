/* Copyright (C) 2026, The AROS Development Team. All rights reserved. */

#include <aros/asmcall.h>
#include <utility/tagitem.h>
#include <proto/alib.h>
#include <proto/intuition.h>
#include <proto/muimaster.h>
#include "imageadapter.h"

/* AROS textengine uses DoShowMethod/DoHideMethod, which are not exported.
 * This bit is private to Zune (classes/area.h); keep the dependency here.
 * The SDK exposes _flags(), but not the symbolic constant. */
#define LISTAR_ZUNE_CANDRAW (1UL << 14)

struct ImageAdapterData
{
    Object *image;
    BOOL connected;
    BOOL image_connected;
    BOOL setup;
    BOOL image_setup;
    BOOL shown;
    BOOL image_shown;
};

/* End only successful show operations, in reverse order. */
static void HideImage(struct IClass *cl, Object *obj,
    struct ImageAdapterData *data)
{
    struct MUIP_Hide msg = { MUIM_Hide };

    if (data->image_shown)
    {
        data->image_shown = FALSE;
        _flags(data->image) &= ~LISTAR_ZUNE_CANDRAW;
        DoMethodA(data->image, (Msg)&msg);
    }
    if (data->shown)
    {
        data->shown = FALSE;
        DoSuperMethodA(cl, obj, (Msg)&msg);
    }
}

/* Roll back only completed setup stages; failed child setup must unwind itself. */
static void CleanupImage(struct IClass *cl, Object *obj,
    struct ImageAdapterData *data)
{
    struct MUIP_Cleanup msg = { MUIM_Cleanup };

    HideImage(cl, obj, data);
    if (data->image_setup)
    {
        data->image_setup = FALSE;
        DoMethodA(data->image, (Msg)&msg);
    }
    muiRenderInfo(data->image) = NULL;
    if (data->setup)
    {
        data->setup = FALSE;
        DoSuperMethodA(cl, obj, (Msg)&msg);
    }
    muiRenderInfo(obj) = NULL;
}

/* Disconnect completed connections after cleanup. Notify returns zero on disconnect. */
static void DisconnectImage(struct IClass *cl, Object *obj,
    struct ImageAdapterData *data)
{
    struct MUIP_DisconnectParent msg = { MUIM_DisconnectParent };

    CleanupImage(cl, obj, data);
    if (data->image_connected)
    {
        data->image_connected = FALSE;
        DoMethodA(data->image, (Msg)&msg);
    }
    if (data->connected)
    {
        data->connected = FALSE;
        DoSuperMethodA(cl, obj, (Msg)&msg);
    }
}

/* Bridge the List textengine's Area lifecycle to a borrowed, passive image.
 * The ListAR owner retains the image until the adapter has been disposed.
 * Call only from the owning GUI task; no reentrant lifecycle mutation. */
AROS_UFH3(IPTR, ImageAdapterDispatcher,
    AROS_UFHA(struct IClass *, cl, A0),
    AROS_UFHA(Object *, obj, A2),
    AROS_UFHA(Msg, msg, A1))
{
    AROS_USERFUNC_INIT
    struct ImageAdapterData *data;

    if (msg->MethodID == OM_NEW)
        return DoSuperMethodA(cl, obj, msg);

    data = INST_DATA(cl, obj);
    if (!data->image)
        return DoSuperMethodA(cl, obj, msg);

    switch (msg->MethodID)
    {
        case MUIM_ConnectParent:
            if (data->connected || data->image_connected)
                return FALSE;
            if (!DoSuperMethodA(cl, obj, msg))
                return FALSE;
            data->connected = TRUE;
            /* Use the original List parent, not a synthetic Group. */
            if (!DoMethodA(data->image, msg))
            {
                DisconnectImage(cl, obj, data);
                return FALSE;
            }
            data->image_connected = TRUE;
            return TRUE;

        case MUIM_Setup:
            if (!data->connected || !data->image_connected || data->setup)
                return FALSE;
            if (!DoSuperMethodA(cl, obj, msg))
                return FALSE;
            data->setup = TRUE;
            muiRenderInfo(data->image) = ((struct MUIP_Setup *)msg)->RenderInfo;
            if (!DoMethodA(data->image, msg))
            {
                CleanupImage(cl, obj, data);
                return FALSE;
            }
            data->image_setup = TRUE;
            return TRUE;

        case MUIM_AskMinMax:
            if (data->image_setup)
                return DoMethodA(data->image, msg);
            return DoSuperMethodA(cl, obj, msg);

        case MUIM_Show:
            if (!data->image_setup || data->shown)
                return FALSE;
            if (!DoSuperMethodA(cl, obj, msg))
                return FALSE;
            data->shown = TRUE;
            _left(data->image) = _left(obj);
            _top(data->image) = _top(obj);
            _width(data->image) = _width(obj);
            _height(data->image) = _height(obj);
            if (!DoMethodA(data->image, msg))
            {
                HideImage(cl, obj, data);
                return FALSE;
            }
            data->image_shown = TRUE;
            _flags(data->image) |= LISTAR_ZUNE_CANDRAW;
            return TRUE;

        case MUIM_Draw:
            if (data->image_shown)
                MUI_Redraw(data->image, MADF_DRAWOBJECT);
            return 0;

        case MUIM_Hide:
            HideImage(cl, obj, data);
            return TRUE;

        case MUIM_Cleanup:
            CleanupImage(cl, obj, data);
            return TRUE;

        case MUIM_DisconnectParent:
            DisconnectImage(cl, obj, data);
            return 0;

        case OM_DISPOSE:
            DisconnectImage(cl, obj, data);
            data->image = NULL;
            break;
    }
    return DoSuperMethodA(cl, obj, msg);
    AROS_USERFUNC_EXIT
}

/* Create a private Area subclass; owner must outlive all adapter instances. */
struct MUI_CustomClass *ListAR_CreateImageAdapterClass(struct Library *owner)
{
    return MUI_CreateCustomClass(owner, (ClassID)MUIC_Area, NULL,
        sizeof(struct ImageAdapterData), ImageAdapterDispatcher);
}

/* Borrow a detached passive Area image. Failure leaves ownership unchanged. */
Object *ListAR_NewImageAdapter(struct MUI_CustomClass *adapter, Object *image)
{
    Object *obj;
    struct ImageAdapterData *data;

    if (!adapter || !image)
        return NULL;
    obj = NewObject(adapter->mcc_Class, NULL,
        MUIA_FillArea, FALSE,
        MUIA_Frame, MUIV_Frame_None,
        MUIA_InnerLeft, 0, MUIA_InnerRight, 0,
        MUIA_InnerTop, 0, MUIA_InnerBottom, 0,
        TAG_DONE);
    if (obj)
    {
        data = INST_DATA(adapter->mcc_Class, obj);
        data->image = image;
        data->connected = data->image_connected = FALSE;
        data->setup = data->image_setup = FALSE;
        data->shown = data->image_shown = FALSE;
    }
    return obj;
}

/* Query the actual setup result before publishing a List image handle. */
BOOL ListAR_ImageAdapterReady(struct MUI_CustomClass *adapter, Object *obj)
{
    struct ImageAdapterData *data;

    if (!adapter || !obj)
        return FALSE;
    data = INST_DATA(adapter->mcc_Class, obj);
    return data->connected && data->image_connected &&
        data->setup && data->image_setup;
}
