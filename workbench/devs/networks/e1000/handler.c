/*
 * $Id$
 */
/*
    This program is free software; you can redistribute it and/or modify
    it under the terms of the GNU General Public License as published by
    the Free Software Foundation; either version 2 of the License, or
    (at your option) any later version.

    This program is distributed in the hope that it will be useful, but
    WITHOUT ANY WARRANTY; without even the implied warranty of
    MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the GNU
    General Public License for more details.

    You should have received a copy of the GNU General Public License
    along with this program; if not, write to the Free Software
    Foundation, Inc., 59 Temple Place - Suite 330, Boston,
    MA 02111-1307, USA.
*/

#include <exec/types.h>
#include <exec/resident.h>
#include <exec/io.h>
#include <exec/ports.h>
#include <exec/errors.h>

#include <devices/sana2.h>
#include <devices/sana2specialstats.h>
#include <devices/newstyle.h>

#include <utility/utility.h>
#include <utility/tagitem.h>
#include <utility/hooks.h>

#include <proto/exec.h>
#include <proto/dos.h>
#include <proto/battclock.h>

#include <stdlib.h>
#include <string.h>

#include "e1000_osdep.h"
#include "e1000.h"
#include "e1000_defines.h"
#include "e1000_api.h"

#include "unit.h"
#include LC_LIBDEFS_FILE

#define KNOWN_EVENTS \
    (S2EVENT_ERROR | S2EVENT_TX | S2EVENT_RX | S2EVENT_ONLINE \
    | S2EVENT_CONNECT | S2EVENT_DISCONNECT \
    | S2EVENT_OFFLINE | S2EVENT_BUFF | S2EVENT_HARDWARE | S2EVENT_SOFTWARE)

static BOOL CmdInvalid(LIBBASETYPEPTR LIBBASE, struct IOSana2Req *request);
static BOOL CmdRead(LIBBASETYPEPTR LIBBASE, struct IOSana2Req *request);
static BOOL CmdWrite(LIBBASETYPEPTR LIBBASE, struct IOSana2Req *request);
static BOOL CmdFlush(LIBBASETYPEPTR LIBBASE, struct IORequest *request);
static BOOL CmdS2DeviceQuery(LIBBASETYPEPTR LIBBASE, struct IOSana2Req *request);
static BOOL CmdGetStationAddress(LIBBASETYPEPTR LIBBASE, struct IOSana2Req *request);
static BOOL CmdConfigInterface(LIBBASETYPEPTR LIBBASE, struct IOSana2Req *request);
static BOOL CmdBroadcast(LIBBASETYPEPTR LIBBASE, struct IOSana2Req *request);
static BOOL CmdTrackType(LIBBASETYPEPTR LIBBASE, struct IOSana2Req *request);
static BOOL CmdUntrackType(LIBBASETYPEPTR LIBBASE, struct IOSana2Req *request);
static BOOL CmdGetTypeStats(LIBBASETYPEPTR LIBBASE, struct IOSana2Req *request);
static BOOL CmdGetGlobalStats(LIBBASETYPEPTR LIBBASE, struct IOSana2Req *request);
static BOOL CmdDeviceQuery(LIBBASETYPEPTR LIBBASE, struct IOStdReq *request);
static BOOL CmdOnEvent(LIBBASETYPEPTR LIBBASE, struct IOSana2Req *request);
static BOOL CmdReadOrphan(LIBBASETYPEPTR LIBBASE, struct IOSana2Req *request);
static BOOL CmdOnline(LIBBASETYPEPTR LIBBASE, struct IOSana2Req *request);
static BOOL CmdOffline(LIBBASETYPEPTR LIBBASE, struct IOSana2Req *request);
static BOOL CmdAddMulticastAddresses(LIBBASETYPEPTR LIBBASE, struct IOSana2Req *request);
static BOOL CmdDelMulticastAddresses(LIBBASETYPEPTR LIBBASE, struct IOSana2Req *request);

static const UWORD supported_commands[] =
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
//    S2_GETSPECIALSTATS,
    S2_GETGLOBALSTATS,
    S2_ONEVENT,
    S2_READORPHAN,
    S2_ONLINE,
    S2_OFFLINE,
    NSCMD_DEVICEQUERY,
    S2_ADDMULTICASTADDRESSES,
    S2_DELMULTICASTADDRESSES,
    0
};

