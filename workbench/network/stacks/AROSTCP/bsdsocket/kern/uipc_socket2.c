/*
 * Copyright (C) 1993 AmiTCP/IP Group, <amitcp-group@hut.fi>
 *                    Helsinki University of Technology, Finland.
 *                    All rights reserved.
 * Copyright (C) 2005 Neil Cafferkey
 * Copyright (C) 2005 Pavel Fedin
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License version 2 as
 * published by the Free Software Foundation.
 *
 * This program is distributed in the hope that it will be useful, but
 * WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the GNU
 * General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program; if not, write to the Free Software
 * Foundation, Inc., 59 Temple Place - Suite 330, Boston,
 * MA 02111-1307, USA.
 *
 */

/*
 * Mach Operating System
 * Copyright (C) 1992 Carnegie Mellon University
 * All Rights Reserved.
 *
 * Permission to use, copy, modify and distribute this software and its
 * documentation is hereby granted, provided that both the copyright
 * notice and this permission notice appear in all copies of the
 * software, derivative works or modified versions, and any portions
 * thereof, and that both notices appear in supporting documentation.
 *
 * CARNEGIE MELLON ALLOWS FREE USE OF THIS SOFTWARE IN ITS "AS IS"
 * CONDITION.  CARNEGIE MELLON DISCLAIMS ANY LIABILITY OF ANY KIND FOR
 * ANY DAMAGES WHATSOEVER RESULTING FROM THE USE OF THIS SOFTWARE.
 *
 * Carnegie Mellon requests users of this software to return to
 *
 *  Software Distribution Coordinator  or  Software.Distribution@CS.CMU.EDU
 *  School of Computer Science
 *  Carnegie Mellon University
 *  Pittsburgh PA 15213-3890
 *
 * any improvements or extensions that they make and grant Carnegie Mellon
 * the rights to redistribute these changes.
 */

/*
 * Copyright (C) 1982, 1986, 1988, 1990 Regents of the University of California.
 * All rights reserved.
 *
 * Redistribution and use in source and binary forms, with or without
 * modification, are permitted provided that the following conditions
 * are met:
 * 1. Redistributions of source code must retain the above copyright
 *    notice, this list of conditions and the following disclaimer.
 * 2. Redistributions in binary form must reproduce the above copyright
 *    notice, this list of conditions and the following disclaimer in the
 *    documentation and/or other materials provided with the distribution.
 * 3. All advertising materials mentioning features or use of this software
 *    must display the following acknowledgement:
 *	This product includes software developed by the University of
 *	California, Berkeley and its contributors.
 * 4. Neither the name of the University nor the names of its contributors
 *    may be used to endorse or promote products derived from this software
 *    without specific prior written permission.
 *
 * THIS SOFTWARE IS PROVIDED BY THE REGENTS AND CONTRIBUTORS ``AS IS'' AND
 * ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE
 * IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE
 * ARE DISCLAIMED.  IN NO EVENT SHALL THE REGENTS OR CONTRIBUTORS BE LIABLE
 * FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL
 * DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS
 * OR SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS INTERRUPTION)
 * HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT
 * LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY
 * OUT OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF
 * SUCH DAMAGE.
 *
 *	@(#)uipc_socket2.c	7.17 (Berkeley) 5/4/91
 */

#include <conf.h>

#include <sys/param.h>
#include <sys/systm.h>
#include <sys/malloc.h>
#include <sys/mbuf.h>
#include <sys/protosw.h>
#include <sys/socket.h>
#include <sys/socketvar.h>
#include <sys/synch.h>

#include <api/amiga_api.h>
#include <kern/amiga_includes.h>

#include <kern/uipc_socket2_protos.h>
#include <kern/amiga_select_protos.h>
#include <proto/timer.h>
#include <time.h>               /* timespec_get() */

/*
 * Primitive routines for operating on sockets and socket buffers
 */

/* strings for sleep message: */
char	netio[] = "netio";
char	netcon[] = "netcon";
char	netcls[] = "netcls";

u_long	sb_max = SB_MAX;		/* patchable */

/*
 * Procedures to manipulate state flags of socket
 * and do appropriate wakeups.  Normal sequence from the
 * active (originating) side is that soisconnecting() is
 * called during processing of connect() call,
 * resulting in an eventual call to soisconnected() if/when the
 * connection is established.  When the connection is torn down
 * soisdisconnecting() is called during processing of disconnect() call,
 * and soisdisconnected() is called when the connection to the peer
 * is totally severed.  The semantics of these routines are such that
 * connectionless protocols can call soisconnected() and soisdisconnected()
 * only, bypassing the in-progress calls when setting up a ``connection''
 * takes no time.
 *
 * From the passive side, a socket is created with
 * two queues of sockets: so_q0 for connections in progress
 * and so_q for connections already made and awaiting user acceptance.
 * As a protocol is preparing incoming connections, it creates a socket
 * structure queued on so_q0 by calling sonewconn().  When the connection
 * is established, soisconnected() is called, and transfers the
 * socket structure to so_q, making it available to accept().
 *
 * If a socket is closed with sockets on either
 * so_q0 or so_q, these sockets are dropped.
 *
 * If higher level protocols are implemented in
 * the kernel, the wakeups done here will sometimes
 * cause software-interrupt process scheduling.
 */

