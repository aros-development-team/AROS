/*
 * SPDX-License-Identifier: BSD-2-Clause
 * Copyright 2026 Jaime Dias
 *
 * mdns_cache.c - the records heard on the links, and the questions that
 * keep them (RFC 6762 sections 5.2, 7.1, 10)
 *
 * Every answer mdnsd hears goes into one cache: owner name and the names in
 * the RDATA as uncompressed wire labels (so a dot inside an instance name
 * is never a separator), type, class, the link it came by, its TTL. What a
 * client wants is a watch: a question (name, type, one link or all) asked
 * on the links as RFC 6762 says - first within 20-120 ms, then after 1, 2,
 * 4 s... up to an hour, with the answers already known in it (section
 * 7.1) - and a function told of each record that matches as it comes and
 * as it goes. A record watched is asked for again at 80, 85, 90 and 95 % of
 * its life (section 5.2); one a cache-flush answer replaces, or a goodbye
 * (TTL 0), goes a second later (sections 10.2, 10.1).
 *
 * The host's own records - its name's addresses, its services' - come in
 * as they are announced (mdnsReflectPacket()) and stay until their goodbye,
 * which ends them a second later as any: nobody refreshes them. A name the
 * host no longer holds - lost to another host, which gets no goodbye from
 * it, or given up - has its own records dropped (mdnsCacheDropLocal()).
 *
 * Memory: each record is allocated by itself, within mc_Limit; when
 * that is full, a record nobody watches goes first, the one nearest its end;
 * then, only if none is left, a watched one.
 *
 * The questions due on a link at one time go out together, in one query
 * (more than one only when they do not fit), each with its known answers.
 *
 * This is mdnsd's only cache: dnssd.library's operations (dnssd_server.c)
 * are watches on it.
 */
#include <exec/memory.h>
#include <proto/exec.h>
#include <string.h>
#include <stdlib.h>                     /* arc4random() */
#include <netinet/in.h>
#include "mdnsd.h"

#define TICKS               50          /* mdnsTicks() per second */
#define QUERY_MAX_INTERVAL  (3600 * TICKS)

struct CacheWatch
{
    struct MinNode      cw_Node;
    struct CacheQuestion *cw_Question;
    MDNSCacheNotify     cw_Notify;
    APTR                cw_Data;
    /* what was in the cache when it began (records up to cw_Upto) is told
     * up to cw_Told: a record between the two is told by the replay, not
     * as it comes and goes */
    ULONG               cw_Told;
    ULONG               cw_Upto;
};

struct CacheQuestion
{
    struct MinNode  cq_Node;
    UBYTE           cq_Name[256];
    UWORD           cq_Type;
    BOOL            cq_Asking;          /* due in this turn */
    ULONG           cq_Link;            /* 0: every link */
    ULONG           cq_Next;            /* mdnsTicks() of the next query */
    ULONG           cq_Interval;
    struct MinList  cq_Watches;
};

/* a record whose refresh is asked for in this turn */
#define CACHE_ASKING        0x80

/* A query that goes out: its questions, each a name and a type. */
#define ASK_MAX             16
#define ASK_PACKET          1400        /* one Ethernet frame */

struct CacheAsk
{
    const UBYTE    *ca_Name;
    UWORD           ca_Type;
    LONG            ca_Offset;          /* where its name is in the packet */
};

struct MDNSCache
{
    struct MinList  mc_Records;
    struct MinList  mc_Questions;
    ULONG           mc_Bytes;
    ULONG           mc_Limit;       /* mc_Bytes at most */
    ULONG           mc_Seed;
    ULONG           mc_Seq;         /* the last record's ce_Seq */
    BOOL            mc_Notifying;
};

static BOOL
due(ULONG now, ULONG at)
{
    return (LONG)(now - at) >= 0;
}

static ULONG
random_ticks(struct MDNSCache *c, ULONG low, ULONG high)
{
    c->mc_Seed = c->mc_Seed * 1103515245UL + 12345UL;
    return low + (c->mc_Seed >> 16) % (high - low + 1);
}

/*
 * The RDATA of a record at rdoffset (rdlength bytes) with the names in it
 * expanded, into data (MDNS_MAX_PACKET bytes); its length, or -1.
 */