void handle_request(LIBBASETYPEPTR LIBBASE, struct IOSana2Req *request)
{
    struct e1000Unit *unit = (APTR)request->ios2_Req.io_Unit;
    BOOL complete;

    switch(request->ios2_Req.io_Command)
    {
        case CMD_READ:
            complete = CmdRead(LIBBASE, request);
            break;

        case CMD_WRITE:
        case S2_MULTICAST:
            complete = CmdWrite(LIBBASE, request);
            break;

        case CMD_FLUSH:
            complete = CmdFlush(LIBBASE, (struct IORequest *)request);
            break;

        case S2_DEVICEQUERY:
            complete = CmdS2DeviceQuery(LIBBASE, request);
            break;

        case S2_GETSTATIONADDRESS:
            complete = CmdGetStationAddress(LIBBASE, request);
            break;

        case S2_CONFIGINTERFACE:
            complete = CmdConfigInterface(LIBBASE, request);
            break;

        case S2_BROADCAST:
            complete = CmdBroadcast(LIBBASE, request);
            break;

        case S2_TRACKTYPE:
            complete = CmdTrackType(LIBBASE, request);
            break;

        case S2_UNTRACKTYPE:
            complete = CmdUntrackType(LIBBASE, request);
            break;

        case S2_GETTYPESTATS:
            complete = CmdGetTypeStats(LIBBASE, request);
            break;

        case S2_GETGLOBALSTATS:
            complete = CmdGetGlobalStats(LIBBASE, request);
            break;

        case S2_ONEVENT:
            complete = CmdOnEvent(LIBBASE, request);
            break;

        case S2_READORPHAN:
            complete = CmdReadOrphan(LIBBASE, request);
            break;

        case S2_ONLINE:
            complete = CmdOnline(LIBBASE, request);
            break;

        case S2_OFFLINE:
            complete = CmdOffline(LIBBASE, request);
            break;

        case S2_ADDMULTICASTADDRESS:
        case S2_ADDMULTICASTADDRESSES:
            complete = CmdAddMulticastAddresses(LIBBASE, request);
            break;

        case S2_DELMULTICASTADDRESS:
        case S2_DELMULTICASTADDRESSES:
            complete = CmdDelMulticastAddresses(LIBBASE, request);
            break;

        case NSCMD_DEVICEQUERY:
            complete = CmdDeviceQuery(LIBBASE, (struct IOStdReq *)request);
            break;

        default:
            complete = CmdInvalid(LIBBASE, request);
    }

    if(complete && (request->ios2_Req.io_Flags & IOF_QUICK) == 0)
        ReplyMsg((APTR)request);

    ReleaseSemaphore(&unit->e1ku_unit_lock);
}

static BOOL CmdInvalid(LIBBASETYPEPTR LIBBASE, struct IOSana2Req *request)
{
    request->ios2_Req.io_Error = IOERR_NOCMD;
    request->ios2_WireError = S2WERR_GENERIC_ERROR;

    return TRUE;
}

static BOOL CmdRead(LIBBASETYPEPTR LIBBASE, struct IOSana2Req *request)
{
    struct e1000Unit *unit;
    struct Opener *opener;
    BOOL complete = FALSE;

    unit = (APTR)request->ios2_Req.io_Unit;

    D(bug("[%s]: %s()\n", unit->e1ku_name, __func__));

    if((unit->e1ku_ifflags & IFF_UP) != 0)
    {
        opener = request->ios2_BufferManagement;
        request->ios2_Req.io_Flags &= ~IOF_QUICK;
        PutMsg(&opener->read_port, (struct Message *)request);
    }
    else
    {
        request->ios2_Req.io_Error = S2ERR_OUTOFSERVICE;
        request->ios2_WireError = S2WERR_UNIT_OFFLINE;
        complete = TRUE;
    }

    /* Return */

    return complete;
}

