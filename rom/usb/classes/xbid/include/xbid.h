#ifndef XBID_LIBRARY_H
#define XBID_LIBRARY_H

/*
    DEPRECATED. arosx.library no longer exists: xbid.class registers every
    XInput pad with controller.hidd (see <hidd/controller.h>), which is the
    interface applications should use. The definitions below are kept for
    the class' own use (its binding GUI) and for source compatibility only.
*/

#include <exec/types.h>

#define XBID_CONTROLLER_TYPE_UNKNOWN  0x00
#define XBID_CONTROLLER_TYPE_GAMEPAD  0x01

#define XBID_GAMEPAD_DPAD_UP          0x0001
#define XBID_GAMEPAD_DPAD_DOWN        0x0002
#define XBID_GAMEPAD_DPAD_LEFT        0x0004
#define XBID_GAMEPAD_DPAD_RIGHT       0x0008
#define XBID_GAMEPAD_START            0x0010
#define XBID_GAMEPAD_BACK             0x0020
#define XBID_GAMEPAD_LEFT_THUMB       0x0040
#define XBID_GAMEPAD_RIGHT_THUMB      0x0080
#define XBID_GAMEPAD_LEFT_SHOULDER    0x0100
#define XBID_GAMEPAD_RIGHT_SHOULDER   0x0200
#define XBID_GAMEPAD_A                0x1000
#define XBID_GAMEPAD_B                0x2000
#define XBID_GAMEPAD_X                0x4000
#define XBID_GAMEPAD_Y                0x8000

struct XBID_GAMEPAD {
    ULONG   Timestamp;
    UWORD   Buttons;
    UBYTE   LeftTrigger;
    UBYTE   RightTrigger;
    WORD    ThumbLX;
    WORD    ThumbLY;
    WORD    ThumbRX;
    WORD    ThumbRY;
};

#define XBID_EHMB_CONNECT    0x00
#define XBID_EHMB_DISCONNECT 0x01
#define XBID_EHMF_CONNECT    (1L<<XBID_EHMB_CONNECT)
#define XBID_EHMF_DISCONNECT (1L<<XBID_EHMB_DISCONNECT)

struct XBID_EventHook {
    struct Node         eh_Node;
    struct MsgPort     *eh_MsgPort;
    ULONG               eh_MsgMask;
};

struct XBID_EventNote {
    struct Message      en_Msg;
    ULONG               en_Event;
    APTR                en_Param1;
    APTR                en_Param2;
};

#endif /* XBID_LIBRARY_H */
