/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    Desc: controller.hidd devices for the XInput gamepad class.

    controller.hidd lives on disk. This class is ROM resident, so pads seen
    before DOS is available are not bound until then (xbidCtrlDeferBinding);
    the class scan that follows DOS startup binds them. When DOS is up and
    controller.hidd still cannot be opened the binding proceeds without a
    controller device, i.e. with the class' own gamepad structure only.
*/

#define __OOP_NOATTRBASES__
#define __OOP_NOMETHODBASES__

#include "debug.h"
#include "xbid.class.h"
#include "xbidcontroller.h"

#include <hidd/hidd.h>
#include <hidd/input.h>
#include <hidd/controller.h>
#include <oop/oop.h>
#include <proto/oop.h>
#include <proto/exec.h>
#include <proto/utility.h>
#include <proto/poseidon.h>

/* attribute and method bases live in the class base */
#undef HiddAttrBase
#undef HiddControllerAB
#undef HWAttrBase
#undef HWBase
#undef HiddControllerBase
#undef HWControllerBase
#define HiddAttrBase        (xbidb->CtrlAB[0])
#define HiddControllerAB    (xbidb->CtrlAB[1])
#define HWAttrBase          (xbidb->CtrlAB[2])
#define HWBase              (xbidb->CtrlMB[0])
#define HiddControllerBase  (xbidb->CtrlMB[1])
#define HWControllerBase    (xbidb->CtrlMB[2])

struct XBIDCtrlDev
{
    struct XBIDClassController *Binding;
};

/*****************************************************************************************
    the device class (a subclass of CLID_Hidd_Controller created by hand)
*****************************************************************************************/

static OOP_Object *XCtrl__Root__New(OOP_Class *cl, OOP_Object *o, struct pRoot_New *msg)
{
    struct XBIDClassBase *xbidb = (struct XBIDClassBase *)cl->UserData;
    struct XBIDClassController *xbidc = (struct XBIDClassController *)GetTagData(aHidd_DriverData, 0, msg->attrList);

    if (!xbidc)
        return NULL;
    o = (OOP_Object *)OOP_DoSuperMethod(cl, o, (OOP_Msg)msg);
    if (o)
    {
        struct XBIDCtrlDev *data = OOP_INST_DATA(cl, o);
        data->Binding = xbidc;
    }
    return o;
}

static VOID XCtrl__Root__Dispose(OOP_Class *cl, OOP_Object *o, OOP_Msg msg)
{
    OOP_DoSuperMethod(cl, o, msg);
}

/* Hand an output request to the pad's task, which owns the pipes */
static void xbidCtrlSignalTask(struct XBIDClassController *xbidc)
{
    if (xbidc->Task && xbidc->TaskMsgPort)
        Signal(xbidc->Task, 1L << xbidc->TaskMsgPort->mp_SigBit);
}

static BOOL XCtrl__Hidd_Controller__SetRumble(OOP_Class *cl, OOP_Object *o, struct pHidd_Controller_SetRumble *msg)
{
    struct XBIDCtrlDev *data = OOP_INST_DATA(cl, o);
    struct XBIDClassController *xbidc = data->Binding;
    struct XBIDCtrl *ctrl;

    if (!msg->params || !xbidc)
        return FALSE;

    Forbid();
    ctrl = xbidc->Ctrl;
    if (ctrl)
    {
        ctrl->RumbleLow = msg->params->low;
        ctrl->RumbleHigh = msg->params->high;
        ctrl->RumblePending = TRUE;
        xbidCtrlSignalTask(xbidc);
    }
    Permit();

    return (BOOL)OOP_DoSuperMethod(cl, o, &msg->mID);
}

static BOOL XCtrl__Hidd_Controller__SetPlayerIndex(OOP_Class *cl, OOP_Object *o, struct pHidd_Controller_SetPlayerIndex *msg)
{
    struct XBIDCtrlDev *data = OOP_INST_DATA(cl, o);
    struct XBIDClassController *xbidc = data->Binding;
    struct XBIDCtrl *ctrl;

    if (!xbidc)
        return FALSE;

    Forbid();
    ctrl = xbidc->Ctrl;
    if (ctrl)
    {
        ctrl->Player = msg->index;
        ctrl->LEDPending = TRUE;
        xbidCtrlSignalTask(xbidc);
    }
    Permit();

    return (BOOL)OOP_DoSuperMethod(cl, o, &msg->mID);
}

