/*
 * Copyright (C) 1985, 1989 Regents of the University of California.
 * All rights reserved.
 * Copyright (C) 2005-2026 The AROS Dev Team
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

 */

#if defined(LIBC_SCCS) && !defined(lint)
static char sccsid[] = "@(#)res_send.c	6.27 (Berkeley) 2/24/91";
#endif /* LIBC_SCCS and not lint */

/*
 * Send query to name server and wait for reply.
 */

#include <conf.h>

#include <sys/param.h>
#include <sys/systm.h>
#include <sys/malloc.h>
#include <sys/time.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <sys/errno.h>

#include <arpa/nameser.h>
#include <api/resolv.h>
#include <kern/amiga_includes.h>
#include <api/apicalls.h>
#include <api/amiga_api.h>
#include <kern/amiga_subr.h>
#include <kern/amiga_netdb.h>
#include <stdio.h>

#include <net/netcore_map.h>        /* always the last include */

#ifndef AMITCP /* AmiTCP has this in the SocketBase */
static int res_sock = -1;	/* socket used for communications */
#endif

#ifndef FD_SET
#define	NFDBITS		32
#define	FD_SETSIZE	32
#define	FD_SET(n, p)	((p)->fds_bits[(n)/NFDBITS] |= (1 << ((n) % NFDBITS)))
#define	FD_CLR(n, p)	((p)->fds_bits[(n)/NFDBITS] &= ~(1 << ((n) % NFDBITS)))
#define	FD_ISSET(n, p)	((p)->fds_bits[(n)/NFDBITS] & (1 << ((n) % NFDBITS)))
#define FD_ZERO(p)	bzero((char *)(p), sizeof(*(p)))
#endif

extern const char *const __sys_errlist[];
#define Perror(string) Printf("%s: %s\n", string, __sys_errlist[readErrnoValue(libPtr)])

/*
 * The name at p, of labels and not compressed, against the one at q, whatever
 * the case of its letters (RFC 1035 section 2.3.3; some servers give them
 * back as asked, some not). The length of both, 0 if they differ or run
 * beyond an end.
 */
static int
res_nameeq(const u_char *p, const u_char *pe, const u_char *q, const u_char *qe)
{
    const u_char *start = p;
    int l, c, d;

    do {
        if(p >= pe || q >= qe || *p != *q || (*p & INDIR_MASK) != 0)
            return 0;
        l = *p;
        if(l >= pe - p || l >= qe - q)
            return 0;
        p++, q++;
        for(c = l; c > 0; c--, p++, q++) {
            d = *p ^ *q;
            if(d != 0 && (d != 0x20 || (*p | 0x20) < 'a' || (*p | 0x20) > 'z'))
                return 0;
        }
    } while(l != 0);
    return p - start;
}

/*
 * Whether answer is one to query: RFC 5452 section 9.1 wants the ID, and the
 * name, the class and the type asked for (the addresses and ports are the
 * connected socket's to match). A datagram that is none is not a reply of any
 * kind, whatever it says.
 */
static int
res_isanswer(const char *query, int qlen, const char *answer, int alen)
{
    const HEADER *qh = (const HEADER *)query, *ah = (const HEADER *)answer;
    const u_char *q = (const u_char *)query, *a = (const u_char *)answer;
    int n;

    if(alen < (int)sizeof(HEADER) || ah->id != qh->id || !ah->qr ||
            ah->opcode != qh->opcode || ah->qdcount != qh->qdcount)
        return 0;
    if(ntohs(qh->qdcount) != 1)                 /* nothing asked by name */
        return 1;
    n = res_nameeq(q + sizeof(HEADER), q + qlen, a + sizeof(HEADER), a + alen);
    return n > 0 && qlen - (int)sizeof(HEADER) >= n + QFIXEDSZ &&
           alen - (int)sizeof(HEADER) >= n + QFIXEDSZ &&
           bcmp(q + sizeof(HEADER) + n, a + sizeof(HEADER) + n, QFIXEDSZ) == 0;
}

