#ifndef XBIDClass_H
#define XBIDClass_H

struct XBIDCtrl;

#include <libraries/mui.h>
#include <sys/time.h>

#include "include/xbid.h"

#define ID_ABOUT        0x55555555
#define ID_STORE_CONFIG 0xaaaaaaaa

struct ClsGlobalCfg
{
    ULONG cgc_ChunkID;
    ULONG cgc_Length;
    ULONG cgc_MidiMinOctave;
    ULONG cgc_KeyMaxOctave;
    ULONG cgc_AutoKeyUp;
};

struct XBIDClassBase
{
    struct Library               Library;     /* standard */

    struct Library              *MUIBase;     /* MUI master base */
    struct Library              *PsdBase;     /* Poseidon base */

    ULONG                        tv_secs;
    ULONG                        tv_micro;

    UBYTE                        xbidc_count;

    struct SignalSemaphore       xbidc_lock;

    struct XBIDClassController *xbidc_0;
    struct XBIDClassController *xbidc_1;
    struct XBIDClassController *xbidc_2;
    struct XBIDClassController *xbidc_3;

    struct SignalSemaphore       event_lock;
    struct List                  event_port_list;
    struct MsgPort               event_reply_port;

    /* controller.hidd integration (xbidcontroller.c) */
    struct SignalSemaphore       CtrlLock;
    BOOL                         DOSAvailable;   /* UCM_DOSAvailableEvent seen */
    struct Library              *CtrlHiddBase;   /* controller.hidd */
    APTR                         CtrlClass;      /* our CLID_Hidd_Controller subclass */
    APTR                         CtrlHW;         /* CLID_HW_Controller singleton */
    IPTR                         CtrlAB[3];      /* attr bases: Hidd, Hidd_Controller, HW */
    IPTR                         CtrlMB[3];      /* method bases: HW, Hidd_Controller, HW_Controller */
};

#define XBID_PROTOCOL_XINPUT   0   /* interface 255/93/1 */
#define XBID_PROTOCOL_GIP      1   /* interface 255/71/208: Xbox One and Series controllers */

struct XBIDClassController
{
    struct Node         Node;         /* Node linkage */

    UBYTE   id;
    UBYTE   name[64];

    UBYTE   controller_type;
    UBYTE   protocol;           /* XBID_PROTOCOL_* */
    UBYTE   gip_seq;
    BOOL    gip_awake;
    UBYTE   gip_report[20];     /* the last input, in the XInput report layout */

    ULONG                        initial_tv_secs;
    ULONG                        initial_tv_micro;

    struct XBIDClassController_status {
        BOOL    connected;

        BOOL    wireless;
        BOOL    signallost;

        UBYTE   battery_type;
        UBYTE   battery_level;
    } status;

    union {
        struct XBID_GAMEPAD xbid_gamepad;
    };

    struct Device               *TimerBase;
    struct MsgPort              *TimerMP;
    struct timerequest          *TimerIO;

    struct XBIDClassBase  *xbidb;      /* Up linkage */

    struct Library     *Base;         /* Poseidon base */
    struct PsdDevice   *Device;       /* Up linkage */
    struct PsdConfig   *Config;       /* Up linkage */
    struct PsdInterface *Interface;   /* Up linkage */

    struct PsdPipe     *EP0Pipe;      /* Endpoint 0 pipe */
    UBYTE              *EP0Buf;       /* Packet buffer for EP0 */

    struct PsdEndpoint *EPIn;         /* Endpoint 1 */
    struct PsdPipe     *EPInPipe;     /* Endpoint 1 pipe */
    UBYTE              *EPInBuf;      /* Packet buffer for EP1 */

    struct PsdEndpoint *EPOut;         /* Endpoint 2 */
    struct PsdPipe     *EPOutPipe;     /* Endpoint 2 pipe */
    UBYTE              *EPOutBuf;      /* Packet buffer for EP2 */

    struct Task        *ReadySigTask; /* Task to send ready signal to */
    LONG                ReadySignal;  /* Signal to send when ready */
    struct Task        *Task;         /* Subtask */
    struct MsgPort     *TaskMsgPort;  /* Message Port of Subtask */
    struct MsgPort     *InpMsgPort;   /* input.device MsgPort */
    struct IOStdReq    *InpIOReq;     /* input.device IORequest */
    struct InputEvent   FakeEvent;    /* Input Event */
    struct Library     *InputBase;    /* Pointer to input.device base */

    IPTR                IfNum;        /* Interface Number */

    STRPTR              devname;

    struct PsdDescriptor *pdd;
    UBYTE                *xinput_desc;

    struct Task        *GUITask;       /* GUI Task */

    struct XBIDCtrl   *Ctrl;          /* controller.hidd device (xbidcontroller.c) */
    BOOL                CtrlWanted;    /* attach requested from another context */
};

#endif /* XBIDClass_H */
