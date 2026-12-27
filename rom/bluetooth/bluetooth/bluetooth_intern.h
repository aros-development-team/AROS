/*
 *----------------------------------------------------------------------------
 *                Internal includes for bluetooth.library
 *----------------------------------------------------------------------------
 *
 * Structure and naming follow rom/usb/poseidon/poseidon_intern.h so that the
 * two stacks can be read side by side.
 */

#ifndef _LIBRARIES_BLUETOOTH_H
#define _LIBRARIES_BLUETOOTH_H

#include <libraries/bluetooth.h>
#include <exec/ports.h>
#include <exec/tasks.h>
#include <exec/lists.h>
#include <exec/semaphores.h>
#include <exec/devices.h>
#include <exec/io.h>
#include <dos/dos.h>
#include <utility/hooks.h>

/* Configuration stuff

   Configurations are stored in an IFF structure managed by the prefs program
   and the stack itself; class drivers only inject, delete or read out their
   own sections. The layout mirrors poseidon.prefs:

   FORM BTLC/BTBC (Bluetooth config file)

[1*] FORM STKC (Stack config)
[n*]   FORM BHWD (Bluetooth hardware device)
         CHNK NAME [varlen] (exec device name)
         CHNK UNIT [4 bytes]
         CHNK OFFL (present if the hardware is not to be started)
[n*]   FORM BCLS (Bluetooth class driver)
         CHNK NAME [varlen] (library name)
       CHNK GCFG (struct BtGlobalCfg)

[n*] FORM CLSC (Class config)
       CHNK OWNR [varlen] name of class which stores this data
       FORM GCPD (global class private data) <- the form the class can modify

[n*] FORM DEVC (Device configurations, one per known remote device)
       CHNK DVID [varlen] DeviceID-String ("BT:xx:xx:xx:xx:xx:xx")
       CHNK NAME [varlen] Custom name
       CHNK FBND [varlen] <classname> (forced device binding)
       CHNK POPO (struct BtPoPoCfg)
       CHNK DREG (struct BtRegDevCfg, present iff the device is registered)
       CHNK KEYS (opaque bond key blob, present iff bonded)
[n*]   FORM DCFG (Device configuration data)
         CHNK OWNR [varlen] name of class for binding
         FORM DCPD (device config private data) <- the form the class can modify
[n*]   FORM SCFG (Service configuration data)
         CHNK OWNR [varlen] name of class for binding
         CHNK SVID [varlen] ServiceID-String
         CHNK FBND [varlen] <classname> (forced binding)
         FORM SCPD (service config private data) <- the form the class can modify

   The bt*Cfg*() calls behave exactly like their psd*Cfg*() counterparts.
*/

/* Private stuff starts here */

struct BtLockSem
{
    struct Node         bls_Node;         /* Linkage */
    BOOL                bls_Dead;         /* Has Semaphore been deactivated? */
    struct List         bls_WaitQueue;    /* List of waiting tasks (ReadLock structs) */
    struct List         bls_ReadLocks;    /* List of obtained shared locks */
    struct Task        *bls_Owner;        /* Current owner of exclusive lock */
    UWORD               bls_ExclLockCount; /* Exclusive lock count */
    UWORD               bls_SharedLockCount; /* Count of *different* shared lock owners */
};

struct BtReadLock
{
    struct Node         brl_Node;         /* Linkage */
    BOOL                brl_IsExcl;       /* Is this lock exclusive? */
    struct Task        *brl_Task;         /* Task waiting for or obtaining this lock */
    UWORD               brl_Count;        /* Shared lock count */
};

struct BtSemaInfo
{
    struct Node         bsi_Node;         /* Linkage */
    struct BtLockSem   *bsi_LockSem;      /* Pointer to semaphore */
};

struct BtBorrowLock
{
    struct Node         bbl_Node;         /* Linkage */
    UWORD               bbl_ExclLockCount; /* Was exclusive before */
    UWORD               bbl_Count;        /* Shared lock count */
    struct BtLockSem   *bbl_LockSem;      /* Pointer to semaphore */
    struct BtReadLock  *bbl_ReadLock;     /* Readlock that was changed */
};

