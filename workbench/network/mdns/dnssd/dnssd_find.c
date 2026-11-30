/*
 * SPDX-License-Identifier: BSD-2-Clause
 * Copyright 2026 Jaime Dias
 *
 * dnssd_find.c - DNSSD_FindA(): a browse whose instances are resolved and
 * followed, told to the caller one event per instance, whatever the links
 * it is on.
 *
 * It runs in the caller's task, in its session: a find is a browse and the
 * resolves of what it finds, operations of the session marked as the
 * find's. DNSSD_ReadEvent() hands their events here (dnssdFindTake()), and
 * what the caller is told is made from what is known now
 * (dnssdFindNext()): each instance keeps the event it was last told, so
 * that an instance newly reachable, reachable as something else, or
 * reachable no more is told once, and never lost to a buffer too small.
 *
 * An instance is one name; on each link it is found on it has a link
 * entry, resolved there. A link entry is followed (a resolve with no time
 * limit) while there is room - df_Follow at a time - or else resolved
 * once (df_Resolve at a time) and followed when a followed one goes.
 */
#include <exec/types.h>
#include <exec/memory.h>
#include <exec/lists.h>
#include <string.h>

#include <proto/exec.h>

#include "dnssd_intern.h"


/*------------------------------------------------------------------------*/
/* Memory and lists */

static APTR
find_alloc(ULONG size)
{
    return AllocVec(size, MEMF_PUBLIC | MEMF_CLEAR);
}

static void
link_free(struct DNSSDFindLink *fl)
{
    if (fl->fl_Last != NULL) {
        FreeVec(fl->fl_Last);
    }
    FreeVec(fl);
}

static void
instance_free(struct DNSSDFindInstance *fi)
{
    struct DNSSDFindLink *fl;

    while ((fl = (struct DNSSDFindLink *)RemHead((struct List *)&fi->fi_Links)) != NULL) {
        link_free(fl);
    }
    if (fi->fi_Told != NULL) {
        FreeVec(fi->fi_Told);
    }
    FreeVec(fi);
}

/* The resolve of a link entry ends, its handle with it. */
static void
link_stop(struct DNSSDFind *df, struct DNSSDFindLink *fl)
{
    if (fl->fl_Resolve != NULL) {
        dnssdCancelInner(fl->fl_Resolve);
        fl->fl_Resolve = NULL;
        if (fl->fl_Following) {
            df->df_Following--;
        } else {
            df->df_Once--;
        }
    }
}

static BOOL
reachable(const struct DNSSDFindLink *fl)
{
    return fl->fl_Last != NULL && fl->fl_Last->de_AddressCount != 0 &&
        fl->fl_Last->de_Port != 0;
}

static const UBYTE *
part(const struct DNSSDEvent *e, const struct DNSSDRef *r)
{
    return (const UBYTE *)e + r->dr_Offset;
}

/*------------------------------------------------------------------------*/
/* Following and resolving */

/* While there is room, link entries not followed are followed - those
 * never resolved first; past it, those never resolved are resolved once,
 * df_Resolve at a time. One mdnsd has no room for waits for the next turn. */
static void
schedule(struct DNSSDFind *df)
{
    LONG pass;

    /* no room: nothing to start - what a burst of events costs when every
     * resolve runs (the counts are kept, not counted) */
    if (df->df_Following >= df->df_Follow && df->df_Once >= df->df_Resolve) {
        return;
    }
    for (pass = 0; pass < 3; pass++) {
        const struct DNSSDFindInstance *fi;

        for (fi = (struct DNSSDFindInstance *)df->df_Instances.mlh_Head;
             fi->fi_Node.mln_Succ != NULL;
             fi = (struct DNSSDFindInstance *)fi->fi_Node.mln_Succ) {
            struct DNSSDFindLink *fl;

            for (fl = (struct DNSSDFindLink *)fi->fi_Links.mlh_Head;
                 fl->fl_Node.mln_Succ != NULL;
                 fl = (struct DNSSDFindLink *)fl->fl_Node.mln_Succ) {
                BOOL follows = pass < 2;
                ULONG timeout = follows ? 0 : 5;

                if (fl->fl_Resolve != NULL || fl->fl_Stale ||
                    (pass == 0 && fl->fl_Resolved) ||
                    (pass == 2 && fl->fl_Resolved)) {
                    continue;
                }
                if (follows ? df->df_Following >= df->df_Follow :
                              df->df_Once >= df->df_Resolve) {
                    continue;
                }
                if (dnssdResolveInner(df, fi->fi_Name, fl->fl_Link, timeout,
                        &fl->fl_Resolve) != DNSSD_OK) {
                    fl->fl_Resolve = NULL;
                    return;             /* no room in mdnsd: next turn */
                }
                fl->fl_Following = follows;
                if (follows) {
                    df->df_Following++;
                } else {
                    df->df_Once++;
                }
            }
        }
    }
}