/*****************************************************************************************
    class level setup
*****************************************************************************************/

BOOL xbidCtrlInit(struct XBIDClassBase *xbidb)
{
    BOOL ok = FALSE;

    ObtainSemaphore(&xbidb->CtrlLock);
    if (xbidb->CtrlClass)
    {
        ReleaseSemaphore(&xbidb->CtrlLock);
        return TRUE;
    }

    if (!xbidb->CtrlHiddBase)
        xbidb->CtrlHiddBase = OpenLibrary("controller.hidd", 0);
    if (xbidb->CtrlHiddBase)
    {
        struct OOP_ABDescr attrbases[] =
        {
            { IID_Hidd,            (OOP_AttrBase *)&xbidb->CtrlAB[0] },
            { IID_Hidd_Controller, (OOP_AttrBase *)&xbidb->CtrlAB[1] },
            { IID_HW,              (OOP_AttrBase *)&xbidb->CtrlAB[2] },
            { NULL,                NULL                                 }
        };

        if (OOP_ObtainAttrBases(attrbases))
        {
            OOP_AttrBase MetaAttrBase = OOP_ObtainAttrBase(IID_Meta);

            xbidb->CtrlMB[0] = OOP_GetMethodID(IID_HW, 0);
            xbidb->CtrlMB[1] = OOP_GetMethodID(IID_Hidd_Controller, 0);
            xbidb->CtrlMB[2] = OOP_GetMethodID(IID_HW_Controller, 0);
            xbidb->CtrlHW = OOP_NewObject(NULL, CLID_HW_Controller, NULL);

            if (MetaAttrBase && xbidb->CtrlHW)
            {
                struct OOP_MethodDescr root_descr[] =
                {
                    { (OOP_MethodFunc)XCtrl__Root__New,     moRoot_New     },
                    { (OOP_MethodFunc)XCtrl__Root__Dispose, moRoot_Dispose },
                    { NULL, 0 }
                };
                struct OOP_MethodDescr ctrl_descr[] =
                {
                    { (OOP_MethodFunc)XCtrl__Hidd_Controller__SetRumble,      moHidd_Controller_SetRumble      },
                    { (OOP_MethodFunc)XCtrl__Hidd_Controller__SetPlayerIndex, moHidd_Controller_SetPlayerIndex },
                    { NULL, 0 }
                };
                struct OOP_InterfaceDescr ifdescr[] =
                {
                    { root_descr, IID_Root,            2 },
                    { ctrl_descr, IID_Hidd_Controller, 2 },
                    { NULL, NULL, 0 }
                };
                struct TagItem tags[] =
                {
                    { aMeta_SuperID,        (IPTR)CLID_Hidd_Controller    },
                    { aMeta_InterfaceDescr, (IPTR)ifdescr                 },
                    { aMeta_InstSize,       sizeof(struct XBIDCtrlDev)   },
                    { TAG_DONE,             0                             }
                };
                OOP_Class *cl = OOP_NewObject(NULL, CLID_HiddMeta, tags);

                if (cl)
                {
                    cl->UserData = xbidb;
                    xbidb->CtrlClass = cl;
                    ok = TRUE;
                }
            }
            if (MetaAttrBase)
                OOP_ReleaseAttrBase(IID_Meta);
            if (!ok)
                OOP_ReleaseAttrBases(attrbases);
        }
        if (!ok)
        {
            CloseLibrary(xbidb->CtrlHiddBase);
            xbidb->CtrlHiddBase = NULL;
        }
    }
    ReleaseSemaphore(&xbidb->CtrlLock);
    return ok;
}

