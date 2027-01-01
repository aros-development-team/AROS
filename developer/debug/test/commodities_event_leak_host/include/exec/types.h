/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.
*/

#ifndef AROS_HOST_STUBS_H
#define AROS_HOST_STUBS_H

#include <stddef.h>
#include <stdint.h>

typedef int8_t BYTE;
typedef uint8_t UBYTE;
typedef int16_t WORD;
typedef uint16_t UWORD;
typedef int32_t LONG;
typedef uint32_t ULONG;
typedef uintptr_t IPTR;
typedef void *APTR;
typedef void VOID;
typedef int BOOL;

#define FALSE 0
#define TRUE  1

#define MEMF_ANY    0U
#define MEMF_PUBLIC (1U << 0)
#define MEMF_CLEAR  (1U << 16)

#define NEWLIST(l) do { \
    ((struct List *)(l))->lh_Head = (struct Node *)&((struct List *)(l))->lh_Tail; \
    ((struct List *)(l))->lh_Tail = NULL; \
    ((struct List *)(l))->lh_TailPred = (struct Node *)&((struct List *)(l))->lh_Head; \
} while (0)

#define ForeachNodeSafe(l, n, s) \
    for ((n) = (struct Node *)((struct List *)(l))->lh_Head; \
         (n)->ln_Succ != NULL && (((s) = (n)->ln_Succ) || 1); \
         (n) = (s))

struct Node {
    struct Node *ln_Succ;
    struct Node *ln_Pred;
    UBYTE ln_Type;
    BYTE ln_Pri;
    char *ln_Name;
};

struct MinNode {
    struct MinNode *mln_Succ;
    struct MinNode *mln_Pred;
};

struct List {
    struct Node *lh_Head;
    struct Node *lh_Tail;
    struct Node *lh_TailPred;
};

struct MinList {
    struct MinNode *mlh_Head;
    struct MinNode *mlh_Tail;
    struct MinNode *mlh_TailPred;
};

struct MsgPort {
    struct Node mp_Node;
    UBYTE mp_Flags;
    UBYTE mp_SigBit;
    APTR mp_SigTask;
    struct List mp_MsgList;
};

struct Message {
    struct Node mn_Node;
    struct MsgPort *mn_ReplyPort;
    UWORD mn_Length;
};

struct Library {
    struct Node lib_Node;
};

struct Interrupt {
    struct Node is_Node;
    APTR is_Data;
    VOID (*is_Code)(void);
};

struct SignalSemaphore {
    UBYTE unused;
};

struct IOStdReq {
    struct Message io_Message;
};

struct timerequest {
    struct IOStdReq tr_node;
};

struct Task {
    UBYTE unused;
};

#define CBD_NAMELEN  24
#define CBD_TITLELEN 40
#define CBD_DESCRLEN 40

typedef struct InputEvent_s {
    struct InputEvent_s *ie_NextEvent;
    UBYTE ie_Class;
    UBYTE ie_SubClass;
    UWORD ie_Code;
    UWORD ie_Qualifier;
    union {
        struct {
            WORD ie_x;
            WORD ie_y;
        } ie_xy;
        APTR ie_addr;
    } ie_position;
} CxIEPlaceholder;

/* Redefine struct InputEvent directly */
struct InputEvent {
    struct InputEvent *ie_NextEvent;
    UBYTE ie_Class;
    UBYTE ie_SubClass;
    UWORD ie_Code;
    UWORD ie_Qualifier;
    union {
        struct {
            WORD ie_x;
            WORD ie_y;
        } ie_xy;
        APTR ie_addr;
    } ie_position;
};

#define ie_X            ie_position.ie_xy.ie_x
#define ie_Y            ie_position.ie_xy.ie_y
#define ie_EventAddress ie_position.ie_addr

#define IECLASS_NULL          0x00
#define IECLASS_RAWKEY        0x01
#define IECLASS_RAWMOUSE      0x02
#define IECLASS_POINTERPOS    0x04
#define IECLASS_NEWPOINTERPOS 0x13

#define IESUBCLASS_COMPATIBLE 0x00
#define IESUBCLASS_PIXEL      0x01
#define IESUBCLASS_TABLET     0x02
#define IESUBCLASS_NEWTABLET  0x03

#define IECODE_NOBUTTON       0xFF

struct IEPointerPixel {
    APTR iepp_Screen;
    struct { WORD X; WORD Y; } iepp_Position;
};

struct IEPointerTablet {
    struct { UWORD X; UWORD Y; } iept_Range;
    struct { UWORD X; UWORD Y; } iept_Value;
    WORD iept_Pressure;
};

struct IENewTablet {
    APTR  ient_CallBack;
    UWORD ient_ScaledX;
    UWORD ient_ScaledY;
    UWORD ient_ScaledXFraction;
    UWORD ient_ScaledYFraction;
    ULONG ient_TabletX;
    ULONG ient_TabletY;
    ULONG ient_RangeX;
    ULONG ient_RangeY;
    APTR  ient_TagList;
};

struct InputXpression { UBYTE ix_Version; };
typedef struct InputXpression IX;

#define CXM_IEVENT  2
#define CXM_COMMAND 4
#define CX_BROKER   6

#endif /* AROS_HOST_STUBS_H */