void
soisconnecting(so)
register struct socket *so;
{

    so->so_state &= ~(SS_ISCONNECTED | SS_ISDISCONNECTING);
    so->so_state |= SS_ISCONNECTING;
}

void
soisconnected(so)
register struct socket *so;
{
    register struct socket *head = so->so_head;

    so->so_state &= ~(SS_ISCONNECTING | SS_ISDISCONNECTING | SS_ISCONFIRMING);
    so->so_state |= SS_ISCONNECTED;
    if(head && soqremque(so, 0)) {
        soqinsque(head, so, 1);
        sowakeup(head, &head->so_rcv);
        soevent(head, FD_CONNECT);
        wakeup((caddr_t)&head->so_timeo);
    } else {
        wakeup((caddr_t)&so->so_timeo);
        sowakeup(so, &so->so_rcv);
        sowakeup(so, &so->so_snd);
        soevent(so, FD_CONNECT);
    }
}

void
soisdisconnecting(so)
register struct socket *so;
{

    so->so_state &= ~SS_ISCONNECTING;
    so->so_state |= (SS_ISDISCONNECTING | SS_CANTRCVMORE | SS_CANTSENDMORE);
    wakeup((caddr_t)&so->so_timeo);
    sowakeup(so, &so->so_snd);
    sowakeup(so, &so->so_rcv);
    DEVENTS(__log(LOG_DEBUG, "soisdisconnecting(0x%p) called", so);)
//	soevent(so, FD_CLOSE);
}

void
soisdisconnected(so)
register struct socket *so;
{

    so->so_state &= ~(SS_ISCONNECTING | SS_ISCONNECTED | SS_ISDISCONNECTING);
    so->so_state |= (SS_CANTRCVMORE | SS_CANTSENDMORE);
    wakeup((caddr_t)&so->so_timeo);
    sowakeup(so, &so->so_snd);
    sowakeup(so, &so->so_rcv);
    DEVENTS(__log(LOG_DEBUG, "soisdisconnected(0x%p) called", so);)
//	soevent(so, FD_CLOSE);
}

/*
 * When an attempt at a new connection is noted on a socket
 * which accepts connections, sonewconn is called.  If the
 * connection is possible (subject to space constraints, etc.)
 * then we allocate a new structure, propoerly linked into the
 * data structure of the original socket, and return this.
 * Connstatus may be 0, or SO_ISCONFIRMING, or SO_ISCONNECTED.
 */
struct socket *
sonewconn(head, connstatus)
register struct socket *head;
int connstatus;
{
    register struct socket *so;
    int soqueue = connstatus ? 1 : 0;

    if(head->so_qlen + head->so_q0len > 3 * head->so_qlimit / 2)
        return ((struct socket *)0);
    MALLOC(so, struct socket *, sizeof(*so), M_SOCKET, M_DONTWAIT);
    if(so == NULL)
        return ((struct socket *)0);
    aligned_bzero_const((caddr_t)so, sizeof(*so));
    InitSemaphore(&so->so_rcv.sb_sem);
    InitSemaphore(&so->so_snd.sb_sem);
    so->so_type = head->so_type;
    so->so_options = head->so_options & ~ SO_ACCEPTCONN;
    so->so_linger = head->so_linger;
    so->so_state = head->so_state | SS_NOFDREF;
    so->so_proto = head->so_proto;
    so->so_timeo = head->so_timeo;
    so->so_pgid = head->so_pgid;
    so->so_eventmask = head->so_eventmask;
    (void) soreserve(so, head->so_snd.sb_hiwat, head->so_rcv.sb_hiwat);
    so->so_snd.sb_flags |= head->so_snd.sb_flags & SB_AUTOSIZE;
    so->so_rcv.sb_flags |= head->so_rcv.sb_flags & SB_AUTOSIZE;
    soqinsque(head, so, soqueue);
    if((*so->so_proto->pr_usrreq)(so, PRU_ATTACH,
                                  (struct mbuf *)0, (struct mbuf *)0, (struct mbuf *)0)) {
        (void) soqremque(so, soqueue);
        (void) bsd_free((caddr_t)so, M_SOCKET);
        return ((struct socket *)0);
    }
    so->so_proto->pr_domain->dom_refs++;    /* dropped in sofree() */
    if(connstatus) {
        sowakeup(head, &head->so_rcv);
//		soevent(head, FD_ACCEPT);
        wakeup((caddr_t)&head->so_timeo);
        so->so_state |= connstatus;
    }
    soevent(head, FD_ACCEPT);
    return (so);
}

void
soqinsque(head, so, q)
register struct socket *head, *so;
int q;
{

    register struct socket **prev;
    so->so_head = head;
    if(q == 0) {
        head->so_q0len++;
        so->so_q0 = 0;
        for(prev = &(head->so_q0); *prev;)
            prev = &((*prev)->so_q0);
    } else {
        head->so_qlen++;
        so->so_q = 0;
        for(prev = &(head->so_q); *prev;)
            prev = &((*prev)->so_q);
    }
    *prev = so;
}

