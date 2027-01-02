/* Copyright (C) 2026, The AROS Development Team. All rights reserved. */
#include <exec/memory.h>
#include <proto/exec.h>
#include <proto/alib.h>
#include <proto/intuition.h>
#include <proto/muimaster.h>
#include "listar.h"
#include "listar_private.h"
#include "imageadapter.h"

/****** ListAR.mcc/MUIC_ListAR ***********************************************
*
*   NAME
*       MUIC_ListAR
*
*   SUPERCLASS
*       List.mui
*
*   DESCRIPTION
*       Display managed images in list entries. Register detached passive
*       Area objects while the list is not set up. Successful registration
*       transfers exclusive ownership to the list until disposal.
*       Registered images survive cleanup; their display handles do not.
*       Obtain a fresh handle during each setup cycle. An unavailable image
*       does not prevent the list or other images from being set up.
*
*   NOTES
*       Use the owning GUI task. Do not mutate or dispose the list from
*       image callbacks during lifecycle operations. Keep borrowed image
*       data valid until image disposal. Do not share registered objects
*       with another owner or register them through the legacy List API.
*       This AROS-specific subclass does not extend the List.mui API.
*
*   SEE ALSO
*       MUIM_ListAR_RegisterImage, MUIM_ListAR_GetImage
*
*/

/* Invalidate handles before deleting them while the superclass is set up. */
static void ReleaseHandles(Object *obj, struct ListAR_DATA *data)
{
    struct ListARImage *entry;
    for (entry = data->images; entry; entry = entry->next)
    {
        IPTR handle = entry->handle;
        entry->handle = 0;
        if (handle)
            DoMethod(obj, MUIM_List_DeleteImage, handle);
    }
}

/* Construct an empty list; create the private class lazily on registration. */
IPTR ListAR__OM_NEW(Class *cl, Object *obj, struct opSet *msg)
{
    struct ListAR_DATA *data;
    obj = (Object *)DoSuperMethodA(cl, obj, (Msg)msg);
    if (!obj)
        return 0;
    data = INST_DATA(cl, obj);
    data->images = NULL;
    data->adapterClass = NULL;
    data->active = data->busy = FALSE;
    return (IPTR)obj;
}

/* Release adapters before their borrowed images and private class. */
IPTR ListAR__OM_DISPOSE(Class *cl, Object *obj, Msg msg)
{
    struct ListAR_DATA *data = INST_DATA(cl, obj);
    data->busy = TRUE;
    data->active = FALSE;
    ReleaseHandles(obj, data);
    while (data->images)
    {
        struct ListARImage *entry = data->images;
        data->images = entry->next;
        MUI_DisposeObject(entry->adapter);
        MUI_DisposeObject(entry->image);
        FreeVec(entry);
    }
    if (data->adapterClass)
        MUI_DeleteCustomClass(data->adapterClass);
    return DoSuperMethodA(cl, obj, msg);
}

/* Create handles after superclass setup. Keep failed optional images unavailable until the next setup. */
IPTR ListAR__MUIM_Setup(Class *cl, Object *obj, struct MUIP_Setup *msg)
{
    struct ListAR_DATA *data = INST_DATA(cl, obj);
    struct ListARImage *entry;
    if (data->busy || data->active)
        return FALSE;
    data->busy = TRUE;
    if (!DoSuperMethodA(cl, obj, (Msg)msg))
    {
        data->busy = FALSE;
        return FALSE;
    }
    for (entry = data->images; entry; entry = entry->next)
    {
        entry->handle = DoMethod(obj, MUIM_List_CreateImage, (IPTR)entry->adapter, 0);
        if (!entry->handle || !ListAR_ImageAdapterReady(data->adapterClass, entry->adapter))
        {
            if (entry->handle)
                DoMethod(obj, MUIM_List_DeleteImage, entry->handle);
            entry->handle = 0;
        }
    }
    data->active = TRUE;
    data->busy = FALSE;
    return TRUE;
}

/* Remove managed handles before superclass cleanup. */
IPTR ListAR__MUIM_Cleanup(Class *cl, Object *obj, struct MUIP_Cleanup *msg)
{
    struct ListAR_DATA *data = INST_DATA(cl, obj);
    IPTR result;
    if (!data->active || data->busy)
        return FALSE;
    data->busy = TRUE;
    data->active = FALSE;
    ReleaseHandles(obj, data);
    result = DoSuperMethodA(cl, obj, (Msg)msg);
    data->busy = FALSE;
    return result;
}

