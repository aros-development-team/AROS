#ifndef _E1000_H_
#define _E1000_H_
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

#include <aros/debug.h>

#include <aros/io.h>

#include <exec/types.h>
#include <exec/libraries.h>
#include <exec/semaphores.h>
#include <exec/devices.h>
#include <exec/interrupts.h>
#include <dos/bptr.h>

#include <devices/timer.h>
#include <devices/sana2.h>
#include <devices/sana2specialstats.h>

#include <proto/exec.h>
#include <proto/oop.h>
#if defined(__AROSEXEC_SMP__)
#include <proto/execlock.h>
#include <resources/execlock.h>
#endif

#include <oop/oop.h>

#include <hidd/pci.h>

#include LC_LIBDEFS_FILE

#define USE_FAST_PCICFG

typedef BOOL bool;
typedef UBYTE u8;
typedef UWORD u16;
typedef ULONG u32;
typedef LONG s32;
typedef UQUAD u64;
typedef QUAD s64;

typedef UQUAD __le64;
typedef ULONG __le32;
typedef UWORD __le16;

#define false FALSE
#define true TRUE

#define __iomem volatile

#define e1000_TASK_NAME	"%s.task"
#define e1000_PORT_NAME	"%s.port"

struct e1000Base
{
    struct Device           e1kb_Device;

#if defined(__OOP_NOLIBBASE__)
    struct Library          *e1kb_OOPBase;
#endif
    OOP_Object              *e1kb_PCI;
#if defined(__OOP_NOATTRBASES__)
    OOP_AttrBase            e1kb_PCIDeviceAttrBase;
#endif
#if defined(__OOP_NOMETHODBASES__)
    OOP_MethodID            e1kb_HiddPCIBase;
    OOP_MethodID            e1kb_HiddPCIDeviceBase;
    OOP_MethodID            e1kb_HiddPCIDriverBase;
#endif
    ULONG                   e1kb_UnitCount;
    struct List             e1kb_Units;
    APTR                    e1kb_ExecLockBase;  /* execlock.resource, for the port locks */
};

/*
 * The request ports are filled by PutMsg() in the caller's context and
 * emptied by the interrupt handler and the Tx soft interrupt. On SMP builds
 * Disable() only stops interrupts on the calling CPU, so a Remove() under
 * Disable() alone races a PutMsg() on another CPU and corrupts the list.
 * Take the port's own spinlock as well, the one PutMsg()/GetMsg() use.
 */
static inline void e1000func_lock_port(struct e1000Base *base, struct MsgPort *port)
{
    Disable();
#if defined(__AROSEXEC_SMP__)
    if (base->e1kb_ExecLockBase)
    {
        APTR ExecLockBase = base->e1kb_ExecLockBase;
        ObtainLock(&port->mp_SpinLock, SPINLOCK_MODE_WRITE, 0);
    }
#else
    (void)base; (void)port;
#endif
}

static inline void e1000func_unlock_port(struct e1000Base *base, struct MsgPort *port)
{
#if defined(__AROSEXEC_SMP__)
    if (base->e1kb_ExecLockBase)
    {
        APTR ExecLockBase = base->e1kb_ExecLockBase;
        ReleaseLock(&port->mp_SpinLock, 0);
    }
#else
    (void)base; (void)port;
#endif
    Enable();
}

struct e1000Startup
{
    struct MsgPort          *e1ksm_SyncPort;
    struct e1000Unit        *e1ksm_Unit;
};

#if defined(__OOP_NOLIBBASE__)
#undef OOPBase
#define OOPBase   (LIBBASE->e1kb_OOPBase)
#endif

#if defined(__OOP_NOMETHODBASES__)
#undef HiddPCIBase
#define HiddPCIBase   (LIBBASE->e1kb_HiddPCIBase)
#undef HiddPCIDeviceBase
#define HiddPCIDeviceBase       (LIBBASE->e1kb_HiddPCIDeviceBase)
#undef HiddPCIDriverBase
#define HiddPCIDriverBase       (LIBBASE->e1kb_HiddPCIDriverBase)
#endif

#if defined(__OOP_NOATTRBASES__)
#undef HiddPCIDeviceAttrBase
#define HiddPCIDeviceAttrBase   (LIBBASE->e1kb_PCIDeviceAttrBase)
#endif

enum {
    WRITE_QUEUE,
    ADOPT_QUEUE,
    EVENT_QUEUE,
    GENERAL_QUEUE,
    REQUEST_QUEUE_COUNT
};

struct Opener
{
    struct MinNode  node;
    struct MsgPort  read_port;
    BOOL            (*rx_function)(APTR, APTR, ULONG);
    BOOL            (*tx_function)(APTR, APTR, ULONG);
    struct Hook     *filter_hook;
    struct MinList  initial_stats;
    ULONG           last_carrier;
    ULONG           carrier_session;
};

struct TypeStats
{
    struct MinNode node;
    ULONG packet_type;
    struct Sana2PacketTypeStats stats;
};


struct TypeTracker
{
    struct MinNode node;
    ULONG packet_type;
    struct Sana2PacketTypeStats stats;
    ULONG user_count;
};


struct AddressRange
{
    struct MinNode node;
    ULONG add_count;
    UBYTE lower_bound[6];
    UBYTE upper_bound[6];
};