int
soqremque(so, q)
register struct socket *so;
int q;
{
    register struct socket *head, *prev, *next;

    head = so->so_head;
    prev = head;
    for(;;) {
        next = q ? prev->so_q : prev->so_q0;
        if(next == so)
            break;
        if(next == 0)
            return (0);
        prev = next;
    }
    if(q == 0) {
        prev->so_q0 = next->so_q0;
        head->so_q0len--;
    } else {
        prev->so_q = next->so_q;
        head->so_qlen--;
    }
    next->so_q0 = next->so_q = 0;
    next->so_head = 0;
    return (1);
}

/*
 * Socantsendmore indicates that no more data will be sent on the
 * socket; it would normally be applied to a socket when the user
 * informs the system that no more data is to be sent, by the protocol
 * code (in case PRU_SHUTDOWN).  Socantrcvmore indicates that no more data
 * will be received, and will normally be applied to the socket by a
 * protocol when it detects that the peer will send no more data.
 * Data queued for reading in the socket may yet be read.
 */

void
socantsendmore(so)
struct socket *so;
{

    so->so_state |= SS_CANTSENDMORE;
    sowakeup(so, &so->so_snd);
    DEVENTS(__log(LOG_DEBUG, "socantsendmore(0x%p) called", so);)
}

void
socantrcvmore(so)
struct socket *so;
{

    so->so_state |= SS_CANTRCVMORE;
    sowakeup(so, &so->so_rcv);
    DEVENTS(__log(LOG_DEBUG, "socantrcvmore(0x%p) called", so);)
    soevent(so, FD_CLOSE);
}

/*
 * Socket select/wakeup routines.
 */

/*
 * Queue a process for a select on a socket buffer.
 */
void
sbselqueue(sb, w)
struct sockbuf *sb;
struct SocketWaiter *w;
{
    SOCKBUF_LOCK(sb);
    selenter(w, &sb->sb_sel);
    sb->sb_flags |= SB_SEL; /* notify us if something happens */
    SOCKBUF_UNLOCK(sb);
}

/*
 * Wait for data to arrive at/drain from a socket buffer.
 */
int
sbwait(sb, cp)
struct sockbuf *sb;
struct SocketBase *cp;
{
    int error;

    /*
     * The caller looked at the buffer under its lock and still has it:
     * the lock is let go only when this task is on the sleep queue, and
     * sowakeup() takes it before it looks at SB_WAIT.
     */
    SOCKBUF_LOCK(sb);
    sb->sb_flags |= SB_WAIT;
    error = tsleep_sem(cp, (caddr_t)&sb->sb_cc, netio,
                       (sb->sb_timeo.tv_sec || sb->sb_timeo.tv_usec) ?
                       &sb->sb_timeo : NULL, &sb->sb_sem);
    SOCKBUF_UNLOCK(sb);
    return (error);
}

/*
 * Take SB_LOCK of a sockbuf, waiting for whoever has it unless nowait;
 * return any error returned from sleep (EINTR), EWOULDBLOCK for nowait.
 */
int
sb_lock(sb, cp, nowait)
struct sockbuf *sb;
struct SocketBase *cp;
int nowait;
{
    int error = 0;

    SOCKBUF_LOCK(sb);
    while(sb->sb_flags & SB_LOCK) {
        if(nowait) {
            error = EWOULDBLOCK;
            break;
        }
        sb->sb_flags |= SB_WANT;
        if(error = tsleep_sem(cp, (caddr_t)&sb->sb_flags, netio, NULL, &sb->sb_sem))
            break;
    }
    if(error == 0)
        sb->sb_flags |= SB_LOCK;
    SOCKBUF_UNLOCK(sb);
    return (error);
}

/*
 * Wakeup processes waiting on a socket buffer.
 * Do asynchronous notification via SIGIO
 * if the socket has the SS_ASYNC flag set.
 */
void
sowakeup(so, sb)
register struct socket *so;
register struct sockbuf *sb;
{
#ifndef AMITCP
    struct proc *p;
#endif
    SOCKBUF_LOCK(sb);
    if(sb->sb_flags & SB_SEL) {
        sb->sb_flags &= ~SB_SEL; /* do not notify us any more */
        selwakeup(&sb->sb_sel);
    }
    if(sb->sb_flags & SB_WAIT) {
        sb->sb_flags &= ~SB_WAIT;
        wakeup((caddr_t)&sb->sb_cc);
    }
    SOCKBUF_UNLOCK(sb);
    if(so->so_state & SS_ASYNC) {
#ifdef AMITCP
        /* a shared base has no task to signal until one sets the mask */
        if(so->so_pgid && so->so_pgid->sigIOMask)
            Signal(so->so_pgid->sigIOTask, so->so_pgid->sigIOMask);
#else
        if(so->so_pgid < 0)
            gsignal(-so->so_pgid, SIGIO);
        else if(so->so_pgid > 0 && (p = pfind(so->so_pgid)) != 0)
            psignal(p, SIGIO);
#endif
    }
}

/* Wakeup processes with socket events notification */

void sorwakeup(struct socket *so)
{
    sowakeup(so, &so->so_rcv);
    soevent(so, FD_READ);
}

void sowwakeup(struct socket *so)
{
    sowakeup(so, &so->so_snd);
    if(so->so_state & SS_NBIO)
        soevent(so, FD_WRITE);
}

/* Queue an event for the socket */

