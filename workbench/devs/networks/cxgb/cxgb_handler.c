/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    Desc: Chelsio T3 10GbE SANA-II driver, the command set.
*/

#include <aros/debug.h>

#include <exec/types.h>
#include <exec/errors.h>
#include <devices/newstyle.h>

#include <proto/exec.h>

#include "cxgb.h"

static const UWORD cxgb_supported_commands[] =
{
    CMD_READ,
    CMD_WRITE,
    CMD_FLUSH,
    S2_DEVICEQUERY,
    S2_GETSTATIONADDRESS,
    S2_CONFIGINTERFACE,
    S2_ADDMULTICASTADDRESS,
    S2_DELMULTICASTADDRESS,
    S2_MULTICAST,
    S2_BROADCAST,
    S2_TRACKTYPE,
    S2_UNTRACKTYPE,
    S2_GETTYPESTATS,
    S2_GETSPECIALSTATS,
    S2_GETGLOBALSTATS,
    S2_ONEVENT,
    S2_READORPHAN,
    S2_ONLINE,
    S2_OFFLINE,
    S2_ADDMULTICASTADDRESSES,
    S2_DELMULTICASTADDRESSES,
    NSCMD_DEVICEQUERY,
    0
};

static const char * const cxgb_special_stat_names[STAT_COUNT] =
{
    "Bad multicasts",
    "Retries",
    "Underruns"
};

#define KNOWN_EVENTS \
    (S2EVENT_ERROR | S2EVENT_TX | S2EVENT_RX | S2EVENT_ONLINE | \
     S2EVENT_OFFLINE | S2EVENT_BUFF | S2EVENT_HARDWARE | S2EVENT_SOFTWARE | \
     S2EVENT_CONNECT | S2EVENT_DISCONNECT)

static BOOL CmdInvalid(struct CXGBBase *base, struct IOSana2Req *request)
{
    request->ios2_Req.io_Error = IOERR_NOCMD;
    request->ios2_WireError = S2WERR_GENERIC_ERROR;

    return TRUE;
}

static BOOL CmdRead(struct CXGBBase *base, struct IOSana2Req *request)
{
    struct CXGBUnit *unit = (APTR)request->ios2_Req.io_Unit;
    struct Opener *opener;

    if ((unit->cxu_Flags & IFF_UP) == 0)
    {
        request->ios2_Req.io_Error = S2ERR_OUTOFSERVICE;
        request->ios2_WireError = S2WERR_UNIT_OFFLINE;
        return TRUE;
    }

    opener = request->ios2_BufferManagement;
    request->ios2_Req.io_Flags &= ~IOF_QUICK;
    PutMsg(&opener->read_port, (struct Message *)request);

    return FALSE;
}

static BOOL CmdWrite(struct CXGBBase *base, struct IOSana2Req *request)
{
    struct CXGBUnit *unit = (APTR)request->ios2_Req.io_Unit;
    BYTE error = 0;
    ULONG wire_error = 0;

    if ((unit->cxu_Flags & IFF_UP) == 0)
    {
        error = S2ERR_OUTOFSERVICE;
        wire_error = S2WERR_UNIT_OFFLINE;
    }
    else if (request->ios2_Req.io_Command == S2_MULTICAST &&
             (request->ios2_DstAddr[0] & 0x1) == 0)
    {
        error = S2ERR_BAD_ADDRESS;
        wire_error = S2WERR_BAD_MULTICAST;
    }
    else if (request->ios2_DataLength >
             ((request->ios2_Req.io_Flags & SANA2IOF_RAW) != 0 ?
                  unit->cxu_MTU + ETH_HEADERSIZE : unit->cxu_MTU))
    {
        error = S2ERR_MTU_EXCEEDED;
    }

    if (error != 0)
    {
        request->ios2_Req.io_Error = error;
        request->ios2_WireError = wire_error;
        return TRUE;
    }

    request->ios2_Req.io_Flags &= ~IOF_QUICK;
    PutMsg(unit->cxu_RequestPorts[WRITE_QUEUE], (struct Message *)request);

    return FALSE;
}