struct BtHandlerTask
{
    struct Task        *bh_Task;          /* Event Handler Task */
    struct MsgPort     *bh_MsgPort;       /* Port for EventNote messages */
    LONG                bh_ReadySignal;   /* Signal to respond to task changes */
    struct Task        *bh_ReadySigTask;  /* task to signal */
    struct BtEventHook *bh_EventHandler;  /* Event handler */
    struct MsgPort     *bh_TimerMsgPort;  /* Port for timer requests */
    struct timerequest *bh_TimerIOReq;    /* Standard timer request */
};

/* PoPo-style popup GUI task, spawned on demand to show pairing requests
   from inside the library, the way poseidon.library's PoPo does for USB. */
struct BtPopupTask
{
    struct Task        *bp_Task;          /* the popup GUI task */
    struct MsgPort     *bp_Port;          /* port for pairing popup requests */
    LONG                bp_ReadySignal;
    struct Task        *bp_ReadySigTask;
    struct Library     *bp_MUIMasterBase; /* muimaster, opened by the task */
};

/* A pairing request handed to the popup task. */
struct BtPopupMsg
{
    struct Message      bpm_Msg;
    struct BtDevice    *bpm_Device;
    ULONG               bpm_Type;         /* BPRT_xxx */
    ULONG               bpm_Passkey;
};

struct BtWStringMap
{
    WORD   bsm_ID;
    STRPTR bsm_String;
};

struct BtUWStringMap
{
    UWORD  bsm_ID;
    STRPTR bsm_String;
};

struct BtULStringMap
{
    ULONG  bsm_ID;
    STRPTR bsm_String;
};

/* The library node - private
*/
struct BtBase
{
    struct Library      bt_Library;       /* standard */
    UWORD               bt_Flags;         /* various flags */
    struct UtilityBase *bt_UtilityBase;   /* for tags etc */
    struct Library     *bt_DosBase;       /* for dos stuff */
    BOOL                bt_StackInit;     /* Did we initialize the stack yet? */
    APTR                bt_MemPool;       /* Public Memory Pool */
    APTR                bt_SemaMemPool;   /* Memory Pool exclusively for Semaphore ReadLocks */
    struct List         bt_DeadlockDebug; /* linked list of semaphore allocations */
    struct BtLockSem    bt_Lock;          /* Library base lock */
    struct BtLockSem    bt_ConfigLock;    /* Config semaphore */
    struct timerequest  bt_TimerIOReq;    /* Standard timer request */
    struct List         bt_Hardware;      /* List of Hardware Interfaces in use */
    struct List         bt_Classes;       /* List of Classes loaded */
    struct List         bt_FirmwareLoaders; /* List of struct BtFirmwareLoader (plugins) */
    struct List         bt_ServiceRecords; /* List of struct BtServiceRecord (our SDP records) */
    ULONG               bt_NextRecordHandle; /* next SDP record handle to hand out */
    struct SignalSemaphore bt_FirmwareLock; /* Guards bt_FirmwareLoaders */
    struct List         bt_ErrorMsgs;     /* List of Error Msgs */
    struct List         bt_EventHooks;    /* List of EventHandlers */
    struct MsgPort      bt_EventReplyPort; /* Replyport for Events */
    struct List         bt_ConfigRoot;    /* Configuration FORMs */
    struct List         bt_AlienConfigs;  /* Configuration FORM from outer space */
    BOOL                bt_CfgChangeMute; /* Don't generate config changed events */
    struct SignalSemaphore bt_ReentrantLock; /* Lock for non-reentrant stuff */
    ULONG               bt_MemAllocated;  /* Bytes of memory allocated by stack */
    BOOL                bt_ConfigRead;    /* Has a config been loaded? */
    BOOL                bt_CheckConfigReq; /* Set to true, to check if config changed */
    BOOL                bt_SaveConfigReq; /* device registration/bond changed: write the config to disk */
    ULONG               bt_ConfigHash;    /* Last config hash value */
    ULONG               bt_SavedConfigHash; /* Hash sum of last saved config */
    struct BtGlobalCfg *bt_GlobalCfg;     /* Global Config structure */
    ULONG               bt_ReleaseVersion; /* Release Version for update info */
    ULONG               bt_OSVersion;     /* Internal OS Version descriptor */
    BOOL                bt_StartedAsTask; /* Did we start in Task Mode before DOS was available? */
    struct BtHandlerTask bt_EventHandler; /* Event handler */
    struct BtPopupTask   bt_Popup;        /* PoPo-style pairing popup task */
    /* GATT server */
    UWORD               bt_NextGattHandle; /* next free attribute handle */
    BOOL                bt_LEAdvertising; /* advertise on the LE radios */
    ULONG               bt_LEAdvSeq;      /* bumped when what is advertised changed */
    ULONG               bt_GattSeq;       /* bumped with every value set */
    struct SignalSemaphore bt_GattLock;   /* values and notification queue */
    struct List         bt_GattNotifications; /* queued value snapshots for subscribers */
    ULONG               bt_GattNotificationCount;
    /* SDP server */
    BOOL                bt_EIRServices;   /* name and classic services in the extended inquiry response */
    ULONG               bt_EIRSeq;        /* bumped when what it would say changed */
    ULONG               bt_LEConnInterval; /* BSA_LEConnInterval */
    ULONG               bt_LEServiceInterval; /* enabled-service aggregate */
    ULONG               bt_LEConnSeq;     /* bumped when it changed */
};