void soevent(struct socket *so, u_long event)
{
    struct soevent *tse;
    struct soevent *se = NULL;
    if(so->so_pgid && ((so->so_state & (SS_ASYNC | SS_NOFDREF)) == SS_ASYNC)) {
        if(so->so_pgid->sigEventMask) {
            if(event & so->so_eventmask) {
                DEVENTS(__log(LOG_DEBUG, "Sending event 0x%08lx for socket 0x%p", event, so);)
                ObtainSemaphore(&so->so_pgid->EventLock);
                for(tse = (struct soevent *)so->so_pgid->EventList.mlh_Head; tse->node.mln_Succ;
                        tse = (struct soevent *)tse->node.mln_Succ) {
                    if(tse->socket == so) {
                        se = tse;
                        break;
                    }
                }
                if(se)
                    event |= se->events;
                else {
                    se = bsd_malloc(sizeof(struct soevent), NULL, NULL);
                    if(se) {
                        se->socket = so;
                        AddTail((struct List *)&so->so_pgid->EventList, (struct Node *)se);
                    }
                }
                if(se) {
                    se->events = event;
                    Signal(so->so_pgid->sigEventTask, so->so_pgid->sigEventMask);
                } else
                    __log(LOG_CRIT, "Unable to send socket event, out of memory");
                ReleaseSemaphore(&so->so_pgid->EventLock);
            }
        }
    }
}

/*
 * Socket buffer (struct sockbuf) utility routines.
 *
 * Each socket contains two socket buffers: one for sending data and
 * one for receiving data.  Each buffer contains a queue of mbufs,
 * information about the number of mbufs and amount of data in the
 * queue, and other fields allowing select() statements and notification
 * on data availability to be implemented.
 *
 * Data stored in a socket buffer is maintained as a list of records.
 * Each record is a list of mbufs chained together with the m_next
 * field.  Records are chained together with the m_nextpkt field. The upper
 * level routine soreceive() expects the following conventions to be
 * observed when placing information in the receive buffer:
 *
 * 1. If the protocol requires each message be preceded by the sender's
 *    name, then a record containing that name must be present before
 *    any associated data (mbuf's must be of type MT_SONAME).
 * 2. If the protocol supports the exchange of ``access rights'' (really
 *    just additional data associated with the message), and there are
 *    ``rights'' to be received, then a record containing this data
 *    should be present (mbuf's must be of type MT_RIGHTS).
 * 3. If a name or rights record exists, then it must be followed by
 *    a data record, perhaps of zero length.
 *
 * Before using a new socket structure it is first necessary to reserve
 * buffer space to the socket, by calling sbreserve().  This should commit
 * some of the available buffer space in the system buffer pool for the
 * socket (currently, it does nothing but enforce limits).  The space
 * should be released by calling sbrelease() when the socket is destroyed.
 */

int
soreserve(so, sndcc, rcvcc)
register struct socket *so;
u_long sndcc, rcvcc;
{

    /*
     * These are a protocol's default sizes, not a request of the
     * application's (SO_SNDBUF and SO_RCVBUF go to sbreserve() and may be
     * refused): one above what this machine's sb_max allows is brought down
     * to it. A default sized for a large machine - UDP's 266 KB receive
     * buffer against a 64 KB sb_max - otherwise failed here with ENOBUFS,
     * and no socket of that protocol could be created at all.
     */
    {
        u_long most = sb_max * mbconf.mclbytes / (MSIZE + mbconf.mclbytes);

        if(sndcc > most)
            sndcc = most;
        if(rcvcc > most)
            rcvcc = most;
    }
    if(sbreserve(&so->so_snd, sndcc) == 0)
        goto bad;
    if(sbreserve(&so->so_rcv, rcvcc) == 0)
        goto bad2;
    if(so->so_rcv.sb_lowat == 0)
        so->so_rcv.sb_lowat = 1;
    if(so->so_snd.sb_lowat == 0)
        so->so_snd.sb_lowat = mbconf.mclbytes;
    if(so->so_snd.sb_lowat > so->so_snd.sb_hiwat)
        so->so_snd.sb_lowat = so->so_snd.sb_hiwat;
    return (0);
bad2:
    sbrelease(&so->so_snd);
bad:
    return (ENOBUFS);
}

/*
 * Allot mbufs to a sockbuf.
 * Attempt to scale mbmax so that mbcnt doesn't become limiting
 * if buffering efficiency is near the normal case.
 */
int
sbreserve(sb, cc)
struct sockbuf *sb;
u_long cc;
{
    return (sbreserve_max(sb, cc, sb_max));
}

/*
 * sbreserve() under max in place of sb_max: TCP's buffer autosizing has
 * its own bound (tcp_autobuf_grow()), so that sb_max, which SO_SNDBUF and
 * SO_RCVBUF are checked against, need not be raised for every socket.
 */
static int
sbreserve_max_locked(sb, cc, max)
struct sockbuf *sb;
u_long cc;
u_long max;
{

    if(cc > max * mbconf.mclbytes / (MSIZE + mbconf.mclbytes))
        return (0);
    /*
     * Guard against a zero or absurdly small request. A misconfigured (or
     * unset) sendspace/recvspace tunable would otherwise produce a socket
     * buffer too small to hold even a single reasonable message, stalling
     * all I/O on the socket. Raise anything below a small workable floor of
     * two mbuf clusters up to that floor.
     */
    if(cc < 2 * mbconf.mclbytes)
        cc = 2 * mbconf.mclbytes;
    sb->sb_hiwat = cc;
    sb->sb_mbmax = MIN(cc * 2, max);
    if(sb->sb_lowat > sb->sb_hiwat)
        sb->sb_lowat = sb->sb_hiwat;
    return (1);
}