static BOOL CmdWrite(LIBBASETYPEPTR LIBBASE, struct IOSana2Req *request)
{
    struct e1000Unit *unit;
    BYTE error = 0;
    ULONG wire_error = S2WERR_GENERIC_ERROR;
    BOOL complete = FALSE;

    /* Check request is valid */

    unit = (APTR)request->ios2_Req.io_Unit;
    
    D(bug("[%s]: %s()\n", unit->e1ku_name, __func__));
    
    if((unit->e1ku_ifflags & IFF_UP) == 0)
    {
        error = S2ERR_OUTOFSERVICE;
        wire_error = S2WERR_UNIT_OFFLINE;
    }
    else if((request->ios2_Req.io_Command == S2_MULTICAST) &&
            ((request->ios2_DstAddr[0] & 0x1) == 0))
    {
        error = S2ERR_BAD_ADDRESS;
        wire_error = S2WERR_BAD_MULTICAST;
    }
    else
    {
        /* Reject oversized frames rather than overrun the TX buffer.  For a
         * cooked write the payload must fit the MTU; a raw write already
         * carries the Ethernet header (but not the FCS). */
        ULONG maxlen = (request->ios2_Req.io_Flags & SANA2IOF_RAW)
                     ? (unit->e1ku_mtu + ETH_HEADERSIZE)
                     : unit->e1ku_mtu;
        if(request->ios2_DataLength > maxlen)
        {
            error = S2ERR_MTU_EXCEEDED;
            wire_error = S2WERR_GENERIC_ERROR;
        }
    }

    /* Queue request for sending */

    if(error == 0) {
        request->ios2_Req.io_Flags &= ~IOF_QUICK;
        PutMsg(unit->e1ku_request_ports[WRITE_QUEUE], (APTR)request);
    }
    else
    {
        request->ios2_Req.io_Error = error;
        request->ios2_WireError = wire_error;
        complete = TRUE;
    }

    /* Return */

    return complete;
}

static BOOL CmdFlush(LIBBASETYPEPTR LIBBASE, struct IORequest *request)
{
    FlushUnit(LIBBASE, (APTR)request->io_Unit, EVENT_QUEUE, IOERR_ABORTED);
    return TRUE;
}

static BOOL CmdS2DeviceQuery(LIBBASETYPEPTR LIBBASE, struct IOSana2Req *request)
{
    struct e1000Unit *unit = (APTR)request->ios2_Req.io_Unit;
    struct Sana2DeviceQuery *info;
    ULONG size_available, size;
    UWORD lnk_speed = 0, lnk_duplex = 0;

    D(bug("[%s]: %s()\n", unit->e1ku_name, __func__));

    /* Copy device info */
    info = request->ios2_StatData;
    size = size_available = info->SizeAvailable;
    if(size > sizeof(struct Sana2DeviceQuery))
        size = sizeof(struct Sana2DeviceQuery);

    CopyMem(&unit->e1ku_Sana2Info, info, size);

    e1000_get_speed_and_duplex((struct e1000_hw *)unit->e1ku_Private00, &lnk_speed, &lnk_duplex);

    info->BPS = (1000000 * lnk_speed);
    info->MTU = unit->e1ku_mtu;
    info->HardwareType = S2WireType_Ethernet;
    info->SizeAvailable = size_available;
    info->SizeSupplied = size;

    /* Return */

    return TRUE;
}

static BOOL CmdGetStationAddress(LIBBASETYPEPTR LIBBASE, struct IOSana2Req *request)
{
    struct e1000Unit *unit;

    /* Copy addresses */

    unit = (APTR)request->ios2_Req.io_Unit;
    
    D(bug("[%s]: %s()\n", unit->e1ku_name, __func__));

    CopyMem(unit->e1ku_dev_addr, request->ios2_SrcAddr, ETH_ADDRESSSIZE);
    CopyMem(unit->e1ku_org_addr, request->ios2_DstAddr, ETH_ADDRESSSIZE);

    /* Return */

    return TRUE;
}