/* bt_Flags */
#define BTF_KLOG       0x0001
#define BTF_LEHOSTSCAN 0x0002   /* "btlehost" boot argument: never use the controller's lists */
#define BTF_LESC       0x0004   /* "btlesc" boot argument: offer LE Secure Connections when pairing */

/* one of our SDP records (btAddServiceRecord): what the SDP server hands
   out, and the transport endpoint a class serves behind it */
struct BtServiceRecord
{
    struct Node         bsr_Node;
    ULONG               bsr_Handle;       /* SDP record handle */
    UWORD               bsr_UUID16;       /* service class */
    UWORD               bsr_Protocol;     /* BSVP_RFCOMM / BSVP_L2CAP */
    UWORD               bsr_Channel;      /* RFCOMM server channel */
    UWORD               bsr_PSM;
    STRPTR              bsr_Name;
    UBYTE              *bsr_Attrs;        /* encoded attribute list content */
    ULONG               bsr_AttrsLen;
    BOOL                bsr_Enabled;      /* offered to connecting devices */
    STRPTR              bsr_Owner;
    /* BSVP_ATT: a GATT service. Handles: the declaration at bsr_FirstHandle,
       then three per characteristic (declaration, value, client configuration;
       the last only exists with BGDP_NOTIFY/BGDP_INDICATE). */
    UBYTE               bsr_UUID[16];     /* little-endian, as on the wire */
    UBYTE               bsr_UUID128[16];  /* most significant first, for btGetAttrs() */
    UWORD               bsr_UUIDLen;      /* 2 or 16 */
    UWORD               bsr_FirstHandle;
    UWORD               bsr_LastHandle;
    UWORD               bsr_NumChars;
    UWORD               bsr_LEConnInterval; /* preferred interval while enabled */
    struct BtGattChar  *bsr_Chars;
};

struct BtGattChar
{
    UBYTE               bgc_UUID[16];     /* little-endian */
    UWORD               bgc_UUIDLen;      /* 2 or 16 */
    UWORD               bgc_Properties;   /* BGDP_xxx */
    UWORD               bgc_MaxLen;
    UWORD               bgc_Len;
    UBYTE              *bgc_Value;        /* bgc_MaxLen bytes; under bt_GattLock */
    ULONG               bgc_Seq;          /* bt_GattSeq of the last btSetServiceValue() */
    UWORD               bgc_Subscribers;  /* links subscribed to it (bt_GattLock); a value
                                             nobody follows is not queued for sending */
};

struct BtGattNotification
{
    struct Node             bgn_Node;
    struct BtServiceRecord *bgn_Record;
    ULONG                   bgn_Seq;
    UWORD                   bgn_Index;
    UWORD                   bgn_Length;
    UBYTE                   bgn_Data[1];
};

struct BtEventHook
{
    struct Node         beh_Node;         /* Node linkage */
    struct MsgPort     *beh_MsgPort;      /* Target message port */
    ULONG               beh_MsgMask;      /* Mask of messages to send */
};

struct BtEventNote
{
    struct Message      ben_Msg;          /* Intertask communication message */
    UWORD               ben_Event;        /* Event number as specified above */
    APTR                ben_Param1;       /* Parameter 1 for event */
    APTR                ben_Param2;       /* Parameter 2 */
    APTR                ben_Data;         /* Event-owned data, if any */
    ULONG               ben_DataLength;
    APTR                ben_Device;       /* the device behind the event, if any */
};

struct BtEventNoteInternal
{
    struct Node         beni_Node;        /* Node linkage */
    struct BtEventNote  beni_EventNote;   /* Encapsulated BtEventNote */
};