static LONG
expand_rdata(UWORD type, const UBYTE *pkt, LONG length, LONG rdoffset,
    UWORD rdlength, UBYTE *data)
{
    LONG n;

    if (rdoffset + rdlength > length) {
        return -1;
    }
    switch (type) {
    /* a name in the data ends where the data does, or the record is
     * not what it says */
    case DNS_TYPE_PTR:
    case 5:     /* CNAME */
    case 2:     /* NS */
        if (mdnsSkipName(pkt, length, rdoffset) != rdoffset + rdlength ||
            mdnsWireNameRead(pkt, length, rdoffset, data) < 0) {
            return -1;
        }
        return mdnsWireNameLength(data);
    case DNS_TYPE_SRV:
        if (rdlength < 7 ||
            mdnsSkipName(pkt, length, rdoffset + 6) != rdoffset + rdlength) {
            return -1;
        }
        memcpy(data, pkt + rdoffset, 6);
        if (mdnsWireNameRead(pkt, length, rdoffset + 6, data + 6) < 0) {
            return -1;
        }
        n = mdnsWireNameLength(data + 6);
        return n < 0 ? -1 : 6 + n;
    default:
        if (rdlength > MDNS_MAX_PACKET) {
            return -1;
        }
        memcpy(data, pkt + rdoffset, rdlength);
        return rdlength;
    }
}

/* Is a record still there: not one at its end that the next turn takes. */
static BOOL
alive(const struct MDNSCacheEntry *e, ULONG now)
{
    return !due(now, e->ce_Expires) ||
        ((e->ce_Flags & MDNS_CACHE_LOCAL) && e->ce_TTL != 0);
}

static BOOL
matches(const struct CacheQuestion *q, const struct MDNSCacheEntry *e)
{
    return (q->cq_Link == 0 || q->cq_Link == e->ce_Link) &&
        (q->cq_Type == DNS_TYPE_ANY || q->cq_Type == e->ce_Type) &&
        mdnsWireNameEqual(q->cq_Name, e->ce_Name);
}

/* The watches ended while being told are freed now, and the questions
 * nobody watches any more. */
static void
sweep(struct MDNSCache *c)
{
    struct CacheQuestion *q, *qn;
    struct CacheWatch *w, *wn;

    for (q = (struct CacheQuestion *)c->mc_Questions.mlh_Head;
         (qn = (struct CacheQuestion *)q->cq_Node.mln_Succ) != NULL; q = qn) {
        for (w = (struct CacheWatch *)q->cq_Watches.mlh_Head;
             (wn = (struct CacheWatch *)w->cw_Node.mln_Succ) != NULL; w = wn) {
            if (w->cw_Notify == NULL) {
                Remove((struct Node *)w);
                FreeVec(w);
            }
        }
        if (IsListEmpty((struct List *)&q->cq_Watches)) {
            Remove((struct Node *)q);
            FreeVec(q);
        }
    }
}

static void
tell(struct MDNSCache *c, const struct MDNSCacheEntry *e, BOOL added)
{
    struct CacheQuestion *q, *qn;
    struct CacheWatch *w, *wn;
    BOOL outer = !c->mc_Notifying;

    /* a watch may end itself (or another) from its function, or begin
     * another: what ended is freed only by the outermost telling */
    c->mc_Notifying = TRUE;
    for (q = (struct CacheQuestion *)c->mc_Questions.mlh_Head;
         (qn = (struct CacheQuestion *)q->cq_Node.mln_Succ) != NULL; q = qn) {
        if (!matches(q, e)) {
            continue;
        }
        for (w = (struct CacheWatch *)q->cq_Watches.mlh_Head;
             (wn = (struct CacheWatch *)w->cw_Node.mln_Succ) != NULL; w = wn) {
            /* a record its replay has not told yet: told by the replay,
             * as it is then - not before, nor its end */
            if (w->cw_Notify != NULL &&
                !(e->ce_Seq > w->cw_Told && e->ce_Seq <= w->cw_Upto)) {
                w->cw_Notify(w->cw_Data, e, added);
            }
        }
    }
    if (outer) {
        c->mc_Notifying = FALSE;
        sweep(c);
    }
}