static BOOL CmdConfigInterface(LIBBASETYPEPTR LIBBASE, struct IOSana2Req *request)
{
    struct e1000Unit *unit;

    /* Configure adapter */

    unit = (APTR)request->ios2_Req.io_Unit;

    D(bug("[%s]: %s()\n", unit->e1ku_name, __func__));

    if((unit->e1ku_ifflags & IFF_CONFIGURED) == 0)
    {
        CopyMem(request->ios2_SrcAddr, unit->e1ku_dev_addr, ETH_ADDRESSSIZE);
        e1000func_set_mac(unit);
        unit->e1ku_ifflags |= IFF_CONFIGURED;
    }
    else
    {
        request->ios2_Req.io_Error = S2ERR_BAD_STATE;
        request->ios2_WireError = S2WERR_IS_CONFIGURED;
    }

    /* Return */

    return TRUE;
}

static BOOL CmdBroadcast(LIBBASETYPEPTR LIBBASE, struct IOSana2Req *request)
{
    /* Fill in the broadcast address as destination */
    memset(request->ios2_DstAddr, 0xff, SANA2_MAX_ADDR_BYTES);

    /* Queue the write as normal */

    return CmdWrite(LIBBASE, request);
}

static BOOL CmdTrackType(LIBBASETYPEPTR LIBBASE, struct IOSana2Req *request)
{
    struct e1000Unit *unit;
    struct Opener *opener;
    ULONG packet_type, wire_error=0;
    struct TypeTracker *tracker;
    struct TypeStats *initial_stats;
    BYTE error = 0;

    unit = (APTR)request->ios2_Req.io_Unit;
    
    D(bug("[%s]: %s()\n", unit->e1ku_name, __func__));
    
    packet_type = request->ios2_PacketType;

    /* Get global tracker */

    tracker = (struct TypeTracker *)
        FindTypeStats(LIBBASE, unit, &unit->e1ku_type_trackers, packet_type);

    if(tracker != NULL)
        tracker->user_count++;
    else
    {
        tracker =
            AllocMem(sizeof(struct TypeTracker), MEMF_PUBLIC|MEMF_CLEAR);
        if(tracker != NULL)
        {
            tracker->packet_type = packet_type;
            tracker->user_count = 1;

            Disable();
            AddTail((APTR)&unit->e1ku_type_trackers, (APTR)tracker);
            Enable();
        }
   }

    /* Store initial figures for this opener */

    opener = request->ios2_BufferManagement;
    initial_stats = FindTypeStats(LIBBASE, unit, &opener->initial_stats, packet_type);

    if(initial_stats != NULL)
    {
        error = S2ERR_BAD_STATE;
        wire_error = S2WERR_ALREADY_TRACKED;
    }

    if(error == 0)
    {
        initial_stats = AllocMem(sizeof(struct TypeStats), MEMF_PUBLIC);
        if(initial_stats == NULL)
        {
            error = S2ERR_NO_RESOURCES;
            wire_error = S2WERR_GENERIC_ERROR;
        }
    }

    if(error == 0)
    {
        CopyMem(tracker, initial_stats, sizeof(struct TypeStats));
        AddTail((APTR)&opener->initial_stats, (APTR)initial_stats);
    }

    /* Return */

    request->ios2_Req.io_Error = error;
    request->ios2_WireError = wire_error;
    return TRUE;
}

static BOOL CmdUntrackType(LIBBASETYPEPTR LIBBASE, struct IOSana2Req *request)
{
    struct e1000Unit *unit;
    struct Opener *opener;
    ULONG packet_type;
    struct TypeTracker *tracker;
    struct TypeStats *initial_stats;

    unit = (APTR)request->ios2_Req.io_Unit;
    
    D(bug("[%s]: %s()\n", unit->e1ku_name, __func__));
    
    packet_type = request->ios2_PacketType;

    /* Get global tracker and initial figures */

    tracker = (struct TypeTracker *)
        FindTypeStats(LIBBASE, unit, &unit->e1ku_type_trackers, packet_type);
    opener = request->ios2_BufferManagement;
    initial_stats = FindTypeStats(LIBBASE, unit, &opener->initial_stats, packet_type);

    /* Decrement tracker usage and free unused structures */

    if(initial_stats != NULL)
    {
        if((--tracker->user_count) == 0)
        {
            Disable();
            Remove((APTR)tracker);
            Enable();
            FreeMem(tracker, sizeof(struct TypeTracker));
        }

        Remove((APTR)initial_stats);
        FreeMem(initial_stats, sizeof(struct TypeStats));
    }
    else
    {
        request->ios2_Req.io_Error = S2ERR_BAD_STATE;
        request->ios2_WireError = S2WERR_NOT_TRACKED;
    }

    /* Return */

    return TRUE;
}

