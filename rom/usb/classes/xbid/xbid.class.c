/*
    Copyright (C) 2018-2026, The AROS Development Team. All rights reserved.

    Desc: Gamepad (XInput) USB class driver
*/


#include <aros/libcall.h>
#include <devices/timer.h>

#include <proto/timer.h>

#include "debug.h"

#include "xbid.class.h"
#include "xbidcontroller.h"

struct XBIDClassController *XBIDClass_CreateController(LIBBASETYPEPTR xbidb, UBYTE id);
struct XBIDClassController *XBIDClass_ConnectController(LIBBASETYPEPTR xbidb, UBYTE type);
void XBIDClass_DisconnectController(LIBBASETYPEPTR xbidb, struct XBIDClassController *xbidc);
void XBIDClass_DestroyController(LIBBASETYPEPTR xbidb, struct XBIDClassController *xbidc);



/* /// "Lib Stuff" */
static int libInit(LIBBASETYPEPTR xbidb)
{

    mybug(0, ("libInit xbidb: 0x%08lx SysBase: 0x%08lx\n", xbidb, SysBase));

    xbidb->tv_secs = 0;
    xbidb->tv_micro = 0;

    xbidb->xbidc_count = 0;

    xbidb->xbidc_0 = XBIDClass_CreateController(xbidb, 0);
    xbidb->xbidc_1 = XBIDClass_CreateController(xbidb, 1);
    xbidb->xbidc_2 = XBIDClass_CreateController(xbidb, 2);
    xbidb->xbidc_3 = XBIDClass_CreateController(xbidb, 3);

        InitSemaphore(&xbidb->xbidc_lock);
    InitSemaphore(&xbidb->event_lock);

    memset(&xbidb->event_reply_port, 0, sizeof(xbidb->event_reply_port));
    xbidb->event_reply_port.mp_Flags = PA_IGNORE;
    NewList(&xbidb->event_reply_port.mp_MsgList);

    NewList(&xbidb->event_port_list);

    InitSemaphore(&xbidb->CtrlLock);

    mybug(0, ("libInit: Ok\n"));

    return(TRUE);
}

static int libOpen(LIBBASETYPEPTR xbidb)
{
    mybug(0, ("libOpen xbidb: 0x%08lx\n", xbidb));
    return(TRUE);
}

static int libExpunge(LIBBASETYPEPTR xbidb)
{
    mybug(10, ("libExpunge xbidb: 0x%08lx\n", xbidb));
    xbidCtrlExit(xbidb);
    return(TRUE);
}

ADD2INITLIB(libInit, 0)
ADD2OPENLIB(libOpen, 0)
ADD2EXPUNGELIB(libExpunge, 0)
/* \\\ */

/*
 * ***********************************************************************
 * * Library functions                                                   *
 * ***********************************************************************
 */

#define ps ps
/* /// "usbAttemptInterfaceBinding()" */
struct XBIDClassController * usbAttemptInterfaceBinding(struct XBIDClassBase *xbidb, struct PsdInterface *pif)
{
    struct Library *ps;

    struct XBIDClassController *xbidc;
    
    IPTR ifclass;
    IPTR subclass;
    IPTR proto;

    struct PsdConfig *pc;
    struct PsdDevice *pd;

    struct PsdDescriptor *pdd;
    UBYTE                *xinput_desc;

    UBYTE buf[64];
    struct Task *tmptask;
    BOOL gip;

    mybug(0, ("nepHidAttemptInterfaceBinding(%08lx)\n", pif));

    if((ps = OpenLibrary("poseidon.library", 4)))
    {

        psdGetAttrs(PGA_INTERFACE, pif,
                    IFA_Class, &ifclass,
                    IFA_SubClass, &subclass,
                    IFA_Protocol, &proto,
                    IFA_Config, &pc,
                    TAG_DONE);

        psdGetAttrs(PGA_CONFIG, pc,
                    CA_Device, &pd,
                    TAG_END);

        /*
            Check to see if it is believed to be an XInput Gamepad interface and if so store the XInput descriptor pdd and the data
             - We could extend this class to also house code for other XInput devices,
               but for now it's only XInput Gamepad
        */
        pdd = psdFindDescriptor(pd, NULL, DDA_DescriptorType, 33, DDA_Interface, pif, TAG_END);
        gip = ((ifclass == 255) && (subclass == 71) && (proto == 208));
        if(gip)
        {
            /* the controller is interface 0; the others carry audio */
            IPTR ifnum = ~0;
            psdGetAttrs(PGA_INTERFACE, pif, IFA_InterfaceNum, &ifnum, TAG_END);
            if(ifnum != 0)
            {
                CloseLibrary(ps);
                return(NULL);
            }
        }
        else if(((ifclass != 255) || (subclass != 93) || (proto != 1) || (pdd == NULL)))
        {
            mybug(0, ("nepHidAttemptInterfaceBinding(%08lx) %d %d %d Nope!\n", pif, ifclass, subclass, proto));
            CloseLibrary(ps);
            return(NULL);
        }

        /*
            Make sure the XInput descriptor takes the form we expect
                [16]   33   16    1    1  [36] [129]  20    3    0    3   19    2    0    3    0
                [17]   33   16    1    1  [37] [129]  20    3    3    3    4   19    2    8    3    3
            XInput descriptor length has to match with the "nibble count"
                - XInput "USAGE" seems to take the form of nibbles on the bitmask
                - Nibble byte count seems to relate to the size of the descriptor (adjusted)
            TODO: Make the class bailout earlier if the interface isn't what we want and clean this mess
        */

        if(!gip)
        {
            UBYTE nibble_check;

            psdGetAttrs(PGA_DESCRIPTOR, pdd, DDA_DescriptorData, &xinput_desc, TAG_END);

            nibble_check = ( (( (xinput_desc[5]>>1) + (xinput_desc[5] & 1) ) - 2) );

            mybug(0, ("nepHidAttemptInterfaceBinding(%08lx) Nibble check %d\n", pif, nibble_check));
            nDebugMem(ps, xinput_desc, xinput_desc[0]);

            if( (xinput_desc[6] != 129) | (nibble_check != xinput_desc[0]) )
            {
                mybug(-1, ("nepHidAttemptInterfaceBinding(%08lx) Not a gamepad! (that we know of...)\n", pif));
                CloseLibrary(ps);
                return(NULL);
            }
        }

        /*
            controller.hidd is disk based: until DOS is available the pad stays unbound
            and is picked up by the class scan that follows DOS startup.
        */
        if(xbidCtrlDeferBinding(xbidb))
        {
            psdAddErrorMsg(RETURN_WARN, (STRPTR) libname,
                           "Gamepad binding deferred until controller.hidd is available.");
            CloseLibrary(ps);
            return(NULL);
        }

        if((xbidc = XBIDClass_ConnectController(xbidb, XBID_CONTROLLER_TYPE_GAMEPAD)))
        {

            xbidc->Device = pd;
            xbidc->Interface = pif;
            xbidc->protocol = gip ? XBID_PROTOCOL_GIP : XBID_PROTOCOL_XINPUT;

            psdSafeRawDoFmt(buf, 64, "xbid.class.gamepad.%01x", xbidc->id);
            xbidc->ReadySignal = SIGB_SINGLE;
            xbidc->ReadySigTask = FindTask(NULL);
            SetSignal(0, SIGF_SINGLE);
            if((tmptask = psdSpawnSubTask(buf, nHidTask, xbidc)))
            {
                psdBorrowLocksWait(tmptask, 1UL<<xbidc->ReadySignal);
                if(xbidc->Task)
                {
                    xbidc->ReadySigTask = NULL;
                    //FreeSignal(xbidc->ReadySignal);
                    psdGetAttrs(PGA_DEVICE, pd, DA_ProductName, &xbidc->devname, TAG_END);

                                        psdSafeRawDoFmt(xbidc->name, 64, "%s (%01x)", xbidc->devname, xbidc->id);

                    psdAddErrorMsg(RETURN_OK, (STRPTR) libname, "Play it again, '%s'!", xbidc->name);

                    CloseLibrary(ps);
                    return(xbidc);
                }
            }
            xbidc->ReadySigTask = NULL;
            //FreeSignal(xbidc->ReadySignal);
            XBIDClass_DisconnectController(xbidb, xbidc);;
        }
        CloseLibrary(ps);
    }