static void
drop(struct MDNSCache *c, struct MDNSCacheEntry *e)
{
    Remove((struct Node *)e);
    c->mc_Bytes -= e->ce_Size;
    tell(c, e, FALSE);
    FreeVec(e);
}

static BOOL watched(const struct MDNSCache *c, const struct MDNSCacheEntry *e);

/* Room for bytes more: of the records nobody watches, the one nearest its
 * end goes; when every one is watched, the watched one nearest its end. The
 * host's own records stay. */
static void
make_room(struct MDNSCache *c, ULONG bytes)
{
    while (c->mc_Bytes + bytes > c->mc_Limit) {
        struct MDNSCacheEntry *e, *oldest = NULL;
        BOOL oldestWatched = TRUE;

        for (e = (struct MDNSCacheEntry *)c->mc_Records.mlh_Head;
             e->ce_Node.mln_Succ != NULL;
             e = (struct MDNSCacheEntry *)e->ce_Node.mln_Succ) {
            BOOL w;

            if (e->ce_Flags & MDNS_CACHE_LOCAL) {
                continue;
            }
            w = watched(c, e);
            if (oldest == NULL || (oldestWatched && !w) ||
                (w == oldestWatched &&
                 (LONG)(e->ce_Expires - oldest->ce_Expires) < 0)) {
                oldest = e;
                oldestWatched = w;
            }
        }
        if (oldest == NULL) {
            return;
        }
        drop(c, oldest);
    }
}

void
mdnsCacheRecord(const struct MDNSDaemon *md, const UBYTE *pkt, LONG length,
    LONG offset, ULONG link, BOOL local)
{
    struct MDNSCache *c = md->md_Cache;
    /* RDATA up to a packet's size (a TXT may be 8900 bytes, RFC 6763
     * section 6.2), in storage of its own: mdnsd has one task, and the
     * stack of a 68000's task is small */
    static UBYTE data[MDNS_MAX_PACKET];
    UBYTE name[256];
    struct MDNSCacheEntry *e, *next, *same = NULL;
    LONG consumed, namelen, datalen;
    UWORD type, rclass, rdlength;
    ULONG ttl, now = mdnsTicks(), expires;
    BOOL flush;

    if (c == NULL || link == 0 ||
        (consumed = mdnsWireNameRead(pkt, length, offset, name)) < 0 ||
        offset + consumed + 10 > length) {
        return;
    }
    offset += consumed;
    type = (UWORD)((pkt[offset] << 8) | pkt[offset + 1]);
    rclass = (UWORD)((pkt[offset + 2] << 8) | pkt[offset + 3]);
    ttl = ((ULONG)pkt[offset + 4] << 24) | ((ULONG)pkt[offset + 5] << 16) |
          ((ULONG)pkt[offset + 6] << 8) | pkt[offset + 7];
    rdlength = (UWORD)((pkt[offset + 8] << 8) | pkt[offset + 9]);
    flush = (rclass & 0x8000) != 0;
    rclass &= 0x7fff;
    if (rclass != DNS_CLASS_IN || type == DNS_TYPE_ANY || type == 41 /* OPT */ ||
        (datalen = expand_rdata(type, pkt, length, offset + 10, rdlength, data)) < 0) {
        return;
    }
    if (ttl > 0x7fffffffUL / TICKS) {
        ttl = 0x7fffffffUL / TICKS;
    }
    namelen = mdnsWireNameLength(name);
    /* a goodbye (TTL 0) ends the record a second from now */
    expires = now + (ttl == 0 ? TICKS : ttl * TICKS);

    for (e = (struct MDNSCacheEntry *)c->mc_Records.mlh_Head;
         (next = (struct MDNSCacheEntry *)e->ce_Node.mln_Succ) != NULL; e = next) {
        if (e->ce_Link != link || e->ce_Type != type ||
            !mdnsWireNameEqual(e->ce_Name, name)) {
            continue;
        }
        if (e->ce_DataLength == datalen &&
            memcmp(e->ce_Data, data, datalen) == 0) {
            same = e;
        } else if (flush && !local && !(e->ce_Flags & MDNS_CACHE_LOCAL) &&
                   due(now, e->ce_Received + TICKS) &&
                   (LONG)(e->ce_Expires - (now + TICKS)) > 0) {
            /* the sender holds the whole set: the others go in a second */
            e->ce_Expires = now + TICKS;
        } else if (flush && local && ttl != 0 &&
                   (e->ce_Flags & MDNS_CACHE_LOCAL) && e->ce_TTL != 0 &&
                   due(now, e->ce_Received + TICKS)) {
            /* the host's own set replaced (a TXT or port changed, a host
             * renamed): its old data ends too, as no goodbye says so */
            e->ce_TTL = 0;
            e->ce_Expires = now + TICKS;
        }
    }
    if (same != NULL) {
        if (ttl == 0 && local != ((same->ce_Flags & MDNS_CACHE_LOCAL) != 0)) {
            return;
        }
        same->ce_Received = now;
        same->ce_TTL = ttl;
        same->ce_Expires = expires;
        same->ce_Refresh = 0;
        same->ce_Next = 0;              /* its refreshes from this life */
        return;
    }
    if (ttl == 0) {
        return;
    }
    make_room(c, sizeof(*e) + namelen + datalen);
    e = AllocVec(sizeof(*e) + namelen + datalen, MEMF_ANY | MEMF_CLEAR);
    if (e == NULL) {
        return;
    }
    e->ce_Size = sizeof(*e) + namelen + datalen;
    e->ce_Name = (UBYTE *)(e + 1);
    e->ce_Data = e->ce_Name + namelen;
    memcpy(e->ce_Name, name, namelen);
    memcpy(e->ce_Data, data, datalen);
    e->ce_NameLength = (UWORD)namelen;
    e->ce_DataLength = (UWORD)datalen;
    e->ce_Type = type;
    e->ce_Link = link;
    e->ce_TTL = ttl;
    e->ce_Received = now;
    e->ce_Expires = expires;
    e->ce_Flags = local ? MDNS_CACHE_LOCAL : 0;
    /* in the order they came: mc_Records stays in ce_Seq order */
    e->ce_Seq = ++c->mc_Seq;
    AddTail((struct List *)&c->mc_Records, (struct Node *)e);
    c->mc_Bytes += e->ce_Size;
    tell(c, e, TRUE);
}