void xbidCtrlExit(struct XBIDClassBase *xbidb)
{
    ObtainSemaphore(&xbidb->CtrlLock);
    if (xbidb->CtrlClass)
    {
        struct OOP_ABDescr attrbases[] =
        {
            { IID_Hidd,            (OOP_AttrBase *)&xbidb->CtrlAB[0] },
            { IID_Hidd_Controller, (OOP_AttrBase *)&xbidb->CtrlAB[1] },
            { IID_HW,              (OOP_AttrBase *)&xbidb->CtrlAB[2] },
            { NULL,                NULL                                 }
        };

        OOP_DisposeObject((OOP_Object *)xbidb->CtrlClass);
        xbidb->CtrlClass = NULL;
        OOP_ReleaseAttrBases(attrbases);
    }
    if (xbidb->CtrlHiddBase)
    {
        CloseLibrary(xbidb->CtrlHiddBase);
        xbidb->CtrlHiddBase = NULL;
    }
    ReleaseSemaphore(&xbidb->CtrlLock);
}

/*
 * Every interface this class binds is a game controller, so before DOS is
 * available (controller.hidd out of reach) no binding is made at all.
 */
BOOL xbidCtrlDeferBinding(struct XBIDClassBase *xbidb)
{
    if (xbidCtrlInit(xbidb))
        return FALSE;
    return xbidb->DOSAvailable ? FALSE : TRUE;
}

/* DOS is up: ask every bound pad without a controller device to (re)try, in its own task */
void xbidCtrlDOSAvailable(struct XBIDClassBase *xbidb)
{
    struct XBIDClassController *pads[4];
    ULONG i;

    xbidb->DOSAvailable = TRUE;
    pads[0] = xbidb->xbidc_0;
    pads[1] = xbidb->xbidc_1;
    pads[2] = xbidb->xbidc_2;
    pads[3] = xbidb->xbidc_3;

    Forbid();
    for (i = 0; i < 4; i++)
    {
        struct XBIDClassController *xbidc = pads[i];

        if (xbidc && xbidc->status.connected && !xbidc->Ctrl && xbidc->Task && xbidc->TaskMsgPort)
        {
            xbidc->CtrlWanted = TRUE;
            Signal(xbidc->Task, 1L << xbidc->TaskMsgPort->mp_SigBit);
        }
    }
    Permit();
}

/*****************************************************************************************
    attach / detach (pad task context)
*****************************************************************************************/

void xbidCtrlAttach(struct XBIDClassController *xbidc)
{
    struct XBIDClassBase *xbidb = xbidc->xbidb;
    struct Library *ps = xbidc->Base;
    struct XBIDCtrl *ctrl;
    IPTR vendid = 0, prodid = 0, version = 0, manufacturer = 0, product = 0, serial = 0, ifidstr = 0;

    if (xbidc->Ctrl)
        return;
    if (!xbidCtrlInit(xbidb))
    {
        mybug(10, ("controller.hidd not available\n"));
        return;
    }

    ctrl = psdAllocVec(sizeof(struct XBIDCtrl));
    if (!ctrl)
        return;
    ctrl->Player = -1;

    psdGetAttrs(PGA_DEVICE, xbidc->Device,
                DA_VendorID, &vendid,
                DA_ProductID, &prodid,
                DA_Version, &version,
                DA_Manufacturer, &manufacturer,
                DA_ProductName, &product,
                DA_SerialNumber, &serial,
                TAG_END);
    psdGetAttrs(PGA_INTERFACE, xbidc->Interface, IFA_IDString, &ifidstr, TAG_END);

    {
        struct TagItem tags[] =
        {
            { aHidd_Name,                    (IPTR)"xbid.class"                            },
            { aHidd_HardwareName,            product ? product : (IPTR)"XInput Gamepad"     },
            { aHidd_DriverData,              (IPTR)xbidc                                   },
            { aHidd_Controller_Manufacturer, manufacturer                                   },
            { aHidd_Controller_Serial,       serial                                         },
            { aHidd_Controller_VendorID,     vendid                                         },
            { aHidd_Controller_ProductID,    prodid                                         },
            { aHidd_Controller_Version,      version                                        },
            { aHidd_Controller_Bus,          vHidd_Controller_Bus_USB                       },
            { aHidd_Controller_Family,       vHidd_Controller_Family_Proprietary            },
            { aHidd_Controller_Type,         vHidd_Controller_Type_Gamepad                  },
            { aHidd_Controller_Connection,   xbidc->status.wireless ? vHidd_Controller_Conn_Wireless
                                                                     : vHidd_Controller_Conn_Wired },
            { aHidd_Controller_Path,         ifidstr                                        },
            { aHidd_Controller_ControlTable, (IPTR)xbidctrl_Controls                       },
            /* rumble and the LED are not driven on GIP yet */
            { xbidc->protocol == XBID_PROTOCOL_GIP ? TAG_IGNORE : aHidd_Controller_OutputTable,
                                             (IPTR)xbidctrl_Outputs                        },
            { aHidd_Controller_BindingTable, (IPTR)xbidctrl_Bindings                       },
            { TAG_DONE,                      0                                              }
        };

        ctrl->Device = HW_AddDriver((OOP_Object *)xbidb->CtrlHW, (OOP_Class *)xbidb->CtrlClass, tags);
    }

    if (!ctrl->Device)
    {
        mybug(10, ("controller registration failed\n"));
        psdFreeVec(ctrl);
        return;
    }

    Forbid();
    xbidc->Ctrl = ctrl;
    Permit();
    psdAddErrorMsg(RETURN_OK, (STRPTR)libname, "Registered game controller '%s' (%ld buttons, %ld axes).",
                   xbidc->name, (LONG)XINPUT_BUTTON_COUNT, (LONG)XINPUT_AXIS_COUNT);
}