static BOOL CmdGetTypeStats(LIBBASETYPEPTR LIBBASE, struct IOSana2Req *request)
{
    struct e1000Unit *unit;
    struct Opener *opener;
    ULONG packet_type;
    struct TypeStats *initial_stats, *tracker;
    struct Sana2PacketTypeStats *stats;

    unit = (APTR)request->ios2_Req.io_Unit;

    D(bug("[%s]: %s()\n", unit->e1ku_name, __func__));

    packet_type = request->ios2_PacketType;

    /* Get global tracker and initial figures */

    tracker = FindTypeStats(LIBBASE, unit, &unit->e1ku_type_trackers, packet_type);
    opener = request->ios2_BufferManagement;
    initial_stats = FindTypeStats(LIBBASE, unit, &opener->initial_stats, packet_type);

    /* Copy and adjust figures */
    if(initial_stats != NULL)
    {
        stats = request->ios2_StatData;
        CopyMem(&tracker->stats, stats, sizeof(struct Sana2PacketTypeStats));
        stats->PacketsSent -= initial_stats->stats.PacketsSent;
        stats->PacketsReceived -= initial_stats->stats.PacketsReceived;
        stats->BytesSent -= initial_stats->stats.BytesSent;
        stats->BytesReceived -= initial_stats->stats.BytesReceived;
        stats->PacketsDropped -= initial_stats->stats.PacketsDropped;
    }
    else
    {
        request->ios2_Req.io_Error = S2ERR_BAD_STATE;
        request->ios2_WireError = S2WERR_NOT_TRACKED;
    }

    /* Return */

    return TRUE;
}

static BOOL CmdGetGlobalStats(LIBBASETYPEPTR LIBBASE, struct IOSana2Req *request)
{
    struct e1000Unit *unit;

    /* Update and copy stats */

    unit = (APTR)request->ios2_Req.io_Unit;

    D(bug("[%s]: %s()\n", unit->e1ku_name, __func__));

    CopyMem(&unit->e1ku_stats, request->ios2_StatData,
        sizeof(struct Sana2DeviceStats));

    /* Return */

    return TRUE;
}

static BOOL CmdDeviceQuery(LIBBASETYPEPTR LIBBASE, struct IOStdReq *request)
{
    struct NSDeviceQueryResult *info;

    /* Set structure size twice */

    info = request->io_Data;
    request->io_Actual = info->SizeAvailable =
        offsetof(struct NSDeviceQueryResult, SupportedCommands) + sizeof(APTR);

    /* Report device details */

    info->DeviceType = NSDEVTYPE_SANA2;
    info->DeviceSubType = 0;

    info->SupportedCommands = (APTR)supported_commands;

    /* Return */

    return TRUE;
}

/* ONLINE and OFFLINE are levels: a request for the state the unit is in
 * is answered at once (SANA-II S2_ONEVENT). CONNECT and DISCONNECT are
 * changes of the carrier while online; an opener that received one in this
 * online session and missed a change while it handled the reply is given
 * the current state. */
static ULONG PendingEvent(const struct e1000Unit *unit, const struct Opener *opener, ULONG wanted)
{
    ULONG carrier = wanted & (S2EVENT_CONNECT | S2EVENT_DISCONNECT);
    ULONG last = 0;

    if (!(unit->e1ku_ifflags & IFF_UP))
        return wanted & S2EVENT_OFFLINE;
    if (wanted & S2EVENT_ONLINE)
        return S2EVENT_ONLINE;
    if (opener && opener->carrier_session == unit->e1ku_carrier_session)
        last = opener->last_carrier;
    if (last && last != unit->e1ku_carrier)
        return carrier & unit->e1ku_carrier;
    return 0;
}