/*
 * A query on link (a slot) with count questions, and after them the answers
 * known there that have more than half their life left (RFC 6762 section
 * 7.1), each named by a pointer to its question's name. Answers that do not
 * fit are left out, which only brings more answers.
 */
static void
ask_send(struct MDNSDaemon *md, LONG slot, struct CacheAsk *asks, UWORD count)
{
    const struct MDNSCache *c = md->md_Cache;
    UBYTE *pkt = md->md_TxBuf;
    struct MDNSCacheEntry *e;
    ULONG now = mdnsTicks();
    LONG at = 12;
    UWORD answers = 0, i;
    UWORD savedFamily = md->md_SendFamily;
    BOOL full = FALSE;

    if (pkt == NULL || count == 0) {
        return;
    }
    memset(pkt, 0, 12);
    pkt[4] = (UBYTE)(count >> 8);
    pkt[5] = (UBYTE)count;
    for (i = 0; i < count; i++) {
        LONG namelen = mdnsWireNameLength(asks[i].ca_Name);

        asks[i].ca_Offset = at;
        memcpy(pkt + at, asks[i].ca_Name, namelen);
        at += namelen;
        pkt[at++] = (UBYTE)(asks[i].ca_Type >> 8);
        pkt[at++] = (UBYTE)asks[i].ca_Type;
        pkt[at++] = 0;
        pkt[at++] = DNS_CLASS_IN;
    }
    for (i = 0; i < count && !full; i++) {
        for (e = (struct MDNSCacheEntry *)c->mc_Records.mlh_Head;
             e->ce_Node.mln_Succ != NULL;
             e = (struct MDNSCacheEntry *)e->ce_Node.mln_Succ) {
            LONG left, rdlen;

            if (e->ce_Link != md->md_Ifs[slot].mi_Index ||
                (asks[i].ca_Type != DNS_TYPE_ANY && e->ce_Type != asks[i].ca_Type) ||
                !mdnsWireNameEqual(e->ce_Name, asks[i].ca_Name) ||
                (e->ce_Flags & MDNS_CACHE_LOCAL)) {
                continue;
            }
            left = (LONG)(e->ce_Expires - now) / TICKS;
            if (left <= 0 || (ULONG)left * 2 < e->ce_TTL) {
                continue;
            }
            rdlen = e->ce_DataLength;
            if (at + 2 + 10 + rdlen > ASK_PACKET) {
                full = TRUE;
                break;
            }
            pkt[at++] = (UBYTE)(0xc0 | (asks[i].ca_Offset >> 8));
            pkt[at++] = (UBYTE)asks[i].ca_Offset;
            pkt[at++] = (UBYTE)(e->ce_Type >> 8);
            pkt[at++] = (UBYTE)e->ce_Type;
            pkt[at++] = 0;
            pkt[at++] = DNS_CLASS_IN;
            pkt[at++] = (UBYTE)(left >> 24);
            pkt[at++] = (UBYTE)(left >> 16);
            pkt[at++] = (UBYTE)(left >> 8);
            pkt[at++] = (UBYTE)left;
            pkt[at++] = (UBYTE)(rdlen >> 8);
            pkt[at++] = (UBYTE)rdlen;
            memcpy(pkt + at, e->ce_Data, rdlen);
            at += rdlen;
            answers++;
        }
    }
    pkt[6] = (UBYTE)(answers >> 8);
    pkt[7] = (UBYTE)answers;
    md->md_SendFamily = 0;              /* both families of the link */
    mdnsNetSendOn(md, slot, pkt, at);
    md->md_SendFamily = savedFamily;
}

