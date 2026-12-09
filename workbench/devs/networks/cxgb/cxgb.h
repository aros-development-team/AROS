/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    Desc: Chelsio T3 10GbE SANA-II driver, private definitions.
*/

#ifndef CXGB_H
#define CXGB_H

#include <exec/types.h>
#include <exec/devices.h>
#include <exec/semaphores.h>
#include <exec/interrupts.h>
#include <exec/ports.h>
#include <exec/tasks.h>
#include <aros/types/spinlock_s.h>
#include <proto/exec.h>
#include <proto/execlock.h>
#include <resources/execlock.h>
#include <oop/oop.h>
#include <devices/sana2.h>
#include <devices/sana2specialstats.h>

#include <cxgb_sge.h>

#define ETH_ADDRESSSIZE     6
#define ETH_HEADERSIZE      14
#define ETH_MTU             1500
#define ETH_ZLEN            60

#define CXGB_MAX_UNITS      2
#define CXGB_MAX_MTU        9000
#define CXGB_ENV_MTU        "SYS/Net/cxgb/unit%lu/MTU"   /* read once, when the unit is made */
#define CXGB_RX_BUDGET      256
#define CXGB_DMA_SHARE      4           /* a port's buffers take at most 1/4 of the free MEMF_31BIT memory */
#define CXGB_STORM_LIMIT    100000      /* interrupts that found no work, per second, before the cut-off */

struct eth_frame
{
    UBYTE               eth_packet_dest[ETH_ADDRESSSIZE];
    UBYTE               eth_packet_source[ETH_ADDRESSSIZE];
    UWORD               eth_packet_type;
    UBYTE               eth_packet_data[];
};

/* Deferred request queues, indices into cxu_RequestPorts */
enum
{
    WRITE_QUEUE,
    ADOPT_QUEUE,
    EVENT_QUEUE,
    GENERAL_QUEUE,
    REQUEST_QUEUE_COUNT
};

struct Opener
{
    struct MinNode      node;
    struct MsgPort      read_port;
    BOOL                (*rx_function)(APTR, APTR, ULONG);
    BOOL                (*tx_function)(APTR, APTR, ULONG);
    struct Hook        *filter_hook;
    struct MinList      initial_stats;
};

struct TypeStats
{
    struct MinNode      node;
    ULONG               packet_type;
    struct Sana2PacketTypeStats stats;
};

struct TypeTracker
{
    struct MinNode      node;
    ULONG               packet_type;
    struct Sana2PacketTypeStats stats;
    ULONG               user_count;
};

struct AddressRange
{
    struct MinNode      node;
    ULONG               add_count;
    ULONG               lower_bound_left;
    ULONG               upper_bound_left;
    UWORD               lower_bound_right;
    UWORD               upper_bound_right;
};

#define STAT_COUNT                      3

/* cxu_Flags */
#define IFF_UP                          0x0001
#define IFF_CONFIGURED                  0x0002
#define IFF_PROMISC                     0x0004

struct CXGBUnit
{
    struct CXGBBase    *cxu_Base;
    ULONG               cxu_Port;           /* port of the adapter = unit number */
    struct port_info   *cxu_PI;
    struct cxgb_qset   *cxu_QS;

    struct SignalSemaphore cxu_Lock;
    struct MinList      cxu_Openers;
    struct MinList      cxu_MulticastRanges;
    struct MinList      cxu_TypeTrackers;
    LONG                cxu_RangeCount;
    ULONG               cxu_OpenCount;
    ULONG               cxu_Flags;

    struct MsgPort     *cxu_InputPort;
    struct MsgPort     *cxu_RequestPorts[REQUEST_QUEUE_COUNT];
    struct Task        *cxu_Task;
    struct Task        *cxu_DeathWatch;

    struct Interrupt    cxu_TXInt;

    UBYTE               cxu_DevAddr[ETH_ADDRESSSIZE];
    UBYTE               cxu_OrgAddr[ETH_ADDRESSSIZE];