static BOOL CmdBroadcast(struct CXGBBase *base, struct IOSana2Req *request)
{
    ULONG i;

    for (i = 0; i < ETH_ADDRESSSIZE; i++)
        request->ios2_DstAddr[i] = 0xff;

    return CmdWrite(base, request);
}

static BOOL CmdFlush(struct CXGBBase *base, struct IOSana2Req *request)
{
    struct CXGBUnit *unit = (APTR)request->ios2_Req.io_Unit;

    CXGB_FlushUnit(base, unit, EVENT_QUEUE, IOERR_ABORTED);

    return TRUE;
}

static BOOL CmdDeviceQuery(struct CXGBBase *base, struct IOSana2Req *request)
{
    struct CXGBUnit *unit = (APTR)request->ios2_Req.io_Unit;
    struct Sana2DeviceQuery *info = request->ios2_StatData;
    ULONG size_available = info->SizeAvailable;

    if (size_available < sizeof(struct Sana2DeviceQuery))
    {
        request->ios2_Req.io_Error = S2ERR_BAD_ARGUMENT;
        request->ios2_WireError = S2WERR_BAD_STATDATA;
        return TRUE;
    }

    CopyMem(&unit->cxu_Sana2Info, info, sizeof(struct Sana2DeviceQuery));

    info->BPS = unit->cxu_Sana2Info.BPS;
    info->SizeAvailable = size_available;
    info->SizeSupplied = sizeof(struct Sana2DeviceQuery);

    return TRUE;
}

static BOOL CmdGetStationAddress(struct CXGBBase *base,
                                 struct IOSana2Req *request)
{
    struct CXGBUnit *unit = (APTR)request->ios2_Req.io_Unit;

    CopyMem(unit->cxu_DevAddr, request->ios2_SrcAddr, ETH_ADDRESSSIZE);
    CopyMem(unit->cxu_OrgAddr, request->ios2_DstAddr, ETH_ADDRESSSIZE);

    return TRUE;
}

static BOOL CmdConfigInterface(struct CXGBBase *base,
                               struct IOSana2Req *request)
{
    struct CXGBUnit *unit = (APTR)request->ios2_Req.io_Unit;

    if ((unit->cxu_Flags & IFF_CONFIGURED) != 0)
    {
        request->ios2_Req.io_Error = S2ERR_BAD_STATE;
        request->ios2_WireError = S2WERR_IS_CONFIGURED;
        return TRUE;
    }

    CopyMem(request->ios2_SrcAddr, unit->cxu_DevAddr, ETH_ADDRESSSIZE);
    CXGB_SetMACAddress(unit, unit->cxu_DevAddr);
    unit->cxu_Flags |= IFF_CONFIGURED;

    /* Going online is S2_ONLINE's job; the stack sends it right after */

    return TRUE;
}

static BOOL CmdAddMulticastAddresses(struct CXGBBase *base,
                                     struct IOSana2Req *request)
{
    struct CXGBUnit *unit = (APTR)request->ios2_Req.io_Unit;
    UBYTE *lower, *upper;

    lower = request->ios2_SrcAddr;
    upper = (request->ios2_Req.io_Command == S2_ADDMULTICASTADDRESSES) ?
        request->ios2_DstAddr : lower;

    if (!CXGB_AddMulticastRange(base, unit, lower, upper))
    {
        request->ios2_Req.io_Error = S2ERR_NO_RESOURCES;
        request->ios2_WireError = S2WERR_GENERIC_ERROR;
    }

    return TRUE;
}

static BOOL CmdDelMulticastAddresses(struct CXGBBase *base,
                                     struct IOSana2Req *request)
{
    struct CXGBUnit *unit = (APTR)request->ios2_Req.io_Unit;
    UBYTE *lower, *upper;

    lower = request->ios2_SrcAddr;
    upper = (request->ios2_Req.io_Command == S2_DELMULTICASTADDRESSES) ?
        request->ios2_DstAddr : lower;

    if (!CXGB_RemMulticastRange(base, unit, lower, upper))
    {
        request->ios2_Req.io_Error = S2ERR_BAD_STATE;
        request->ios2_WireError = S2WERR_BAD_MULTICAST;
    }