static BOOL CmdOnEvent(LIBBASETYPEPTR LIBBASE, struct IOSana2Req *request)
{
    struct e1000Unit *unit = (APTR)request->ios2_Req.io_Unit;
    struct MsgPort *port = unit->e1ku_request_ports[EVENT_QUEUE];
    const struct Opener *opener = request->ios2_BufferManagement;
    ULONG wanted = request->ios2_WireError;
    ULONG events;

    if (wanted & ~KNOWN_EVENTS)
    {
        request->ios2_Req.io_Error = S2ERR_NOT_SUPPORTED;
        request->ios2_WireError = S2WERR_BAD_EVENT;
        return TRUE;
    }

    /* Test and enqueue under the same lock as the link interrupt.
     * This PA_IGNORE port needs no signal. PutMsg would lock it twice. */
    e1000func_lock_port(LIBBASE, port);
    events = PendingEvent(unit, opener, wanted);
    if (events)
    {
        RecordEvent(unit, request, events);
    }
    else
    {
        struct Node *node = &request->ios2_Req.io_Message.mn_Node;

        request->ios2_Req.io_Flags &= ~IOF_QUICK;
        node->ln_Type = NT_MESSAGE;
        AddTail(&port->mp_MsgList, node);
    }
    e1000func_unlock_port(LIBBASE, port);
    return events != 0;
}

static BOOL CmdReadOrphan(LIBBASETYPEPTR LIBBASE, struct IOSana2Req *request)
{
    struct e1000Unit *unit;
    BYTE error = 0;
    ULONG wire_error;
    BOOL complete = FALSE;

    /* Check request is valid */

    unit = (APTR)request->ios2_Req.io_Unit;
    D(bug("[%s]: %s()\n", unit->e1ku_name, __func__));

    if((unit->e1ku_ifflags & IFF_UP) == 0)
    {
        error = S2ERR_OUTOFSERVICE;
        wire_error = S2WERR_UNIT_OFFLINE;
    }

    /* Queue request */

    if(error == 0)
    {
        request->ios2_Req.io_Flags &= ~IOF_QUICK;
        PutMsg(unit->e1ku_request_ports[ADOPT_QUEUE], (struct Message *)request);
    }
    else
    {
        request->ios2_Req.io_Error = error;
        request->ios2_WireError = wire_error;
        complete = TRUE;
    }

    /* Return */

    return complete;
}

static BOOL CmdOnline(LIBBASETYPEPTR LIBBASE, struct IOSana2Req *request)
{
    struct e1000Unit *unit = (struct e1000Unit *)request->ios2_Req.io_Unit;
    ULONG wire_error = 0, rctl, tctl;
    int i;
    BYTE error = 0;

    D(bug("[%s]: %s()\n", unit->e1ku_name, __func__));

    /* Check request is valid */
    if((unit->e1ku_ifflags & IFF_CONFIGURED) == 0)
    {
        error = S2ERR_BAD_STATE;
        wire_error = S2WERR_NOT_CONFIGURED;
    }

    /* Clear global and special stats and put adapter back online */

    if((error == 0) && ((unit->e1ku_ifflags & IFF_UP) == 0))
    {
        unit->e1ku_stats.PacketsReceived = 0;
        unit->e1ku_stats.PacketsSent = 0;
        unit->e1ku_stats.BadData = 0;
        unit->e1ku_stats.Overruns = 0;
        unit->e1ku_stats.UnknownTypesReceived = 0;
        unit->e1ku_stats.Reconfigurations = 0;

        for(i = 0; i < SANA2_SPECIAL_STAT_COUNT; i++)
            unit->e1ku_special_stats[i] = 0;

        tctl = E1000_READ_REG((struct e1000_hw *)unit->e1ku_Private00, E1000_TCTL);
        tctl |= E1000_TCTL_EN;
        E1000_WRITE_REG((struct e1000_hw *)unit->e1ku_Private00, E1000_TCTL, tctl);

        rctl = E1000_READ_REG((struct e1000_hw *)unit->e1ku_Private00, E1000_RCTL);
        rctl |= E1000_RCTL_EN;
        E1000_WRITE_REG((struct e1000_hw *)unit->e1ku_Private00, E1000_RCTL, rctl);

        /* The initial link status interrupt is generated by the driver.
         * Only a change from the sampled carrier state is an event. */
        e1000func_lock_port(LIBBASE, unit->e1ku_request_ports[EVENT_QUEUE]);
        unit->e1ku_carrier_session++;
        unit->e1ku_carrier = ReadCarrier(unit);
        unit->e1ku_ifflags |= IFF_UP;
        e1000func_unlock_port(LIBBASE, unit->e1ku_request_ports[EVENT_QUEUE]);
        e1000func_irq_enable(unit);

        D(bug("[%s] %s: Causing Link Status Change..\n", unit->e1ku_name, __func__));
        /* fire a link status change interrupt to start the watchdog */
        E1000_WRITE_REG((struct e1000_hw *)unit->e1ku_Private00, E1000_ICS, E1000_ICS_LSC);

        D(bug("[%s] %s: Reporting Interface is ONLINE..\n", unit->e1ku_name, __func__));
        ReportEvents(LIBBASE, unit, S2EVENT_ONLINE);
    }

    /* Return */

    request->ios2_Req.io_Error = error;
    request->ios2_WireError = wire_error;
    return TRUE;
}