    return(NULL);
}
/* \\\ */

/* /// "usbReleaseInterfaceBinding()" */
void usbReleaseInterfaceBinding(struct XBIDClassBase *xbidb, struct XBIDClassController *xbidc)
{
    struct Library *ps;
    struct PsdConfig *pc;
    struct PsdDevice *pd;
    STRPTR devname;

    mybug(0, ("nepHidReleaseInterfaceBinding(%08lx)\n", xbidc));

    /* Kill the GUITask */
    if(xbidc->GUITask)
    {
        Signal(xbidc->GUITask, SIGBREAKF_CTRL_C);
    }

    if((ps = OpenLibrary("poseidon.library", 4)))
    {
        Forbid();
        xbidc->ReadySignal = SIGB_SINGLE;
        xbidc->ReadySigTask = FindTask(NULL);
        if(xbidc->Task)
        {
            Signal(xbidc->Task, SIGBREAKF_CTRL_C);
        }
        Permit();
        while(xbidc->Task)
        {
            Wait(1L<<xbidc->ReadySignal);
        }
        //FreeSignal(xbidc->ReadySignal);
        psdGetAttrs(PGA_INTERFACE, xbidc->Interface, IFA_Config, &pc, TAG_END);
        psdGetAttrs(PGA_CONFIG, pc, CA_Device, &pd, TAG_END);
        psdGetAttrs(PGA_DEVICE, pd, DA_ProductName, &devname, TAG_END);
        psdAddErrorMsg(RETURN_OK, (STRPTR) libname, "'%s' fell silent!", devname);

        XBIDClass_DisconnectController(xbidb, xbidc);

        CloseLibrary(ps);
    }
}
/* \\\ */

/* /// "usbGetAttrsA()" */
AROS_LH3(LONG, usbGetAttrsA,
         AROS_LHA(ULONG, type, D0),
         AROS_LHA(APTR, usbstruct, A0),
         AROS_LHA(struct TagItem *, tags, A1),
         LIBBASETYPEPTR, xbidb, 5, nep)
{
    AROS_LIBFUNC_INIT

    struct TagItem *ti;
    LONG count = 0;

    mybug(0, ("nepHidGetAttrsA(%ld, %08lx, %08lx)\n", type, usbstruct, tags));
    switch(type)
    {
        case UGA_CLASS:
             if((ti = FindTagItem(UCCA_Priority, tags)))
             {
                 *((SIPTR *) ti->ti_Data) = -100;
                 count++;
             }
             if((ti = FindTagItem(UCCA_Description, tags)))
             {
                 *((STRPTR *) ti->ti_Data) = "Gamepad (XInput)";
                 count++;
             }
             if((ti = FindTagItem(UCCA_HasClassCfgGUI, tags)))
             {
                 *((IPTR *) ti->ti_Data) = FALSE;
                 count++;
             }
             if((ti = FindTagItem(UCCA_HasBindingCfgGUI, tags)))
             {
                 *((IPTR *) ti->ti_Data) = TRUE;
                 count++;
             }
             if((ti = FindTagItem(UCCA_AfterDOSRestart, tags)))
             {
                 *((IPTR *) ti->ti_Data) = FALSE;
                 count++;
             }
             break;
         case UGA_BINDING:
             if((ti = FindTagItem(UCCA_UsingDefaultCfg, tags)))
             {
                 *((IPTR *) ti->ti_Data) = FALSE;
                 count++;
             }
             break;
    }
    return(count);
    AROS_LIBFUNC_EXIT
}
/* \\\ */

/* /// "usbSetAttrsA()" */
AROS_LH3(LONG, usbSetAttrsA,
         AROS_LHA(ULONG, type, D0),
         AROS_LHA(APTR, usbstruct, A0),
         AROS_LHA(struct TagItem *, tags, A1),
         LIBBASETYPEPTR, xbidb, 6, nep)
{
    AROS_LIBFUNC_INIT
    return(0);
    AROS_LIBFUNC_EXIT
}
/* \\\ */

