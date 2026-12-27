/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    Desc: hidd.pwm base class. It holds what every controller has; driving
          the channels is the driver's.
*/

#include <aros/symbolsets.h>
#include <proto/exec.h>
#include <proto/oop.h>
#include <proto/utility.h>

#include <hidd/pwm.h>
#include <utility/tagitem.h>

#include LC_LIBDEFS_FILE

/* No static attribute base, so the class can live in ROM */
#undef HiddPWMAttrBase
#define HiddPWMAttrBase (SD(cl)->hiddPWMAB)

OOP_Object *PWM__Root__New(OOP_Class *cl, OOP_Object *o, struct pRoot_New *msg)
{
    o = (OOP_Object *)OOP_DoSuperMethod(cl, o, (OOP_Msg)msg);
    if (o)
    {
        struct pwm_data *data = OOP_INST_DATA(cl, o);
        struct Library *UtilityBase = TaggedOpenLibrary(TAGGEDOPEN_UTILITY);

        data->name = (STRPTR)"pwm?";
        data->unit = 0;
        if (UtilityBase)
        {
            data->name = (STRPTR)GetTagData(aHidd_PWM_Name, (IPTR)data->name, msg->attrList);
            data->unit = GetTagData(aHidd_PWM_Unit, 0, msg->attrList);
            CloseLibrary(UtilityBase);
        }
    }
    return o;
}

void PWM__Root__Get(OOP_Class *cl, OOP_Object *o, struct pRoot_Get *msg)
{
    struct pwm_data *data = OOP_INST_DATA(cl, o);
    ULONG idx;

    if (IS_PWM_ATTR(msg->attrID, idx))
    {
        switch (idx)
        {
        case aoHidd_PWM_Name:
            *msg->storage = (IPTR)data->name;
            return;
        case aoHidd_PWM_Unit:
            *msg->storage = data->unit;
            return;
        case aoHidd_PWM_Channels:
        case aoHidd_PWM_RPM:
            *msg->storage = 0;
            return;
        }
    }
    OOP_DoSuperMethod(cl, o, (OOP_Msg)msg);
}

/* The driver's job */
BOOL PWM__Hidd_PWM__Set(OOP_Class *cl, OOP_Object *o, struct pHidd_PWM_Set *msg)
{
    return FALSE;
}

static int PWM_Init(LIBBASETYPEPTR LIBBASE)
{
    LIBBASE->sd.hiddPWMAB = OOP_ObtainAttrBase(IID_Hidd_PWM);

    return LIBBASE->sd.hiddPWMAB != 0;
}

ADD2INITLIB(PWM_Init, 0)