/*
 * Free mbufs held by a socket, and reserved mbuf space.
 */
static void
sbrelease_locked(sb)
struct sockbuf *sb;
{

    sbflush(sb);
    sb->sb_hiwat = sb->sb_mbmax = 0;
}

/*
 * Routines to add and remove
 * data from an mbuf queue.
 *
 * The routines sbappend() or sbappendrecord() are normally called to
 * append new mbufs to a socket buffer, after checking that adequate
 * space is available, comparing the function sbspace() with the amount
 * of data to be added.  sbappendrecord() differs from sbappend() in
 * that data supplied is treated as the beginning of a new record.
 * To place a sender's address, optional access rights, and data in a
 * socket receive buffer, sbappendaddr() should be used.  To place
 * access rights and data in a socket receive buffer, sbappendrights()
 * should be used.  In either case, the new data begins a new record.
 * Note that unlike sbappend() and sbappendrecord(), these routines check
 * for the caller that there will be enough space to store the data.
 * Each fails if there is not enough space, or if it cannot find mbufs
 * to store additional information in.
 *
 * Reliable protocols may use the socket send buffer to hold data
 * awaiting acknowledgement.  Data is normally copied from a socket
 * send buffer in a protocol with m_copy for output to a peer,
 * and then removing the data from the socket buffer with sbdrop()
 * or sbdroprecord() when the data is acknowledged by the peer.
 */

/*
 * Append mbuf chain m to the last record in the
 * socket buffer sb.  The additional space associated
 * the mbuf chain is recorded in sb.  Empty mbufs are
 * discarded and mbufs are compacted where possible.
 */
static void
sbappend_locked(sb, m)
struct sockbuf *sb;
struct mbuf *m;
{
    register struct mbuf *n;

    if(m == 0)
        return;
    SBLASTRECORDCHK(sb, "sbappend 1");
    SBLASTMBUFCHK(sb, "sbappend 1");
    /* the end of the last record, kept: the queue is not walked for it */
    if(n = sb->sb_lastrecord) {
#ifdef USE_M_EOR
        do {
            if(n->m_flags & M_EOR) {
                sbappendrecord(sb, m); /* XXXXXX!!!! */
                return;
            }
        } while(n->m_next && (n = n->m_next));
#else
        n = sb->sb_mbtail;
#endif
    }
    sbcompress(sb, m, n);
    /* into an empty buffer: what is there now is its one record */
    if(sb->sb_lastrecord == 0)
        sb->sb_lastrecord = sb->sb_mb;
    SBLASTRECORDCHK(sb, "sbappend 2");
    SBLASTMBUFCHK(sb, "sbappend 2");
}

#ifdef SOCKBUF_DEBUG
void
sbcheck(sb)
register struct sockbuf *sb;
{
    register struct mbuf *m;
    register int len = 0, mbcnt = 0;

    for(m = sb->sb_mb; m; m = m->m_next) {
        len += m->m_len;
        mbcnt += MSIZE;
        if(m->m_flags & M_EXT)
            mbcnt += m->m_ext.ext_size;
        if(m->m_nextpkt)
            panic("sbcheck nextpkt");
    }
    if(len != sb->sb_cc || mbcnt != sb->sb_mbcnt) {
        printf("cc %ld != %ld || mbcnt %ld != %ld\n", len, sb->sb_cc,
               mbcnt, sb->sb_mbcnt);
        panic("sbcheck");
    }
}

/* sb_lastrecord is the last record a walk of the queue finds. */
void
sblastrecordchk(sb, where)
struct sockbuf *sb;
const char *where;
{
    register struct mbuf *m = sb->sb_mb;

    while(m && m->m_nextpkt)
        m = m->m_nextpkt;
    if(m != sb->sb_lastrecord)
        panic("sblastrecordchk from %s: sb_mb %p sb_lastrecord %p last %p\n",
              where, sb->sb_mb, sb->sb_lastrecord, m);
}

/* sb_mbtail is the last mbuf of that record. */
void
sblastmbufchk(sb, where)
struct sockbuf *sb;
const char *where;
{
    register struct mbuf *m = sb->sb_mb;

    while(m && m->m_nextpkt)
        m = m->m_nextpkt;
    while(m && m->m_next)
        m = m->m_next;
    if(m != sb->sb_mbtail)
        panic("sblastmbufchk from %s: sb_mb %p sb_mbtail %p last %p\n",
              where, sb->sb_mb, sb->sb_mbtail, m);
}
#endif

/*
 * As above, except the mbuf chain
 * begins a new record.
 */