/* /// "usbDoMethodA()" */
AROS_LH2(IPTR, usbDoMethodA,
         AROS_LHA(ULONG, methodid, D0),
         AROS_LHA(IPTR *, methoddata, A1),
         LIBBASETYPEPTR, xbidb, 7, nep)
{
    AROS_LIBFUNC_INIT

    mybug(0, ("Do Method %ld\n", methodid));
    switch(methodid)
    {
        case UCM_AttemptInterfaceBinding:
            return((IPTR) usbAttemptInterfaceBinding(xbidb, (struct PsdInterface *) methoddata[0]));

        case UCM_ForceInterfaceBinding:
            return((IPTR) usbAttemptInterfaceBinding(xbidb, (struct PsdInterface *) methoddata[0]));

        case UCM_ReleaseInterfaceBinding:
            usbReleaseInterfaceBinding(xbidb, (struct XBIDClassController *) methoddata[0]);
            return(TRUE);

        case UCM_OpenBindingCfgWindow:
            return(nOpenCfgWindow((struct XBIDClassController *) methoddata[0]));

        case UCM_DOSAvailableEvent:
            xbidCtrlDOSAvailable(xbidb);
            return(TRUE);

        default:
            break;
    }
    return(0);
    AROS_LIBFUNC_EXIT
}
/* \\\ */



struct XBIDClassController *XBIDClass_CreateController(LIBBASETYPEPTR xbidb, UBYTE id) {

    struct XBIDClassController *xbidc;

    xbidc = AllocVec(sizeof(struct XBIDClassController), MEMF_ANY|MEMF_CLEAR);

    if(xbidc == NULL) {
        mybug(-1, ("[XBIDClass] XBIDClass_CreateController: Failed to create new controller structure for controller %01x\n", id));
        return NULL;
    } else {
        xbidc->id = id;

        xbidc->status.connected = FALSE;
        xbidc->status.wireless = FALSE;
        xbidc->status.signallost = FALSE;

        xbidc->xbidb = xbidb;

        mybug(-1, ("[XBIDClass] XBIDClass_CreateController: Created new controller structure %04lx for controller %01x\n", xbidc, xbidc->id));

        if (xbidc->TimerMP = CreatePort(NULL, 0)) {
            if (xbidc->TimerIO = (struct timerequest *)CreateExtIO(xbidc->TimerMP, sizeof(struct timerequest))) {
                if (!(OpenDevice(TIMERNAME, UNIT_MICROHZ, (struct IORequest *)xbidc->TimerIO, 0))) {
                    xbidc->TimerBase = xbidc->TimerIO->tr_node.io_Device;

                    /*
                        Timestamp starts from zero once the first controller structure gets build
                    */
                    if((xbidb->tv_secs == 0) && (xbidb->tv_micro == 0)) {
                        #undef  TimerBase
                        #define TimerBase xbidc->TimerBase
                        struct timeval current;
                        GetSysTime(&current);
                        xbidb->tv_secs = current.tv_secs;
                        xbidb->tv_micro = current.tv_micro;

                        mybug(-1,("Initial timestamp %u %u\n", xbidb->tv_secs, xbidb->tv_micro));
                    }

                    xbidc->initial_tv_secs = xbidb->tv_secs;
                    xbidc->initial_tv_micro = xbidb->tv_micro;

                    FreeSignal(xbidc->TimerMP->mp_SigBit);
                    return xbidc;
                }
                DeleteExtIO((struct IORequest *)xbidc->TimerIO);
            }
            DeletePort(xbidc->TimerMP);
        }
    }

    FreeVec(xbidc);

    return NULL;

}

/*
    Just does a FreeVec, no checks to see if someone is using it...
     - Implemented some sanity
*/
void XBIDClass_DestroyController(LIBBASETYPEPTR xbidb, struct XBIDClassController *xbidc) {

    UBYTE id;

    if(xbidc != NULL) {
        id = xbidc->id;

        ObtainSemaphore(&xbidb->xbidc_lock);
        if(id == 0) {
            FreeVec(xbidb->xbidc_0);
            xbidb->xbidc_0 = NULL;
        }else if(id == 1) {
            FreeVec(xbidb->xbidc_1);
            xbidb->xbidc_1 = NULL;
        }else if(id == 2) {
            FreeVec(xbidb->xbidc_2);
            xbidb->xbidc_2 = NULL;
        }else if(id == 3) {
            FreeVec(xbidb->xbidc_3);
            xbidb->xbidc_3 = NULL;
        }
        ReleaseSemaphore(&xbidb->xbidc_lock);
    }else{
        mybug(-1, ("[XBIDClass] XBIDClass_DestroyController: Called on non existing controller...\n"));
    }
}

struct XBIDClassController *XBIDClass_ConnectController(LIBBASETYPEPTR xbidb, UBYTE type) {

    struct XBIDClassController *xbidc;
    xbidc = NULL;

    ObtainSemaphore(&xbidb->xbidc_lock);

    if(xbidb->xbidc_count != 4) {
        if(xbidb->xbidc_0->status.connected == FALSE) {
            xbidc = xbidb->xbidc_0;
            mybug(-1, ("[XBIDClass] XBIDClass_ConnectController: Assigned to controller number 0\n"));
        }else if(xbidb->xbidc_1->status.connected == FALSE) {
            xbidc = xbidb->xbidc_1;
            mybug(-1, ("[XBIDClass] XBIDClass_ConnectController: Assigned to controller number 1\n"));
        }else if(xbidb->xbidc_2->status.connected == FALSE) {
            xbidc = xbidb->xbidc_2;
            mybug(-1, ("[XBIDClass] XBIDClass_ConnectController: Assigned to controller number 2\n"));
        }else if(xbidb->xbidc_3->status.connected == FALSE) {
            xbidc = xbidb->xbidc_3;
            mybug(-1, ("[XBIDClass] XBIDClass_ConnectController: Assigned to controller number 3\n"));
        }else {
            ReleaseSemaphore(&xbidb->xbidc_lock);
            mybug(-1, ("[XBIDClass] XBIDClass_ConnectController: How did you get here? Failing...\n"));
            return NULL;
        }
    }else {
        ReleaseSemaphore(&xbidb->xbidc_lock);
        mybug(-1, ("[XBIDClass] XBIDClass_ConnectController: Controller count exceeded, failing...\n"));
        return NULL;
    }

    xbidb->xbidc_count++;

    xbidc->controller_type = type;

    xbidc->status.connected = TRUE;

    /*
        Send connect event from this controller.
         - If no event handler has been installed then the msg goes to nowhere and is lost
         - New connect event is sent when event handler is created including this controller
    */

    if(XBIDClass_SendEvent(xbidb, ((((1L<<xbidc->id))<<28) | ((xbidc->controller_type)<<20) | XBID_EHMF_CONNECT), (APTR)1, (APTR)2)) {
        mybug(-1,("Attach event sent\n"));
    } else {
        mybug(-1,("Attach event not sent\n"));
    }

