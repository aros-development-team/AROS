
#include <assert.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

typedef uint32_t ULONG;
typedef uint64_t UQUAD;
typedef int32_t LONG;
typedef uint16_t UWORD;
typedef uint8_t UBYTE;
typedef int8_t BYTE;
typedef uintptr_t IPTR;
typedef void *APTR;
typedef int BOOL;
typedef void VOID;
typedef int spinlock_t;

#define TRUE 1
#define FALSE 0
#define MEMF_CHIP 2
#define MEMF_PUBLIC 1
#define MEMF_CLEAR (1UL << 16)
#define DMA_ReadFromRAM (1UL << 3)
#define ETH_MTU 1500
#define ETH_HEADERSIZE 14
#define ETH_CRCSIZE 4
#define ETH_ZLEN 60
#define ETH_ADDRESSSIZE 6
#define SANA2IOF_RAW (1 << 7)
#define IOF_QUICK 1
#define S2ERR_BAD_STATE 4
#define S2WERR_NOT_CONFIGURED 1
#define S2WERR_RCVRBLE_HDW_ERR 18
#define S2ERR_BAD_ADDRESS 5
#define S2ERR_MTU_EXCEEDED 6
#define S2WERR_BAD_MULTICAST 10
#define IFF_UP 1
#define IFF_CONFIGURED 2
#define IFF_PROMISC 4
#define PA_IGNORE 2
#define PA_SOFTINT 1
#define CMD_READ 2
#define CMD_WRITE 3
#define S2_BROADCAST 17
#define S2_MULTICAST 16
#define WRITE_QUEUE 0
#define ADOPT_QUEUE 1
#define EVENT_QUEUE 2
#define GENERAL_QUEUE 3
#define REQUEST_QUEUE_COUNT 4
#define S2ERR_NO_RESOURCES 1
#define S2ERR_OUTOFSERVICE 10
#define S2WERR_BUFF_ERROR 6
#define S2WERR_UNIT_OFFLINE 3
#define S2EVENT_OFFLINE (1UL << 4)
#define S2EVENT_ONLINE (1UL << 3)
#define S2EVENT_ERROR (1UL << 0)
#define S2EVENT_HARDWARE (1UL << 6)
#define S2EVENT_SOFTWARE (1UL << 7)
#define S2EVENT_BUFF (1UL << 5)
#define S2EVENT_TX (1UL << 1)
#define S2SS_ETHERNET_RETRIES ((1UL << 16) | 1)
#define STAT_COUNT 3
#define NT_INTERRUPT 2
#define SIGBREAKF_CTRL_C (1UL << 12)
#define SIGBREAKF_CTRL_E (1UL << 14)
#define SIGF_SINGLE (1UL << 4)
#define IOERR_ABORTED (-2)
#define INTB_KERNEL 16
#define AROS_INTH1(name, type, arg) BOOL name(type arg)
#define AROS_INTFUNC_INIT
#define AROS_INTFUNC_EXIT
#define AROS_WORD2BE(value) \
    (UWORD)((((UWORD)(value) & 0x00ffU) << 8) | \
            (((UWORD)(value) & 0xff00U) >> 8))
#define DWMAC_PORT_LOCK(base, port) ((void)(base), (void)(port))
#define DWMAC_PORT_UNLOCK(base, port) ((void)(base), (void)(port))
#define DWMAC_LIST_LOCK(base, unit) ((void)(base), (void)(unit))
#define DWMAC_LIST_UNLOCK(base, unit) ((void)(base), (void)(unit))
#define bug(...) ((void)0)
#define D(statement) statement