/* One instance's name and another's: DNS names match without regard to
 * ASCII case (RFC 6762 section 16). */
static BOOL
same_name(const char *name, const UBYTE *label, ULONG length)
{
    ULONG i;

    if (strnlen(name, length + 1) != length) {
        return FALSE;
    }
    for (i = 0; i < length; i++) {
        UBYTE a = (UBYTE)name[i], b = label[i];

        if (a >= 'A' && a <= 'Z') {
            a += 'a' - 'A';
        }
        if (b >= 'A' && b <= 'Z') {
            b += 'a' - 'A';
        }
        if (a != b) {
            return FALSE;
        }
    }
    return TRUE;
}

static struct DNSSDFindInstance *
instance_of(struct DNSSDFind *df, const UBYTE *label, ULONG length, BOOL make)
{
    struct DNSSDFindInstance *fi;

    for (fi = (struct DNSSDFindInstance *)df->df_Instances.mlh_Head;
         fi->fi_Node.mln_Succ != NULL;
         fi = (struct DNSSDFindInstance *)fi->fi_Node.mln_Succ) {
        if (same_name(fi->fi_Name, label, length)) {
            return fi;
        }
    }
    if (!make || length == 0 || length > 63 ||
        (fi = find_alloc(sizeof(*fi))) == NULL) {
        return NULL;
    }
    memcpy(fi->fi_Name, label, length);
    NEWLIST((struct List *)&fi->fi_Links);
    AddTail((struct List *)&df->df_Instances, (struct Node *)fi);
    return fi;
}

static struct DNSSDFindLink *
link_of(const struct DNSSDFindInstance *fi, ULONG link)
{
    struct DNSSDFindLink *fl;

    for (fl = (struct DNSSDFindLink *)fi->fi_Links.mlh_Head;
         fl->fl_Node.mln_Succ != NULL;
         fl = (struct DNSSDFindLink *)fl->fl_Node.mln_Succ) {
        if (fl->fl_Link == link) {
            return fl;
        }
    }
    return NULL;
}

static void
browsed(struct DNSSDFind *df, const struct DNSSDEvent *e)
{
    struct DNSSDFindInstance *fi = instance_of(df, part(e, &e->de_Instance),
        e->de_Instance.dr_Size, e->de_Kind == DNSSD_EVENT_ADD);
    struct DNSSDFindLink *fl;

    if (fi == NULL) {
        return;
    }
    fi->fi_Dirty = TRUE;
    fl = link_of(fi, e->de_Interface);
    if (e->de_Kind == DNSSD_EVENT_ADD) {
        if (fl != NULL) {
            fl->fl_Stale = FALSE;       /* there still, after a LOST */
        } else if ((fl = find_alloc(sizeof(*fl))) != NULL) {
            fl->fl_Instance = fi;
            fl->fl_Link = e->de_Interface;
            AddTail((struct List *)&fi->fi_Links, (struct Node *)fl);
        }
    } else if (fl != NULL) {
        link_stop(df, fl);
        Remove((struct Node *)fl);
        link_free(fl);
    }
    schedule(df);
}

static void
resolved(struct DNSSDFind *df, struct DNSSDFindLink *fl, const struct DNSSDEvent *e)
{
    fl->fl_Instance->fi_Dirty = TRUE;
    if (e->de_Kind == DNSSD_EVENT_RESOLVED) {
        struct DNSSDEvent *copy = find_alloc(e->de_Size);

        if (copy != NULL) {
            CopyMem((APTR)e, copy, e->de_Size);
            if (fl->fl_Last != NULL) {
                FreeVec(fl->fl_Last);
            }
            fl->fl_Last = copy;
        }
        fl->fl_Resolved = TRUE;
    } else if (e->de_Kind == DNSSD_EVENT_REMOVE) {
        /* the service went from that link */
        if (fl->fl_Last != NULL) {
            FreeVec(fl->fl_Last);
            fl->fl_Last = NULL;
        }
    } else if (e->de_Kind == DNSSD_EVENT_END) {
        /* a resolve once is over, resolved or not: the next one's turn.
         * One that followed and ended (an error of mdnsd's) waits too, to
         * be followed again in turn - not at once, round and round */
        fl->fl_Resolved = TRUE;
        link_stop(df, fl);
        schedule(df);
    }
}

