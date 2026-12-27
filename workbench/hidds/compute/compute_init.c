/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    Desc: compute.hidd initialisation
*/

#include <aros/debug.h>
#include <aros/symbolsets.h>

#include <hidd/hidd.h>
#include <hidd/compute.h>
#include <proto/exec.h>
#include <proto/oop.h>

#include "compute_intern.h"

#include LC_LIBDEFS_FILE

/* the subsystem takes its place among the system's hardware subsystems */
static int ComputeHidd_InitClass(LIBBASETYPEPTR LIBBASE)
{
    OOP_Object *root;

    LIBBASE->csd.hwAttrBase = OOP_ObtainAttrBase(IID_HW);
    if (!LIBBASE->csd.hwAttrBase)
        return FALSE;

    root = OOP_NewObject(NULL, CLID_HW_Root, NULL);
    if (root && HW_AddDriver(root, LIBBASE->csd.hwClass, NULL))
        return TRUE;

    D(bug("[Compute] the subsystem could not be registered\n"));
    return FALSE;
}

ADD2INITLIB(ComputeHidd_InitClass, 0)