    ReleaseSemaphore(&xbidb->xbidc_lock);

    return xbidc;

}

void XBIDClass_DisconnectController(LIBBASETYPEPTR xbidb, struct XBIDClassController *xbidc) {

    if(xbidc != NULL) {
        ObtainSemaphore(&xbidb->xbidc_lock);

        xbidb->xbidc_count--;

        xbidc->status.connected = FALSE;

        if(XBIDClass_SendEvent(xbidb, ((((1L<<xbidc->id))<<28) | XBID_EHMF_DISCONNECT), (APTR)1, (APTR)2)) {
            mybug(-1,("Detach event sent\n"));
        } else {
            mybug(-1,("Detach event not sent\n"));
        }

        xbidc->controller_type = XBID_CONTROLLER_TYPE_UNKNOWN;
        ReleaseSemaphore(&xbidb->xbidc_lock);

        mybug(-1, ("[XBIDClass] XBIDClass_DisconnectController: Disconnected controller number %01x\n", xbidc->id));
    }

}

BOOL XBIDClass_SendEvent(LIBBASETYPEPTR xbidb, ULONG ehmt, APTR param1, APTR param2) {

    struct XBID_EventNote *en;
    struct XBID_EventHook *eh;
    ULONG msgmask = ehmt;

    BOOL ret = FALSE;

    while((en = (struct XBID_EventNote *) GetMsg(&xbidb->event_reply_port))) {
        mybug(0, ("    Free SendEvent (%p)\n", en));
        FreeVec(en);
    }

    ObtainSemaphore(&xbidb->event_lock);
    eh = (struct XBID_EventHook *) xbidb->event_port_list.lh_Head;
    while(eh->eh_Node.ln_Succ) {
        /*
            TODO: Make message event mask differentiate controller type also
        */
        if((eh->eh_MsgMask>>28) & (msgmask)>>28) {
            if((en = AllocVec(sizeof(struct XBID_EventNote), MEMF_CLEAR|MEMF_ANY))) {
                en->en_Msg.mn_ReplyPort = &xbidb->event_reply_port;
                en->en_Msg.mn_Length = sizeof(struct XBID_EventNote);
                en->en_Event = ehmt;
                en->en_Param1 = param1;
                en->en_Param2 = param2;
                mybug(0, ("[XBIDClass] SendEvent(%p, %p, %p)\n", ehmt, param1, param2));
                PutMsg(eh->eh_MsgPort, &en->en_Msg);
                ret = TRUE;
            }
        }
        eh = (struct XBID_EventHook *) eh->eh_Node.ln_Succ;
    }
    ReleaseSemaphore(&xbidb->event_lock);

    if(ret) {
            mybug(0,("Event sent\n"));
    } else {
            mybug(0,("Event not sent\n"));
    }

    return ret;

}




/*
    Event handlers, formerly exported by xbid.library. Only the class' own
    binding GUI uses them; applications use controller.hidd.
*/
struct XBID_EventHook *XBIDClass_AddEventHandler(LIBBASETYPEPTR xbidb, struct MsgPort *mp, ULONG msgmask) {

    struct XBIDClassController *pads[4];
    struct XBID_EventHook *eh = NULL;
    ULONG i;

    mybug(-1, ("XBIDClass_AddEventHandler(%p, %p)\n", mp, msgmask));

    if(mp) {
        if((eh = AllocVec(sizeof(struct XBID_EventHook), (MEMF_CLEAR|MEMF_ANY)))) {
            eh->eh_MsgPort = mp;
            eh->eh_MsgMask = msgmask;
            ObtainSemaphore(&xbidb->event_lock);
            AddTail(&xbidb->event_port_list, &eh->eh_Node);
            ReleaseSemaphore(&xbidb->event_lock);

            /*
                Send connect events from those controllers that are already connected and included in the mask
            */
            pads[0] = xbidb->xbidc_0;
            pads[1] = xbidb->xbidc_1;
            pads[2] = xbidb->xbidc_2;
            pads[3] = xbidb->xbidc_3;

            ObtainSemaphore(&xbidb->xbidc_lock);
            for(i = 0; i < 4; i++) {
                struct XBIDClassController *xbidc = pads[i];
                if( xbidc && (((msgmask>>28) & (1<<i)) && (xbidc->status.connected)) ) {
                    XBIDClass_SendEvent(xbidb, (((1<<i)<<28) | ((xbidc->controller_type)<<20) | XBID_EHMF_CONNECT), (APTR)1, (APTR)2);
                    mybug(-1, ("Sent connect event for %ld\n", i));
                }
            }
            ReleaseSemaphore(&xbidb->xbidc_lock);
        }
    }

    return(eh);
}

void XBIDClass_RemEventHandler(LIBBASETYPEPTR xbidb, struct XBID_EventHook *eh) {

    struct Message *msg;
    struct XBID_EventNote *en;

    mybug(-1, ("XBIDClass_RemEventHandler(%p)\n", eh));
    if(!eh) {
        return;
    }

    ObtainSemaphore(&xbidb->event_lock);
    Remove(&eh->eh_Node);
    while((msg = GetMsg(eh->eh_MsgPort))) {
        ReplyMsg(msg);
    }
    ReleaseSemaphore(&xbidb->event_lock);

    while((en = (struct XBID_EventNote *) GetMsg(&xbidb->event_reply_port))) {
        mybug(-1, ("    Free XBID_EventNote(%p)\n", en));
        FreeVec(en);
    }

    FreeVec(eh);
}

/**************************************************************************/

#undef  ps
#define ps xbidc->Base
#undef  TimerBase
#define TimerBase xbidc->TimerBase

/* /// "GIP (Xbox One and Series controllers)" */

/*
    A message is: command, flags, sequence, payload length, payload. The controller announces itself (0x02)
    until it is told to power on (0x05); then it sends its state (0x20) when something changes, and the
    guide button in a message of its own (0x07). Flag 0x10 asks for an acknowledge (0x01).

    The state is rewritten in the XInput report layout, which the rest of the class works with:
        buttons: sync 0x0001, menu 0x0004, view 0x0008, A B X Y 0x0010.., dpad 0x0100.., LB RB LS RS 0x1000..
        triggers 0..1023, sticks -32768..32767 with up positive
*/

