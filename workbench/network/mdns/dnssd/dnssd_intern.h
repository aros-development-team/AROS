/*
 * SPDX-License-Identifier: BSD-2-Clause
 * Copyright 2026 Jaime Dias
 *
 * dnssd_intern.h - what the parts of dnssd.library share
 */
#ifndef DNSSD_INTERN_H
#define DNSSD_INTERN_H

#include <exec/types.h>
#include <exec/libraries.h>
#include <exec/lists.h>
#include <exec/ports.h>
#include <dnssd/dnssd.h>
#include "dnssd_ipc_port.h"

/*
 * Every call is a message to mdnsd (dnssd_ipc.h), one block the library
 * allocates for the call and frees after the reply. A session and its
 * operations are the caller's memory: the session lends mdnsd its
 * notification message, which mdnsd replies to the caller's port when
 * there are events to read. The one DNS-SD state the library keeps is a
 * find's (dnssd_find.c): what it found and what it told, in the caller's
 * task like the rest.
 */
struct DNSSDIntern
{
    struct Library  di_Lib;
};

struct DNSSDSession
{
    struct Message  ds_Notify;      /* lent to mdnsd while it is not on ds_Port */
    struct MsgPort *ds_Port;
    ULONG           ds_Session;
    ULONG           ds_Incarnation;
    struct MinList  ds_Operations;
    struct Task    *ds_Task;        /* the opener: the session is its own */
    struct DNSSDIPCMsg *ds_Close;   /* made at open: closing needs no memory */
    struct MsgPort *ds_ClosePort;
    /* with finds: events are read here first, and a find's are taken */
    UBYTE          *ds_Raw;
    ULONG           ds_RawSize;
    BOOL            ds_Pending;     /* ds_Raw holds one for the caller */
    UBYTE          *ds_Scratch;     /* where a find's events are made */
    ULONG           ds_ScratchSize;
    struct DNSSDAddress *ds_Addresses;  /* and their addresses gathered,
                                           DNSSD_FIND_ADDRESSES: off the
                                           caller's stack */
};

#define DNSSD_FIND_ADDRESSES    32  /* addresses a find's event carries */

#define DNSSD_OP_PLAIN  0           /* the caller's */
#define DNSSD_OP_FIND   1           /* a find, the caller's */
#define DNSSD_OP_INNER  2           /* a find's browse or resolve */

struct DNSSDOperation
{
    struct MinNode  do_Node;
    struct DNSSDSession *do_Session;
    ULONG           do_ID;
    UWORD           do_Kind;
    struct DNSSDFind *do_Find;      /* FIND and INNER: whose */
};

/* An instance a find found, on one link: resolved there. */
struct DNSSDFindLink
{
    struct MinNode  fl_Node;
    struct DNSSDFindInstance *fl_Instance;
    ULONG           fl_Link;
    struct DNSSDOperation *fl_Resolve;  /* NULL: not being resolved */
    BOOL            fl_Following;   /* fl_Resolve has no time limit */
    BOOL            fl_Resolved;    /* resolved once: waits to be followed */
    BOOL            fl_Stale;       /* not found again since a LOST */
    struct DNSSDEvent *fl_Last;     /* its last RESOLVED; NULL: gone there */
};

/* An instance: one name, on the links it is found on. */
struct DNSSDFindInstance
{
    struct MinNode  fi_Node;
    char            fi_Name[64];
    struct MinList  fi_Links;
    struct DNSSDEvent *fi_Told;     /* what it was last told as, or NULL */
    BOOL            fi_Dirty;       /* changed since it was last compared */
};

struct DNSSDFind
{
    struct DNSSDSession *df_Session;
    struct DNSSDOperation *df_Browse;
    ULONG           df_ID;          /* its first browse's: its events' */
    ULONG           df_Follow;      /* followed at a time */
    ULONG           df_Resolve;     /* resolved once at a time */
    ULONG           df_Interface;   /* 0: every link */
    ULONG           df_Following;   /* resolves running that follow */
    ULONG           df_Once;        /* resolves running once */
    BOOL            df_Settling;    /* a browse begun again: read to EMPTY */
    char            df_Type[256];
    char            df_Domain[256];
    char            df_Subtype[64];
    struct MinList  df_Instances;
};

struct DNSSDIPCMsg *dnssdNewMsg(UWORD command, const struct dnssd_ipc_parts *parts,
    const struct DNSSDSession *ds, LONG *rc);
LONG dnssdSend(struct DNSSDIPCMsg *msg);
LONG dnssdSendOn(struct DNSSDIPCMsg *msg, struct MsgPort *reply);

/* dnssd_api.c: a find's operations */
LONG dnssdBrowseInner(struct DNSSDFind *df, struct DNSSDOperation **op);
LONG dnssdResolveInner(struct DNSSDFind *df, const char *instance, ULONG link,
    ULONG timeout, struct DNSSDOperation **op);
void dnssdCancelInner(struct DNSSDOperation *op);

/* dnssd_find.c */
LONG dnssdFindNext(struct DNSSDSession *ds, struct DNSSDEvent *event, ULONG *size);
BOOL dnssdFindTake(const struct DNSSDSession *ds, const struct DNSSDEvent *e);
void dnssdFindRestart(struct DNSSDFind *df);
void dnssdFindLost(const struct DNSSDSession *ds);
void dnssdFindSettled(const struct DNSSDSession *ds);
void dnssdFindEnded(const struct DNSSDSession *ds);
void dnssdFindFree(struct DNSSDFind *df, BOOL cancel);

#endif /* DNSSD_INTERN_H */