/* Standard interface flags (netdevice->flags). */
#define IFF_UP          0x1             /* interface is up              */
#define IFF_BROADCAST   0x2             /* broadcast address valid      */
#define IFF_DEBUG       0x4             /* turn on debugging            */
#define IFF_LOOPBACK    0x8             /* is a loopback net            */
#define IFF_POINTOPOINT 0x10            /* interface is has p-p link    */
#define IFF_NOTRAILERS  0x20            /* avoid use of trailers        */
#define IFF_RUNNING     0x40            /* resources allocated          */
#define IFF_NOARP       0x80            /* no ARP protocol              */
#define IFF_PROMISC     0x100           /* receive all packets          */
#define IFF_ALLMULTI    0x200           /* receive all multicast packets*/

#define IFF_MASTER      0x400           /* master of a load balancer    */
#define IFF_SLAVE       0x800           /* slave of a load balancer     */

#define IFF_MULTICAST   0x1000          /* Supports multicast           */

#define IFF_VOLATILE    (IFF_LOOPBACK|IFF_POINTOPOINT|IFF_BROADCAST|IFF_MASTER|IFF_SLAVE|IFF_RUNNING)

#define IFF_PORTSEL     0x2000          /* can set media type           */
#define IFF_AUTOMEDIA   0x4000          /* auto media select active     */
#define IFF_DYNAMIC     0x8000          /* dialup device with changing addresses*/
#define IFF_SHARED      0x10000         /* interface may be shared */
#define IFF_CONFIGURED  0x20000         /* interface already configured */

/*
 *      We tag multicasts with these structures.
 */

#define MAX_ADDR_LEN    32

struct dev_mc_list
{
    struct dev_mc_list      *next;
    UBYTE                   dmi_addr[MAX_ADDR_LEN];
    unsigned char           dmi_addrlen;
    int                     dmi_users;
    int                     dmi_gusers;
};

#define pci_name(unit)  (unit->e1ku_name)

/* ENET defines */

#define HZ                  1000000
#define ETH_DATA_LEN        1500

#define ETH_ADDRESSSIZE     6
#define ETH_HEADERSIZE      14
#define ETH_CRCSIZE         4
#define ETH_MTU             (ETH_DATA_LEN)
#define ETH_MAXPACKETSIZE   ((ETH_HEADERSIZE) + (ETH_MTU) + (ETH_CRCSIZE))

#define ETH_PACKET_DEST     0
#define ETH_PACKET_SOURCE   6
#define ETH_PACKET_TYPE     12
#define ETH_PACKET_IEEELEN  12
#define ETH_PACKET_SNAPTYPE 20
#define ETH_PACKET_DATA     14
#define ETH_PACKET_CRC      (ETH_PACKET_DATA + ETH_MTU)

#define RXTX_ALLOC_BUFSIZE  (ETH_MAXPACKETSIZE + 26)
 
#define TX_LIMIT_STOP   63
#define TX_LIMIT_START  62

struct eth_frame {
    UBYTE eth_packet_dest[6];
    UBYTE eth_packet_source[6];
    UWORD eth_packet_type;
    UBYTE eth_packet_data[ETH_MTU];
    UBYTE eth_packet_crc[4];
    UBYTE eth_pad[RXTX_ALLOC_BUFSIZE - ETH_MAXPACKETSIZE];
} __attribute__((packed));
#define eth_packet_ieeelen eth_packet_type

/* Media selection options. */
enum {
        IF_PORT_UNKNOWN = 0,
        IF_PORT_10BASE2,
        IF_PORT_10BASET,
        IF_PORT_AUI,
        IF_PORT_100BASET,
        IF_PORT_100BASETX,
        IF_PORT_100BASEFX
};

/* These flag bits are private to the generic network queueing
 * layer, they may not be explicitly referenced by any other
 * code.
 */

enum netdev_state_t
{
        __LINK_STATE_XOFF=0,
        __LINK_STATE_START,
        __LINK_STATE_PRESENT,
        __LINK_STATE_SCHED,
        __LINK_STATE_NOCARRIER,
        __LINK_STATE_RX_SCHED,
        __LINK_STATE_LINKWATCH_PENDING
};

#include "e1000_hw.h"

struct e1000_buffer {
    APTR buffer;
	APTR dma;
	UWORD length;
	UWORD next_to_watch;
};

struct e1000_rx_buffer {
    APTR buffer;
	APTR dma;
};

struct e1000_tx_ring {
	/* pointer to the descriptor ring memory */
	struct e1000_tx_desc *desc;
	/* physical address of the descriptor ring */
	APTR dma;
	/* length of descriptor ring in bytes */
	ULONG size;
	/* number of descriptors in the ring */
	ULONG count;
	/* next descriptor to associate a buffer with */
	unsigned int next_to_use;
	/* next descriptor to check for DD status bit */
	unsigned int next_to_clean;
	struct e1000_buffer *buffer_info;

	UWORD tdh;
	UWORD tdt;
	/* Size of each preallocated per-descriptor Tx buffer. The buffers are
	 * allocated once in e1000func_setup_tx_resources (task context) and
	 * reused for the ring's lifetime: exec AllocMem()/FreeMem() must never
	 * run in the Tx soft interrupt or the hardware interrupt handler. */
	ULONG buf_size;
};

struct e1000_rx_ring {
	/* pointer to the descriptor ring memory */
	struct e1000_rx_desc *desc;
	/* physical address of the descriptor ring */
	APTR dma;
	/* length of descriptor ring in bytes */
	ULONG size;
	/* number of descriptors in the ring */
	ULONG count;
	/* next descriptor to associate a buffer with */
	unsigned int next_to_use;
	/* next descriptor to check for DD status bit */
	unsigned int next_to_clean;
	struct e1000_rx_buffer *buffer_info;

	UWORD rdh;
	UWORD rdt;
};

void handle_request(LIBBASETYPEPTR, struct IOSana2Req *);

#endif /* _E1000_H_ */