#define GIP_CMD_ACK         0x01
#define GIP_CMD_ANNOUNCE    0x02
#define GIP_CMD_POWER       0x05
#define GIP_CMD_GUIDE       0x07
#define GIP_CMD_INPUT       0x20
#define GIP_FLAG_ACK        0x10
#define GIP_FLAG_INTERNAL   0x20

static void nGipFeed(struct XBIDClassController *xbidc)
{
    struct XBIDClassBase *xbidb = xbidc->xbidb;

    if(Gamepad_ParseMsg(xbidc, xbidc->gip_report, 20))
    {
        XBIDClass_SendEvent(xbidb, (((1L<<(xbidc->id)))<<28), (APTR)1, (APTR)2);
    }
    xbidCtrlHandleReport(xbidc, xbidc->gip_report, 20);
}

static void nGipMessage(struct XBIDClassController *xbidc, UBYTE *msg, ULONG len)
{
    UBYTE *xr = xbidc->gip_report;
    UBYTE *out = xbidc->EPOutBuf;
    LONG ioerr;

    if(len < 4)
    {
        return;
    }

    if(msg[1] & GIP_FLAG_ACK)
    {
        out[0] = GIP_CMD_ACK;
        out[1] = GIP_FLAG_INTERNAL;
        out[2] = msg[2];
        out[3] = 9;
        out[4] = 0x00;
        out[5] = msg[0];
        out[6] = GIP_FLAG_INTERNAL;
        out[7] = msg[3];
        out[8] = out[9] = out[10] = out[11] = out[12] = 0x00;
        if((ioerr = psdDoPipe(xbidc->EPOutPipe, out, 13)))
        {
            mybug(1, ("GIP acknowledge failed %ld\n", ioerr));
        }
    }

    switch(msg[0])
    {
        case GIP_CMD_ANNOUNCE:
            out[0] = GIP_CMD_POWER;
            out[1] = GIP_FLAG_INTERNAL;
            out[2] = ++xbidc->gip_seq;
            out[3] = 1;
            out[4] = 0x00;
            /* the controller announces itself again if this did not arrive */
            if((ioerr = psdDoPipe(xbidc->EPOutPipe, out, 5)))
            {
                mybug(1, ("GIP power on failed %ld\n", ioerr));
            }
            return;
    }

    /* anything else means the controller is powered on (it may have been before we came) */
    if(!xbidc->gip_awake)
    {
        xbidc->gip_awake = TRUE;
        xbidCtrlAttach(xbidc);
    }

    switch(msg[0])
    {

        case GIP_CMD_INPUT:
            if(len >= 18)
            {
                UWORD lt = msg[6] | (msg[7] << 8);
                UWORD rt = msg[8] | (msg[9] << 8);
                UBYTE guide = xr[3] & 0x04;

                xr[2] = (msg[5] & 0x0f)                 /* dpad */
                      | ((msg[4] & 0x04) ? 0x10 : 0)    /* menu -> start */
                      | ((msg[4] & 0x08) ? 0x20 : 0)    /* view -> back */
                      | (msg[5] & 0xc0);                /* stick buttons */
                xr[3] = ((msg[5] & 0x10) ? 0x01 : 0)    /* LB */
                      | ((msg[5] & 0x20) ? 0x02 : 0)    /* RB */
                      | guide
                      | (msg[4] & 0xf0);                /* A B X Y */
                xr[4] = (lt > 1023 ? 1023 : lt) >> 2;
                xr[5] = (rt > 1023 ? 1023 : rt) >> 2;
                CopyMem(msg + 10, xr + 6, 8);           /* sticks, same form */
                nGipFeed(xbidc);
            }
            break;

        case GIP_CMD_GUIDE:
            if(len >= 5)
            {
                xr[3] = (xr[3] & ~0x04) | ((msg[4] & 0x01) ? 0x04 : 0);
                nGipFeed(xbidc);
            }
            break;
    }
}

static void nGipRun(struct XBIDClassController *xbidc, ULONG sigmask)
{
    struct PsdPipe *pp;
    UBYTE *epinbuf = xbidc->EPInBuf;
    ULONG sigs, i;
    LONG ioerr;

    xbidc->status.wireless = FALSE;
    xbidc->gip_awake = FALSE;
    xbidc->gip_seq = 0;
    for(i = 0; i < sizeof(xbidc->gip_report); i++)
    {
        xbidc->gip_report[i] = 0;
    }
    xbidc->gip_report[1] = 0x14;
    xbidc->gip_report[14] = (1<<4);    /* signal present */

    psdSendPipe(xbidc->EPInPipe, epinbuf, 64);
    do
    {
        sigs = Wait(sigmask);
        while((pp = (struct PsdPipe *) GetMsg(xbidc->TaskMsgPort)))
        {
            if(pp == xbidc->EPInPipe)
            {
                if(!(ioerr = psdGetPipeError(pp)))
                {
                    nGipMessage(xbidc, epinbuf, psdGetPipeActual(pp));
                } else {
                    mybug(1, ("Int Pipe failed %ld\n", ioerr));
                    psdDelayMS(200);
                }
                psdSendPipe(xbidc->EPInPipe, epinbuf, 64);
                break;
            }
        }
        if(xbidc->CtrlWanted)
        {
            xbidc->CtrlWanted = FALSE;
            if(xbidc->gip_awake)
            {
                xbidCtrlAttach(xbidc);
            }
        }
    } while(!(sigs & SIGBREAKF_CTRL_C));
}
/* \\\ */

