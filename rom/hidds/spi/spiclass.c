/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    Desc: hidd.spi base class. It holds what every bus has; the transfer
          is the driver's.
*/

#include <aros/symbolsets.h>
#include <proto/exec.h>
#include <proto/oop.h>
#include <proto/utility.h>

#include <hidd/spi.h>
#include <utility/tagitem.h>

#include LC_LIBDEFS_FILE

/* No static attribute base, so the class can live in ROM */
#undef HiddSPIAttrBase
#define HiddSPIAttrBase (SD(cl)->hiddSPIAB)

OOP_Object *SPI__Root__New(OOP_Class *cl, OOP_Object *o, struct pRoot_New *msg)
{
    o = (OOP_Object *)OOP_DoSuperMethod(cl, o, (OOP_Msg)msg);
    if (o)
    {
        struct spi_data *data = OOP_INST_DATA(cl, o);
        struct Library *UtilityBase = TaggedOpenLibrary(TAGGEDOPEN_UTILITY);

        data->name = (STRPTR)"spi?";
        data->unit = 0;
        if (UtilityBase)
        {
            data->name = (STRPTR)GetTagData(aHidd_SPI_Name, (IPTR)data->name, msg->attrList);
            data->unit = GetTagData(aHidd_SPI_Unit, 0, msg->attrList);
            CloseLibrary(UtilityBase);
        }
    }
    return o;
}

void SPI__Root__Get(OOP_Class *cl, OOP_Object *o, struct pRoot_Get *msg)
{
    struct spi_data *data = OOP_INST_DATA(cl, o);
    ULONG idx;

    if (IS_SPI_ATTR(msg->attrID, idx))
    {
        switch (idx)
        {
        case aoHidd_SPI_Name:
            *msg->storage = (IPTR)data->name;
            return;
        case aoHidd_SPI_Unit:
            *msg->storage = data->unit;
            return;
        case aoHidd_SPI_ChipSelects:
            *msg->storage = 0;
            return;
        }
    }
    OOP_DoSuperMethod(cl, o, (OOP_Msg)msg);
}

/* The driver's job */
BOOL SPI__Hidd_SPI__Transfer(OOP_Class *cl, OOP_Object *o, struct pHidd_SPI_Transfer *msg)
{
    return FALSE;
}

static int SPI_Init(LIBBASETYPEPTR LIBBASE)
{
    LIBBASE->sd.hiddSPIAB = OOP_ObtainAttrBase(IID_Hidd_SPI);

    return LIBBASE->sd.hiddSPIAB != 0;
}

ADD2INITLIB(SPI_Init, 0)