/* One more question for a query being made on slot: sent first when the
 * query is full; one already in it is not asked twice. */
static void
ask_add(struct MDNSDaemon *md, LONG slot, struct CacheAsk *asks, UWORD *count,
    LONG *size, const UBYTE *name, UWORD type)
{
    LONG namelen = mdnsWireNameLength(name);
    UWORD i;

    for (i = 0; i < *count; i++) {
        if (asks[i].ca_Type == type && mdnsWireNameEqual(asks[i].ca_Name, name)) {
            return;
        }
    }
    if (*count == ASK_MAX || *size + namelen + 4 > ASK_PACKET) {
        ask_send(md, slot, asks, *count);
        *count = 0;
        *size = 12;
    }
    asks[*count].ca_Name = name;
    asks[*count].ca_Type = type;
    (*count)++;
    *size += namelen + 4;
}

static BOOL
link_active(const struct MDNSDaemon *md, ULONG link)
{
    LONG i;

    for (i = 0; i < md->md_IfCount; i++) {
        if (md->md_Ifs[i].mi_Index == link) {
            return TRUE;
        }
    }
    return FALSE;
}

static BOOL
watched(const struct MDNSCache *c, const struct MDNSCacheEntry *e)
{
    const struct CacheQuestion *q;

    for (q = (const struct CacheQuestion *)c->mc_Questions.mlh_Head;
         q->cq_Node.mln_Succ != NULL;
         q = (const struct CacheQuestion *)q->cq_Node.mln_Succ) {
        if (matches(q, e)) {
            return TRUE;
        }
    }
    return FALSE;
}

/* The next of 80, 85, 90, 95 % of a record's life, with up to 2 % more
 * (RFC 6762 section 5.2). */
static ULONG
refresh_at(struct MDNSCache *c, const struct MDNSCacheEntry *e)
{
    ULONG life = e->ce_TTL * TICKS;
    ULONG percent = 80 + 5 * e->ce_Refresh;

    return e->ce_Received + life / 100 * percent +
        random_ticks(c, 0, life / 50 + 1);
}

/* When the next of the questions is to be asked (0: none). */
static ULONG
questions_next(const struct MDNSCache *c)
{
    const struct CacheQuestion *q;
    ULONG soonest = 0;

    for (q = (const struct CacheQuestion *)c->mc_Questions.mlh_Head;
         q->cq_Node.mln_Succ != NULL;
         q = (const struct CacheQuestion *)q->cq_Node.mln_Succ) {
        soonest = mdnsSooner(soonest, q->cq_Next);
    }
    return soonest;
}

/*
 * The records whose time is up go, those due for a refresh are asked for
 * again with the questions due, on each link in one query. Returns when the
 * next of those is (mdnsTicks(), 0 for none), as this turn left them:
 * mdnsd wakes for it - a question's first query 20-120 ms after it is
 * asked (RFC 6762 section 5.2) - not on its next second.
 */
