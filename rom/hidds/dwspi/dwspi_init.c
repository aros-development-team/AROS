/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    Desc: Finding the DesignWare SSI controllers. How is machine specific,
          so an arch replaces this file; without one there are none.
*/

#include <aros/symbolsets.h>

#include LC_LIBDEFS_FILE
#include "dwspi_intern.h"

static int DWSPI_Init(LIBBASETYPEPTR LIBBASE)
{
    return FALSE;
}

ADD2INITLIB(DWSPI_Init, 0)