struct BtErrorMsg
{
    struct Node         bem_Node;         /* Node linkage */
    struct BtBase      *bem_Base;         /* Uplinking */
    UWORD               bem_Level;        /* RC: 0=Note, 5=Warn, 10=Error, 20=Fail */
    STRPTR              bem_Origin;       /* From whom? */
    STRPTR              bem_Msg;          /* Actual error message */
    struct DateStamp    bem_DateStamp;    /* Date Stamp (if DOS available) */
};

struct BtIFFContext
{
    struct Node         bic_Node;         /* Node linkage */
    struct List         bic_SubForms;     /* All sub forms */
    ULONG               bic_FormID;       /* 4 bytes FORM ID */
    ULONG               bic_FormLength;   /* Length of form */
    ULONG              *bic_Chunks;       /* Chunks (no forms) */
    ULONG               bic_ChunksLen;    /* Total length of chunks */
    ULONG               bic_BufferLen;    /* size of buffer allocated */
};

struct BtClass
{
    struct Node         bc_Node;          /* Node linkage */
    struct BtBase      *bc_Base;          /* Uplinking */
    struct Library     *bc_ClassBase;     /* Library pointer */
    STRPTR              bc_ClassName;     /* Name of class */
    STRPTR              bc_FullPath;      /* Full path and class name */
    UWORD               bc_UseCnt;        /* Number of bindings in use */
    BOOL                bc_RemoveMe;      /* Class scheduled for removal */
};

struct BtAppBinding
{
    struct Node         bab_Node;         /* Node linkage */
    struct BtDevice    *bab_Device;       /* Uplinking */
    struct Hook        *bab_ReleaseHook;  /* CallBackHook for releasing binding */
    IPTR                bab_UserData;     /* User Data */
    struct Task        *bab_Task;         /* Task bound to */
    BOOL                bab_ForceRelease; /* Force release of other app or class bindings */
};

/* Flags for bth_Flags */
#define BTHF_CLASSIC        0x0001        /* BR/EDR supported */
#define BTHF_LE             0x0002        /* LE supported */
#define BTHF_DISCOVERING    0x0004        /* discovery running */
#define BTHF_DISCOVERABLE   0x0008        /* inquiry scan on */
#define BTHF_CONNECTABLE    0x0010        /* page scan on */
#define BTHF_REMOVEME       0x0100        /* scheduled for removal */
#define BTHF_FWLOADED       0x0200        /* firmware download done (or not needed) */
#define BTHF_FWPENDING      0x0400        /* firmware load requested, awaiting a loader */

/* bth_LECaps (same values as the public BHLC_xxx) */
#define BTLC_ACCEPTLIST     0x01          /* filter accept list (4.0) */
#define BTLC_LLPRIVACY      0x02          /* resolving list + address resolution (4.2) */
#define BTLC_SECURECONN     0x04          /* LE Secure Connections: P-256 + DHKey commands */
#define BTLC_EXTADV         0x08          /* LE extended advertising (5.0) */
/* bth_LEReconnect (same values as the public BHLR_xxx) */
#define BTLR_HOST           0             /* host scans for adverts and initiates */
#define BTLR_ACCEPTLIST     1             /* the controller connects to accept-listed identities */
#define BTLR_RESOLVING      2             /* as above, resolving private addresses itself */

#define BT_ADDRSTR_LEN      18            /* "xx:xx:xx:xx:xx:xx" + NUL */
#define BT_NAME_MAX         248           /* HCI local/remote name */

struct BtHardware
{
    struct Node         bth_Node;               /* Node linkage */
    struct BtBase      *bth_Base;               /* Uplinking */
    struct Task        *bth_ReadySigTask;       /* Task to send ready signal to */
    LONG                bth_ReadySignal;        /* Signal to send when ready */
    struct Task        *bth_Task;               /* Device task */
    STRPTR              bth_DevName;            /* Device name */
    ULONG               bth_Unit;               /* Unit number */

    STRPTR              bth_ProductName;        /* Product name */
    STRPTR              bth_Manufacturer;       /* Manufacturer name */
    STRPTR              bth_Description;        /* Description string */
    STRPTR              bth_Copyright;          /* Copyright string */
    UWORD               bth_Version;            /* Version of device */
    UWORD               bth_Revision;           /* Device revision */
    UWORD               bth_DriverVers;         /* Driver version */