    ULONG               cxu_SpeedMbps;
    BOOL                cxu_LinkUp;
    BOOL                cxu_LinkEvent;      /* the timer is running short for a link event */
    ULONG               cxu_LinkChecks;
    ULONG               cxu_TXShown;
    ULONG               cxu_TXStalls;
    ULONG               cxu_LastIrqs, cxu_LastHits, cxu_LastRX, cxu_LastTX, cxu_LastRsp, cxu_LastStalls;
    ULONG               cxu_MTU;

    struct Sana2DeviceQuery cxu_Sana2Info;
    struct Sana2DeviceStats cxu_Stats;
    ULONG               cxu_SpecialStats[STAT_COUNT];

    spinlock_t          cxu_ListLock;       /* the three lists above */
};

struct CXGBBase
{
    struct Device       cxm_Device;
    APTR                cxm_UtilityBase;
    APTR                cxm_ExecLockBase;
    struct Library     *cxm_OOPBase;
    struct Device      *cxm_TimerBase;
    struct timerequest *cxm_TimerReq;
    OOP_AttrBase        cxm_PCIDeviceAttrBase;
    OOP_Object         *cxm_PCI;
    OOP_Object         *cxm_PCIDevice;
    OOP_Object         *cxm_PCIDriver;
    IPTR                cxm_RegSize;
    const struct adapter_info *cxm_Info;
    BOOL                cxm_Found;          /* adapter prepared */
    BOOL                cxm_Up;             /* hardware initialised, queues running */
    BOOL                cxm_IRQAdded;
    BOOL                cxm_MSI;            /* one MSI vector instead of the PCI pin */
    ULONG               cxm_MSIInt;         /* its interrupt number */
    BOOL                cxm_Tripped;        /* the interrupt cut-off silenced the card */
    BOOL                cxm_Expunging;      /* no open may start any more */
    UQUAD               cxm_StormStart;
    ULONG               cxm_StormCount;
    volatile ULONG      cxm_QSReady;        /* bit n: queue set n may be polled */
    ULONG               cxm_Irqs;           /* interrupts of ours */
    ULONG               cxm_BudgetHits;     /* receive loops that used their whole budget */
    volatile ULONG      cxm_SlowPending;    /* the interrupt saw an error/link event */
    struct Interrupt    cxm_IRQHandler;
    struct adapter      cxm_Adapter;
    struct cxgb_qset    cxm_QS[CXGB_MAX_UNITS];
    UBYTE               cxm_RXMap[8];
    ULONG               cxm_QSMTU[CXGB_MAX_UNITS];  /* the MTU each queue set was sized for */
    struct CXGBUnit    *cxm_Units[CXGB_MAX_UNITS];
    struct SignalSemaphore cxm_UnitSem;     /* unit creation and adapter bring-up */
    struct SignalSemaphore cxm_HWSem;       /* slow path of the hardware layer */
    struct SignalSemaphore cxm_MDIOSem;
    struct SignalSemaphore cxm_ElmerSem;
};

/* cxgb_os.c */
BOOL CXGB_FindAdapter(struct CXGBBase *base);
void CXGB_ReleaseAdapter(struct CXGBBase *base);

/* cxgb_unit.c */
struct CXGBUnit *CXGB_CreateUnit(struct CXGBBase *base, ULONG port);
void CXGB_DeleteUnit(struct CXGBBase *base, struct CXGBUnit *unit);
void CXGB_AdapterStop(struct CXGBBase *base);
void CXGB_AdapterDown(struct CXGBBase *base);
void CXGB_FlushUnit(struct CXGBBase *base, struct CXGBUnit *unit,
                     UBYTE last_queue, BYTE error);
void CXGB_GoOnline(struct CXGBBase *base, struct CXGBUnit *unit);
void CXGB_GoOffline(struct CXGBBase *base, struct CXGBUnit *unit);
void CXGB_SetMACAddress(struct CXGBUnit *unit, const UBYTE *addr);
BOOL CXGB_AddressFilter(struct CXGBBase *base, struct CXGBUnit *unit,
                         UBYTE *address);
void CXGB_CopyPacket(struct CXGBBase *base, struct CXGBUnit *unit,
                      struct IOSana2Req *request, ULONG packet_size,
                      UWORD packet_type, struct eth_frame *frame);
