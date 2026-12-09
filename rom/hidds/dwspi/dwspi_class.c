/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    Desc: The bus class: a hidd.spi on a DesignWare SSI controller.
*/

#include <aros/symbolsets.h>
#include <proto/exec.h>
#include <proto/oop.h>
#include <proto/utility.h>

#include <hidd/spi.h>
#include <utility/tagitem.h>

#include LC_LIBDEFS_FILE
#include "dwspi_intern.h"

/* A unit is the controller at that index, set up at init */
OOP_Object *DWSPI__Root__New(OOP_Class *cl, OOP_Object *o, struct pRoot_New *msg)
{
    struct dwspi_staticdata *psd = PSD(cl);
    struct pRoot_New superMsg;
    struct TagItem superTags[2];
    IPTR unit = GetTagData(aHidd_SPI_Unit, 0, msg->attrList);

    if (unit >= psd->ctrlCount || !psd->ctrl[unit].base)
        return NULL;

    superTags[0].ti_Tag  = aHidd_SPI_Name;
    superTags[0].ti_Data = (IPTR)psd->ctrl[unit].name;
    superTags[1].ti_Tag  = TAG_MORE;
    superTags[1].ti_Data = (IPTR)msg->attrList;
    superMsg.mID      = msg->mID;
    superMsg.attrList = superTags;

    o = (OOP_Object *)OOP_DoSuperMethod(cl, o, (OOP_Msg)&superMsg);
    if (o)
    {
        struct dwspi_busdata *data = OOP_INST_DATA(cl, o);

        data->ctrl = &psd->ctrl[unit];
    }
    return o;
}

void DWSPI__Root__Get(OOP_Class *cl, OOP_Object *o, struct pRoot_Get *msg)
{
    struct dwspi_busdata *data = OOP_INST_DATA(cl, o);
    ULONG idx;

    if (IS_SPI_ATTR(msg->attrID, idx) && idx == aoHidd_SPI_ChipSelects)
    {
        *msg->storage = data->ctrl->ncs;
        return;
    }
    OOP_DoSuperMethod(cl, o, (OOP_Msg)msg);
}

BOOL DWSPI__Hidd_SPI__Transfer(OOP_Class *cl, OOP_Object *o, struct pHidd_SPI_Transfer *msg)
{
    struct dwspi_busdata *data = OOP_INST_DATA(cl, o);
    struct dwspi_ctrl *ctrl = data->ctrl;
    BOOL ok;

    if (!msg->length)
        return TRUE;
    if (msg->chipSelect >= ctrl->ncs)
        return FALSE;

    ObtainSemaphore(&ctrl->lock);
    ok = DWSPI_HWTransfer(ctrl, msg->chipSelect, msg->mode, msg->speed,
                          msg->txBuffer, msg->rxBuffer, msg->length);
    ReleaseSemaphore(&ctrl->lock);

    return ok;
}