/* /// "nHidTask()" */
AROS_UFH0(void, nHidTask)
{
    AROS_USERFUNC_INIT

    struct XBIDClassController *xbidc;
    struct XBIDClassBase *xbidb;

    struct PsdPipe *pp;

    ULONG sigmask;
    ULONG sigs;

    UBYTE *epinbuf;
        UBYTE *ep0buf;

    LONG ioerr;
    ULONG len;

    /*
        This does not allocate xbidc, it is already present. It only fetches it from the task tc_UserData.
         - Currently code assumes controller to be a gamepad
    */
    if((xbidc = nAllocHid()))
    {

        xbidb = xbidc->xbidb;

        xbidc->TimerMP->mp_SigBit = AllocSignal(-1);
        xbidc->TimerIO->tr_node.io_Message.mn_ReplyPort->mp_SigBit = xbidc->TimerMP->mp_SigBit;
        xbidc->TimerIO->tr_node.io_Message.mn_ReplyPort->mp_SigTask = FindTask(NULL);

        epinbuf = xbidc->EPInBuf;
                ep0buf  = xbidc->EP0Buf;

        xbidc->status.signallost = TRUE;

        Forbid();
        if(xbidc->ReadySigTask)
        {
            Signal(xbidc->ReadySigTask, 1L<<xbidc->ReadySignal);
        }
        Permit();
        sigmask = (1L<<xbidc->TaskMsgPort->mp_SigBit)|SIGBREAKF_CTRL_C;

        if(xbidc->protocol == XBID_PROTOCOL_GIP)
        {
            nGipRun(xbidc, sigmask);
            goto down;
        }

        psdDelayMS(2000);

        psdPipeSetup(xbidc->EP0Pipe, URTF_IN|URTF_VENDOR|URTF_INTERFACE, 0x01, 0x0100, 0x00);
        do {
                ioerr = psdDoPipe(xbidc->EP0Pipe, ep0buf, 20);
        } while(ioerr);

        mybug(0, ("EP0: %02lx %02lx %02lx %02lx %02lx %02lx %02lx %02lx %02lx %02lx %02lx %02lx %02lx %02lx %02lx %02lx %02lx %02lx %02lx %02lx\n",
                    ep0buf[0], ep0buf[1], ep0buf[2], ep0buf[3], ep0buf[4], ep0buf[5], ep0buf[6], ep0buf[7], ep0buf[8], ep0buf[9], ep0buf[10],
                        ep0buf[11], ep0buf[12], ep0buf[13], ep0buf[14], ep0buf[15], ep0buf[16], ep0buf[17], ep0buf[18], ep0buf[19]));

        xbidc->status.wireless = (ep0buf[18]&(1<<0))? TRUE:FALSE;

                /*
                        :) First

            Wireless Logitech F710
                        EP0: 00 14 ff f7 ff ff c0 ff c0 ff c0 ff c0 ff 00 00 00 00 01 00
                         - What we have here is a bitmask for all(?) the inputs
                         - We're the first, I think...
                         - If this holds true then the analog thumb stick values aren't exactly 16-bit wide :)
            EPIn: 00 14 00 00 00 00 80 00 80 00 80 00 80 00 b4 00 55 00 00 00

            Wired Logitech F310
            EP0: 00 14 ff f7 ff ff c0 ff c0 ff c0 ff c0 ff 00 00 00 00 00 00

            XInput descriptors for various gamepads, we have one for this interface in *xinput_desc as a UBYTE array
             - Check if it's an index to the bitmask

            [Gamepad F710 descriptors, wireless]
              0   1   2   3   4   5   6   7   8   9  10  11  12  13  14  15  16
             16  33  16   1   1  36 129  20   3   0   3  19   2   0   3   0

            [Gamepad F510 descriptors]
              0   1   2   3   4   5   6   7   8   9  10  11  12  13  14  15  16
             16  33  16   1   1  36 129  20   3   0   3  19   2   0   3   0

            [Gamepad F310 descriptors]
              0   1   2   3   4   5   6   7   8   9  10  11  12  13  14  15  16
             16  33  16   1   1  36 129  20   3   0   3  19   2   0   3   0

            [Xbox360 Controller, other]
              0   1   2   3   4   5   6   7   8   9  10  11  12  13  14  15  16
             16  33  16   1   1  36 129  20   3   0   3  19   2   0   3   0

            [Xbox360 Controller, v1.60]
              0   1   2   3   4   5   6   7   8   9  10  11  12  13  14  15  16
             17  33  16   1   1  37 129  20   3   3   3   4  19   2   8   3   3

                */

        /*
                Set led ring to gamepad number. Should flash for a while and then lid on constantly.
        */

        UBYTE *bufout;
        bufout = xbidc->EPOutBuf;

        bufout[0] = 0x01;
        bufout[1] = 0x03;
        bufout[2] = xbidc->id + 2;
        bufout[3] = 0x00;
        bufout[4] = 0x00;
        bufout[5] = 0x00;
        bufout[6] = 0x00;
        bufout[7] = 0x00;
                bufout[8] = 0x00;
        bufout[9] = 0x00;
        bufout[10] = 0x00;
                bufout[11] = 0x00;

        psdDoPipe(xbidc->EPOutPipe, bufout, 12);

        /* the receiver type is known now, register the pad with controller.hidd */
        xbidCtrlAttach(xbidc);

        psdSendPipe(xbidc->EPInPipe, epinbuf, 20);
        do
        {
            sigs = Wait(sigmask);
            while((pp = (struct PsdPipe *) GetMsg(xbidc->TaskMsgPort)))
            {
                if(pp == xbidc->EPInPipe)
                {
                    if(!(ioerr = psdGetPipeError(pp)))
                    {
                        len = psdGetPipeActual(pp);

                        if(Gamepad_ParseMsg(xbidc, epinbuf, len)) {
                            XBIDClass_SendEvent(xbidb, (((1L<<(xbidc->id)))<<28), (APTR)1, (APTR)2);
                            mybug(0,("Timestamp %u #%x\n", xbidc->xbid_gamepad.Timestamp, xbidc->id));
                        }
                        xbidCtrlHandleReport(xbidc, epinbuf, len);

                        /* Wait */
                        /*
                        xbidc->TimerIO->tr_node.io_Command = TR_ADDREQUEST;
                        xbidc->TimerIO->tr_time.tv_secs = 0;
                        xbidc->TimerIO->tr_time.tv_micro = 1000;
                        DoIO((struct IORequest *)xbidc->TimerIO);
                        */

                    } else {
                        mybug(1, ("Int Pipe failed %ld\n", ioerr));
                        psdDelayMS(200);
                    }
                    /*
                        TODO: One Chinese gamepad doesn't wait for new input but sends data back at once (8mS apart...)
                                   - Check if response is the same and not much time has elapsed between and set some babble flag and force wait between calls
                    */
                    //psdDelayMS(1);
                    psdSendPipe(xbidc->EPInPipe, epinbuf, 20);
                    break;
                }
            }
            if(xbidc->CtrlWanted)
            {
                xbidc->CtrlWanted = FALSE;
                xbidCtrlAttach(xbidc);
            }
            xbidCtrlFlushOutput(xbidc);
        } while(!(sigs & SIGBREAKF_CTRL_C));

down:
        mybug(-1, ("(%d) Going down the river!\n", xbidc->id));
        xbidCtrlDetach(xbidc);
        psdAbortPipe(xbidc->EPInPipe);
        psdWaitPipe(xbidc->EPInPipe);
        nFreeHid(xbidc);
    }
    
    AROS_USERFUNC_EXIT
}
/* \\\ */

