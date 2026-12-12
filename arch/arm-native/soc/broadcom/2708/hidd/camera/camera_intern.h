#ifndef CAMERA_INTERN_H
#define CAMERA_INTERN_H

/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.
*/

#include <exec/libraries.h>
#include <oop/oop.h>

struct CameraSensorData
{
    OOP_Object  *bus;
};

struct camera_staticdata
{
    struct Library  *cs_OOPBase;
    OOP_Class       *sensorClass;
    OOP_AttrBase     sensorAB;
};

struct CameraSensorBase
{
    struct Library              csb_Lib;
    struct camera_staticdata    csd;
};

#define CSD(cl)     (&((struct CameraSensorBase *)(cl)->UserData)->csd)

#endif /* CAMERA_INTERN_H */
