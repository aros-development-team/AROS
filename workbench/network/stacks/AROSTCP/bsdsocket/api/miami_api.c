/* Copyright (C) 2005 by Pavel Fedin.
 * Copyright (C) 2005-2027 The AROS Dev Team
 */

//#include <clib/debug_protos.h>
#include <dos/dos.h>
//#include <emul/emulregs.h>
#include <exec/libraries.h>
#include <exec/lists.h>
#include <exec/resident.h>
#include <exec/semaphores.h>
#include <sys/types.h>
#include <libraries/miami.h>
#include <proto/exec.h>
#include <proto/utility.h>

#define _GRP_H_
#define _PWD_H_
#define USE_INLINE_STDARG
//#include <proto/usergroup.h>

#include <conf.h>
#include <sys/malloc.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <kern/amiga_log.h>
#include <net/route.h>
#include <net/if.h>
#include <net/if_types.h>
#include <net/if_protos.h>
#include <net/pfil.h>
#include <net/netmodule.h>      /* netfamily_running() */
#include <sys/socketvar.h>
#include <sys/sysctl.h>
#include <errno.h>
#include <netdb.h>
#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#include <syslog.h>
#include <version.h>

#include "amiga_api.h"
#include "gethtbynamadr.h"
#include "miami_api.h"

#include <proto/bsdsocket.h>
#include <api/apicalls.h>

extern const char *__inet_ntop(int af, const void *src, char *dst, socklen_t size, struct SocketBase *SocketBase);
extern int __inet_pton(int af, const char *src, void *dst, struct SocketBase *SocketBase);

#undef SocketBase
#define SocketBase MiamiBase->_SocketBase
#define UserGroupBase MiamiBase->_UserGroupBase

typedef VOID (* f_void)(APTR args, ...);

extern f_void Miami_UserFuncTable[];

void __MiamiLIB_Cleanup(struct MiamiBase *MiamiBase)
{
    void *freestart;
    IPTR size;

#if defined(__AROS__)
    D(bug("[AROSTCP.MIAMI] miami_api.c: __MiamiLIB_Cleanup()\n"));
#endif

    if(SocketBase)
        CloseLibrary(&SocketBase->libNode);

    freestart = (void *)((IPTR)MiamiBase - (IPTR)MiamiBase->Lib.lib_NegSize);
    size = MiamiBase->Lib.lib_NegSize + MiamiBase->Lib.lib_PosSize;
    FreeMem(freestart, size);
}

AROS_LH1(struct Library *, Open,
         AROS_LHA(ULONG, version, D0),
         struct Library *, MasterBase, 1, Miami)
{
    AROS_LIBFUNC_INIT

    struct MiamiBase *MiamiBase;
    WORD *i;

#if defined(__AROS__)
    D(bug("[AROSTCP.MIAMI] miami_api.c: MiamiLIB_Open()\n"));
#endif

    D(kprintf("MiamiLIB_Open: 0x%p <%s> OpenCount %ld\n",
              MasterBase,
              MasterBase->lib_Node.ln_Name,
              (long)MasterBase->lib_OpenCnt));

    MiamiBase = (struct MiamiBase *)MakeLibrary(Miami_UserFuncTable,
#if !defined(__AROS__)
                (UWORD *)&Miami_initTable,
#else
                NULL,
#endif
                NULL,
                sizeof(struct MiamiBase),
                BNULL);
#if defined(__AROS__)
    ((struct Library *)MiamiBase)->lib_Node.ln_Type = NT_LIBRARY;
    ((struct Library *)MiamiBase)->lib_Node.ln_Name = (APTR)MIAMILIBNAME;
    ((struct Library *)MiamiBase)->lib_Flags = (LIBF_SUMUSED | LIBF_CHANGED);
    ((struct Library *)MiamiBase)->lib_Version = MIAMI_VERSION;
    ((struct Library *)MiamiBase)->lib_Revision = MIAMI_REVISION;
    ((struct Library *)MiamiBase)->lib_IdString = (APTR)RELEASESTRING MIAMI_VSTRING;

