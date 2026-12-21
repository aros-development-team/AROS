#ifndef XBID_CLASS_H
#define XBID_CLASS_H

#include "common.h"

#include "xbid.h"

static const STRPTR libname = MOD_NAME_STRING;

//struct XBIDClassController * usbAttemptInterfaceBinding(struct XBIDClassBase *nh, struct PsdInterface *pif);
//void usbReleaseInterfaceBinding(struct XBIDClassBase *nh, struct XBIDClassController *xbidc);

BOOL Gamepad_ParseMsg(struct XBIDClassController *xbidc, UBYTE *buf, ULONG len);

/* connect/disconnect/input notifications for the class' own GUI (formerly xbid.library) */
BOOL XBIDClass_SendEvent(struct XBIDClassBase *xbidb, ULONG ehmt, APTR param1, APTR param2);
struct XBID_EventHook *XBIDClass_AddEventHandler(struct XBIDClassBase *xbidb, struct MsgPort *mp, ULONG msgmask);
void XBIDClass_RemEventHandler(struct XBIDClassBase *xbidb, struct XBID_EventHook *eh);

struct XBIDClassController * nAllocHid(void);
void nFreeHid(struct XBIDClassController *xbidc);

LONG nOpenCfgWindow(struct XBIDClassController *xbidc);

void nGUITaskCleanup(struct XBIDClassController *xbidc);

AROS_UFP0(void, nHidTask);
AROS_UFP0(void, nGUITask);

void nDebugMem(struct Library *ps, UBYTE *rptr, ULONG rptlen);

#endif /* XBID_CLASS_H */
