#ifndef COMPUTE_INTERN_H
#define COMPUTE_INTERN_H

/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    Desc: compute.hidd internals
*/

#include <exec/libraries.h>
#include <oop/oop.h>

struct ComputeData
{
    ULONG                       unused;
};

struct compute_staticdata
{
    OOP_Class                  *computeClass;   /* CLID_Hidd_Compute */
    OOP_Class                  *hwClass;        /* CLID_HW_Compute */
    OOP_Object                 *hwObject;       /* the subsystem */
    OOP_AttrBase                hwAttrBase;
};

struct computebase
{
    struct Library              LibNode;
    struct compute_staticdata   csd;
};

#define CSD(cl) (&((struct computebase *)(cl)->UserData)->csd)

#endif /* COMPUTE_INTERN_H */
