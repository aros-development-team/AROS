/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    Desc: the card as a compute device. An object of a subclass of
          hidd.compute is added to the compute subsystem when the card is
          set up, so the card can be found and used for computing without
          a display. Its CreateObject hands out the card's Vulkan driver
          object as the display's does; the Vulkan driver itself is only
          loaded then.
*/

#include "nvgfx_intern.h"

#include <aros/debug.h>
#include <proto/exec.h>
#include <proto/oop.h>
#include <hidd/compute.h>
#include <hidd/vulkan_hidd.h>

/* This file's own attribute base, obtained when the object is created */
static OOP_AttrBase computeHiddAB;

#undef HiddAttrBase
#define HiddAttrBase    computeHiddAB

/* The classes of object the card computes with: Vulkan, unless its driver was looked for and is not there */
static ULONG NVGfxCompute__Hidd_Compute__GetObjectClasses(OOP_Class *cl, OOP_Object *o,
    struct pHidd_Compute_GetObjectClasses *msg)
{
    if (SD(cl)->nvkNvddFailed)
        return 0;

    if (msg->classIDs && msg->max > 0)
        msg->classIDs[0] = CLID_Hidd_Vulkan;
    return 1;
}

static OOP_Object *NVGfxCompute__Hidd_Compute__CreateObject(OOP_Class *cl, OOP_Object *o,
    struct pHidd_Compute_CreateObject *msg)
{
    /* A Vulkan object, from nvk.nvdd (opened on first use with the caller's
       base class); NULL for a card NVK cannot drive */
    if (msg->cl && (msg->cl == OOP_FindClass(CLID_Hidd_Vulkan)))
        return HIDDNVGfxNVDDVulkanObject(SD(cl), msg->cl, NULL, msg->attrList);

    return NULL;
}

/* Add the compute device of the card 'gfx' drives to the compute subsystem */
VOID HIDDNVGfxComputeInit(OOP_Class *cl, OOP_Object *gfx)
{
    struct staticdata *sd = SD(cl);
    struct TagItem tags[] =
    {
        { TAG_IGNORE, (IPTR)"nvgfx.hidd"        },
        { TAG_IGNORE, (IPTR)sd->hardwarename    },
        { TAG_DONE,   0                         }
    };
    OOP_Object *root, *compute;

    /* compute.hidd has the subsystem and the base class; without it the
       card is simply not offered for computing */
    if (!sd->computeBase && !(sd->computeBase = OpenLibrary("compute.hidd", 0)))
        return;

    if (!computeHiddAB && !(computeHiddAB = OOP_ObtainAttrBase(IID_Hidd)))
        return;

    if (!sd->computeclass)
    {
        struct OOP_MethodDescr compute_descr[] =
        {
            {(OOP_MethodFunc)NVGfxCompute__Hidd_Compute__GetObjectClasses, moHidd_Compute_GetObjectClasses},
            {(OOP_MethodFunc)NVGfxCompute__Hidd_Compute__CreateObject, moHidd_Compute_CreateObject},
            {NULL, 0}
        };
        struct OOP_InterfaceDescr ifdescr[] =
        {
            {compute_descr, IID_Hidd_Compute, 2},
            {NULL, NULL, 0}
        };
        OOP_AttrBase MetaAttrBase = OOP_GetAttrBase(IID_Meta);
        struct TagItem ctags[] =
        {
            {aMeta_SuperID, (IPTR)CLID_Hidd_Compute},
            {aMeta_InterfaceDescr, (IPTR)ifdescr},
            {aMeta_InstSize, sizeof(ULONG)},
            {TAG_DONE, 0}
        };

        sd->computeclass = (OOP_Class *)OOP_NewObject(NULL, CLID_HiddMeta, ctags);
        if (!sd->computeclass)
            return;
        sd->computeclass->UserData = cl->UserData;
    }

    root = OOP_NewObject(NULL, CLID_HW_Compute, NULL);
    if (!root)
        return;

    tags[0].ti_Tag = aHidd_Name;
    tags[1].ti_Tag = aHidd_HardwareName;
    compute = HW_AddDriver(root, sd->computeclass, tags);

    /* the driver exposes it */
    if (compute)
        HIDD_AddRelation(gfx, vHidd_Relation_Exposes, compute, NULL);
}
