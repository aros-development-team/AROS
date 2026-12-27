#ifndef XBIDCONTROLLER_H
#define XBIDCONTROLLER_H

/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    Desc: controller.hidd devices for the XInput gamepad class.

    Each bound pad is registered as a device of a CLID_Hidd_Controller
    subclass owned by this class, with the fixed control, output and binding
    tables from xbidctrl_map.c. Input messages are pushed as raw reports;
    rumble and the player LED are driven through the pad's interrupt OUT
    pipe from the pad's own task.
*/

#include "xbid.h"
#include "xbidctrl_map.h"

struct XBIDCtrl
{
    APTR                            Device;         /* controller.hidd device object */
    struct pHidd_Controller_RawReport Raw;
    UWORD                           RumbleLow;      /* pending output, task context sends it */
    UWORD                           RumbleHigh;
    WORD                            Player;
    BOOL                            RumblePending;
    BOOL                            LEDPending;
};

BOOL xbidCtrlInit(struct XBIDClassBase *xbidb);
void xbidCtrlExit(struct XBIDClassBase *xbidb);
BOOL xbidCtrlDeferBinding(struct XBIDClassBase *xbidb);
void xbidCtrlDOSAvailable(struct XBIDClassBase *xbidb);
void xbidCtrlAttach(struct XBIDClassController *xbidc);
void xbidCtrlDetach(struct XBIDClassController *xbidc);
void xbidCtrlHandleReport(struct XBIDClassController *xbidc, UBYTE *buf, ULONG len);
void xbidCtrlFlushOutput(struct XBIDClassController *xbidc);

#endif /* XBIDCONTROLLER_H */