    UWORD               bth_State;              /* BHS_xxx */
    UWORD               bth_Flags;              /* BTHF_xxx */
    BD_ADDR             bth_Address;            /* Local BD_ADDR */
    UBYTE               bth_AddrString[BT_ADDRSTR_LEN];
    STRPTR              bth_LocalName;          /* Local name: NULL, or bth_NameBuf */
    ULONG               bth_ClassOfDevice;      /* Local class of device */
    UWORD               bth_HCIVersion;
    UWORD               bth_HCIRevision;
    UWORD               bth_LMPVersion;
    UWORD               bth_LMPSubversion;
    UWORD               bth_ManufacturerID;
    UBYTE               bth_Features[8];        /* LMP features page 0 */
    UBYTE               bth_LEFeatures[8];      /* LE controller features (Vol 6 Part B 4.6; byte 0 bit 6 = LL privacy) */
    UBYTE               bth_SupportedCmds[64];  /* HCI Read Local Supported Commands bitmap */
    UBYTE               bth_LECaps;             /* BTLC_xxx: what the controller can do for us */
    UBYTE               bth_AcceptListSize;     /* filter accept list slots (0 = none) */
    UBYTE               bth_ResolvingListSize;  /* resolving list slots (0 = none) */
    UBYTE               bth_LEReconnect;        /* BTLR_xxx: how bonded LE peers get reconnected */
    BOOL                bth_LEListsDirty;       /* the bonded set changed: reprogram the controller's lists */
    UBYTE               bth_NameBuf[249];       /* the radio's name (HCI: 248 bytes and NUL), re-applied on a re-init */
    UBYTE               bth_StackLocalName[sizeof(((struct BtGlobalCfg *) 0)->bgc_LocalName)]; /* Hardware task only */
    UWORD               bth_ACLMaxPktSize;
    UWORD               bth_ACLNumPkts;
    UWORD               bth_SCOMaxPktSize;
    UWORD               bth_SCONumPkts;
    UWORD               bth_LEACLMaxPktSize;
    UWORD               bth_LEACLNumPkts;
    UWORD               bth_LENotifyPayload;    /* smallest notification payload on this radio's
                                                   LE links, 0 without one (radio task) */
    BOOL                bth_RemoveMe;           /* Hardware scheduled for removal */
    ULONG               bth_ErrorCount;         /* transport errors */
    ULONG               bth_LastHCIError;       /* last HCI status */

    struct IOBTHCIReq  *bth_RootIOReq;          /* First IO Request (query/flush) */
    struct List         bth_Devices;            /* List of devices */
    struct List         bth_DeadDevices;        /* Devices being freed */
    ULONG               bth_NumDevices;
    struct MsgPort      bth_TaskMsgPort;        /* Channels and control messages in */
    struct MsgPort      bth_DevMsgPort;         /* IORequest replies from the HCI device */
    struct MsgPort      bth_EventMsgPort;       /* BTHCIEventMsg in */
    volatile ULONG      bth_MsgCount;           /* Number of IORequests pending at the driver */
    APTR                bth_Core;               /* struct BtHWCore (hwtask.c private) */
    ULONG               bth_DiscoveryEnd;       /* discovery deadline (secs), 0 = none */
};

/* Flags for bd_Flags */

#define BDFF_CLASSIC        0x0001
#define BDFF_LE             0x0002
#define BDFF_DISCOVERED     0x0004
#define BDFF_REGISTERED     0x0008
#define BDFF_BONDED         0x0010
#define BDFF_CONNECTED      0x0020
#define BDFF_ENCRYPTED      0x0040
#define BDFF_DEAD           0x0080
#define BDFF_SERVICESKNOWN  0x0100
#define BDFF_CONNECTING     0x0200
#define BDFF_APPBINDING     0x4000
#define BDFF_DELEXPUNGE     0x8000

#define BT_ADVDATA_MAX      62            /* adv + scan response */

/* SDP records of a registered classic device, in its DEVC form: a BE32
   format, then per record the BE32 handle, BE32 length and the raw attribute
   list. Bump the format when the requested attribute list changes; records
   of an older list are used until a link we page enumerates again. */
#define IFFCHNK_SDPCACHE    MAKE_ID('S','D','P','C')
#define BT_SDPCACHE_FORMATID 0x534443                  /* "SDC", not a record handle */
#define BT_SDPCACHE_FORMAT  MAKE_ID('S','D','C','1')