    return TRUE;
}

static BOOL CmdTrackType(struct CXGBBase *base, struct IOSana2Req *request)
{
    struct CXGBUnit *unit = (APTR)request->ios2_Req.io_Unit;
    struct Opener *opener = request->ios2_BufferManagement;
    ULONG packet_type = request->ios2_PacketType;
    struct TypeStats *initial;
    struct TypeTracker *tracker;

    if (CXGB_FindTypeStats(&opener->initial_stats, packet_type) != NULL)
    {
        request->ios2_Req.io_Error = S2ERR_BAD_STATE;
        request->ios2_WireError = S2WERR_ALREADY_TRACKED;
        return TRUE;
    }

    initial = AllocMem(sizeof(struct TypeStats), MEMF_PUBLIC | MEMF_CLEAR);
    if (!initial)
    {
        request->ios2_Req.io_Error = S2ERR_NO_RESOURCES;
        return TRUE;
    }

    tracker = (struct TypeTracker *)
        CXGB_FindTypeStats(&unit->cxu_TypeTrackers, packet_type);
    if (tracker)
        tracker->user_count++;
    else
    {
        tracker = AllocMem(sizeof(struct TypeTracker),
                           MEMF_PUBLIC | MEMF_CLEAR);
        if (!tracker)
        {
            FreeMem(initial, sizeof(struct TypeStats));
            request->ios2_Req.io_Error = S2ERR_NO_RESOURCES;
            return TRUE;
        }
        tracker->packet_type = packet_type;
        tracker->user_count = 1;
        CXGB_LIST_LOCK(base, unit);
        AddTail((struct List *)&unit->cxu_TypeTrackers,
                (struct Node *)tracker);
        CXGB_LIST_UNLOCK(base, unit);
    }

    initial->packet_type = packet_type;
    initial->stats = tracker->stats;
    AddTail((struct List *)&opener->initial_stats, (struct Node *)initial);

    return TRUE;
}

static BOOL CmdUntrackType(struct CXGBBase *base, struct IOSana2Req *request)
{
    struct CXGBUnit *unit = (APTR)request->ios2_Req.io_Unit;
    struct Opener *opener = request->ios2_BufferManagement;
    ULONG packet_type = request->ios2_PacketType;
    struct TypeStats *initial;
    struct TypeTracker *tracker;

    initial = CXGB_FindTypeStats(&opener->initial_stats, packet_type);
    if (!initial)
    {
        request->ios2_Req.io_Error = S2ERR_BAD_STATE;
        request->ios2_WireError = S2WERR_NOT_TRACKED;
        return TRUE;
    }

    Remove((struct Node *)initial);
    FreeMem(initial, sizeof(struct TypeStats));

    tracker = (struct TypeTracker *)
        CXGB_FindTypeStats(&unit->cxu_TypeTrackers, packet_type);
    if (tracker && --tracker->user_count == 0)
    {
        CXGB_LIST_LOCK(base, unit);
        Remove((struct Node *)tracker);
        CXGB_LIST_UNLOCK(base, unit);
        FreeMem(tracker, sizeof(struct TypeTracker));
    }

    return TRUE;
}

static BOOL CmdGetTypeStats(struct CXGBBase *base, struct IOSana2Req *request)
{
    struct CXGBUnit *unit = (APTR)request->ios2_Req.io_Unit;
    struct Opener *opener = request->ios2_BufferManagement;
    ULONG packet_type = request->ios2_PacketType;
    struct TypeStats *initial, *tracker;
    struct Sana2PacketTypeStats *stats;

    initial = CXGB_FindTypeStats(&opener->initial_stats, packet_type);
    tracker = CXGB_FindTypeStats(&unit->cxu_TypeTrackers, packet_type);

    if (!initial || !tracker)
    {
        request->ios2_Req.io_Error = S2ERR_BAD_STATE;
        request->ios2_WireError = S2WERR_NOT_TRACKED;
        return TRUE;
    }

    stats = request->ios2_StatData;
    stats->PacketsSent = tracker->stats.PacketsSent -
                         initial->stats.PacketsSent;
    stats->PacketsReceived = tracker->stats.PacketsReceived -
                             initial->stats.PacketsReceived;
    stats->BytesSent = tracker->stats.BytesSent - initial->stats.BytesSent;
    stats->BytesReceived = tracker->stats.BytesReceived -
                           initial->stats.BytesReceived;
    stats->PacketsDropped = tracker->stats.PacketsDropped -
                            initial->stats.PacketsDropped;

    return TRUE;
}

