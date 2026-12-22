/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    Desc: CLID_Hidd_Compute - the base class of the compute devices
*/

#include <aros/debug.h>

#include <hidd/hidd.h>
#include <hidd/compute.h>
#include <oop/oop.h>
#include <proto/oop.h>

#include "compute_intern.h"

/*****************************************************************************************

    NAME
        moHidd_Compute_GetObjectClasses

    SYNOPSIS
        ULONG OOP_DoMethod(OOP_Object *obj, struct pHidd_Compute_GetObjectClasses *msg);

        ULONG HIDD_Compute_GetObjectClasses(OOP_Object *obj, CONST_STRPTR *classIDs,
                                            ULONG max);

    LOCATION
        CLID_Hidd_Compute

    FUNCTION
        Tell which classes of object moHidd_Compute_CreateObject makes for
        the device.

    INPUTS
        obj      - the compute device
        classIDs - where to put the class IDs, or NULL
        max      - the number of entries there is room for

    RESULT
        The number of classes the device makes objects of, which may be
        more than max. Up to max class IDs are stored; the strings belong
        to the device and stay valid as long as it does.

    NOTES
        The answer is what the driver expects of its device. It loads
        nothing, so moHidd_Compute_CreateObject may still return NULL for
        a class listed here, when what the object needs cannot be loaded.

        The base class makes no objects and returns 0.

*****************************************************************************************/

ULONG Compute__Hidd_Compute__GetObjectClasses(OOP_Class *cl, OOP_Object *o,
    struct pHidd_Compute_GetObjectClasses *msg)
{
    return 0;
}

/*****************************************************************************************

    NAME
        moHidd_Compute_CreateObject

    SYNOPSIS
        OOP_Object *OOP_DoMethod(OOP_Object *obj, struct pHidd_Compute_CreateObject *msg);

        OOP_Object *HIDD_Compute_CreateObject(OOP_Object *obj, OOP_Class *cl,
                                              struct TagItem *attrList);

    LOCATION
        CLID_Hidd_Compute

    FUNCTION
        Make an object of the device that implements an API for computing.

    INPUTS
        obj      - the compute device
        cl       - the base class of the object wanted, the same class a
                   display's moHidd_Display_CreateObject is asked with
                   (the hidd.vulkan class for a Vulkan driver object)
        attrList - the attributes to make it with

    RESULT
        The object, which the caller disposes, or NULL when the device has
        none of that class (see moHidd_Compute_GetObjectClasses).

    NOTES
        The base class has nothing to offer and returns NULL. A device's
        driver overrides the method, and loads what the object needs when
        it is first asked.

*****************************************************************************************/

OOP_Object *Compute__Hidd_Compute__CreateObject(OOP_Class *cl, OOP_Object *o,
    struct pHidd_Compute_CreateObject *msg)
{
    return NULL;
}