int
res_send(struct SocketBase 	*libPtr,
         const char 		*buf,
         int			buflen,
         char 			*answer,
         int 			anslen)
{
    register int n;
    int try, v_circuit, resplen, nscount;
    int gotsomewhere = 0, connected = 0;
    int connreset = 0;
    u_short len;
    char *cp;
    fd_set dsmask;
    struct timeval timeout;
    struct sockaddr_storage *ns;   /* current nameserver (AF_INET or AF_INET6) */
    socklen_t hlen;                /* length of the sockaddr ns points at */
    int sock_af = AF_UNSPEC;       /* family res_sock was opened for */
    HEADER *anhp = (HEADER *) answer;
    u_char terrno = ETIMEDOUT;
#define JUNK_SIZE 512
    char junk[JUNK_SIZE]; /* buffer for trash data */

#if defined(__AROS__)
    D(bug("[AROSTCP](res_send.c) res_send()\n"));
    D(bug("[AROSTCP](res_send.c) res_send: using socket %d\n", res_sock));
#endif

#ifdef RES_DEBUG
    printf("res_send()\n");
    __p_query(buf, libPtr);
#endif /* RES_DEBUG */

    v_circuit = (_res.options & RES_USEVC) || buflen > PACKETSZ;
    /*
     * Send request, RETRY times, or until successful
     */
    for(try = 0;
                try < _res.retry;
                    try++) {
#if defined(__AROS__)
                    D(bug("[AROSTCP](res_send.c) res_send: Attempt %d\n", try));
#endif
                    nscount = 0;
                    DRES(Printf("Retry #%ld\n", (long)try);)
                    for(ns = _res.nsaddr_list; ns->ss_family; ns++) {
                        nscount++;
                        /* ns is a fully-formed sockaddr (family + port + addr);
                         * pick the matching length for connect(). */
                        hlen = (ns->ss_family == AF_INET6)
                                   ? sizeof(struct sockaddr_in6)
                                   : sizeof(struct sockaddr_in);
#if defined(__AROS__)
                        D(bug("[AROSTCP](res_send.c) res_send: Querying server #%ld (family %d)\n",
                              (long)nscount, (int)ns->ss_family));
#endif

#ifdef RES_DEBUG
                        Printf("Querying server #%ld (family %d)\n", (long)nscount,
                               (int)ns->ss_family);
#endif /* RES_DEBUG */
usevc:
                        if(v_circuit) {
#if defined(__AROS__)
                            D(bug("[AROSTCP](res_send.c) res_send: Using v_circuit\n"));
#endif
                            int truncated = 0;

                            /*
                             * Use virtual circuit;
                             * at most one attempt per server.
                             */
                            try = _res.retry;
                            /* A socket left open from a server of a different
                             * family cannot reach this one; drop it first. */
                            if(res_sock >= 0 && sock_af != (int)ns->ss_family) {
                                (void) __CloseSocket(res_sock, libPtr);
                                res_sock = -1;
                            }
                            if(res_sock < 0) {
                                res_sock = __socket(ns->ss_family, SOCK_STREAM, 0, libPtr);
                                if(res_sock < 0) {
#if defined(__AROS__)
                                    D(bug("[AROSTCP](res_send.c) res_send: Failed to create socket!!\n"));
                                    terrno = readErrnoValue(libPtr);
#endif
#ifdef RES_DEBUG
                                    Perror("socket (vc)");
#endif /* RES_DEBUG */
                                    continue;
                                }
                                sock_af = ns->ss_family;
#if defined(__AROS__)
                                D(bug("[AROSTCP](res_send.c) res_send: created socket %d\n", res_sock));
#endif
                                if(__connect(res_sock,
                                             (struct sockaddr *)ns,
                                             hlen, libPtr) < 0) {
#if defined(__AROS__)
                                    D(bug("[AROSTCP](res_send.c) res_send: Failed to connect\n"));
#endif
                                    terrno = readErrnoValue(libPtr);
#ifdef RES_DEBUG
                                    Perror("connect (vc)");
#endif /* RES_DEBUG */
                                    (void) __CloseSocket(res_sock, libPtr);
                                    res_sock = -1;
                                    continue;
                                }
                            }
                            /*
                             * Send length & message
                             */
                            len = htons((u_short)buflen);
                            if((__send(res_sock, (char *)&len, sizeof(len), 0, libPtr)
                                    != sizeof(len)) ||
                                    ((__send(res_sock, (char *)buf, buflen, 0, libPtr)
                                      != buflen))) {
#if defined(__AROS__)
                                D(bug("[AROSTCP](res_send.c) res_send: Failed sending query\n"));
#endif
                                terrno = readErrnoValue(libPtr);
#ifdef RES_DEBUG
                                Perror("write(vc)");
#endif /* RES_DEBUG */
                                (void) __CloseSocket(res_sock, libPtr);
                                res_sock = -1;
                                continue;
                            }
                            /*
                             * Receive length & response
                             */
                            cp = answer;
                            len = sizeof(short);
                            while(len != 0 &&
                                    (n = __recv(res_sock,
                                                (char *)cp, (int)len, 0, libPtr)) > 0) {
                                cp += n;
                                len -= n;
                            }
                            if(n <= 0) {
                                terrno = readErrnoValue(libPtr);
#if defined(__AROS__)
                                D(bug("[AROSTCP](res_send.c) res_send: Failed receiving response\n"));
#endif
#ifdef RES_DEBUG
                                Perror("read (vc)");
#endif /* RES_DEBUG */
                                (void) __CloseSocket(res_sock, libPtr);
                                res_sock = -1;
                                /*
                                 * A long running process might get its TCP
                                 * connection reset if the remote server was
                                 * restarted.  Requery the server instead of
                                 * trying a new one.  When there is only one
                                 * server, this means that a query might work
                                 * instead of failing.  We only allow one reset
                                 * per query to prevent looping.
                                 */
                                if(terrno == ECONNRESET && !connreset) {
                                    connreset = 1;
                                    ns--;
                                }
                                continue;
                            }
                            cp = answer;
                            if((resplen = ntohs(*(u_short *)cp)) > anslen) {
#if defined(__AROS__)
                                D(bug("[AROSTCP](res_send.c) res_send: Truncated response\n"));
#endif
#ifdef RES_DEBUG
                                Printf("response truncated\n");
#endif /* RES_DEBUG */
                                len = anslen;
                                truncated = 1;
                            } else
                                len = resplen;
                            while(len != 0 &&
                                    (n = __recv(res_sock,
                                                (char *)cp, (int)len, 0, libPtr)) > 0) {
                                cp += n;
                                len -= n;
                            }
                            if(n <= 0) {
#if defined(__AROS__)
                                D(bug("[AROSTCP](res_send.c) res_send: Error receiving response\n"));
#endif
                                terrno = readErrnoValue(libPtr);
#ifdef RES_DEBUG
                                Perror("read (vc)");
#endif /* RES_DEBUG */
                                (void) __CloseSocket(res_sock, libPtr);
                                res_sock = -1;
                                continue;
                            }
                            if(truncated) {
                                /*
                                 * Flush rest of answer
                                 * so connection stays in synch.
                                 */
                                anhp->tc = 1;
                                len = resplen - anslen;
                                while(len != 0) {
                                    n = (len > JUNK_SIZE ? JUNK_SIZE : len);
                                    if((n = __recv(res_sock,
                                                   junk, n, 0, libPtr)) > 0)
                                        len -= n;
                                    else
                                        break;
                                }
                            }
                            if(!res_isanswer(buf, buflen, answer,
                                             truncated ? anslen : resplen)) {
                                (void) __CloseSocket(res_sock, libPtr);
                                res_sock = -1;
                                continue;
                            }
                        } else {
#if defined(__AROS__)
                            D(bug("[AROSTCP](res_send.c) res_send: Using datagrams\n"));
#endif
                            /*
                             * Use datagrams.
                             * Close and reopen for each query to randomize
                             * the source port (DNS source port randomization,
                             * mitigates cache poisoning per RFC 5452).
                             */
                            if(res_sock >= 0) {
                                (void) __CloseSocket(res_sock, libPtr);
                                res_sock = -1;
                                connected = 0;
                            }
                            res_sock = __socket(ns->ss_family, SOCK_DGRAM, 0, libPtr);
                            if(res_sock < 0) {
#if defined(__AROS__)
                                D(bug("[AROSTCP](res_send.c) res_send: Failed to create socket\n"));
#endif
                                terrno = readErrnoValue(libPtr);
#ifdef RES_DEBUG
                                Perror("socket (dg)");
#endif /* RES_DEBUG */
                                continue;
                            }
                            sock_af = ns->ss_family;
                            /*
                             * I'm tired of answering this question, so:
                             * On a 4.3BSD+ machine (client and server,
                             * actually), sending to a nameserver datagram
                             * port with no nameserver will cause an
                             * ICMP port unreachable message to be returned.
                             * If our datagram socket is "connected" to the
                             * server, we get an ECONNREFUSED error on the next
                             * socket operation, and select returns if the
                             * error message is received.  We can thus detect
                             * the absence of a nameserver without timing out.
                             * If we have sent queries to at least two servers,
                             * however, we don't want to remain connected,
                             * as we wish to receive answers from the first
                             * server to respond.
                             */
                            /*
                             * Always connect the datagram socket to the
                             * queried nameserver before sending.  A fresh
                             * socket is created for every query (for the
                             * source-port randomization above) and each query
                             * is directed at exactly one server, so there is
                             * never a need to stay unconnected in order to hear
                             * from a second server on the same socket.
                             *
                             * Connecting makes the kernel discard any reply
                             * whose source address or port does not match the
                             * queried server.  This source-filters the
                             * __recv() below and closes a DNS response-spoofing
                             * exposure that an unconnected receive would leave
                             * open, while still letting ECONNREFUSED surface a
                             * dead nameserver without waiting for the timeout.
                             */
                            if(connected == 0) {
                                if(__connect(res_sock,
                                             (struct sockaddr *)ns,
                                             hlen,
                                             libPtr) < 0) {
#if defined(__AROS__)
                                    D(bug("[AROSTCP](res_send.c) res_send: Error connecting\n"));
#endif
#ifdef RES_DEBUG
                                    Perror("connect (dg)");
#endif /* RES_DEBUG */
                                    continue;
                                }
                                connected = 1;
                            }
                            if(__send(res_sock,
                                      buf, buflen, 0, libPtr) != buflen) {
#if defined(__AROS__)
                                D(bug("[AROSTCP](res_send.c) res_send: Error sending\n"));
#endif
#ifdef RES_DEBUG
                                Perror("send (dg)");
#endif /* RES_DEBUG */
                                continue;
                            }

                            /*
                             * Wait for reply
                             */
                            timeout.tv_sec = (_res.retrans << try);
                            if(try > 0)
                                    timeout.tv_sec /= nscount;
                            if(timeout.tv_sec <= 0)
                                timeout.tv_sec = 1;
                            timeout.tv_usec = 0;
wait:
                            FD_ZERO(&dsmask);
                            FD_SET(res_sock, &dsmask);
                            n = __WaitSelect(res_sock + 1, &dsmask, NULL,
                                             NULL, &timeout, NULL, libPtr);
                            if(n < 0) {
#if defined(__AROS__)
                                D(bug("[AROSTCP](res_send.c) res_send: [__WaitSelect] Error\n"));
#endif
#ifdef RES_DEBUG
                                Perror("select");
#endif /* RES_DEBUG */

                                terrno = readErrnoValue(libPtr);
                                if(terrno == EINTR) {
#if defined(__AROS__)
                                    D(bug("[AROSTCP](res_send.c) res_send: closing socket\n"));
#endif
                                    __CloseSocket(res_sock, libPtr);
                                    res_sock = -1;
                                    return (-1);
                                }
                                continue;
                            }
                            if(n == 0) {
                                /*
                                 * timeout
                                 */
#if defined(__AROS__)
                                D(bug("[AROSTCP](res_send.c) res_send: Timeout!\n"));
#endif
#ifdef RES_DEBUG
                                Printf("timeout\n");
#endif /* RES_DEBUG */
#if 1 || BSD >= 43
                                gotsomewhere = 1;
#endif
                                continue;
                            }
                            if((resplen = __recv(res_sock,
                                                 answer, anslen, 0, libPtr)) <= 0) {
#if defined(__AROS__)
                                D(bug("[AROSTCP](res_send.c) res_send: Error receiving\n"));
#endif
#ifdef RES_DEBUG
                                Perror("recv (dg)");
#endif /* RES_DEBUG */
                                continue;
                            }
                            gotsomewhere = 1;
                            if(!res_isanswer(buf, buflen, answer, resplen)) {
                                /*
                                 * response from old query, or one forged:
                                 * ignore it
                                 */
#ifdef RES_DEBUG
                                Printf("old answer:\n");
                                __p_query(answer, libPtr);
#endif /* RES_DEBUG */
                                goto wait;
                            }
                            if(!(_res.options & RES_IGNTC) && anhp->tc) {
                                /*
                                 * get rest of answer;
                                 * use TCP with same server.
                                 */
#if defined(__AROS__)
                                D(bug("[AROSTCP](res_send.c) res_send: Response is truncated\n"));
#endif
#ifdef RES_DEBUG
                                Printf("truncated answer\n");
#endif /* RES_DEBUG */
                                (void)__CloseSocket(res_sock, libPtr);
                                res_sock = -1;
                                v_circuit = 1;
                                goto usevc;
                            }
                        }

#if defined(__AROS__)
                        D(bug("[AROSTCP](res_send.c) res_send: Received answer\n"));
#endif

#ifdef RES_DEBUG
                        Printf("got answer:\n");
                        __p_query(answer, libPtr);
#endif /* RES_DEBUG */
                        /*
                         * If using virtual circuits, we assume that the first server
                         * is preferred * over the rest (i.e. it is on the local
                         * machine) and only keep that one open.
                         * If we have temporarily opened a virtual circuit,
                         * or if we haven't been asked to keep a socket open,
                         * close the socket.
                         */
                        if((v_circuit &&
                                ((_res.options & RES_USEVC) == 0 || ns->ss_family != 0)) ||
                                (_res.options & RES_STAYOPEN) == 0) {
#if defined(__AROS__)
                            D(bug("[AROSTCP](res_send.c) res_send: Closing socket\n"));
#endif
                            (void) __CloseSocket(res_sock, libPtr);
                            res_sock = -1;
                        }
                        return (resplen);
                    }
                }
    if(res_sock >= 0) {
#if defined(__AROS__)
        D(bug("[AROSTCP](res_send.c) res_send: Closing open socket\n"));
#endif
        (void) __CloseSocket(res_sock, libPtr);
        res_sock = -1;
    }

    if(v_circuit == 0) {
        if(gotsomewhere == 0) {
#if defined(__AROS__)
            D(bug("[AROSTCP](res_send.c) res_send: No NAMESERVERs Found!\n"));
#endif
            writeErrnoValue(libPtr, ECONNREFUSED); /* no nameservers found */
        } else {
#if defined(__AROS__)
            D(bug("[AROSTCP](res_send.c) res_send: No Response!\n"));
#endif
            writeErrnoValue(libPtr, ETIMEDOUT);	   /* no answer obtained */
        }
    } else writeErrnoValue(libPtr, terrno);

#if defined(__AROS__)
    D(bug("[AROSTCP](res_send.c) res_send: Finished\n"));
#endif

    DRES(Perror("res_send()");)
    return (-1);
}

/*
 * This routine is for closing the socket if a virtual circuit is used and
 * the program wants to close it.  This provides support for endhostent()
 * which expects to close the socket.
 *
 * This routine is not expected to be user visible.
 */
void
_res_close(struct SocketBase *libPtr)
{
#if defined(__AROS__)
    D(bug("[AROSTCP](res_send.c) _res_close()\n"));
#endif
    if(res_sock != -1) {
#if defined(__AROS__)
        D(bug("[AROSTCP](res_send.c) _res_close: Closing socket\n"));
#endif
        (void) __CloseSocket(res_sock, libPtr);
        res_sock = -1;
    }
}