void xbidCtrlDetach(struct XBIDClassController *xbidc)
{
    struct XBIDClassBase *xbidb = xbidc->xbidb;
    struct Library *ps = xbidc->Base;
    struct XBIDCtrl *ctrl;

    Forbid();
    ctrl = xbidc->Ctrl;
    xbidc->Ctrl = NULL;
    Permit();
    if (!ctrl)
        return;
    if (ctrl->Device)
        HW_RemoveDriver((OOP_Object *)xbidb->CtrlHW, (OOP_Object *)ctrl->Device);
    psdFreeVec(ctrl);
}

/*****************************************************************************************
    input and output (pad task context)
*****************************************************************************************/

void xbidCtrlHandleReport(struct XBIDClassController *xbidc, UBYTE *buf, ULONG len)
{
    struct XBIDClassBase *xbidb = xbidc->xbidb;
    struct XBIDCtrl *ctrl = xbidc->Ctrl;

    if (!ctrl || !ctrl->Device)
        return;
    if (xbidctrl_Decode(buf, len, &ctrl->Raw))
        HIDD_Controller_PushReport((OOP_Object *)ctrl->Device, &ctrl->Raw);
}

void xbidCtrlFlushOutput(struct XBIDClassController *xbidc)
{
    struct Library *ps = xbidc->Base;
    struct XBIDCtrl *ctrl = xbidc->Ctrl;
    UWORD low = 0, high = 0;
    WORD player = -1;
    BOOL rumble, led;

    if (!ctrl || !xbidc->EPOutPipe)
        return;

    Forbid();
    rumble = ctrl->RumblePending;
    led = ctrl->LEDPending;
    ctrl->RumblePending = FALSE;
    ctrl->LEDPending = FALSE;
    low = ctrl->RumbleLow;
    high = ctrl->RumbleHigh;
    player = ctrl->Player;
    Permit();

    if (rumble)
    {
        ULONG n = xbidctrl_BuildRumble(xbidc->EPOutBuf, low, high);
        LONG ioerr = psdDoPipe(xbidc->EPOutPipe, xbidc->EPOutBuf, n);
        if (ioerr)
            mybug(1, ("Rumble command failed %ld\n", ioerr));
    }
    if (led)
    {
        ULONG n = xbidctrl_BuildLED(xbidc->EPOutBuf, player);
        LONG ioerr = psdDoPipe(xbidc->EPOutPipe, xbidc->EPOutBuf, n);
        if (ioerr)
            mybug(1, ("LED command failed %ld\n", ioerr));
    }
}
