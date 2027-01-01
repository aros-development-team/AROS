/*
    Copyright (C) 2026-2027, The AROS Development Team. All rights reserved.
*/

#ifndef DRM_INTERN_H
#define DRM_INTERN_H

#include <exec/libraries.h>
#include <oop/oop.h>

struct HIDDDRMI2CData
{
    IPTR i2c_adapter;
};

struct DRMLibBase
{
    struct Library  lib;
    OOP_Class       *i2cclass;      /* CLID_Hidd_I2C_DRM */
};

#endif /* DRM_INTERN_H */