ULONG
mdnsCacheTick(struct MDNSDaemon *md)
{
    struct MDNSCache *c = md->md_Cache;
    struct MDNSCacheEntry *e, *next;
    struct CacheQuestion *q;
    ULONG now = mdnsTicks(), soonest = 0;
    BOOL asking = FALSE;
    LONG i;

    if (c == NULL) {
        return 0;
    }
    for (e = (struct MDNSCacheEntry *)c->mc_Records.mlh_Head;
         (next = (struct MDNSCacheEntry *)e->ce_Node.mln_Succ) != NULL; e = next) {
        /* one of the host's own goes with its goodbye (TTL 0), the others
         * when their time is up */
        if (!link_active(md, e->ce_Link) || !alive(e, now)) {
            drop(c, e);
            continue;
        }
        if (!(e->ce_Flags & MDNS_CACHE_LOCAL) || e->ce_TTL == 0) {
            soonest = mdnsSooner(soonest, e->ce_Expires);
        }
        if (e->ce_Flags & MDNS_CACHE_LOCAL || e->ce_Refresh >= 4 ||
            e->ce_TTL < 2) {
            continue;
        }
        if (e->ce_Next == 0) {
            e->ce_Next = refresh_at(c, e) | 1;
        }
        if (due(now, e->ce_Next)) {
            e->ce_Refresh++;
            e->ce_Next = 0;
            if (watched(c, e)) {
                e->ce_Flags |= CACHE_ASKING;
                asking = TRUE;
            }
        } else {
            soonest = mdnsSooner(soonest, e->ce_Next);
        }
    }
    if (md->md_Socket < 0) {
        for (e = (struct MDNSCacheEntry *)c->mc_Records.mlh_Head;
             e->ce_Node.mln_Succ != NULL;
             e = (struct MDNSCacheEntry *)e->ce_Node.mln_Succ) {
            e->ce_Flags &= ~CACHE_ASKING;
        }
        return soonest;                 /* no question asked without a socket */
    }
    for (q = (struct CacheQuestion *)c->mc_Questions.mlh_Head;
         q->cq_Node.mln_Succ != NULL;
         q = (struct CacheQuestion *)q->cq_Node.mln_Succ) {
        q->cq_Asking = due(now, q->cq_Next);
        asking |= q->cq_Asking;
    }
    if (!asking) {
        return mdnsSooner(soonest, questions_next(c));
    }
    /* what is due on each link, together */
    for (i = 0; i < md->md_IfCount; i++) {
        struct CacheAsk asks[ASK_MAX];
        UWORD count = 0;
        LONG size = 12;
        ULONG link = md->md_Ifs[i].mi_Index;

        for (q = (struct CacheQuestion *)c->mc_Questions.mlh_Head;
             q->cq_Node.mln_Succ != NULL;
             q = (struct CacheQuestion *)q->cq_Node.mln_Succ) {
            if (q->cq_Asking && (q->cq_Link == 0 || q->cq_Link == link)) {
                ask_add(md, i, asks, &count, &size, q->cq_Name, q->cq_Type);
            }
        }
        for (e = (struct MDNSCacheEntry *)c->mc_Records.mlh_Head;
             e->ce_Node.mln_Succ != NULL;
             e = (struct MDNSCacheEntry *)e->ce_Node.mln_Succ) {
            if ((e->ce_Flags & CACHE_ASKING) && e->ce_Link == link) {
                ask_add(md, i, asks, &count, &size, e->ce_Name, e->ce_Type);
            }
        }
        ask_send(md, i, asks, count);
    }
    for (e = (struct MDNSCacheEntry *)c->mc_Records.mlh_Head;
         e->ce_Node.mln_Succ != NULL;
         e = (struct MDNSCacheEntry *)e->ce_Node.mln_Succ) {
        e->ce_Flags &= ~CACHE_ASKING;
    }
    for (q = (struct CacheQuestion *)c->mc_Questions.mlh_Head;
         q->cq_Node.mln_Succ != NULL;
         q = (struct CacheQuestion *)q->cq_Node.mln_Succ) {
        if (!q->cq_Asking) {
            continue;
        }
        q->cq_Asking = FALSE;
        q->cq_Next = now + q->cq_Interval;
        q->cq_Interval = q->cq_Interval * 2 > QUERY_MAX_INTERVAL ?
            QUERY_MAX_INTERVAL : q->cq_Interval * 2;
    }
    return mdnsSooner(soonest, questions_next(c));
}