    D(bug("[AROSTCP](miami_api.c) MiamiLIB_Open: Created MIAMI user library base: 0x%p\n", MiamiBase));
#endif
    D(kprintf("Created user miami.library base: 0x%p\n", MiamiBase);)
    if(MiamiBase) {
        for(i = (WORD *)((struct Library *)MiamiBase + 1); i < (WORD *)(MiamiBase + 1); i++)
            *i = 0;
        MiamiBase->Lib.lib_OpenCnt = 1;
        SocketBase = (APTR)OpenLibrary("bsdsocket.library", VERSION);
        if(SocketBase) {
            D(__log(LOG_DEBUG, "miami.library opened: SocketBase = 0x%p, MiamiBase = 0x%p", (IPTR)SocketBase, (IPTR)MiamiBase);)
            ObtainSemaphore(&baselist_semaphore);
            MasterBase->lib_OpenCnt++;
            ReleaseSemaphore(&baselist_semaphore);
            return((struct Library *)MiamiBase);
        }
        D(else kprintf("Unable to open bsdsocket.library\n");)
            __MiamiLIB_Cleanup(MiamiBase);
    }
    return(NULL);

    AROS_LIBFUNC_EXIT
}

AROS_LH0(ULONG *, Close, struct MiamiBase *, MiamiBase, 2, Miami)
{
    AROS_LIBFUNC_INIT

#if defined(__AROS__)
    D(bug("[AROSTCP.MIAMI] miami_api.c: MiamiLIB_Close()\n"));
#endif

    D(kprintf("MiamiLIB_Close: 0x%p <%s> OpenCount %ld\n",
              MiamiBase,
              MasterMiamiBase->lib_Node.ln_Name,
              (long)MasterMiamiBase->lib_OpenCnt));

    if(MiamiBase->_UserGroupBase)
        CloseLibrary(MiamiBase->_UserGroupBase);

    __MiamiLIB_Cleanup(MiamiBase);
    ObtainSemaphore(&baselist_semaphore);
    MasterMiamiBase->lib_OpenCnt--;
    ReleaseSemaphore(&baselist_semaphore);
    D(kprintf("MiamiLIB_Close: done\n"));

    return(0);
    AROS_LIBFUNC_EXIT
}


AROS_LH7(int, MiamiSysCtl,
         AROS_LHA(LONG *, name, A0),
         AROS_LHA(ULONG, namelen, D0),
         AROS_LHA(void *, oldp, A1),
         AROS_LHA(LONG *, oldlenp, A2),
         AROS_LHA(void *, newp, A3),
         AROS_LHA(LONG, newlen, D1),
         AROS_LHA(int, len, D2),
         struct MiamiBase *, MiamiBase, 5, Miami
        )
{
    AROS_LIBFUNC_INIT
#ifdef ENABLE_SYSCTL
    size_t oldlen = 0, nlen;
    int error;
#endif

#if defined(__AROS__)
    D(bug("[AROSTCP.MIAMI] miami_api.c: MiamiSysCtl()\n"));
#endif

#ifdef ENABLE_SYSCTL
    /*
     * BSD sysctl() over the net.inet.{ip,tcp,udp} MIB (kern_sysctl()).  The
     * six leading arguments are the standard sysctl() parameters; name[] is
     * the MIB OID path, e.g. { CTL_NET, PF_INET, IPPROTO_TCP, TCPCTL_STATS }.
     * Returns 0 on success or a (positive) BSD error number.
     *
     * oldlenp may be NULL, as when a value is set and the old one not asked
     * for: it counts as a length of 0, so a buffer without one is ENOMEM.
     * What serves a name always gets a length to read and to write.
     *
     * NOTE: the 7th argument (len, register D2) is a Miami-specific parameter
     * whose meaning is not yet verified against the Miami SDK autodoc.  For
     * native AROS callers the MIB name[] is a LONG array (LONG == int here),
     * so no element-stride fix-up is needed and len is ignored; reconcile with
     * the SDK before relying on it.
     */
    (void)len;
    if(name == NULL || namelen == 0)
        return EINVAL;

    if(oldlenp)
        oldlen = (size_t)(ULONG)*oldlenp;
    nlen = (size_t)(ULONG)newlen;

    api_lock();
    error = kern_sysctl((int *)name, (u_int)namelen, oldp,
                        &oldlen, newp, nlen);
    api_unlock();

    if(oldlenp)
        *oldlenp = (LONG)oldlen;
    return error;
#else
    __log(LOG_CRIT, "MiamiSysCtl() is not implemented");
    return ENOSYS;
#endif
    AROS_LIBFUNC_EXIT
}

