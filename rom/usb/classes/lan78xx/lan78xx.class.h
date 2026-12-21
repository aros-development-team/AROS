#ifndef LAN78XX_CLASS_H
#define LAN78XX_CLASS_H

/*
 *----------------------------------------------------------------------------
 *                        Includes for lan78xx class
 *----------------------------------------------------------------------------
 *                   Copyright (C) 2026, The AROS Development Team.
 */

#include "common.h"

#include <devices/newstyle.h>
#include <devices/sana2.h>
#include <devices/sana2specialstats.h>
#include <exec/devices.h>
#include <intuition/intuition.h>
#include <intuition/intuitionbase.h>
#include <libraries/gadtools.h>
#include <libraries/mui.h>

#include <stddef.h>
#include <stdio.h>
#include <string.h>

#include "dev.h"
#include "lan78xx_regs.h"

#define DDF_CONFIGURED (1 << 2)
#define DDF_ONLINE (1 << 3)
#define DDF_OFFLINE (1 << 4)

/* nReadIOReq() results */
#define RXFILTERED (1 << 0) /* the packet filter refused it; not replied */
#define RXBUFERR (1 << 1)   /* CopyToBuf failed; replied with an error */

#define ETH_BPS 1000000000
/* S2_DEVICEQUERY: the negotiated speed once the link is up */
#define ETH_LINK_BPS(ncp) ((ncp)->ncp_LinkUp ? (ULONG)(ncp)->ncp_LinkSpeed * 1000000 : ETH_BPS)

/*
 * Per-unit lock for the lists and state shared by the class task and
 * SANA-II callers. Disable() alone only covers the local CPU.
 * Not recursive: never call nDoEvent() while holding it. Never call the
 * opener's CopyToBuf/CopyFromBuf/PacketFilter under it either; they may block.
 */
#if defined(__AROSEXEC_SMP__)
#include <proto/kernel.h>
extern APTR KernelBase;
#define ETH_LOCK(ncp)                                                                                                  \
    do {                                                                                                               \
        Disable();                                                                                                     \
        KrnSpinLock(&(ncp)->ncp_Lock, NULL, SPINLOCK_MODE_WRITE);                                                      \
    } while (0)
#define ETH_UNLOCK(ncp)                                                                                                \
    do {                                                                                                               \
        KrnSpinUnLock(&(ncp)->ncp_Lock);                                                                               \
        Enable();                                                                                                      \
    } while (0)
#else
#define ETH_LOCK(ncp) Disable()
#define ETH_UNLOCK(ncp) Enable()
#endif

/* A devOpen() caller waiting for ncp_HwReady */
struct OpenWaiter {
    struct MinNode ow_Node;
    struct Task *ow_Task;
};

#define ID_ABOUT 0x55555555
#define ID_STORE_CONFIG 0xaaaaaaaa
#define ID_DEF_CONFIG 0xaaaaaaab

struct ClsDevCfg {
    ULONG lc_ChunkID;
    ULONG lc_Length;
    ULONG lc_DefaultUnit;
    ULONG lc_MediaType;
};

struct EtherPacketHeader {
    UBYTE eph_Dest[ETHER_ADDR_SIZE];
    UBYTE eph_Src[ETHER_ADDR_SIZE];
    UWORD eph_Type;
};

struct BufMan {
    struct Node bm_Node;
    APTR bm_DMACopyFromBuf32;
    APTR bm_CopyFromBuf;
    APTR bm_DMACopyToBuf32;
    APTR bm_CopyToBuf;
    APTR bm_PacketFilter;
    struct List bm_RXQueue;
};

struct MulticastAddressRange {
    struct Node mar_Node;
    ULONG mar_UseCount;
    UBYTE mar_LowerAddr[ETHER_ADDR_SIZE];
    UBYTE mar_UpperAddr[ETHER_ADDR_SIZE];
};

struct PacketTypeStats {
    struct Node pts_Node;
    ULONG pts_PacketType;
    struct Sana2PacketTypeStats pts_Stats;
};

struct NepClassHid;

struct NepEthDevBase {
    struct Library np_Library;
    UWORD np_Flags;

    BPTR np_SegList;
    struct NepEthBase *np_ClsBase;
    struct Library *np_UtilityBase;
};

/*
 * Bulk-IN queue depth: overlap the BULK_IN_DLY holds instead of paying
 * one transfer per hold period. Poseidon serialises within a pipe, so
 * each slot needs its own.
 */
#define LAN78XX_RX_QUEUE 4

/* Consecutive empty bulk-IN reads before the link counts as idle. */
#define LAN78XX_RX_IDLE_STREAK 1

struct NepClassEth {
    struct Unit ncp_Unit;
    ULONG ncp_UnitNo;
    ULONG ncp_OpenFlags;
    struct NepEthBase *ncp_ClsBase;
    struct NepEthDevBase *ncp_DevBase;
    struct Library *ncp_Base;
    struct PsdDevice *ncp_Device;
    struct PsdConfig *ncp_Config;
    struct PsdInterface *ncp_Interface;
    struct Task *ncp_ReadySigTask;
    LONG ncp_ReadySignal;
    struct Task *ncp_Task;
    struct MsgPort *ncp_TaskMsgPort;