static void
sbappendrecord_locked(sb, m0)
register struct sockbuf *sb;
register struct mbuf *m0;
{
    register struct mbuf *m;

    if(m0 == 0)
        return;
    SBLASTRECORDCHK(sb, "sbappendrecord 1");
    /*
     * Put the first mbuf on the queue, after the last record.
     * Note this permits zero length records.
     */
    sballoc(sb, m0);
    if(m = sb->sb_lastrecord)
        m->m_nextpkt = m0;
    else
        sb->sb_mb = m0;
    sb->sb_lastrecord = m0;
    sb->sb_mbtail = m0;
    m = m0->m_next;
    m0->m_next = 0;
#ifdef USE_M_EOR
    if(m && (m0->m_flags & M_EOR)) {
        m0->m_flags &= ~M_EOR;
        m->m_flags |= M_EOR;
    }
#endif
    sbcompress(sb, m, m0);
    SBLASTRECORDCHK(sb, "sbappendrecord 2");
    SBLASTMBUFCHK(sb, "sbappendrecord 2");
}

/*
 * As above except that OOB data
 * is inserted at the beginning of the sockbuf,
 * but after any other OOB data.
 */
static void
sbinsertoob_locked(sb, m0)
register struct sockbuf *sb;
register struct mbuf *m0;
{
    register struct mbuf *m;
    register struct mbuf **mp;
    struct mbuf *tail;
    int last;

    if(m0 == 0)
        return;
    SBLASTRECORDCHK(sb, "sbinsertoob 1");
    for(mp = &sb->sb_mb; m = *mp; mp = &((*mp)->m_nextpkt)) {
again:
        switch(m->m_type) {

        case MT_OOBDATA:
            continue;		/* WANT next train */

        case MT_CONTROL:
            if(m = m->m_next)
                goto again;	/* inspect THIS train further */
        }
        break;
    }
    /*
     * Put the first mbuf on the queue.
     * Note this permits zero length records.
     */
    sballoc(sb, m0);
    m0->m_nextpkt = *mp;
    /*
     * After every record there is, it is the new last one. Before one,
     * the buffer's last mbuf stays what it is, whatever sbcompress()
     * links into this record.
     */
    last = (*mp == 0);
    tail = sb->sb_mbtail;
    if(last) {
        sb->sb_lastrecord = m0;
        sb->sb_mbtail = m0;
    }
    *mp = m0;
    m = m0->m_next;
    m0->m_next = 0;
#ifdef USE_M_EOR
    if(m && (m0->m_flags & M_EOR)) {
        m0->m_flags &= ~M_EOR;
        m->m_flags |= M_EOR;
    }
#endif
    sbcompress(sb, m, m0);
    if(!last)
        sb->sb_mbtail = tail;
    SBLASTRECORDCHK(sb, "sbinsertoob 2");
    SBLASTMBUFCHK(sb, "sbinsertoob 2");
}

/*
 * Append address and data, and optionally, control (ancillary) data
 * to the receive queue of a socket.  If present,
 * m0 must include a packet header with total length.
 * Returns 0 if no space in sockbuf or insufficient mbufs.
 */
static int
sbappendaddr_locked(sb, asa, m0, control)
register struct sockbuf *sb;
struct sockaddr *asa;
struct mbuf *m0, *control;
{
    register struct mbuf *m, *n;
    int space = asa->sa_len;

    if(m0 && (m0->m_flags & M_PKTHDR) == 0)
        panic("sbappendaddr");
    if(m0)
        space += m0->m_pkthdr.len;
    for(n = control; n; n = n->m_next) {
        space += n->m_len;
        if(n->m_next == 0)	/* keep pointer to last control buf */
            break;
    }
    if(space > sbspace(sb))
        return (0);
    if(asa->sa_len > MLEN)
        return (0);
    MGET(m, M_DONTWAIT, MT_SONAME);
    if(m == 0)
        return (0);
    m->m_len = asa->sa_len;
    aligned_bcopy((caddr_t)asa, mtod(m, caddr_t), asa->sa_len);
    if(n)
        n->m_next = m0;		/* concatenate data to control */
    else
        control = m0;
    m->m_next = control;
    SBLASTRECORDCHK(sb, "sbappendaddr 1");
    for(n = m; n->m_next; n = n->m_next)
        sballoc(sb, n);
    sballoc(sb, n);
    /* a new last record, n its last mbuf */
    if(sb->sb_lastrecord)
        sb->sb_lastrecord->m_nextpkt = m;
    else
        sb->sb_mb = m;
    sb->sb_lastrecord = m;
    sb->sb_mbtail = n;
    SBLASTRECORDCHK(sb, "sbappendaddr 2");
    SBLASTMBUFCHK(sb, "sbappendaddr 2");
    return (1);
}

static int
sbappendcontrol_locked(sb, m0, control)
struct sockbuf *sb;
struct mbuf *control, *m0;
{
    register struct mbuf *m, *n;
    int space = 0;

    if(control == 0)
        panic("sbappendcontrol");
    for(m = control; ; m = m->m_next) {
        space += m->m_len;
        if(m->m_next == 0)
            break;
    }
    n = m;			/* save pointer to last control buffer */
    for(m = m0; m; m = m->m_next)
        space += m->m_len;
    if(space > sbspace(sb))
        return (0);
    n->m_next = m0;			/* concatenate data to control */
    SBLASTRECORDCHK(sb, "sbappendcontrol 1");
    for(m = control; m->m_next; m = m->m_next)
        sballoc(sb, m);
    sballoc(sb, m);
    /* a new last record, m its last mbuf */
    if(sb->sb_lastrecord)
        sb->sb_lastrecord->m_nextpkt = control;
    else
        sb->sb_mb = control;
    sb->sb_lastrecord = control;
    sb->sb_mbtail = m;
    SBLASTRECORDCHK(sb, "sbappendcontrol 2");
    SBLASTMBUFCHK(sb, "sbappendcontrol 2");
    return (1);
}