static BOOL CmdGetSpecialStats(struct CXGBBase *base,
                               struct IOSana2Req *request)
{
    struct CXGBUnit *unit = (APTR)request->ios2_Req.io_Unit;
    struct Sana2SpecialStatHeader *header = request->ios2_StatData;
    struct Sana2SpecialStatRecord *record;
    ULONG stat_count, i;

    stat_count = header->RecordCountMax;
    if (stat_count > STAT_COUNT)
        stat_count = STAT_COUNT;

    record = (struct Sana2SpecialStatRecord *)(header + 1);
    for (i = 0; i < stat_count; i++, record++)
    {
        record->Type = (S2WireType_Ethernet << 16) + i;
        record->Count = unit->cxu_SpecialStats[i];
        record->String = (STRPTR)cxgb_special_stat_names[i];
    }
    header->RecordCountSupplied = stat_count;

    return TRUE;
}

static BOOL CmdGetGlobalStats(struct CXGBBase *base,
                              struct IOSana2Req *request)
{
    struct CXGBUnit *unit = (APTR)request->ios2_Req.io_Unit;

    CopyMem(&unit->cxu_Stats, request->ios2_StatData,
            sizeof(struct Sana2DeviceStats));

    return TRUE;
}

static BOOL CmdOnEvent(struct CXGBBase *base, struct IOSana2Req *request)
{
    struct CXGBUnit *unit = (APTR)request->ios2_Req.io_Unit;
    ULONG events, wanted_events;

    wanted_events = request->ios2_WireError;
    if ((wanted_events & ~KNOWN_EVENTS) != 0)
    {
        request->ios2_Req.io_Error = S2ERR_NOT_SUPPORTED;
        request->ios2_WireError = S2WERR_BAD_EVENT;
        return TRUE;
    }

    /*
     * Online and offline are states: a request for the one the unit is in
     * is answered at once. Connect and disconnect are changes of the link
     * and are reported when it changes (t3_os_link_changed()), never from
     * here: a request that asks for them waits.
     */
    if ((unit->cxu_Flags & IFF_UP) != 0)
        events = S2EVENT_ONLINE;
    else
        events = S2EVENT_OFFLINE;

    events &= wanted_events;
    if (events != 0)
    {
        request->ios2_WireError = events;
        return TRUE;
    }

    request->ios2_Req.io_Flags &= ~IOF_QUICK;
    PutMsg(unit->cxu_RequestPorts[EVENT_QUEUE], (struct Message *)request);

    return FALSE;
}

static BOOL CmdReadOrphan(struct CXGBBase *base, struct IOSana2Req *request)
{
    struct CXGBUnit *unit = (APTR)request->ios2_Req.io_Unit;

    if ((unit->cxu_Flags & IFF_UP) == 0)
    {
        request->ios2_Req.io_Error = S2ERR_OUTOFSERVICE;
        request->ios2_WireError = S2WERR_UNIT_OFFLINE;
        return TRUE;
    }

    request->ios2_Req.io_Flags &= ~IOF_QUICK;
    PutMsg(unit->cxu_RequestPorts[ADOPT_QUEUE], (struct Message *)request);

    return FALSE;
}

static BOOL CmdOnline(struct CXGBBase *base, struct IOSana2Req *request)
{
    struct CXGBUnit *unit = (APTR)request->ios2_Req.io_Unit;

    if ((unit->cxu_Flags & IFF_CONFIGURED) == 0)
    {
        request->ios2_Req.io_Error = S2ERR_BAD_STATE;
        request->ios2_WireError = S2WERR_NOT_CONFIGURED;
        return TRUE;
    }

    if ((unit->cxu_Flags & IFF_UP) == 0)
        CXGB_GoOnline(base, unit);

    return TRUE;
}