/****** ListAR.mcc/MUIM_ListAR_RegisterImage **********************************
*
*   NAME
*       MUIM_ListAR_RegisterImage
*
*   SYNOPSIS
*       result = DoMethod(obj, MUIM_ListAR_RegisterImage, (IPTR)image, index);
*
*   FUNCTION
*       Register a detached passive Area image before setup or after cleanup.
*       Transfer
*       exclusive ownership on success. Duplicate indices and objects
*       registered through this method are rejected.
*
*   INPUTS
*       obj - ListAR object.
*       image - Detached passive Area object, not used by another owner.
*       index - ULONG identifying the image within this ListAR.
*
*   RESULT
*       IPTR: TRUE on success, FALSE otherwise. Failure leaves ownership unchanged.
*       Registration fails during setup or lifecycle mutation, for a NULL
*       image, the list itself, an unavailable or nonzero parent attribute,
*       a duplicate index or object, or allocation or adapter creation failure.
*
*   NOTES
*       Use only from the owning GUI task. Do not mix legacy registrations
*       of the same image with managed registration. The caller must keep
*       borrowed source data valid until disposal. Image callbacks must not
*       mutate or dispose the list during lifecycle operations. Failed image
*       setup must unwind its own partial initialization.
*
*   SEE ALSO
*       MUIM_ListAR_GetImage
*
*/
IPTR ListAR__MUIM_ListAR_RegisterImage(Class *cl, Object *obj,
    struct MUIP_ListAR_RegisterImage *msg)
{
    struct ListAR_DATA *data = INST_DATA(cl, obj);
    struct ListARImage *entry;
    IPTR parent = 0;
    if (data->active || data->busy || !msg->image || msg->image == obj)
        return FALSE;
    if (!GetAttr(MUIA_Parent, msg->image, &parent) || parent)
        return FALSE;
    for (entry = data->images; entry; entry = entry->next)
        if (entry->index == msg->index || entry->image == msg->image)
            return FALSE;
    entry = AllocVec(sizeof(*entry), MEMF_CLEAR);
    if (!entry)
        return FALSE;
    if (!data->adapterClass)
        data->adapterClass = ListAR_CreateImageAdapterClass(NULL);
    entry->adapter = ListAR_NewImageAdapter(data->adapterClass, msg->image);
    if (!entry->adapter)
    {
        FreeVec(entry);
        return FALSE;
    }
    entry->image = msg->image;
    entry->index = msg->index;
    entry->next = data->images;
    data->images = entry;
    return TRUE;
}

/****** ListAR.mcc/MUIM_ListAR_GetImage ***************************************
*
*   NAME
*       MUIM_ListAR_GetImage
*
*   SYNOPSIS
*       handle = DoMethod(obj, MUIM_ListAR_GetImage, index);
*
*   FUNCTION
*       Obtain an opaque List image handle for display text.
*
*   INPUTS
*       obj - ListAR object.
*       index - Registered ULONG index.
*
*   RESULT
*       IPTR: Opaque handle while the registered image is available, otherwise
*       zero (including unknown indices, inactive list or lifecycle mutation).
*
*   NOTES
*       Use the owning GUI task. Obtain in the display hook. Do not retain
*       across cleanup or delete
*       the handle directly. An image whose setup fails remains unavailable
*       until the next setup cycle; other images remain usable.
*       The handle is borrowed, not an Object pointer.
*
*   EXAMPLE
*       handle = DoMethod(list, MUIM_ListAR_GetImage, (ULONG)0);
*       if (handle)
*           snprintf(text, sizeof(text), "\033O[%08lx] Item",
*               (unsigned long)handle);
*       else
*           snprintf(text, sizeof(text), "Item");
*
*   SEE ALSO
*       MUIM_ListAR_RegisterImage
*
*/
IPTR ListAR__MUIM_ListAR_GetImage(Class *cl, Object *obj,
    struct MUIP_ListAR_GetImage *msg)
{
    struct ListAR_DATA *data = INST_DATA(cl, obj);
    struct ListARImage *entry;
    if (!data->active || data->busy)
        return 0;
    for (entry = data->images; entry; entry = entry->next)
        if (entry->index == msg->index)
            return entry->handle;
    return 0;
}
