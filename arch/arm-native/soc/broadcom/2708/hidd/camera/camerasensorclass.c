/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    Desc: hidd.camera.sensor, the base of image sensor classes. It keeps
    the i2c bus; everything else is for the subclass, and fails here.
*/

#include <aros/symbolsets.h>
#include <proto/oop.h>
#include <proto/utility.h>

#include LC_LIBDEFS_FILE

#undef HiddCameraSensorAB
#define HiddCameraSensorAB  (CSD(cl)->sensorAB)

OOP_Object *CameraSensor__Root__New(OOP_Class *cl, OOP_Object *o, struct pRoot_New *msg)
{
    OOP_Object *bus = (OOP_Object *)GetTagData(aHidd_CameraSensor_I2CBus, 0, msg->attrList);

    if (!bus)
        return NULL;
    o = (OOP_Object *)OOP_DoSuperMethod(cl, o, (OOP_Msg)msg);
    if (o)
        ((struct CameraSensorData *)OOP_INST_DATA(cl, o))->bus = bus;
    return o;
}

VOID CameraSensor__Root__Get(OOP_Class *cl, OOP_Object *o, struct pRoot_Get *msg)
{
    struct CameraSensorData *data = OOP_INST_DATA(cl, o);
    ULONG idx;

    if (IS_IF_ATTR(msg->attrID, idx, HiddCameraSensorAB, num_Hidd_CameraSensor_Attrs))
    {
        switch (idx)
        {
        case aoHidd_CameraSensor_I2CBus:    *msg->storage = (IPTR)data->bus; return;
        case aoHidd_CameraSensor_Model:     *msg->storage = (IPTR)"unknown"; return;
        case aoHidd_CameraSensor_Lanes:     *msg->storage = 0; return;
        case aoHidd_CameraSensor_ModeCount: *msg->storage = 0; return;
        }
    }
    OOP_DoSuperMethod(cl, o, (OOP_Msg)msg);
}

BOOL CameraSensor__Hidd_CameraSensor__GetMode(OOP_Class *cl, OOP_Object *o, struct pHidd_CameraSensor_GetMode *msg)
{
    return FALSE;
}

BOOL CameraSensor__Hidd_CameraSensor__Start(OOP_Class *cl, OOP_Object *o, struct pHidd_CameraSensor_Start *msg)
{
    return FALSE;
}

void CameraSensor__Hidd_CameraSensor__Stop(OOP_Class *cl, OOP_Object *o, struct pHidd_CameraSensor_Stop *msg)
{
}

BOOL CameraSensor__Hidd_CameraSensor__SetControl(OOP_Class *cl, OOP_Object *o, struct pHidd_CameraSensor_SetControl *msg)
{
    return FALSE;
}

BOOL CameraSensor__Hidd_CameraSensor__GetControl(OOP_Class *cl, OOP_Object *o, struct pHidd_CameraSensor_GetControl *msg)
{
    return FALSE;
}

BOOL CameraSensor__Hidd_CameraSensor__QueryControl(OOP_Class *cl, OOP_Object *o, struct pHidd_CameraSensor_QueryControl *msg)
{
    return FALSE;
}

BOOL CameraSensor__Hidd_CameraSensor__SetMode(OOP_Class *cl, OOP_Object *o, struct pHidd_CameraSensor_SetMode *msg)
{
    return FALSE;
}

static int CameraSensor_Init(LIBBASETYPEPTR LIBBASE)
{
    struct Library *OOPBase = LIBBASE->csd.cs_OOPBase;

    LIBBASE->csd.sensorAB = OOP_ObtainAttrBase(IID_Hidd_CameraSensor);
    return LIBBASE->csd.sensorAB != 0;
}

ADD2INITLIB(CameraSensor_Init, 0)
