/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    Desc: Finding the DesignWare i2c controllers. How is machine specific,
          so an arch replaces this file; without one there are none.
*/

#include <aros/symbolsets.h>

#include LC_LIBDEFS_FILE
#include "dwi2c_intern.h"

static int DWI2C_Init(LIBBASETYPEPTR LIBBASE)
{
    return FALSE;
}

ADD2INITLIB(DWI2C_Init, 0)