    struct PsdPipe *ncp_EP0Pipe;
    struct PsdEndpoint *ncp_EPOut;
    struct PsdPipe *ncp_EPOutPipe;
    IPTR ncp_EPOutMaxPktSize;
    struct PsdEndpoint *ncp_EPIn;
    struct PsdPipe *ncp_EPInPipe[LAN78XX_RX_QUEUE];
    struct MsgPort *ncp_DevMsgPort;
    UWORD ncp_UnitProdID;
    UWORD ncp_UnitVendorID;

    struct List ncp_BufManList;
    struct List ncp_EventList;
    struct List ncp_TrackList;
    struct List ncp_Multicasts;
    UBYTE ncp_MacAddress[ETHER_ADDR_SIZE];
    UBYTE ncp_ROMAddress[ETHER_ADDR_SIZE];

    UBYTE ncp_MulticastArray[8];
    ULONG ncp_StateFlags;

    ULONG ncp_Retries;
    ULONG ncp_BadMulticasts;

    UBYTE *ncp_ReadBuffer[LAN78XX_RX_QUEUE];
    UBYTE *ncp_WriteBuffer[2];

    UWORD ncp_WriteBufNum;
    UWORD ncp_RxIdleStreak;

    ULONG ncp_ChipID;
    UWORD ncp_ChipRev;
    UWORD ncp_ChipFlags; /* LAN78XX_FLAG_LAN7500, ... */
    UBYTE ncp_EepromPresent;
    UBYTE ncp_PhyNo;
    UWORD ncp_LinkSpeed;
    UBYTE ncp_FullDuplex;
    UBYTE ncp_LinkUp;
    UBYTE ncp_Promisc; /* SANA2OPF_PROM as last programmed */
    UBYTE ncp_HwReady;            /* nInitHardware done, MAC known */
    struct MinList ncp_OpenWaiters; /* struct OpenWaiter, under ncp_Lock */
#if defined(__AROSEXEC_SMP__)
    spinlock_t ncp_Lock;
#endif

    struct Sana2DeviceStats ncp_DeviceStats;
    struct Sana2PacketTypeStats *ncp_TypeStats2048;
    struct Sana2PacketTypeStats *ncp_TypeStats2054;

    UBYTE ncp_ReadArmed[LAN78XX_RX_QUEUE];
    struct IOSana2Req *ncp_WritePending;
    struct List ncp_OrphanQueue;
    struct List ncp_WriteQueue;

    UBYTE ncp_DevIDString[128];

    BOOL ncp_UsingDefaultCfg;
    struct ClsDevCfg *ncp_CDC;

    struct Library *ncp_MUIBase;
    struct Library *ncp_PsdBase;
    struct Library *ncp_IntBase;
    struct Task *ncp_GUITask;
    struct NepClassHid *ncp_GUIBinding;

    Object *ncp_App;
    Object *ncp_MainWindow;
    Object *ncp_UnitObj;
    Object *ncp_MediaTypeObj;
    Object *ncp_UseObj;
    Object *ncp_SetDefaultObj;
    Object *ncp_CloseObj;
    Object *ncp_AboutMI;
    Object *ncp_UseMI;
    Object *ncp_SetDefaultMI;
    Object *ncp_MUIPrefsMI;
};

struct NepEthBase {
    struct Library nh_Library;
    UWORD nh_Flags;

    struct Library *nh_UtilityBase;

    struct NepEthDevBase *nh_DevBase;
    struct List nh_Units;

    struct NepClassEth nh_DummyNCP;
    struct NepClassEth *nh_DTMacUnit; /* the unit that took the board MAC */
};

struct NepClassEth *usbAttemptDeviceBinding(struct NepEthBase *nh, struct PsdDevice *pd);
struct NepClassEth *usbForceDeviceBinding(struct NepEthBase *nh, struct PsdDevice *pd);
void usbReleaseDeviceBinding(struct NepEthBase *nh, struct NepClassEth *ncp);

struct NepClassEth *nAllocEth(void);
void nFreeEth(struct NepClassEth *ncp);

BOOL nInitHardware(struct NepClassEth *ncp);
void nSetOnline(struct NepClassEth *ncp);
void nUpdateRXMode(struct NepClassEth *ncp);

void nDoEvent(struct NepClassEth *ncp, ULONG events);
BOOL nWritePacket(struct NepClassEth *ncp, struct IOSana2Req *ioreq);
BOOL nReadPacket(struct NepClassEth *ncp, UBYTE *pktptr, ULONG len);

BOOL nLoadClassConfig(struct NepEthBase *nh);
BOOL nLoadBindingConfig(struct NepClassEth *ncp);
LONG nOpenBindingCfgWindow(struct NepEthBase *nh, struct NepClassEth *ncp);

void nGUITaskCleanup(struct NepClassEth *nh);

LONG lan78xx_read_reg(struct NepClassEth *ncp, UWORD reg, ULONG *val);
LONG lan78xx_write_reg(struct NepClassEth *ncp, UWORD reg, ULONG val);
LONG lan78xx_phy_read(struct NepClassEth *ncp, UWORD reg, UWORD *val);
LONG lan78xx_phy_write(struct NepClassEth *ncp, UWORD reg, UWORD val);

AROS_UFP0(void, nEthTask);
AROS_UFP0(void, nGUITask);

#endif