static BOOL CmdOffline(struct CXGBBase *base, struct IOSana2Req *request)
{
    struct CXGBUnit *unit = (APTR)request->ios2_Req.io_Unit;

    if ((unit->cxu_Flags & IFF_UP) != 0)
        CXGB_GoOffline(base, unit);

    return TRUE;
}

static BOOL CmdNSDeviceQuery(struct CXGBBase *base,
                             struct IOSana2Req *request)
{
    struct IOStdReq *io = (struct IOStdReq *)request;
    struct NSDeviceQueryResult *info = io->io_Data;

    io->io_Actual = info->SizeAvailable =
        offsetof(struct NSDeviceQueryResult, SupportedCommands) +
        sizeof(APTR);
    info->DeviceType = NSDEVTYPE_SANA2;
    info->DeviceSubType = 0;
    info->SupportedCommands = (UWORD *)cxgb_supported_commands;

    return TRUE;
}

void CXGB_HandleRequest(struct CXGBBase *base, struct IOSana2Req *request)
{
    struct CXGBUnit *unit = (APTR)request->ios2_Req.io_Unit;
    BOOL complete;

    /*
     * Off every queue while it is being looked at, so AbortIO can tell
     * a request it may Remove() from one it may not. Queueing it again
     * or replying restores a valid node type.
     */
    request->ios2_Req.io_Message.mn_Node.ln_Type = NT_FREEMSG;
    request->ios2_Req.io_Error = 0;
    /* S2_ONEVENT brings its event mask in ios2_WireError */
    if (request->ios2_Req.io_Command != S2_ONEVENT)
        request->ios2_WireError = 0;

    switch (request->ios2_Req.io_Command)
    {
    case CMD_READ:
        complete = CmdRead(base, request);
        break;
    case CMD_WRITE:
    case S2_MULTICAST:
        complete = CmdWrite(base, request);
        break;
    case S2_BROADCAST:
        complete = CmdBroadcast(base, request);
        break;
    case CMD_FLUSH:
        complete = CmdFlush(base, request);
        break;
    case S2_DEVICEQUERY:
        complete = CmdDeviceQuery(base, request);
        break;
    case S2_GETSTATIONADDRESS:
        complete = CmdGetStationAddress(base, request);
        break;
    case S2_CONFIGINTERFACE:
        complete = CmdConfigInterface(base, request);
        break;
    case S2_ADDMULTICASTADDRESS:
    case S2_ADDMULTICASTADDRESSES:
        complete = CmdAddMulticastAddresses(base, request);
        break;
    case S2_DELMULTICASTADDRESS:
    case S2_DELMULTICASTADDRESSES:
        complete = CmdDelMulticastAddresses(base, request);
        break;
    case S2_TRACKTYPE:
        complete = CmdTrackType(base, request);
        break;
    case S2_UNTRACKTYPE:
        complete = CmdUntrackType(base, request);
        break;
    case S2_GETTYPESTATS:
        complete = CmdGetTypeStats(base, request);
        break;
    case S2_GETSPECIALSTATS:
        complete = CmdGetSpecialStats(base, request);
        break;
    case S2_GETGLOBALSTATS:
        complete = CmdGetGlobalStats(base, request);
        break;
    case S2_ONEVENT:
        complete = CmdOnEvent(base, request);
        break;
    case S2_READORPHAN:
        complete = CmdReadOrphan(base, request);
        break;
    case S2_ONLINE:
        complete = CmdOnline(base, request);
        break;
    case S2_OFFLINE:
        complete = CmdOffline(base, request);
        break;
    case NSCMD_DEVICEQUERY:
        complete = CmdNSDeviceQuery(base, request);
        break;
    default:
        complete = CmdInvalid(base, request);
        break;
    }

    if (complete && (request->ios2_Req.io_Flags & IOF_QUICK) == 0)
        ReplyMsg((struct Message *)request);

    ReleaseSemaphore(&unit->cxu_Lock);
}