/*------------------------------------------------------------------------*/
/* What the caller is told */

/* An instance's event as it is now, into buf (flags 0): its parts from rep,
 * its addresses from every reachable link. The size, or 0 when it is
 * reachable on no link. */
static ULONG
build(const struct DNSSDFind *df, const struct DNSSDFindInstance *fi, UBYTE *buf,
    ULONG max, struct DNSSDAddress *all)
{
    const struct DNSSDFindLink *fl, *rep = NULL;
    BOOL repV4 = FALSE;
    struct DNSSDEvent *e = (struct DNSSDEvent *)buf;
    const struct DNSSDEvent *r;
    ULONG count = 0, size, at, i;
    const struct DNSSDRef *refs[5];
    struct DNSSDRef *to[5];

    for (fl = (const struct DNSSDFindLink *)fi->fi_Links.mlh_Head;
         fl->fl_Node.mln_Succ != NULL;
         fl = (const struct DNSSDFindLink *)fl->fl_Node.mln_Succ) {
        const struct DNSSDAddress *a;
        BOOL v4 = FALSE;

        if (!reachable(fl)) {
            continue;
        }
        a = (const struct DNSSDAddress *)part(fl->fl_Last, &fl->fl_Last->de_Addresses);
        for (i = 0; i < fl->fl_Last->de_AddressCount; i++) {
            ULONG k, at2;

            if (a[i].da_Family == DNSSD_FAMILY_IPV4) {
                v4 = TRUE;
            }
            /* in mdnsd's order (link, family, bytes), each once */
            for (k = 0; k < count; k++) {
                const struct DNSSDAddress *b = &all[k];
                LONG c;

                if (a[i].da_Interface != b->da_Interface) {
                    c = a[i].da_Interface < b->da_Interface ? -1 : 1;
                } else if (a[i].da_Family != b->da_Family) {
                    c = a[i].da_Family < b->da_Family ? -1 : 1;
                } else {
                    c = memcmp(a[i].da_Bytes, b->da_Bytes, sizeof(b->da_Bytes));
                }
                if (c <= 0) {
                    break;
                }
            }
            if (k < count && memcmp(&a[i], &all[k], sizeof(all[k])) == 0) {
                continue;
            }
            if (count == DNSSD_FIND_ADDRESSES) {
                continue;
            }
            for (at2 = count; at2 > k; at2--) {
                all[at2] = all[at2 - 1];
            }
            all[k] = a[i];
            count++;
        }
        /* told as it is on a link with an IPv4 address, if any: the one
         * most programs can reach */
        if (rep == NULL || (v4 && !repV4)) {
            rep = fl;
            repV4 = v4;
        }
    }
    if (rep == NULL) {
        return 0;
    }
    r = rep->fl_Last;
    refs[0] = &r->de_Instance; to[0] = &e->de_Instance;
    refs[1] = &r->de_Type;     to[1] = &e->de_Type;
    refs[2] = &r->de_Domain;   to[2] = &e->de_Domain;
    refs[3] = &r->de_Target;   to[3] = &e->de_Target;
    refs[4] = &r->de_TXT;      to[4] = &e->de_TXT;
    size = sizeof(struct DNSSDEvent);
    for (i = 0; i < 5; i++) {
        if (refs[i]->dr_Size != 0) {
            size = ((size + 3) & ~3UL) + refs[i]->dr_Size;
        }
    }
    size = ((size + 3) & ~3UL) + count * sizeof(struct DNSSDAddress);
    if (size > max) {
        return size;                    /* the caller sees it is too small */
    }
    memset(buf, 0, size);
    e->de_Size = size;
    e->de_Version = DNSSD_EVENT_VERSION;
    e->de_HeaderSize = sizeof(struct DNSSDEvent);
    e->de_Kind = DNSSD_EVENT_FOUND;
    e->de_Incarnation = r->de_Incarnation;
    e->de_Session = r->de_Session;
    e->de_Operation = df->df_ID;
    e->de_Interface = rep->fl_Link;
    e->de_TTL = r->de_TTL;
    e->de_Priority = r->de_Priority;
    e->de_Weight = r->de_Weight;
    e->de_Port = r->de_Port;
    e->de_AddressCount = (UWORD)count;
    at = sizeof(struct DNSSDEvent);
    for (i = 0; i < 5; i++) {
        if (refs[i]->dr_Size != 0) {
            at = (at + 3) & ~3UL;
            to[i]->dr_Offset = at;
            to[i]->dr_Size = refs[i]->dr_Size;
            CopyMem((APTR)part(r, refs[i]), buf + at, refs[i]->dr_Size);
            at += refs[i]->dr_Size;
        }
    }
    at = (at + 3) & ~3UL;
    if (count != 0) {
        e->de_Addresses.dr_Offset = at;
        e->de_Addresses.dr_Size = count * sizeof(struct DNSSDAddress);
        CopyMem(all, buf + at, count * sizeof(struct DNSSDAddress));
    }
    return size;
}