/* The host no longer holds a name (wire labels): its own records owned by
 * owner, or its PTRs that name target, which would never end, go now - the
 * watches told - and another host's, if any, stay. */
void
mdnsCacheDropLocal(const struct MDNSDaemon *md, const UBYTE *owner,
    const UBYTE *target)
{
    struct MDNSCache *c = md->md_Cache;
    struct MDNSCacheEntry *e, *next;

    if (c == NULL || (owner == NULL && target == NULL)) {
        return;
    }
    for (e = (struct MDNSCacheEntry *)c->mc_Records.mlh_Head;
         (next = (struct MDNSCacheEntry *)e->ce_Node.mln_Succ) != NULL; e = next) {
        if (!(e->ce_Flags & MDNS_CACHE_LOCAL)) {
            continue;
        }
        if ((owner != NULL && mdnsWireNameEqual(e->ce_Name, owner)) ||
            (target != NULL && e->ce_Type == DNS_TYPE_PTR &&
             mdnsWireNameEqual(e->ce_Data, target))) {
            drop(c, e);
        }
    }
}

static struct CacheWatch *
watch(const struct MDNSDaemon *md, const UBYTE *name, UWORD type, ULONG link,
    MDNSCacheNotify notify, APTR data)
{
    struct MDNSCache *c = md->md_Cache;
    struct CacheQuestion *q;
    struct CacheWatch *w;
    LONG namelen = mdnsWireNameLength(name);

    if (c == NULL || namelen < 0 || notify == NULL) {
        return NULL;
    }
    for (q = (struct CacheQuestion *)c->mc_Questions.mlh_Head;
         q->cq_Node.mln_Succ != NULL;
         q = (struct CacheQuestion *)q->cq_Node.mln_Succ) {
        if (q->cq_Type == type && q->cq_Link == link &&
            mdnsWireNameEqual(q->cq_Name, name)) {
            break;
        }
    }
    w = AllocVec(sizeof(*w), MEMF_ANY | MEMF_CLEAR);
    if (w == NULL) {
        return NULL;
    }
    if (q->cq_Node.mln_Succ == NULL) {
        q = AllocVec(sizeof(*q), MEMF_ANY | MEMF_CLEAR);
        if (q == NULL) {
            FreeVec(w);
            return NULL;
        }
        memcpy(q->cq_Name, name, namelen);
        q->cq_Type = type;
        q->cq_Link = link;
        q->cq_Interval = TICKS;
        q->cq_Next = mdnsTicks() + random_ticks(c, 1, 6);  /* 20-120 ms */
        NEWLIST((struct List *)&q->cq_Watches);
        AddTail((struct List *)&c->mc_Questions, (struct Node *)q);
    }
    w->cw_Question = q;
    w->cw_Notify = notify;
    w->cw_Data = data;
    /* what the cache holds now is the replay's to tell */
    w->cw_Upto = c->mc_Seq;
    AddTail((struct List *)&q->cq_Watches, (struct Node *)w);
    return w;
}

APTR
mdnsCacheWatch(const struct MDNSDaemon *md, const UBYTE *name, UWORD type,
    ULONG link, MDNSCacheNotify notify, APTR data)
{
    struct CacheWatch *w = watch(md, name, type, link, notify, data);

    /* what is known already, at once */
    if (w != NULL) {
        mdnsCacheReplay(md, w, (ULONG)~0);
    }
    return w;
}

APTR
mdnsCacheWatchPaced(const struct MDNSDaemon *md, const UBYTE *name, UWORD type,
    ULONG link, MDNSCacheNotify notify, APTR data)
{
    return watch(md, name, type, link, notify, data);
}