static BOOL CmdOffline(LIBBASETYPEPTR LIBBASE, struct IOSana2Req *request)
{
    struct e1000Unit *unit;
	ULONG rctl, tctl;
    /* Put adapter offline */

    unit = (APTR)request->ios2_Req.io_Unit;

    D(bug("[%s]: %s()\n", unit->e1ku_name, __func__));

    if((unit->e1ku_ifflags & IFF_UP) != 0)
    {
        e1000func_lock_port(LIBBASE, unit->e1ku_request_ports[EVENT_QUEUE]);
        unit->e1ku_ifflags &= ~IFF_UP;
        e1000func_unlock_port(LIBBASE, unit->e1ku_request_ports[EVENT_QUEUE]);

        tctl = E1000_READ_REG((struct e1000_hw *)unit->e1ku_Private00, E1000_TCTL);
        tctl &= ~E1000_TCTL_EN;
        E1000_WRITE_REG((struct e1000_hw *)unit->e1ku_Private00, E1000_TCTL, tctl);

        rctl = E1000_READ_REG((struct e1000_hw *)unit->e1ku_Private00, E1000_RCTL);
        rctl &= ~E1000_RCTL_EN;
        E1000_WRITE_REG((struct e1000_hw *)unit->e1ku_Private00, E1000_RCTL, rctl);

        e1000func_irq_disable(unit);

        D(bug("[%s] %s: Reporting Interface is OFFLINE..\n", unit->e1ku_name, __func__));

        ReportEvents(LIBBASE, unit, S2EVENT_OFFLINE);
    }

    /* Return */
    return TRUE;
}

static BOOL CmdAddMulticastAddresses(LIBBASETYPEPTR LIBBASE, struct IOSana2Req *request)
{
    struct e1000Unit *unit;
    UBYTE *lower_bound, *upper_bound;

    unit = (APTR)request->ios2_Req.io_Unit;

    D(bug("[%s]: %s()\n", unit->e1ku_name, __func__));

    lower_bound = request->ios2_SrcAddr;
    if(request->ios2_Req.io_Command == S2_ADDMULTICASTADDRESS)
        upper_bound = lower_bound;
    else
        upper_bound = request->ios2_DstAddr;

    if(!AddMulticastRange(LIBBASE, unit, lower_bound, upper_bound))
    {
        request->ios2_Req.io_Error = S2ERR_NO_RESOURCES;
        request->ios2_WireError = S2WERR_GENERIC_ERROR;
    }

    /* Return */

    return TRUE;
}

static BOOL CmdDelMulticastAddresses(LIBBASETYPEPTR LIBBASE, struct IOSana2Req *request)
{
    struct e1000Unit *unit;
    UBYTE *lower_bound, *upper_bound;

    unit = (APTR)request->ios2_Req.io_Unit;

    D(bug("[%s]: %s()\n", unit->e1ku_name, __func__));

    lower_bound = request->ios2_SrcAddr;
    if(request->ios2_Req.io_Command == S2_DELMULTICASTADDRESS)
        upper_bound = lower_bound;
    else
        upper_bound = request->ios2_DstAddr;

    if(!RemMulticastRange(LIBBASE, unit, lower_bound, upper_bound))
    {
        request->ios2_Req.io_Error = S2ERR_BAD_STATE;
        request->ios2_WireError = S2WERR_BAD_MULTICAST;
    }

    /* Return */

    return TRUE;
}