/* Bond keys of a device (private; persisted as the KEYS chunk of its DEVC
   form, never handed out through btGetAttrs) */
struct BtKeyCfg
{
    ULONG bkc_ChunkID;                    /* IFFCHNK_KEYS */
    ULONG bkc_Length;                     /* sizeof(struct BtKeyCfg)-8 */
    UBYTE bkc_Flags;                      /* BKCF_xxx */
    UBYTE bkc_LinkKeyType;                /* BR/EDR link key type */
    UBYTE bkc_LinkKey[16];                /* BR/EDR link key */
    UBYTE bkc_LTK[16];                    /* LE long term key */
    UBYTE bkc_EDIV[2];
    UBYTE bkc_Rand[8];
    UBYTE bkc_IRK[16];
    UBYTE bkc_CSRK[16];
    UBYTE bkc_Reserved[4];
    /* Key our peripheral role distributed to a remote central.  It cannot
       share bkc_LTK, which is the peer key used when we are central. */
    UBYTE bkc_LocalLTK[16];
    UBYTE bkc_LocalEDIV[2];
    UBYTE bkc_LocalRand[8];
};

#define BKCF_LINKKEY 0x01
#define BKCF_LTK     0x02
#define BKCF_IRK     0x04
#define BKCF_CSRK    0x08
#define BKCF_SC      0x10                 /* LE secure connections key */
#define BKCF_LOCAL_LTK 0x20               /* our key, used while peripheral */
#define BKCF_LOCAL_SC  0x40               /* local key is secure connections */

struct BtDevice
{
    struct Node         bd_Node;          /* Node linkage */
    struct BtHardware  *bd_Hardware;      /* Interfacing hardware */
    struct BtLockSem    bd_Lock;          /* Access locking */
    APTR                bd_DevBinding;    /* Device binding */
    struct BtClass     *bd_ClsBinding;    /* Which class has the bond? */
    UWORD               bd_UseCnt;        /* Usage counter */
    UWORD               bd_Flags;         /* BDFF_xxx */
    BD_ADDR             bd_Address;       /* Remote address */
    UBYTE               bd_AddrType;      /* BDAT_xxx */
    UBYTE               bd_Role;          /* BDR_xxx */
    UBYTE               bd_LinkType;      /* BDLT_xxx */
    UBYTE               bd_PairingState;  /* BDPS_xxx */
    UBYTE               bd_PairingRequest;/* BPRT_xxx */
    UBYTE               bd_AdvDataLen;
    UBYTE               bd_AddrString[BT_ADDRSTR_LEN];
    UWORD               bd_ConnHandle;    /* ACL connection handle */
    UWORD               bd_Appearance;    /* LE appearance */
    UWORD               bd_DeadCount;     /* Number of failures on the device */
    UWORD               bd_LMPVersion;
    UWORD               bd_ManufacturerID;
    UWORD               bd_VendorIDSource;
    UWORD               bd_VendorID;
    UWORD               bd_ProductID;
    UWORD               bd_ProductVersion;
    ULONG               bd_ClassOfDevice;
    ULONG               bd_PairingPasskey;
    LONG                bd_RSSI;          /* dBm, 127 unknown */
    STRPTR              bd_Name;          /* Name (custom?) */
    STRPTR              bd_OrigName;      /* Name reported by the device */
    STRPTR              bd_IDString;      /* Whole Device ID string */
    struct List         bd_Services;      /* List of services */
    ULONG               bd_NumServices;
    struct DateStamp    bd_FirstSeen;
    struct DateStamp    bd_LastSeen;
    BOOL                bd_IsNewToMe;     /* Whether the device is seen the first time */
    struct BtPoPoCfg    bd_PoPoCfg;       /* Inhibit PopUp and Class scan Config */
    UBYTE               bd_AdvData[BT_ADVDATA_MAX];
    struct BtKeyCfg     bd_Keys;          /* bond keys */
    UBYTE              *bd_SDPCache;      /* SDP records of the last enumeration (SDPC chunk) */
    ULONG               bd_SDPCacheLen;
    BOOL                bd_SelfReconnect; /* HID: HIDReconnectInitiate, it pages us itself */
    struct BtHWConn    *bd_Conns[2];      /* per-bearer link state: [0]=BR/EDR, [1]=LE (hwconn.c private) */
    /* The address the peer is using right now when it differs from
       bd_Address: a bonded LE peer advertising from a resolvable private
       address that its IRK resolved to this device. Links are created to
       and matched against this address while bd_CurAddrValid. */
    UBYTE               bd_CurAddr[6];
    UBYTE               bd_CurAddrType;
    BOOL                bd_CurAddrValid;
    /* reconnect backoff: how long a class waits for an advert before the next
       direct connect attempt doubles (reset on link-up or a heard advert) */
    UWORD               bd_RetryShift;
    /* BR/EDR reconnect: hc_Tick deadline for the next page attempt
       (bConnClassicTick(); classic peers never advertise, we must page) */
    ULONG               bd_NextAttempt;
    BOOL                bd_AutoHold;      /* user disconnected it: no automatic reconnect until asked */
};