struct Node {
    struct Node *next;
    ULONG ln_Type;
};
struct Message { struct Node mn_Node; };
struct List { struct Node *head, *tail; };
struct MsgPort {
    struct List mp_MsgList;
    ULONG mp_Flags;
    APTR mp_SigTask;
};
struct SignalSemaphore { int unused; };
struct Task { int unused; };
struct Interrupt { struct Node is_Node; };
struct IORequest {
    struct Message io_Message;
    APTR io_Unit;
    ULONG io_Command;
    ULONG io_Flags;
    BYTE io_Error;
};
struct IOSana2Req {
    struct IORequest ios2_Req;
    ULONG ios2_DataLength;
    ULONG ios2_PacketType;
    APTR ios2_BufferManagement;
    APTR ios2_Data;
    UBYTE ios2_DstAddr[ETH_ADDRESSSIZE];
    UBYTE ios2_SrcAddr[ETH_ADDRESSSIZE];
    ULONG ios2_WireError;
};
struct Opener {
    BOOL (*tx_function)(APTR destination, APTR source, ULONG length);
};
struct Sana2PacketTypeStats {
    ULONG PacketsSent, BytesSent, PacketsReceived, BytesReceived;
};
struct TypeStats {
    ULONG packet_type;
    struct Sana2PacketTypeStats stats;
};
struct eth_frame {
    UBYTE eth_packet_dest[ETH_ADDRESSSIZE];
    UBYTE eth_packet_source[ETH_ADDRESSSIZE];
    UWORD eth_packet_type;
    UBYTE eth_packet_data[];
};
struct DWMACBase { int unused; };
struct dwmac_hw {
    IPTR phys;
    ULONG irq;
    BOOL gmac3;
    ULONG maxSpeed;
    ULONG rxFifo, txFifo;
};
struct DWMACUnitStats {
    ULONG PacketsSent, PacketsReceived, BadData, Overruns;
    ULONG UnknownTypesReceived;
};
struct DWMACUnitOps;
struct DWMACUnit {
    struct DWMACBase *dwu_Base;
    struct dwmac_hw *dwu_HW;
    const struct DWMACUnitOps *dwu_Ops;
    struct SignalSemaphore dwu_Lock;
    struct MsgPort *dwu_RequestPorts[REQUEST_QUEUE_COUNT];
    struct Task *dwu_Task, *dwu_DeathWatch;
    struct Interrupt dwu_TXInt, dwu_IRQHandler;
    spinlock_t dwu_DMAGate;
    BOOL dwu_DMARunning;
    ULONG dwu_DMAFault;
    BOOL dwu_DMAStopFailed;
    BOOL dwu_IRQAdded;
    UBYTE dwu_DevAddr[ETH_ADDRESSSIZE];
    ULONG dwu_SpeedMbps, dwu_Flags;
    BOOL dwu_FullDuplex, dwu_LinkUp;
    ULONG dwu_MTU, dwu_FrameMax, dwu_BufSize, dwu_DSL;
    UBYTE *dwu_TXDesc, *dwu_RXDesc, *dwu_TXBuf, *dwu_RXBuf;
    APTR dwu_DescMem, dwu_BufMem;
    ULONG dwu_DescMemSize, dwu_BufMemSize;
    ULONG dwu_TXHead, dwu_TXTail, dwu_RXCurrent;
    int dwu_TypeTrackers;
    struct DWMACUnitStats dwu_Stats;
    ULONG dwu_SpecialStats[STAT_COUNT];
};

APTR CachePreDMA(APTR, ULONG *, ULONG);
void CachePostDMA(APTR, ULONG *, ULONG);

#define DWMAC_H 1
#include "../gmac3_regs.h"
#include "../dwmac_unit_hw.h"

ULONG DWMAC_Read(struct dwmac_hw *, ULONG);
void DWMAC_Write(struct dwmac_hw *, ULONG, ULONG);
BOOL DWMAC_HWInit(struct dwmac_hw *);
void DWMAC_SetMACAddress(struct dwmac_hw *, const UBYTE *);
void DWMAC_ReportEvents(struct DWMACBase *, struct DWMACUnit *, ULONG);
struct TypeStats *DWMAC_FindTypeStats(void *, ULONG);
void DWMAC_FlushUnit(struct DWMACBase *, struct DWMACUnit *, UBYTE, BYTE);
void DWMAC_RXPacket(struct DWMACBase *, struct DWMACUnit *,
                    struct eth_frame *, ULONG);
void PutMsg(struct MsgPort *, struct Message *);
APTR GetMsg(struct MsgPort *);
struct Node *RemHead(struct List *);
void ReplyMsg(APTR);
void Cause(struct Interrupt *);
void Signal(struct Task *, ULONG);
void ObtainSemaphore(struct SignalSemaphore *);
void ReleaseSemaphore(struct SignalSemaphore *);
struct Task *FindTask(APTR);
void Forbid(void);
void Permit(void);
ULONG Wait(ULONG);
void RemIntServer(ULONG, struct Interrupt *);
void FreeMem(APTR, ULONG);
void CopyMem(const APTR, APTR, ULONG);
BOOL DWMAC_GoOnline(struct DWMACBase *, struct DWMACUnit *);
BOOL DWMAC_GoOffline(struct DWMACBase *, struct DWMACUnit *);
BOOL DWMAC_DeleteUnit(struct DWMACBase *, struct DWMACUnit *);
void lifecycle_run_tx_softint(struct DWMACUnit *);
void lifecycle_run_irq(struct DWMACUnit *);

static inline void DWMAC_SpinLock(struct DWMACBase *base, spinlock_t *lock)
{ (void)base; (void)lock; }
static inline void DWMAC_SpinUnlock(struct DWMACBase *base, spinlock_t *lock)
{ (void)base; (void)lock; }

#define IsListEmpty(list) ((list)->head == NULL)

BOOL lifecycle_check_dma_range(IPTR address, ULONG bytes);
BOOL lifecycle_cmd_write(struct DWMACBase *base, struct IOSana2Req *req);
BOOL lifecycle_cmd_online(struct DWMACBase *base, struct IOSana2Req *req);
