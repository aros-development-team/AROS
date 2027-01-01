/*
    Copyright 2026, The AROS Development Team. All rights reserved.

    Desc: the cards as compute devices. An object of a subclass of
          hidd.compute is added to the compute subsystem for each card the
          driver runs, so a card can be found and used for computing
          without a display of its own. Its CreateObject hands out a Vulkan driver
          object for its card as the display's does; radv.amdd itself is
          only opened then.
*/

#include "amdgpu_intern.h"

#include <aros/debug.h>
#include <proto/exec.h>
#include <proto/oop.h>
#include <proto/utility.h>
#include <hidd/compute.h>
#include <hidd/vulkan_hidd.h>

/* drm-aros/drm_drv.c, drm-aros/amdgpu_aros.c */
int amdgpu_aros_card_count(void);
BOOL amdgpu_aros_has_3d(int card);
void *amdgpu_aros_pcidevice(int card);

/* This file's own attribute base, obtained when the object is created */
static OOP_AttrBase computeHiddAB;

#undef HiddAttrBase
#define HiddAttrBase    computeHiddAB

/* The class's own attribute: which of the driver's cards an object is */
#define IID_Hidd_Compute_Amdgpu     "hidd.compute.amdgpu"
#define aHidd_Compute_Amdgpu_Card   (XSD(cl)->computeAttrBase + 0)

struct AmdgpuComputeData
{
    LONG card;
};

static OOP_Object *AmdgpuCompute__Root__New(OOP_Class *cl, OOP_Object *o, struct pRoot_New *msg)
{
    o = (OOP_Object *)OOP_DoSuperMethod(cl, o, (OOP_Msg)msg);
    if (o)
    {
        struct AmdgpuComputeData *data = OOP_INST_DATA(cl, o);

        data->card = (LONG)GetTagData(aHidd_Compute_Amdgpu_Card, 0, msg->attrList);
    }
    return o;
}

/* The classes of object the card computes with: Vulkan, unless radv.amdd was looked for and is not there */
static ULONG AmdgpuCompute__Hidd_Compute__GetObjectClasses(OOP_Class *cl, OOP_Object *o,
    struct pHidd_Compute_GetObjectClasses *msg)
{
    if (XSD(cl)->radvAmddFailed)
        return 0;

    if (msg->classIDs && msg->max > 0)
        msg->classIDs[0] = CLID_Hidd_Vulkan;
    return 1;
}

static OOP_Object *AmdgpuCompute__Hidd_Compute__CreateObject(OOP_Class *cl, OOP_Object *o,
    struct pHidd_Compute_CreateObject *msg)
{
    struct AmdgpuComputeData *data = OOP_INST_DATA(cl, o);

    /* A Vulkan object from radv.amdd, opened on first use with the caller's base class */
    if (msg->cl && (msg->cl == OOP_FindClass(CLID_Hidd_Vulkan)))
        return HIDDAmdgpuAMDDVulkanObject(XSD(cl), data->card, msg->cl, NULL, msg->attrList);

    return NULL;
}

/* Add a compute device for each card the driver runs to the compute subsystem */
VOID HIDDAmdgpuComputeInit(OOP_Class *cl, OOP_Object *gfx)
{
    struct Amdgpu_staticdata *sd = XSD(cl);
    OOP_Object *root;
    int card;

    /* compute.hidd has the subsystem and the base class; without it the
       cards are simply not offered for computing */
    if (!sd->computeBase && !(sd->computeBase = OpenLibrary("compute.hidd", 0)))
        return;

    if (!computeHiddAB && !(computeHiddAB = OOP_ObtainAttrBase(IID_Hidd)))
        return;
    if (!sd->computeAttrBase && !(sd->computeAttrBase = OOP_ObtainAttrBase(IID_Hidd_Compute_Amdgpu)))
        return;

    if (!sd->computeclass)
    {
        struct OOP_MethodDescr root_descr[] =
        {
            {(OOP_MethodFunc)AmdgpuCompute__Root__New, moRoot_New},
            {NULL, 0}
        };
        struct OOP_MethodDescr compute_descr[] =
        {
            {(OOP_MethodFunc)AmdgpuCompute__Hidd_Compute__GetObjectClasses, moHidd_Compute_GetObjectClasses},
            {(OOP_MethodFunc)AmdgpuCompute__Hidd_Compute__CreateObject, moHidd_Compute_CreateObject},
            {NULL, 0}
        };
        struct OOP_InterfaceDescr ifdescr[] =
        {
            {root_descr, IID_Root, 1},
            {compute_descr, IID_Hidd_Compute, 2},
            {NULL, NULL, 0}
        };
        OOP_AttrBase MetaAttrBase = OOP_GetAttrBase(IID_Meta);
        struct TagItem ctags[] =
        {
            {aMeta_SuperID, (IPTR)CLID_Hidd_Compute},
            {aMeta_InterfaceDescr, (IPTR)ifdescr},
            {aMeta_InstSize, sizeof(struct AmdgpuComputeData)},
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

    for (card = 0; card < amdgpu_aros_card_count(); card++)
    {
        struct TagItem tags[] =
        {
            { aHidd_Name,                (IPTR)"amdgpu.hidd" },
            { aHidd_HardwareName,        (IPTR)"AMD Radeon"  },
            { aHidd_Compute_Amdgpu_Card, card                },
            { TAG_DONE,                  0                   }
        };
        OOP_Object *compute;

        if (!amdgpu_aros_has_3d(card))
            continue;

        compute = HW_AddDriver(root, sd->computeclass, tags);

        /* the driver exposes it, and it is that PCI device */
        if (compute)
        {
            HIDD_AddRelation(gfx, vHidd_Relation_Exposes, compute, NULL);
            HIDD_AddRelation(compute, vHidd_Relation_Device, (OOP_Object *)amdgpu_aros_pcidevice(card), NULL);
        }
    }
}
