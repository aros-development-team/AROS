/*
    Copyright (C) 2010-2027, The AROS Development Team. All rights reserved.
*/

#include <aros/symbolsets.h>
#include <aros/debug.h>
#include <proto/exec.h>
#include <proto/utility.h>
#include <proto/oop.h>
#include <hidd/i2c.h>

#include <linux/i2c.h>
#include <linux/i2c-algo-bit.h>
#include <drm-aros/drm_aros_i2c.h>

#include "drm_intern.h"

#define METHOD(base, id, name) \
    base##__##id##__##name (OOP_Class *cl, OOP_Object *o, struct p##id##_##name *msg)

extern OOP_AttrBase HiddI2CDRMAttrBase;

OOP_Object * METHOD(DRMI2C, Root, New)
{
    o = (OOP_Object *)OOP_DoSuperMethod(cl, o, (OOP_Msg)msg);

    if (o)
    {
        struct HIDDDRMI2CData * i2cdata = OOP_INST_DATA(cl, o);

        i2cdata->i2c_adapter = GetTagData(aHidd_I2C_DRM_Adapter, (IPTR)0, msg->attrList);

        if (i2cdata->i2c_adapter == (IPTR)0)
        {
            /* Fail creation of driver if i2c_adapter was not passed */
            OOP_MethodID disp_mid = OOP_GetMethodID((STRPTR)IID_Root, moRoot_Dispose);
            OOP_CoerceMethod(cl, o, (OOP_Msg) &disp_mid);
            o = NULL;
        }
    }

    return o;
}

void METHOD(DRMI2C, Hidd_I2C, PutBits)
{
    struct HIDDDRMI2CData * i2cdata = OOP_INST_DATA(cl, o);
    struct i2c_adapter *adap = (struct i2c_adapter *)i2cdata->i2c_adapter;
    struct i2c_algo_bit_data *bit = adap->algo_data;

    bit->setsda(bit->data, msg->sda);
    bit->setscl(bit->data, msg->scl);
}

void METHOD(DRMI2C, Hidd_I2C, GetBits)
{
    struct HIDDDRMI2CData * i2cdata = OOP_INST_DATA(cl, o);
    struct i2c_adapter *adap = (struct i2c_adapter *)i2cdata->i2c_adapter;
    struct i2c_algo_bit_data *bit = adap->algo_data;

    *msg->sda = bit->getsda(bit->data);
    *msg->scl = bit->getscl(bit->data);
}

ADD2LIBS((STRPTR)"i2c.hidd", 0, static struct Library *, I2CBase);