/* /// "Gamepad_ParseMsg()" */
BOOL Gamepad_ParseMsg(struct XBIDClassController *xbidc, UBYTE *buf, ULONG len) {

    struct XBID_GAMEPAD  xbid_gamepad_new;

    struct XBID_GAMEPAD *xbid_gamepad;
    xbid_gamepad = &xbidc->xbid_gamepad;

    struct timeval current;

    BOOL ret = FALSE;

/* TODO: Check the input message type... */

/*
    Ta-daa!!
    When Logitech Wireless Gamepad F710 goes to sleep we get this in our endpoint
        Msg: 00 14 00 00 00 00 80 00 80 00 80 00 80 00 84 00 00 00 0 0 00
        bit 4 on byte 14

    And this is the first message after it wakes on "A" button press
        Msg: 00 14 00 00 00 00 80 00 80 00 80 00 80 00 94 00 55 00 00 00
        followed by this, the "A" button msg
        Msg: 00 14 00 10 00 00 80 00 80 00 80 00 80 00 b4 00 55 00 00 00

    Mode LED on
        Msg: 00 14 00 00 00 00 80 00 80 00 80 00 80 00 9c 00 55 00 00 00

    Mode LED off
        Msg: 00 14 00 00 00 00 80 00 80 00 80 00 80 00 94 00 55 00 00 00

    Long vibration (Enables rumble effect on controller)
        Msg: 00 14 00 00 00 00 80 00 80 00 80 00 80 00 b4 00 55 00 00 00

    Short vibration (Disables rumble effect on controller)
        Msg: 00 14 00 00 00 00 80 00 80 00 80 00 80 00 94 00 55 00 00 00

    Taking the controller out of range and we get this (same as removing the battery)
        Msg: 00 14 00 00 00 00 80 00 80 00 80 00 80 00 a4 00 00 00 00 00

    Taking the battery out and the dongle soon sends this
        Msg: 00 14 00 00 00 00 80 00 80 00 80 00 80 00 a4 00 00 00 00 00

    Re-inserting the battery and we get this
        Msg: 00 14 00 00 00 00 80 00 80 00 80 00 80 00 b4 00 55 00 00 00

    Pressing "A" on Logitech (wired) Gamepad F310
        Msg: 00 14 00 10 00 00 80 00 80 00 80 00 80 00 00 00 00 00 00 00

    Toggling mode button on Logitech (wired) Gamepad F310 has no effect on the msg but we get one
        some bit from byte 14 and on could tell if it's a wireless or wired (bit 7 of byte 14)
        Byte 16 might be the battery level on Wireless F710?
        Msg: 00 14 00 00 00 00 80 00 80 00 80 00 80 00 00 00 00 00 00 00
        Msg: 00 14 00 00 00 00 80 00 80 00 80 00 80 00 00 00 00 00 00 00

    mybug(0, ("EPIn: %02lx %02lx %02lx %02lx %02lx %02lx %02lx %02lx %02lx %02lx %02lx %02lx %02lx %02lx %02lx %02lx %02lx %02lx %02lx %02lx\n",
                    buf[0], buf[1], buf[2], buf[3], buf[4], buf[5], buf[6], buf[7], buf[8], buf[9], buf[10],
                    buf[11], buf[12], buf[13], buf[14], buf[15], buf[16], buf[17], buf[18], buf[19]));
    */

    /*
        Works at least with Logitech F710
    */
        xbidc->status.signallost = (buf[14]&(1<<4))? FALSE:TRUE;

        /*
        This will map everything according to Microsoft game controller API
        Check if our gamepad needs a timestamp (change on inputs)
    */
    xbid_gamepad_new.Buttons = (UWORD)(buf[2]<<0) | (buf[3]<<8);
    if(xbid_gamepad_new.Buttons != xbid_gamepad->Buttons) {
        xbid_gamepad->Buttons = xbid_gamepad_new.Buttons;
        ret = TRUE;
    }

    xbid_gamepad_new.LeftTrigger = (UBYTE)(buf[4]);
    if(xbid_gamepad_new.LeftTrigger != xbid_gamepad->LeftTrigger) {
        xbid_gamepad->LeftTrigger = xbid_gamepad_new.LeftTrigger;
        ret = TRUE;
    }

    xbid_gamepad_new.RightTrigger = (UBYTE)(buf[5]);
    if(xbid_gamepad_new.RightTrigger != xbid_gamepad->RightTrigger) {
        xbid_gamepad->RightTrigger = xbid_gamepad_new.RightTrigger;
        ret = TRUE;
    }

    xbid_gamepad_new.ThumbLX = (WORD)((buf[6])  | (buf[7]<<8));
    if(xbid_gamepad_new.ThumbLX != xbid_gamepad->ThumbLX) {
        xbid_gamepad->ThumbLX = xbid_gamepad_new.ThumbLX;
        ret = TRUE;
    }

    xbid_gamepad_new.ThumbLY = (WORD)((buf[8])  | (buf[9]<<8));
    if(xbid_gamepad_new.ThumbLY != xbid_gamepad->ThumbLY) {
        xbid_gamepad->ThumbLY = xbid_gamepad_new.ThumbLY;
        ret = TRUE;
    }

    xbid_gamepad_new.ThumbRX = (WORD)((buf[10]) | (buf[11]<<8));
    if(xbid_gamepad_new.ThumbRX != xbid_gamepad->ThumbRX) {
        xbid_gamepad->ThumbRX = xbid_gamepad_new.ThumbRX;
        ret = TRUE;
    }

    xbid_gamepad_new.ThumbRY = (WORD)((buf[12]) | (buf[13]<<8));
    if(xbid_gamepad_new.ThumbRY != xbid_gamepad->ThumbRY) {
        xbid_gamepad->ThumbRY = xbid_gamepad_new.ThumbRY;
        ret = TRUE;
    }

    /* Rumble effect
    UBYTE *bufout;
    bufout = xbidc->EPOutBuf;

    bufout[0] = 0x00;
    bufout[1] = 0x08;
    bufout[2] = 0x00;
    bufout[3] = buf[6];
    bufout[4] = buf[7];
    bufout[5] = 0x00;
    bufout[6] = 0x00;
    bufout[7] = 0x00;
    psdDoPipe(xbidc->EPOutPipe, bufout, 8);
    */

    if(ret) {
        GetSysTime(&current);
        xbid_gamepad->Timestamp = (ULONG)((((current.tv_secs-xbidc->initial_tv_secs) * 1000000) + (current.tv_micro-xbidc->initial_tv_micro))/1000);
    }

    return ret;

}
/* \\\ */