/*
 * Create a control mbuf holding one control message - a cmsghdr of the given
 * level and type followed by size bytes from p - for a protocol to hand to
 * sbappendaddr() with a datagram. The data starts at CMSG_DATA(), which on
 * an LP64 target lies past padding after the header, so cmsg_len is
 * CMSG_LEN(size), and the mbuf holds CMSG_SPACE(size) so the next message in
 * a chain starts aligned, as 4.4BSD-Lite's sbcreatecontrol(). Returns NULL
 * when no mbuf is free or the message does not fit in one.
 */
struct mbuf *
sbcreatecontrol(caddr_t p, int size, int type, int level)
{
    struct cmsghdr *cp;
    struct mbuf *m;

    if(CMSG_SPACE((u_int)size) > MLEN)
        return ((struct mbuf *)NULL);
    if((m = m_get(M_DONTWAIT, MT_CONTROL)) == NULL)
        return ((struct mbuf *)NULL);
    cp = mtod(m, struct cmsghdr *);
    bzero(cp, CMSG_SPACE((u_int)size));
    if(size)
        bcopy(p, CMSG_DATA(cp), size);
    m->m_len = CMSG_SPACE((u_int)size);
    cp->cmsg_len = CMSG_LEN((u_int)size);
    cp->cmsg_level = level;
    cp->cmsg_type = type;
    return (m);
}

/*
 * The receive time of a datagram for a socket that asked with SO_TIMESTAMP,
 * as a control mbuf, or NULL (FreeBSD's SO_TIMESTAMP and SO_TS_CLOCK).
 * Called as the datagram is handed to the socket, before it waits in the
 * buffer; the clock is read once, of the kind so_ts_clock names:
 * - SO_TS_REALTIME_MICRO: SCM_TIMESTAMP, a struct timeval - the C
 *   runtime's timespec_get(TIME_UTC), which is the time posixc's
 *   gettimeofday() gives (the system time from 1970, in UTC by the
 *   locale's offset at that moment), so the stack keeps no conversion of
 *   its own;
 * - SO_TS_MONOTONIC: SCM_MONOTONIC, a struct timespec - timer.device's
 *   GetUpTime(), which is posixc's CLOCK_MONOTONIC.
 */
struct mbuf *
sbcreatetimestamp(struct socket *so)
{
    struct timespec ts;
    struct timeval tv;

    if(!(so->so_options & SO_TIMESTAMP))
        return NULL;
    if(so->so_ts_clock == SO_TS_MONOTONIC) {
        GetUpTime(&tv);
        ts.tv_sec = tv.tv_sec;
        ts.tv_nsec = (long)tv.tv_usec * 1000;
        return sbcreatecontrol((caddr_t)&ts, sizeof(ts), SCM_MONOTONIC, SOL_SOCKET);
    }
    if(timespec_get(&ts, TIME_UTC) != TIME_UTC)
        return NULL;
    tv.tv_sec = ts.tv_sec;
    tv.tv_usec = ts.tv_nsec / 1000;
    return sbcreatecontrol((caddr_t)&tv, sizeof(tv), SCM_TIMESTAMP, SOL_SOCKET);
}

/*
 * Compress mbuf chain m into the socket
 * buffer sb following mbuf n.  If n
 * is null, the buffer is presumed empty.
 * The last mbuf linked becomes sb_mbtail: n is the end of the buffer's
 * last record for every caller but sbinsertoob(), which puts sb_mbtail
 * back when the record it filled is not the last.
 */
void
sbcompress(sb, m, n)
register struct sockbuf *sb;
register struct mbuf *m, *n;
{
#ifdef USE_M_EOR
    register int eor = 0;
#endif
    register struct mbuf *o;

    while(m) {
#ifdef USE_M_EOR
        eor |= m->m_flags & M_EOR;
#endif
        if(m->m_len == 0 &&
                (
#ifdef USE_M_EOR
                    eor == 0 ||
#endif
                    (((o = m->m_next) || (o = n)) &&
                     o->m_type == m->m_type))) {
            m = m_free(m);
            continue;
        }
        if(n && (n->m_flags & (M_EXT
#ifdef USE_M_EOR
                               |	M_EOR
#endif
                              )) == 0 &&
                (n->m_data + n->m_len + m->m_len) < &n->m_dat[MLEN] &&
                n->m_type == m->m_type) {
            bcopy(mtod(m, caddr_t), mtod(n, caddr_t) + n->m_len,
                  (unsigned)m->m_len);
            n->m_len += m->m_len;
            sb->sb_cc += m->m_len;
            m = m_free(m);
            continue;
        }
        if(n)
            n->m_next = m;
        else
            sb->sb_mb = m;
        sb->sb_mbtail = m;
        sballoc(sb, m);
        n = m;
#ifdef USE_M_EOR
        m->m_flags &= ~M_EOR;
#endif
        m = m->m_next;
        n->m_next = 0;
    }
#ifdef USE_M_EOR
    if(eor) {
        if(n)
            n->m_flags |= eor;
        else
            printf("semi-panic: sbcompress\n");
    }
#endif
}