AROS_LH1(void, MiamiDisallowDNS,
         AROS_LHA(LONG, value, D0),
         struct MiamiBase *, MiamiBase, 11, Miami
        )
{
    AROS_LIBFUNC_INIT

#if defined(__AROS__)
    D(bug("[AROSTCP.MIAMI] miami_api.c: MiamiDisallowDNS()\n"));
#endif

    DSYSCALLS(__log(LOG_DEBUG, "MiamiDisallowDNS(%ld) called", value);)
    if(value)
        SocketBase->res_state.options |= AROSTCP_RES_DISABLED;
    else
        SocketBase->res_state.options &= ~AROSTCP_RES_DISABLED;

    AROS_LIBFUNC_EXIT
}

AROS_LH0(void *, MiamiGetPid,
         struct MiamiBase *, MiamiBase, 13, Miami
        )
{
    AROS_LIBFUNC_INIT

#if defined(__AROS__)
    D(bug("[AROSTCP.MIAMI] miami_api.c: MiamiGetPid()\n"));
#endif

    return FindTask(NULL);

    AROS_LIBFUNC_EXIT
}

AROS_LH3(APTR, MiamiPFAddHook,
         AROS_LHA(struct Hook *, hook, A0),
         AROS_LHA(UBYTE *, interface, A1),
         AROS_LHA(struct TagItem *, taglist, A2),
         struct MiamiBase *, MiamiBase, 16, Miami
        )
{
    AROS_LIBFUNC_INIT

    struct packet_filter_hook *pf = NULL;
    struct ifnet *ifp;

#if defined(__AROS__)
    D(bug("[AROSTCP.MIAMI] miami_api.c: MiamiPFAddHook()\n"));
#endif

#ifdef ENABLE_PACKET_FILTER
    DPF(__log(LOG_DEBUG, "MiamiPFAddHook(0x%p, %s) called", hook, interface);)

    ifp = ifunit(interface);
    DPF(__log(LOG_DEBUG, "ifp = 0x%pn");)
    if(ifp) {
        pf = bsd_malloc(sizeof(struct packet_filter_hook), NULL, NULL);
        DPF(syslog(LOG_DEBUG, "Handle = 0x%p", pf);)
        if(pf) {
            pf->pfil_if = ifp;
            pf->pfil_hook = hook;
            pf->pfil_hooktype = GetTagData(MIAMITAG_HOOKTYPE, MIAMICPU_M68KREG, taglist);
            /*
             * IPv6 packets only to a hook that asks for them: one written
             * for IPv4 and ARP need not look at ptype (net/pfil.h).
             */
            pf->pfil_ip6 = GetTagData(MIAMITAG_IPV6, FALSE, taglist) ? 1 : 0;
            pfil_miami_add(pf);
            DPF(__log(LOG_DEBUG, "Added packet filter hook:");)
            DPF(__log(LOG_DEBUG, "Function: 0x%p", hook->h_Entry);)
            DPF(__log(LOG_DEBUG, "CPU type: %lu", pf->pfil_hooktype);)
        }
    }
#else
    __log(LOG_CRIT, "Miami packet filter disabled", NULL);
#endif
    return pf;

    AROS_LIBFUNC_EXIT
}

AROS_LH1(void, MiamiPFRemoveHook,
         AROS_LHA(APTR, handle, A0),
         struct MiamiBase *, MiamiBase, 17, Miami
        )
{
    AROS_LIBFUNC_INIT

#if defined(__AROS__)
    D(bug("[AROSTCP.MIAMI] miami_api.c: MiamiPFRemoveHook()\n"));
#endif

    DPF(log("MiamiPFRemoveHook(0x%p) called", handle);)
#ifdef ENABLE_PACKET_FILTER
    if(handle) {
        pfil_miami_remove(handle);
        bsd_free(handle, NULL);
    }
#endif

    AROS_LIBFUNC_EXIT
}