/* /// "nAllocHid()" */
struct XBIDClassController * nAllocHid(void)
{
    struct Task *thistask;
    struct XBIDClassController *xbidc;

    thistask = FindTask(NULL);
    xbidc = thistask->tc_UserData;
    do
    {
        if(!(xbidc->Base = OpenLibrary("poseidon.library", 4)))
        {
            Alert(AG_OpenLib);
            break;
        }
        psdGetAttrs(PGA_INTERFACE, xbidc->Interface,
                    IFA_Config, &xbidc->Config,
                    IFA_InterfaceNum, &xbidc->IfNum,
                    TAG_END);
        psdGetAttrs(PGA_CONFIG, xbidc->Config,
                    CA_Device, &xbidc->Device,
                    TAG_END);

        xbidc->EPIn = psdFindEndpoint(xbidc->Interface, NULL,
                                       EA_IsIn, TRUE,
                                       EA_TransferType, USEAF_INTERRUPT,
                                       TAG_END);

        xbidc->EPOut = psdFindEndpoint(xbidc->Interface, NULL,
                                       EA_IsIn, FALSE,
                                       EA_TransferType, USEAF_INTERRUPT,
                                       TAG_END);

        if((!xbidc->EPIn)|(!xbidc->EPOut))
        {
            mybug(1, ("Ooops!?! No Endpoints defined?\n"));
            psdAddErrorMsg(RETURN_FAIL, (STRPTR) libname,
                           "Failed to get endpoints!");
            break;
        }
        if((xbidc->InpMsgPort = CreateMsgPort()))
        {
            if((xbidc->InpIOReq = (struct IOStdReq *) CreateIORequest(xbidc->InpMsgPort, sizeof(struct IOStdReq))))
            {
                if(!OpenDevice("input.device", 0, (struct IORequest *) xbidc->InpIOReq, 0))
                {
                    xbidc->InputBase = (struct Library *) xbidc->InpIOReq->io_Device;
                    if((xbidc->TaskMsgPort = CreateMsgPort()))
                    {
                        if((xbidc->EP0Pipe = psdAllocPipe(xbidc->Device, xbidc->TaskMsgPort, NULL)))
                        {
                            if((xbidc->EPInPipe = psdAllocPipe(xbidc->Device, xbidc->TaskMsgPort, xbidc->EPIn)))
                            {
                                psdSetAttrs(PGA_PIPE, xbidc->EPInPipe,
                                            PPA_NakTimeout, FALSE,
                                            PPA_AllowRuntPackets, TRUE,
                                            TAG_END);

                                if((xbidc->EP0Buf = psdAllocVec(100)))
                                {
                                        if((xbidc->EPInBuf = psdAllocVec(100)))
                                        {
                                        if((xbidc->EPOutPipe = psdAllocPipe(xbidc->Device, xbidc->TaskMsgPort, xbidc->EPOut)))
                                        {
                                                psdSetAttrs(PGA_PIPE, xbidc->EPOutPipe,
                                                PPA_NakTimeout, FALSE,
                                                PPA_AllowRuntPackets, TRUE,
                                                        TAG_END);

                                                if((xbidc->EPOutBuf = psdAllocVec(100)))
                                                {
                                                xbidc->Task = thistask;
                                                return(xbidc);
                                                }
                                                psdFreePipe(xbidc->EPOutPipe);
                                        }
                                        psdFreeVec(xbidc->EPInBuf);
                                        }
                                        psdFreeVec(xbidc->EP0Buf);
                                }
                                psdFreePipe(xbidc->EPInPipe);
                            }
                            psdFreePipe(xbidc->EP0Pipe);
                        }
                        DeleteMsgPort(xbidc->TaskMsgPort);
                    }
                    CloseDevice((struct IORequest *) xbidc->InpIOReq);
                }
                DeleteIORequest((struct IORequest *) xbidc->InpIOReq);
            }
            DeleteMsgPort(xbidc->InpMsgPort);
        }
    } while(FALSE);
    CloseLibrary(xbidc->Base);
    Forbid();
    xbidc->Task = NULL;
    if(xbidc->ReadySigTask)
    {
        Signal(xbidc->ReadySigTask, 1L<<xbidc->ReadySignal);
    }
    return(NULL);
}
/* \\\ */

/* /// "nFreeHid()" */
void nFreeHid(struct XBIDClassController *xbidc)
{
    psdFreeVec(xbidc->EPOutBuf);
    psdFreeVec(xbidc->EPInBuf);

    psdFreePipe(xbidc->EPOutPipe);
    psdFreePipe(xbidc->EPInPipe);
    psdFreePipe(xbidc->EP0Pipe);

    DeleteMsgPort(xbidc->TaskMsgPort);
    CloseDevice((struct IORequest *) xbidc->InpIOReq);
    DeleteIORequest((struct IORequest *) xbidc->InpIOReq);
    DeleteMsgPort(xbidc->InpMsgPort);

    CloseLibrary(xbidc->Base);

    Forbid();
    xbidc->Task = NULL;
    if(xbidc->ReadySigTask)
    {
        Signal(xbidc->ReadySigTask, 1L<<xbidc->ReadySignal);
    }
}
/* \\\ */

/**************************************************************************/

#undef ps

/* /// "nOpenCfgWindow()" */
LONG nOpenCfgWindow(struct XBIDClassController *xbidc)
{
    struct Library *ps;
    mybug(10, ("Opening GUI...\n"));
    if(!(ps = OpenLibrary("poseidon.library", 4)))
    {
        return(FALSE);
    }
    Forbid();
    if(!xbidc->GUITask)
    {
        if((xbidc->GUITask = psdSpawnSubTask(MOD_NAME_STRING " GUI", nGUITask, xbidc)))
        {
            Permit();
            CloseLibrary(ps);
            return(TRUE);
        }
    }
    Permit();
    CloseLibrary(ps);
    return(FALSE);
}
/* \\\ */
