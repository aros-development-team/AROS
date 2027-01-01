/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    Desc: CLID_HW_Compute - the compute device subsystem
*/

#include <aros/debug.h>

#include <hidd/hidd.h>
#include <hidd/compute.h>
#include <oop/oop.h>
#include <utility/tagitem.h>
#include <proto/oop.h>

#include "compute_intern.h"

#undef HWAttrBase
#define HWAttrBase (CSD(cl)->hwAttrBase)

/* the subsystem is a singleton: every New returns the one object */
OOP_Object *ComputeHW__Root__New(OOP_Class *cl, OOP_Object *o, struct pRoot_New *msg)
{
    struct compute_staticdata *csd = CSD(cl);

    if (!csd->hwObject)
    {
        struct TagItem new_tags[] =
        {
            { aHW_ClassName, (IPTR)"Compute devices" },
            { TAG_DONE,      0                       }
        };
        struct pRoot_New new_msg =
        {
            .mID      = msg->mID,
            .attrList = new_tags
        };

        csd->hwObject = (OOP_Object *)OOP_DoSuperMethod(cl, o, &new_msg.mID);
    }
    return csd->hwObject;
}

VOID ComputeHW__Root__Dispose(OOP_Class *cl, OOP_Object *o, OOP_Msg msg)
{
    /* never disposed */
}