BOOL
mdnsCacheReplay(const struct MDNSDaemon *md, APTR handle, ULONG budget)
{
    struct MDNSCache *c = md->md_Cache;
    struct CacheWatch *w = handle;
    struct MDNSCacheEntry *e;
    ULONG now = mdnsTicks();
    BOOL left, outer;

    if (c == NULL || w == NULL || w->cw_Notify == NULL) {
        return FALSE;
    }
    /* the records come in ce_Seq order: on from the last one told. A watch
     * may be begun from a notify function (a resolve's address watches):
     * only the outermost telling frees what ended */
    outer = !c->mc_Notifying;
    c->mc_Notifying = TRUE;
    for (e = (struct MDNSCacheEntry *)c->mc_Records.mlh_Head;
         e->ce_Node.mln_Succ != NULL && w->cw_Told < w->cw_Upto &&
         w->cw_Notify != NULL;
         e = (struct MDNSCacheEntry *)e->ce_Node.mln_Succ) {
        if (e->ce_Seq <= w->cw_Told) {
            continue;
        }
        if (e->ce_Seq > w->cw_Upto) {
            break;
        }
        if (matches(w->cw_Question, e) && alive(e, now)) {
            if (budget == 0) {
                break;
            }
            budget--;
            w->cw_Told = e->ce_Seq;
            w->cw_Notify(w->cw_Data, e, TRUE);
        } else {
            w->cw_Told = e->ce_Seq;
        }
    }
    if (e->ce_Node.mln_Succ == NULL || (e->ce_Seq > w->cw_Upto)) {
        w->cw_Told = w->cw_Upto;        /* all of it told */
    }
    left = w->cw_Notify != NULL && w->cw_Told < w->cw_Upto;
    if (outer) {
        c->mc_Notifying = FALSE;
        sweep(c);
    }
    return left;
}

void
mdnsCacheUnwatch(const struct MDNSDaemon *md, APTR handle)
{
    const struct MDNSCache *c = md->md_Cache;
    struct CacheWatch *w = handle;
    struct CacheQuestion *q;

    if (c == NULL || w == NULL) {
        return;
    }
    if (c->mc_Notifying) {
        w->cw_Notify = NULL;            /* freed after the telling */
        return;
    }
    q = w->cw_Question;
    Remove((struct Node *)w);
    FreeVec(w);
    if (IsListEmpty((struct List *)&q->cq_Watches)) {
        Remove((struct Node *)q);
        FreeVec(q);
    }
}

/* The links changed: what each watch wants is asked for again at once. */
void
mdnsCacheLinksChanged(const struct MDNSDaemon *md)
{
    struct MDNSCache *c = md->md_Cache;
    struct CacheQuestion *q;

    if (c == NULL) {
        return;
    }
    for (q = (struct CacheQuestion *)c->mc_Questions.mlh_Head;
         q->cq_Node.mln_Succ != NULL;
         q = (struct CacheQuestion *)q->cq_Node.mln_Succ) {
        q->cq_Interval = TICKS;
        q->cq_Next = mdnsTicks() + random_ticks(c, 1, 6);
    }
}

BOOL
mdnsCacheInit(struct MDNSDaemon *md)
{
    struct MDNSCache *c = AllocVec(sizeof(*c), MEMF_ANY | MEMF_CLEAR);

    if (c == NULL) {
        return FALSE;
    }
    NEWLIST((struct List *)&c->mc_Records);
    NEWLIST((struct List *)&c->mc_Questions);
    c->mc_Limit = mdnsShare(md, MDNS_CACHE_SHARE, MDNS_CACHE_FLOOR,
        MDNS_CACHE_CAP);
    c->mc_Seed = arc4random();         /* the C runtime: entropy.resource */
    md->md_Cache = c;
    return TRUE;
}

void
mdnsCacheFree(struct MDNSDaemon *md)
{
    struct MDNSCache *c = md->md_Cache;
    struct Node *n;

    if (c == NULL) {
        return;
    }
    while ((n = RemHead((struct List *)&c->mc_Records)) != NULL) {
        FreeVec(n);
    }
    while ((n = RemHead((struct List *)&c->mc_Questions)) != NULL) {
        struct CacheQuestion *q = (struct CacheQuestion *)n;
        struct Node *w;

        while ((w = RemHead((struct List *)&q->cq_Watches)) != NULL) {
            FreeVec(w);
        }
        FreeVec(q);
    }
    FreeVec(c);
    md->md_Cache = NULL;
}