/* One thing to tell, into event (*size bytes): DNSSD_OK, DNSSD_ERR_TOOSMALL
 * (*size: how much it needs; it stays to be told), or DNSSD_ERR_EMPTY. */
LONG
dnssdFindNext(struct DNSSDSession *ds, struct DNSSDEvent *event, ULONG *size)
{
    const struct DNSSDOperation *op;

    for (op = (struct DNSSDOperation *)ds->ds_Operations.mlh_Head;
         op->do_Node.mln_Succ != NULL;
         op = (struct DNSSDOperation *)op->do_Node.mln_Succ) {
        const struct DNSSDFind *df = op->do_Find;
        struct DNSSDFindInstance *fi, *next;

        if (op->do_Kind != DNSSD_OP_FIND || df->df_Settling) {
            continue;
        }
        for (fi = (struct DNSSDFindInstance *)df->df_Instances.mlh_Head;
             (next = (struct DNSSDFindInstance *)fi->fi_Node.mln_Succ) != NULL;
             fi = next) {
            const struct DNSSDEvent *told = fi->fi_Told;
            ULONG need, flags;

            /* only what changed since it was last compared is built: a
             * burst of events costs what it changed, not every instance */
            if (!fi->fi_Dirty) {
                continue;
            }
            if (ds->ds_Addresses == NULL &&
                (ds->ds_Addresses = find_alloc(DNSSD_FIND_ADDRESSES *
                    sizeof(struct DNSSDAddress))) == NULL) {
                return DNSSD_ERR_NOMEM;
            }
            need = build(df, fi, ds->ds_Scratch, ds->ds_ScratchSize, ds->ds_Addresses);

            if (need > ds->ds_ScratchSize) {
                /* the scratch grows to the largest event made */
                UBYTE *bigger = find_alloc(need);

                if (bigger == NULL) {
                    return DNSSD_ERR_NOMEM;
                }
                if (ds->ds_Scratch != NULL) {
                    FreeVec(ds->ds_Scratch);
                }
                ds->ds_Scratch = bigger;
                ds->ds_ScratchSize = need;
                need = build(df, fi, ds->ds_Scratch, ds->ds_ScratchSize,
                    ds->ds_Addresses);
            }
            if (need == 0) {
                if (told == NULL) {
                    fi->fi_Dirty = FALSE;
                    if (IsListEmpty((struct List *)&fi->fi_Links)) {
                        Remove((struct Node *)fi);
                        instance_free(fi);
                    }
                    continue;
                }
                /* reachable on no link: what it was, removed */
                if (event == NULL || *size < told->de_Size) {
                    *size = told->de_Size;
                    return DNSSD_ERR_TOOSMALL;
                }
                CopyMem((APTR)told, event, told->de_Size);
                event->de_Flags = DNSSD_EVENTF_REMOVED;
                *size = told->de_Size;
                FreeVec(fi->fi_Told);
                fi->fi_Told = NULL;
                fi->fi_Dirty = FALSE;
                if (IsListEmpty((struct List *)&fi->fi_Links)) {
                    Remove((struct Node *)fi);
                    instance_free(fi);
                }
                return DNSSD_OK;
            }
            if (told != NULL && told->de_Size == need &&
                memcmp(told, ds->ds_Scratch, need) == 0) {
                fi->fi_Dirty = FALSE;
                continue;               /* told so already */
            }
            flags = told != NULL ? DNSSD_EVENTF_CHANGED : 0;
            if (event == NULL || *size < need) {
                *size = need;
                return DNSSD_ERR_TOOSMALL;
            }
            {
                struct DNSSDEvent *copy = find_alloc(need);

                if (copy == NULL) {
                    return DNSSD_ERR_NOMEM;
                }
                CopyMem(ds->ds_Scratch, copy, need);
                if (fi->fi_Told != NULL) {
                    FreeVec(fi->fi_Told);
                }
                fi->fi_Told = copy;
            }
            CopyMem(ds->ds_Scratch, event, need);
            event->de_Flags = flags;
            *size = need;
            fi->fi_Dirty = FALSE;
            return DNSSD_OK;
        }
    }
    return DNSSD_ERR_EMPTY;
}

