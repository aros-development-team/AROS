/*
 * Copyright (C) 1993 AmiTCP/IP Group, <amitcp-group@hut.fi>
 *                    Helsinki University of Technology, Finland.
 *                    All rights reserved.
 * Copyright (C) 2005-2026 The AROS Dev Team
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
 * Copyright (C) 1982, 1986 Regents of the University of California.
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
 *	@(#)if_loop.c	7.13 (Berkeley) 4/26/91
 */

/*
 * Loopback interface driver for protocol testing and timing.
 */

#include <conf.h>

#include <sys/param.h>
#include <sys/systm.h>
#include <sys/mbuf.h>
#include <sys/socket.h>
#include <sys/errno.h>
#include <sys/sockio.h>
#include <sys/synch.h>

#include <net/if.h>
#include <net/if_types.h>
#include <net/netisr.h>
#include <net/netmodule.h>
#include <net/route.h>


#if	INET || INET6
#include <netinet/in.h>
#endif
#if	INET
#include <netinet/in_systm.h>
#include <netinet/in_var.h>
#include <netinet/ip.h>
#endif

#if INET6
#include <netinet6/in6_var.h>
#endif

#if NS
#include <netns/ns.h>
#include <netns/ns_if.h>
#endif

#if ISO
#include <netiso/iso.h>
#include <netiso/iso_var.h>
#endif

#include <net/if_protos.h>
#include <net/if_loop_protos.h>

/*
 * The loopback MTU follows the memory the machine has when the stack
 * starts. A segment of LOMTU fits one mbuf cluster, which is what a small
 * machine gets. With LOMTU_MINFREE of memory free - the amount TCP's buffer
 * autosizing asks for before it grows anything (TCP_AUTOBUF_MINFREE) - it
 * is LOMTU_LARGE, as on the BSDs: a loopback segment is then a chain of
 * clusters, and far fewer of them cross the stack for the same data.
 * lo_maxmtu is the larger of the two this machine may have, and the most
 * SIOCSIFMTU accepts.
 */
#define	LOMTU		(1024+512)
#define	LOMTU_LARGE	16384
#define	LOMTU_MIN	1280		/* IPv6's minimum link MTU */
#define	LOMTU_MINFREE	(16UL * 1024 * 1024)

struct	ifnet loif = {0};
static u_long lo_maxmtu = LOMTU;

void
loattach()
{
    register struct ifnet *ifp = &loif;

    lo_maxmtu = AvailMem(MEMF_ANY) >= LOMTU_MINFREE ? LOMTU_LARGE : LOMTU;
    ifp->if_name = "lo";
    ifp->if_mtu = lo_maxmtu;
    ifp->if_flags = IFF_LOOPBACK;
    ifp->if_ioctl = loioctl;
    ifp->if_output = looutput;
    ifp->if_type = IFT_LOOP;
    ifp->if_hdrlen = 0;
    ifp->if_addrlen = 0;
    if_attach(ifp);
}

void loconfig()
{
    struct ifreq ifr = { };
    struct sockaddr_in *ifr_saddr = (struct sockaddr_in *)&ifr.ifr_addr;
    ifr.ifr_addr.sa_len = sizeof(struct sockaddr_in);
    ifr.ifr_addr.sa_family = AF_INET;
    ifr_saddr->sin_addr.s_addr = htonl(0x7F000001);
    /* 127.0.0.1, when IPv4 is part of the running stack */
    (void)netfamily_control(AF_INET, NULL, SIOCSIFADDR, (caddr_t)&ifr, &loif);

#if INET6
    {
        static const struct in6_addr loopback6 = IN6ADDR_LOOPBACK_INIT;
        struct in6_aliasreq ifra6 = { };
        ifra6.ifra_addr.sin6_len    = sizeof(struct sockaddr_in6);
        ifra6.ifra_addr.sin6_family = AF_INET6;
        ifra6.ifra_addr.sin6_addr   = loopback6; /* ::1 */
        ifra6.ifra_prefixmask.sin6_len    = sizeof(struct sockaddr_in6);
        ifra6.ifra_prefixmask.sin6_family = AF_INET6;
        /* /128 prefix mask: all bits set */
        memset(&ifra6.ifra_prefixmask.sin6_addr, 0xff,
               sizeof(ifra6.ifra_prefixmask.sin6_addr));
        (void)netfamily_control(AF_INET6, NULL, SIOCAIFADDR_IN6, (caddr_t)&ifra6, &loif);
    }
#endif
}

int
looutput(ifp, m, dst, rt)
struct ifnet *ifp;
register struct mbuf *m;
struct sockaddr *dst;
register struct rtentry *rt;
{
    int isr;
    spl_t s;
    register struct ifqueue *ifq;

    if((m->m_flags & M_PKTHDR) == 0)
        panic("looutput no HDR");
    m->m_pkthdr.rcvif = ifp;

    if(rt && rt->rt_flags & RTF_REJECT) {
        m_freem(m);
        DROUTE(log(LOG_DEBUG, "lo0: packet rejected");)
        return (rt->rt_flags & RTF_HOST ? EHOSTUNREACH : ENETUNREACH);
    }
    ifp->if_opackets++;
    ifp->if_obytes += m->m_pkthdr.len;
    /* the input queue of the destination's family, if one is registered */
    {
        const struct netinput *ni = netinput_find(dst->sa_family);

        if(ni == NULL) {
            printf("lo%ld: can't handle af%ld\n", (long)ifp->if_unit,
                   (long)dst->sa_family);
            m_freem(m);
            return (EAFNOSUPPORT);
        }
        ifq = ni->ni_queue;
        isr = ni->ni_isr;
    }
    s = splimp();
    if(IF_QFULL(ifq)) {
        IF_DROP(ifq);
        m_freem(m);
        splx(s);
        return (ENOBUFS);
    }
    IF_ENQUEUE(ifq, m);
    schednetisr(isr);
    ifp->if_ipackets++;
    ifp->if_ibytes += m->m_pkthdr.len;
    splx(s);
    return (0);
}

void lortrequest(int cmd,
                 struct rtentry *rt,
                 struct sockaddr *sa)
{
    if(rt)
        rt->rt_rmx.rmx_mtu = loif.if_mtu;
}

/*
 * Process an ioctl request.
 */
int
loioctl(register struct ifnet *ifp, int cmd, caddr_t data)
{
    register struct ifaddr *ifa;
    int error = 0;

    switch(cmd) {

    case SIOCSIFADDR:
        ifp->if_flags |= IFF_UP;
        ifa = (struct ifaddr *)data;
        if(ifa != 0 && ifa->ifa_addr->sa_family == AF_ISO)
            ifa->ifa_rtrequest = lortrequest;
        /*
         * Everything else is done at a higher level.
         */
        break;

    case SIOCSIFMTU:
        /* from IPv6's minimum to what this machine's memory allows */
    {
        struct ifreq *ifr = (struct ifreq *)data;

        if(ifr->ifr_mtu < LOMTU_MIN || (u_long)ifr->ifr_mtu > lo_maxmtu)
            error = EINVAL;
        else
            ifp->if_mtu = ifr->ifr_mtu;
        break;
    }

    default:
        error = EINVAL;
    }
    return (error);
}