AROS_LH1(int, MiamiGetHardwareLen,
         AROS_LHA(char *, name, A0),
         struct MiamiBase *, MiamiBase, 18, Miami
        )
{
    AROS_LIBFUNC_INIT
    struct ifnet *ifp;
    int len = 0;

#if defined(__AROS__)
    D(bug("[AROSTCP.MIAMI] miami_api.c: MiamiGetHardwareLen(%s)\n", name ? name : "(null)"));
#endif

    /*
     * Return the link-layer (hardware) address length, in bytes, of the
     * named interface -- 6 for an ethernet or Wi-Fi link.  Only interfaces
     * that actually carry a hardware MAC qualify (IFT_ETHER, set solely by
     * the SANA-II ethernet wire type, and IFT_IEEE80211 for Wi-Fi); a
     * loopback, point-to-point (PPP/SLIP), tunnel or unknown interface -- or
     * one that is not present -- has no hardware address and returns 0.
     */
    if(name != NULL) {
        api_lock();
        ifp = ifunit((char *)name);
        if(ifp != NULL &&
           (ifp->if_type == IFT_ETHER || ifp->if_type == IFT_IEEE80211))
            len = ifp->if_addrlen;
        api_unlock();
    }
    return len;

    AROS_LIBFUNC_EXIT
}

AROS_LH1(struct Library *, MiamiOpenSSL,
         AROS_LHA(struct TagItem *, taglist, A0),
         struct MiamiBase *, MiamiBase, 25, Miami
        )
{
    AROS_LIBFUNC_INIT

#if defined(__AROS__)
    D(bug("[AROSTCP.MIAMI] miami_api.c: MiamiOpenSSL()\n"));
#endif
    return NULL;

    AROS_LIBFUNC_EXIT
}

AROS_LH0(void, MiamiCloseSSL,
         struct MiamiBase *, MiamiBase, 26, Miami
        )
{
    AROS_LIBFUNC_INIT

#if defined(__AROS__)
    D(bug("[AROSTCP.MIAMI] miami_api.c: MiamiCloseSSL()\n"));
#endif

    AROS_LIBFUNC_EXIT
}

AROS_LH2(int, MiamiSetSocksConn,
         AROS_LHA(struct sockaddr *, sa, A0),
         AROS_LHA(int, len, D0),
         struct MiamiBase *, MiamiBase, 33, Miami
        )
{
    AROS_LIBFUNC_INIT

#if defined(__AROS__)
    D(bug("[AROSTCP.MIAMI] miami_api.c: MiamiSetSocksConn()\n"));
#endif
    __log(LOG_CRIT, "MiamiSetSocksConn() is not implemented");
    return FALSE;

    AROS_LIBFUNC_EXIT
}

AROS_LH1(int, MiamiIsOnline,
         AROS_LHA(char *, name, A0),
         struct MiamiBase *, MiamiBase, 35, Miami
        )
{
    AROS_LIBFUNC_INIT

    struct ifnet *ifp;
    long online = FALSE;

#if defined(__AROS__)
    D(bug("[AROSTCP.MIAMI] miami_api.c: MiamiIsOnline()\n"));
#endif

    DSYSCALLS(__log(LOG_DEBUG, "MiamiIsOnline(%s) called", (ULONG)(name ? name : "<NULL>"));)
    if(name && strcmp(name, "mi0")) {
        ifp = ifunit(name);
        if(ifp)
            online = (ifp->if_flags & IFF_UP) ? TRUE : FALSE;
    } else {
        for(ifp = ifnet; ifp; ifp = ifp->if_next) {
            DSYSCALLS(__log(LOG_DEBUG, "Checking interface %s%u", ifp->if_name, ifp->if_unit);)
            if((ifp->if_flags & (IFF_UP | IFF_LOOPBACK)) == IFF_UP) {
                online = TRUE;
                break;
            }
        }
    }
    DSYSCALLS(__log(LOG_DEBUG, "MiamiIsOnline() result: %ld", online);)
    return online;

    AROS_LIBFUNC_EXIT
}

AROS_LH2(void, MiamiOnOffline,
         AROS_LHA(char *, name, A0),
         AROS_LHA(int, online, D0),
         struct MiamiBase *, MiamiBase, 36, Miami
        )
{
    AROS_LIBFUNC_INIT

    struct ifnet *ifp;

#if defined(__AROS__)
    D(bug("[AROSTCP.MIAMI] miami_api.c: MiamiOnOffline()\n"));
#endif

    ifp = ifunit(name);
    if(ifp)
        ifupdown(ifp, online);

    AROS_LIBFUNC_EXIT
}