struct BtService
{
    struct Node         bsv_Node;         /* Node linkage */
    struct BtDevice    *bsv_Device;       /* Up linkage */
    APTR                bsv_SvcBinding;   /* Service Binding */
    struct BtClass     *bsv_ClsBinding;   /* Which class has the bond? */
    BOOL                bsv_BindingInProgress; /* a class scan is binding this service; do not free it */
    UBYTE               bsv_UUID[16];     /* 128 bit UUID, big endian */
    UWORD               bsv_UUID16;       /* 16 bit UUID or 0 */
    UWORD               bsv_Protocol;     /* BSVP_xxx */
    UWORD               bsv_PSM;          /* L2CAP PSM */
    UWORD               bsv_RFCOMMChannel;      /* RFCOMM channel */
    UWORD               bsv_Version;      /* Profile version */
    UWORD               bsv_StartHandle;  /* GATT */
    UWORD               bsv_EndHandle;    /* GATT */
    UWORD               bsv_NumEPs;
    BOOL                bsv_IsPrimary;
    BOOL                bsv_Stale;        /* kept across a re-enumeration, not yet seen again */
    BOOL                bsv_Incoming;     /* a peer connected to one of our service records */
    BOOL                bsv_Gone;         /* incoming connection closed: being released and freed */
    ULONG               bsv_RecordHandle; /* SDP record handle */
    STRPTR              bsv_Name;         /* Service name */
    STRPTR              bsv_IDString;     /* Service ID string */
    UWORD              *bsv_ServiceClassIDs; /* 0 terminated array of 16 bit ids */
    UBYTE              *bsv_HidDescriptor; /* SDP HIDDescriptorList report descriptor (classic HID), or NULL */
    UWORD               bsv_HidDescriptorLen;
    struct List         bsv_Endpoints;    /* List of endpoints */
};

struct BtHWConn;
struct BtHWEndpoint;

struct BtEndpoint
{
    struct Node         bep_Node;         /* Node linkage */
    struct BtService   *bep_Service;      /* Up linkage */
    UWORD               bep_Type;         /* BEPT_xxx */
    UWORD               bep_CanRead;      /* device -> host possible */
    UWORD               bep_CanWrite;     /* host -> device possible */
    UWORD               bep_PSM;
    UWORD               bep_CID;
    UWORD               bep_RFCOMMChannel;
    UWORD               bep_Handle;       /* GATT value handle */
    UWORD               bep_UUID16;
    UWORD               bep_Properties;
    UWORD               bep_MaxPktSize;   /* MTU */
    UWORD               bep_EndHandle;    /* GATT: last handle belonging to this characteristic */
    UWORD               bep_CCCDHandle;   /* GATT: Client Characteristic Configuration descriptor (0 = unknown) */
    UWORD               bep_RefHandle;    /* GATT: HID Report Reference descriptor (0 = none) */
    UWORD               bep_ReportID;     /* HID report id from the Report Reference */
    UWORD               bep_ReportType;   /* 1 input, 2 output, 3 feature */
    UWORD               bep_DescDone;     /* descriptors have been looked at */
    UWORD               bep_EnumMark;     /* matched by the current re-enumeration (hwconn.c) */
    UWORD               bep_Incoming;     /* opened by the peer to our server channel: never initiated by us */
    UWORD               bep_Secondary;    /* a further channel to a PSM another endpoint already has (AVDTP transport); not listened on */
    UBYTE               bep_UUID[16];
    STRPTR              bep_Name;
    struct BtHWEndpoint *bep_Chan;        /* open channel state (hwconn.c private) */
    ULONG               bep_UseCnt;       /* BtChannels allocated on it (hardware task) */
};

