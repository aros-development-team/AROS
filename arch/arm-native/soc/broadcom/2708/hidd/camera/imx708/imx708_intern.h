#ifndef IMX708_INTERN_H
#define IMX708_INTERN_H

/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.
*/

#include <exec/libraries.h>
#include <oop/oop.h>

#define CLID_Hidd_CameraSensor_IMX708   "hidd.camera.sensor.imx708"

struct IMX708Data
{
    OOP_Object  *dev;           /* the sensor, i2c 0x1a */
    OOP_Object  *lens;          /* DW9817 focus lens, i2c 0x0c; NULL if none */
    ULONG        module;        /* 0x0000: wide lens, NoIR */
    ULONG        mode;          /* the mode Start() set, or will */
    BOOL         streaming;
    LONG         exposure, again, dgain, vblank, hflip, vflip, test, focus;
    LONG         lenspos;       /* where the lens is now */
};

struct imx708_staticdata
{
    struct Library  *cs_OOPBase;
    struct Library  *cs_DOSBase;
    OOP_Class       *imxClass;
    OOP_AttrBase     sensorAB;
    OOP_AttrBase     i2cDevAB;
    OOP_MethodID     i2cDevMB;
};

struct IMX708Base
{
    struct Library              ib_Lib;
    struct imx708_staticdata    isd;
};

#define ISD(cl)     (&((struct IMX708Base *)(cl)->UserData)->isd)

#endif /* IMX708_INTERN_H */