AROS_LH4(STRPTR, inet_ntop,
         AROS_LHA(LONG, family, D0),
         AROS_LHA(char *, addrptr, A0),
         AROS_LHA(char *, strptr, A1),
         AROS_LHA(LONG, len, D1),
         struct MiamiBase *, MiamiBase, 38, Miami
        )
{
    AROS_LIBFUNC_INIT

#if defined(__AROS__)
    D(bug("[AROSTCP.MIAMI] miami_api.c: inet_ntop()\n"));
#endif

    DSYSCALLS(__log(LOG_DEBUG, "inet_ntop(%ld) called", family);)
    return (STRPTR)__inet_ntop((int)family, addrptr, strptr, (socklen_t)len, SocketBase);

    AROS_LIBFUNC_EXIT
}

AROS_LH2(int, Miami_inet_aton,
         AROS_LHA(char *, strptr, A0),
         AROS_LHA(void *, addrptr, A2),
         struct MiamiBase *, MiamiBase, 39, Miami
        )
{
    AROS_LIBFUNC_INIT

#if defined(__AROS__)
    D(bug("[AROSTCP.MIAMI] miami_api.c: Miami_inet_aton()\n"));
#endif

    DSYSCALLS(syslog(LOG_DEBUG, "inet_aton(%s) called", (ULONG)strptr);)
    return __inet_aton(strptr, addrptr);

    AROS_LIBFUNC_EXIT
}

AROS_LH3(int, inet_pton,
         AROS_LHA(LONG, family, D0),
         AROS_LHA(char *, strptr, A0),
         AROS_LHA(void *, addrptr, A1),
         struct MiamiBase *, MiamiBase, 40, Miami
        )
{
    AROS_LIBFUNC_INIT

#if defined(__AROS__)
    D(bug("[AROSTCP.MIAMI] miami_api.c: inet_pton()\n"));
#endif

    DSYSCALLS(__log(LOG_DEBUG, "inet_pton(%ld, %s) called", family, (ULONG)strptr);)
    return __inet_pton((int)family, strptr, addrptr, SocketBase);

    AROS_LIBFUNC_EXIT
}


AROS_LH0(LONG, MiamiSupportsIPV6,
         struct MiamiBase *, MiamiBase, 50, Miami
        )
{
    AROS_LIBFUNC_INIT

#if defined(__AROS__)
    D(bug("[AROSTCP.MIAMI] miami_api.c: MiamiSupportsIPV6()\n"));
#endif

    DSYSCALLS(__log(LOG_DEBUG, "MiamiSupportsIPV6() called");)
#if INET6
    return TRUE;
#else
    return FALSE;
#endif

    AROS_LIBFUNC_EXIT
}


AROS_LH1(LONG, sockatmark,
         AROS_LHA(LONG, sockfd, D0),
         struct MiamiBase *, MiamiBase, 53, Miami
        )
{
    AROS_LIBFUNC_INIT
    struct socket *so;
    LONG atmark;

#if defined(__AROS__)
    D(bug("[AROSTCP.MIAMI] miami_api.c: sockatmark(%ld)\n", sockfd));
#endif

    /*
     * POSIX.1g sockatmark(): return 1 if the socket's read pointer is at
     * the out-of-band mark, 0 if not, -1 (errno EBADF) for a bad descriptor.
     * This is the state the SIOCATMARK ioctl reports (SB_RCVATMARK, kept by
     * the TCP input and receive paths).  The descriptor is resolved in the
     * SocketBase miami.library holds (SocketBase == MiamiBase->_SocketBase),
     * as with every fd-based Miami call.
     */
    if(SocketBase == NULL) {
        return -1;
    }

    ObtainSyscallSemaphore(SocketBase);
    if((ULONG)sockfd >= (ULONG)SocketBase->dTableSize ||
       (so = SocketBase->dTable[(short)sockfd]) == NULL) {
        ReleaseSyscallSemaphore(SocketBase);
        writeErrnoValue(SocketBase, EBADF);
        return -1;
    }
    atmark = (so->so_rcv.sb_flags & SB_RCVATMARK) != 0;
    ReleaseSyscallSemaphore(SocketBase);

    return atmark;

    AROS_LIBFUNC_EXIT
}

AROS_LH3(void, MiamiSupportedCPUs,
         AROS_LHA(ULONG *, apis, A0),
         AROS_LHA(ULONG *, callbacks, A1),
         AROS_LHA(ULONG *, kernel, A2),
         struct MiamiBase *, MiamiBase, 54, Miami
        )
{
    AROS_LIBFUNC_INIT

#if defined(__AROS__)
    D(bug("[AROSTCP.MIAMI] miami_api.c: MiamiSupportedCPUs()\n"));
#endif

    DSYSCALLS(__log(LOG_DEBUG, "MiamiSupportedCPUs() called");)
    *apis = MIAMICPU_M68KREG;
    *callbacks = MIAMICPU_M68KREG;
    *kernel = MIAMICPU_PPCV4;

    AROS_LIBFUNC_EXIT
}