/* Flags for bch_Flags */
#define BCHF_AUTOCONNECT    0x0001
#define BCHF_NOWAIT         0x0002
#define BCHF_QUEUED         0x0100        /* internal: pending in the hardware task */
#define BCHF_ABORTED        0x0200        /* internal: abort requested */

/* Internal request codes for the default channel (bch_Request); public codes are
   BTPR_xxx from libraries/bluetooth.h */
#define BTPRI_BASE          0x8000
#define BTPRI_DISCOVERY     (BTPRI_BASE + 0x01) /* data = struct BtDiscoveryParams */
#define BTPRI_STOPDISCOVERY (BTPRI_BASE + 0x02)
#define BTPRI_CONNECT       (BTPRI_BASE + 0x03)
#define BTPRI_DISCONNECT    (BTPRI_BASE + 0x04)
#define BTPRI_PAIR          (BTPRI_BASE + 0x05) /* data = struct BtPairParams */
#define BTPRI_PAIRREPLY     (BTPRI_BASE + 0x06) /* data = struct BtPairParams */
#define BTPRI_UNPAIR        (BTPRI_BASE + 0x07)
#define BTPRI_REGISTER      (BTPRI_BASE + 0x08)
#define BTPRI_UNREGISTER    (BTPRI_BASE + 0x09)
#define BTPRI_ENUMSERVICES  (BTPRI_BASE + 0x0a)
#define BTPRI_SETLOCALNAME  (BTPRI_BASE + 0x0b) /* data = name; value = BTNAME_* */

/* BTPRI_SETLOCALNAME modes */
#define BTNAME_APPLICATION  0
#define BTNAME_ENUMERATE    1
#define BTNAME_CONFIG       2
#define BTPRI_SETSCANMODE   (BTPRI_BASE + 0x0c) /* val = discoverable, idx = connectable */
#define BTPRI_SETCOD        (BTPRI_BASE + 0x0d) /* data = &ULONG */
#define BTPRI_OPENCHANNEL   (BTPRI_BASE + 0x0e) /* endpoint channel: open channel */
#define BTPRI_CLOSECHANNEL  (BTPRI_BASE + 0x0f)

struct BtDiscoveryParams
{
    ULONG bdp_Duration;                   /* seconds */
    BOOL  bdp_Classic;
    BOOL  bdp_LE;
    BOOL  bdp_ResolveNames;
    BOOL  bdp_ClearOld;
};

struct BtPairParams
{
    BOOL  bpp_Bond;
    BOOL  bpp_MITM;
    UWORD bpp_IOCapability;
    STRPTR bpp_PINCode;
    ULONG bpp_Passkey;
    BOOL  bpp_Confirm;
    BOOL  bpp_HaveConfirm;
    BOOL  bpp_HavePasskey;
};

struct BtChannel
{
    struct Message      bch_Msg;           /* Intertask communication message */
    struct BtDevice    *bch_Device;        /* Up linkage */
    struct BtEndpoint  *bch_Endpoint;      /* Endpoint linkage or NULL for default channel */
    struct MsgPort     *bch_MsgPort;       /* Msg Port of task allocated channel */
    struct BtChannel      *bch_AbortChannel;     /* Channel to abort */
    struct BtHardware  *bch_Hardware;      /* Hardware (for hardware level requests) */
    UWORD               bch_Flags;         /* BCHF_xxx */
    UWORD               bch_Request;       /* default channel: BTPR_xxx / BTPRI_xxx */
    UWORD               bch_Value;
    UWORD               bch_Index;
    APTR                bch_Data;          /* transfer buffer */
    ULONG               bch_Length;        /* transfer length */
    ULONG               bch_Actual;        /* bytes transferred */
    LONG                bch_Error;         /* result */
    ULONG               bch_Timeout;       /* ms */
    struct MinNode      bch_QueueNode;     /* hardware task internal queue linkage */
    ULONG               bch_Deadline;      /* hardware task internal */
    APTR                bch_UserData;      /* caller private */
};

/* helpers shared inside the library */
void bAddrToStr(const UBYTE *addr, STRPTR buf);
BOOL bStrToAddr(CONST_STRPTR str, UBYTE *addr);
void bUUID16To128(UWORD uuid16, UBYTE *uuid128);
BOOL bUUID128To16(const UBYTE *uuid128, UWORD *uuid16);
void bUUIDToStr(const UBYTE *uuid128, STRPTR buf); /* buf >= 37 bytes */

#endif /* _LIBRARIES_BLUETOOTH_H */