/*
 * Free all mbufs in a sockbuf.
 * Check that all resources are reclaimed.
 */
static void
sbflush_locked(sb)
register struct sockbuf *sb;
{

    if(sb->sb_flags & SB_LOCK)
        panic("sbflush");
    while(sb->sb_mbcnt)
        sbdrop(sb, (int)sb->sb_cc);
    if(sb->sb_cc || sb->sb_mb)
        panic("sbflush 2");
}

/*
 * Drop data from (the front of) a sockbuf.
 */
static void
sbdrop_locked(sb, len)
register struct sockbuf *sb;
register int len;
{
    register struct mbuf *m, *mn;
    struct mbuf *next;

    next = (m = sb->sb_mb) ? m->m_nextpkt : 0;
    while(len > 0) {
        if(m == 0) {
            if(next == 0)
                panic("sbdrop");
            m = next;
            next = m->m_nextpkt;
            continue;
        }
        if(m->m_len > len) {
            m->m_len -= len;
            m->m_data += len;
            sb->sb_cc -= len;
            break;
        }
        len -= m->m_len;
        sbfree(sb, m);
        MFREE(m, mn);
        m = mn;
    }
    while(m && m->m_len == 0) {
        sbfree(sb, m);
        MFREE(m, mn);
        m = mn;
    }
    if(m) {
        sb->sb_mb = m;
        m->m_nextpkt = next;
    } else
        sb->sb_mb = next;
    /*
     * Nothing left: no last record or mbuf either. Part of the last
     * record dropped: what is left of it is where that record begins.
     */
    m = sb->sb_mb;
    if(m == 0) {
        sb->sb_mbtail = 0;
        sb->sb_lastrecord = 0;
    } else if(m->m_nextpkt == 0)
        sb->sb_lastrecord = m;
    SBLASTRECORDCHK(sb, "sbdrop");
    SBLASTMBUFCHK(sb, "sbdrop");
}

/*
 * Drop a record off the front of a sockbuf
 * and move the next record to the front.
 */
static void
sbdroprecord_locked(sb)
register struct sockbuf *sb;
{
    register struct mbuf *m, *mn;

    m = sb->sb_mb;
    if(m) {
        sb->sb_mb = m->m_nextpkt;
        do {
            sbfree(sb, m);
            MFREE(m, mn);
        } while(m = mn);
    }
    SB_EMPTY_FIXUP(sb);
    SBLASTRECORDCHK(sb, "sbdroprecord");
    SBLASTMBUFCHK(sb, "sbdroprecord");
}

/*
 * What the rest of the stack calls: each of the routines above with the
 * buffer's lock held (sys/socketvar.h). A caller that has the lock
 * already takes it once more here.
 */
void
sbappend(struct sockbuf *sb, struct mbuf *m)
{
    SOCKBUF_LOCK(sb);
    sbappend_locked(sb, m);
    SOCKBUF_UNLOCK(sb);
}

void
sbappendrecord(struct sockbuf *sb, struct mbuf *m0)
{
    SOCKBUF_LOCK(sb);
    sbappendrecord_locked(sb, m0);
    SOCKBUF_UNLOCK(sb);
}

void
sbinsertoob(struct sockbuf *sb, struct mbuf *m0)
{
    SOCKBUF_LOCK(sb);
    sbinsertoob_locked(sb, m0);
    SOCKBUF_UNLOCK(sb);
}

int
sbappendaddr(struct sockbuf *sb, struct sockaddr *asa, struct mbuf *m0, struct mbuf *control)
{
    int r;

    SOCKBUF_LOCK(sb);
    r = sbappendaddr_locked(sb, asa, m0, control);
    SOCKBUF_UNLOCK(sb);
    return (r);
}

int
sbappendcontrol(struct sockbuf *sb, struct mbuf *m0, struct mbuf *control)
{
    int r;

    SOCKBUF_LOCK(sb);
    r = sbappendcontrol_locked(sb, m0, control);
    SOCKBUF_UNLOCK(sb);
    return (r);
}

void
sbflush(struct sockbuf *sb)
{
    SOCKBUF_LOCK(sb);
    sbflush_locked(sb);
    SOCKBUF_UNLOCK(sb);
}

void
sbdrop(struct sockbuf *sb, int len)
{
    SOCKBUF_LOCK(sb);
    sbdrop_locked(sb, len);
    SOCKBUF_UNLOCK(sb);
}

void
sbdroprecord(struct sockbuf *sb)
{
    SOCKBUF_LOCK(sb);
    sbdroprecord_locked(sb);
    SOCKBUF_UNLOCK(sb);
}

int
sbreserve_max(struct sockbuf *sb, u_long cc, u_long max)
{
    int r;

    SOCKBUF_LOCK(sb);
    r = sbreserve_max_locked(sb, cc, max);
    SOCKBUF_UNLOCK(sb);
    return (r);
}

void
sbrelease(struct sockbuf *sb)
{
    SOCKBUF_LOCK(sb);
    sbrelease_locked(sb);
    SOCKBUF_UNLOCK(sb);
}