/*------------------------------------------------------------------------*/
/* The events of a find's operations */

/* An event of one of the session's operations, by its ID: TRUE when it was
 * a find's, taken here. */
BOOL
dnssdFindTake(const struct DNSSDSession *ds, const struct DNSSDEvent *e)
{
    const struct DNSSDOperation *op;

    for (op = (struct DNSSDOperation *)ds->ds_Operations.mlh_Head;
         op->do_Node.mln_Succ != NULL;
         op = (struct DNSSDOperation *)op->do_Node.mln_Succ) {
        struct DNSSDFind *df;
        const struct DNSSDFindInstance *fi;

        if (op->do_ID != e->de_Operation || op->do_Kind == DNSSD_OP_PLAIN) {
            continue;
        }
        df = op->do_Find;
        if (op->do_Kind == DNSSD_OP_FIND || op == df->df_Browse) {
            if (e->de_Kind == DNSSD_EVENT_ADD || e->de_Kind == DNSSD_EVENT_REMOVE) {
                browsed(df, e);
            } else if (e->de_Kind == DNSSD_EVENT_END) {
                /* the browse ended (mdnsd refused to go on): begun again
                 * at the next LOST or never; what it found goes */
                dnssdFindRestart(df);
            }
            return TRUE;
        }
        for (fi = (struct DNSSDFindInstance *)df->df_Instances.mlh_Head;
             fi->fi_Node.mln_Succ != NULL;
             fi = (struct DNSSDFindInstance *)fi->fi_Node.mln_Succ) {
            struct DNSSDFindLink *fl;

            for (fl = (struct DNSSDFindLink *)fi->fi_Links.mlh_Head;
                 fl->fl_Node.mln_Succ != NULL;
                 fl = (struct DNSSDFindLink *)fl->fl_Node.mln_Succ) {
                if (fl->fl_Resolve == op) {
                    resolved(df, fl, e);
                    return TRUE;
                }
            }
        }
        return TRUE;
    }
    return FALSE;
}

/*
 * mdnsd dropped the session's events (LOST): each find begins its browse
 * again. What it knew stays, marked stale; what the new browse finds again
 * is kept, and what it does not is let go when the first burst is read
 * (dnssdFindSettled()), so that nothing still there is told gone and back.
 */
void
dnssdFindRestart(struct DNSSDFind *df)
{
    struct DNSSDFindInstance *fi;

    for (fi = (struct DNSSDFindInstance *)df->df_Instances.mlh_Head;
         fi->fi_Node.mln_Succ != NULL;
         fi = (struct DNSSDFindInstance *)fi->fi_Node.mln_Succ) {
        struct DNSSDFindLink *fl;

        for (fl = (struct DNSSDFindLink *)fi->fi_Links.mlh_Head;
             fl->fl_Node.mln_Succ != NULL;
             fl = (struct DNSSDFindLink *)fl->fl_Node.mln_Succ) {
            fl->fl_Stale = TRUE;
        }
        fi->fi_Dirty = TRUE;
    }
    if (df->df_Browse != NULL) {
        dnssdCancelInner(df->df_Browse);
        df->df_Browse = NULL;
    }
    df->df_Settling = TRUE;
    if (dnssdBrowseInner(df, &df->df_Browse) != DNSSD_OK) {
        df->df_Browse = NULL;
    }
}

/*
 * mdnsd dropped the session's events (LOST): each find begins its browse
 * again, once. A LOST again before that browse settled is what a browse of
 * more instances than the session's queue holds brings (B81: mdnsd gives a
 * new browse all it knows at once): beginning again would only bring it
 * once more, round and round. The find then keeps what it has - nothing it
 * told is told gone for it - and goes on with the events that come; what
 * the burst held is told only as it changes.
 */