AROS_LH1(LONG, MiamiGetFdCallback,
         AROS_LHA(fdCallback_t *, cbptr, A0),
         struct MiamiBase *, MiamiBase, 55, Miami
        )
{
    AROS_LIBFUNC_INIT

#if defined(__AROS__)
    D(bug("[AROSTCP.MIAMI] miami_api.c: MiamiGetFdCallback()\n"));
#endif

    *cbptr = SocketBase->fdCallback;
    DSYSCALLS(__log(LOG_DEBUG, "MiamiGetFdCallback() called, *cbptr = 0x%p", (ULONG)*cbptr);)
    return *cbptr ? MIAMICPU_M68KREG : 0;

    AROS_LIBFUNC_EXIT
}

AROS_LH2(LONG, MiamiSetFdCallback,
         AROS_LHA(fdCallback_t, cbptr, A0),
         AROS_LHA(LONG, cputype, D0),
         struct MiamiBase *, MiamiBase, 56, Miami
        )
{
    AROS_LIBFUNC_INIT

#if defined(__AROS__)
    D(bug("[AROSTCP.MIAMI] miami_api.c: MiamiSetFdCallback()\n"));
#endif

    DSYSCALLS(__log(LOG_DEBUG, "MiamiSetFdCallback(0x%p, %ld) called", (ULONG)cbptr, cputype);)
    if(cputype == MIAMICPU_M68KREG) {
        SocketBase->fdCallback = cbptr;
        return TRUE;
    } else
        return FALSE;

    AROS_LIBFUNC_EXIT
}

AROS_LH0(void, SetSysLogPort,
         struct MiamiBase *, MiamiBase, 6, Miami
        )
{
    AROS_LIBFUNC_INIT

#if defined(__AROS__)
    D(bug("[AROSTCP.MIAMI] miami_api.c: SetSysLogPort()\n"));
#endif

    DSYSCALLS(__log(LOG_DEBUG, "SetSysLogPort() called");)
    ExtLogPort = FindPort("SysLog");

    AROS_LIBFUNC_EXIT
}

AROS_LH2(int, Miami_sethostname,
         AROS_LHA(const char *, name, A0),
         AROS_LHA(size_t, namelen, D0),
         struct MiamiBase *, MiamiBase, 23, Miami
        )
{
    AROS_LIBFUNC_INIT

#if defined(__AROS__)
    D(bug("[AROSTCP.MIAMI] miami_api.c: Miami_sethostname()\n"));
#endif

    return sethostname(name, namelen);

    AROS_LIBFUNC_EXIT
}

AROS_LH2(void, Miami_QueryInterfaceTagList,
         AROS_LHA(STRPTR, interface_name, A0),
         AROS_LHA(struct TagItem *, tags, A1),
         struct MiamiBase *, MiamiBase, 7, Miami
        )
{
    AROS_LIBFUNC_INIT

#if defined(__AROS__)
    D(bug("[AROSTCP.MIAMI] miami_api.c: Miami_QueryInterfaceTagList()\n"));
#endif
    // "return" removed, because we are a void function
    __QueryInterfaceTagList(interface_name, tags, SocketBase);

    AROS_LIBFUNC_EXIT
}

AROS_LH0(struct UserGroupCredentials *, MiamiGetCredentials,
         struct MiamiBase *, MiamiBase, 58, Miami)
{
    AROS_LIBFUNC_INIT

#if defined(__AROS__)
    D(bug("[AROSTCP.MIAMI] miami_api.c: MiamiGetCredentials()\n"));
#endif

    /* We don't want to have this library at all, so we open it only if we really need it */
    if(!UserGroupBase)
        UserGroupBase = OpenLibrary("usergroup.library", 4);

    DSYSCALLS(__log(LOG_DEBUG, "MiamiGetCredentials(): UserGroupBase = 0x%p", (IPTR)UserGroupBase);)
    /* TODO: uncomment the following lines once we have a working usergroups.library implemenetation */
//		if (UserGroupBase)
//		return getcredentials(NULL);

    return NULL;

    AROS_LIBFUNC_EXIT
}