void CXGB_ReportEvents(struct CXGBBase *base, struct CXGBUnit *unit,
                        ULONG events);
struct TypeStats *CXGB_FindTypeStats(struct MinList *list, ULONG packet_type);
BOOL CXGB_AddMulticastRange(struct CXGBBase *base, struct CXGBUnit *unit,
                             const UBYTE *lower, const UBYTE *upper);
BOOL CXGB_RemMulticastRange(struct CXGBBase *base, struct CXGBUnit *unit,
                             const UBYTE *lower, const UBYTE *upper);

/* cxgb_handler.c */
void CXGB_HandleRequest(struct CXGBBase *base, struct IOSana2Req *request);

/*
 * The interrupt and the soft interrupt run on whichever CPU takes them;
 * requests are queued and aborted from any other. Disable() only stops
 * this CPU, so every list they share is guarded by a spinlock as well.
 */
static inline void CXGB_SpinLock(struct CXGBBase *base, spinlock_t *lock)
{
    Disable();
#if defined(__AROSEXEC_SMP__)
    if (base->cxm_ExecLockBase)
    {
        APTR ExecLockBase = base->cxm_ExecLockBase;
        ObtainLock(lock, SPINLOCK_MODE_WRITE, 0);
    }
#else
    (void)base; (void)lock;
#endif
}

static inline void CXGB_SpinUnlock(struct CXGBBase *base, spinlock_t *lock)
{
#if defined(__AROSEXEC_SMP__)
    if (base->cxm_ExecLockBase)
    {
        APTR ExecLockBase = base->cxm_ExecLockBase;
        ReleaseLock(lock, 0);
    }
#else
    (void)base; (void)lock;
#endif
    Enable();
}

#if defined(__AROSEXEC_SMP__)
#define CXGB_PORT_LOCK(base, port)     CXGB_SpinLock((base), &(port)->mp_SpinLock)
#define CXGB_PORT_UNLOCK(base, port)   CXGB_SpinUnlock((base), &(port)->mp_SpinLock)
#else
#define CXGB_PORT_LOCK(base, port)     ((void)(port), CXGB_SpinLock((base), NULL))
#define CXGB_PORT_UNLOCK(base, port)   ((void)(port), CXGB_SpinUnlock((base), NULL))
#endif
/* cxu_Openers, cxu_TypeTrackers and cxu_MulticastRanges */
#define CXGB_LIST_LOCK(base, unit)     CXGB_SpinLock((base), &(unit)->cxu_ListLock)
#define CXGB_LIST_UNLOCK(base, unit)   CXGB_SpinUnlock((base), &(unit)->cxu_ListLock)

/*
 * Takes the first request off a queue. The node type is changed under the
 * queue's lock, so AbortIO never sees a dequeued request as still queued.
 */
static inline struct IOSana2Req *CXGB_TakeHead(struct CXGBBase *base, struct MsgPort *port)
{
    struct IOSana2Req *request;

    CXGB_PORT_LOCK(base, port);
    request = (struct IOSana2Req *)RemHead(&port->mp_MsgList);
    if (request)
        request->ios2_Req.io_Message.mn_Node.ln_Type = NT_FREEMSG;
    CXGB_PORT_UNLOCK(base, port);

    return request;
}

/* The queue a request sits on while it waits */
static inline struct MsgPort *CXGB_QueuePort(struct CXGBUnit *unit, struct IOSana2Req *req)
{
    struct Opener *opener = req->ios2_BufferManagement;

    switch (req->ios2_Req.io_Command)
    {
    case CMD_READ:          return opener ? &opener->read_port : NULL;
    case CMD_WRITE:
    case S2_BROADCAST:
    case S2_MULTICAST:      return unit->cxu_RequestPorts[WRITE_QUEUE];
    case S2_ONEVENT:        return unit->cxu_RequestPorts[EVENT_QUEUE];
    case S2_READORPHAN:     return unit->cxu_RequestPorts[ADOPT_QUEUE];
    default:                return unit->cxu_InputPort;
    }
}

#endif /* CXGB_H */