void
dnssdFindLost(const struct DNSSDSession *ds)
{
    const struct DNSSDOperation *op;

    for (op = (struct DNSSDOperation *)ds->ds_Operations.mlh_Head;
         op->do_Node.mln_Succ != NULL;
         op = (struct DNSSDOperation *)op->do_Node.mln_Succ) {
        struct DNSSDFind *df = op->do_Find;

        if (op->do_Kind != DNSSD_OP_FIND) {
            continue;
        }
        if (!df->df_Settling) {
            dnssdFindRestart(df);
        } else {
            struct DNSSDFindInstance *fi;

            df->df_Settling = FALSE;
            for (fi = (struct DNSSDFindInstance *)df->df_Instances.mlh_Head;
                 fi->fi_Node.mln_Succ != NULL;
                 fi = (struct DNSSDFindInstance *)fi->fi_Node.mln_Succ) {
                struct DNSSDFindLink *fl;

                for (fl = (struct DNSSDFindLink *)fi->fi_Links.mlh_Head;
                     fl->fl_Node.mln_Succ != NULL;
                     fl = (struct DNSSDFindLink *)fl->fl_Node.mln_Succ) {
                    fl->fl_Stale = FALSE;
                }
                fi->fi_Dirty = TRUE;
            }
            schedule(df);
        }
    }
}

/* mdnsd's queue was read to its end: what a restarted browse did not find
 * again is gone. */
void
dnssdFindSettled(const struct DNSSDSession *ds)
{
    const struct DNSSDOperation *op;

    for (op = (struct DNSSDOperation *)ds->ds_Operations.mlh_Head;
         op->do_Node.mln_Succ != NULL;
         op = (struct DNSSDOperation *)op->do_Node.mln_Succ) {
        struct DNSSDFind *df = op->do_Find;
        struct DNSSDFindInstance *fi;

        if (op->do_Kind != DNSSD_OP_FIND || !df->df_Settling) {
            continue;
        }
        df->df_Settling = FALSE;
        for (fi = (struct DNSSDFindInstance *)df->df_Instances.mlh_Head;
             fi->fi_Node.mln_Succ != NULL;
             fi = (struct DNSSDFindInstance *)fi->fi_Node.mln_Succ) {
            struct DNSSDFindLink *fl, *next;

            for (fl = (struct DNSSDFindLink *)fi->fi_Links.mlh_Head;
                 (next = (struct DNSSDFindLink *)fl->fl_Node.mln_Succ) != NULL;
                 fl = next) {
                if (fl->fl_Stale) {
                    link_stop(df, fl);
                    Remove((struct Node *)fl);
                    link_free(fl);
                    fi->fi_Dirty = TRUE;
                }
            }
        }
        schedule(df);
    }
}

/* mdnsd ended: every find's links go - what was told is told gone. */
void
dnssdFindEnded(const struct DNSSDSession *ds)
{
    const struct DNSSDOperation *op;

    for (op = (struct DNSSDOperation *)ds->ds_Operations.mlh_Head;
         op->do_Node.mln_Succ != NULL;
         op = (struct DNSSDOperation *)op->do_Node.mln_Succ) {
        struct DNSSDFind *df = op->do_Find;
        struct DNSSDFindInstance *fi;

        if (op->do_Kind != DNSSD_OP_FIND) {
            continue;
        }
        df->df_Settling = FALSE;
        df->df_Browse = NULL;           /* its handle goes with the session */
        df->df_Following = 0;
        df->df_Once = 0;
        for (fi = (struct DNSSDFindInstance *)df->df_Instances.mlh_Head;
             fi->fi_Node.mln_Succ != NULL;
             fi = (struct DNSSDFindInstance *)fi->fi_Node.mln_Succ) {
            struct DNSSDFindLink *fl;

            while ((fl = (struct DNSSDFindLink *)RemHead(
                    (struct List *)&fi->fi_Links)) != NULL) {
                fl->fl_Resolve = NULL;  /* its handle goes with the session */
                link_free(fl);
            }
            fi->fi_Dirty = TRUE;
        }
    }
}

/* A find's memory; its operations are cancelled when cancel is TRUE. */
void
dnssdFindFree(struct DNSSDFind *df, BOOL cancel)
{
    struct DNSSDFindInstance *fi;

    while ((fi = (struct DNSSDFindInstance *)RemHead(
            (struct List *)&df->df_Instances)) != NULL) {
        struct DNSSDFindLink *fl;

        for (fl = (struct DNSSDFindLink *)fi->fi_Links.mlh_Head;
             fl->fl_Node.mln_Succ != NULL;
             fl = (struct DNSSDFindLink *)fl->fl_Node.mln_Succ) {
            if (!cancel) {
                fl->fl_Resolve = NULL;
            }
            link_stop(df, fl);
        }
        instance_free(fi);
    }
    if (cancel && df->df_Browse != NULL) {
        dnssdCancelInner(df->df_Browse);
    }
    FreeVec(df);
}
