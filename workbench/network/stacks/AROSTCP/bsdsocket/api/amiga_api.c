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
 * NOTE: Exec has turned off task switching while in Open, Close, Expunge and
 *	 Reserved functions (via Forbid()/Permit()) so we should not take
 *	 too long in them.
 */

#include <conf.h>
#include <version.h>

#include <aros/libcall.h>
#include <aros/asmcall.h>
#include <utility/hooks.h>
#include <libraries/bsdsocket.h>	/* struct ErrorHookMsg */

#include <sys/param.h>
#include <sys/systm.h>
#include <sys/syslog.h>

#include <kern/amiga_includes.h>
#include <bsdsocket/socketbasetags.h>
#include <libraries/netservice.h>

#include <api/amiga_api.h>
#include <api/allocdatabuffer.h>
#include <api/amiga_libcallentry.h>
#include <api/apicalls.h>

#include <kern/amiga_subr.h>
#include <kern/amiga_log.h>

#include <api/dns_cache.h>

#if defined(__AROSPLATFORM_SMP__)
#include <aros/types/spinlock_s.h>
#include <proto/execlock.h>
#include <resources/execlock.h>
#endif

#include <sys/synch.h>
#include <sys/socketvar.h>
#include <netinet/in.h>
#include <netinet/in_pcb.h>
#include <net/raw_cb.h>
#include <net/netmodule.h>	/* netvar_find() */

#if 0
/*#if sizeof (fd_mask) != 4 || sizeof (long) != 4*/
#error AmiTCP/IP currently depends on fd_mask and longword size of 32 bits.
#endif

/*
 *  Semaphore to prevent simultaneous access to library functions.
 */
struct SignalSemaphore syscall_semaphore = { {0} };
/* the fence's gate, the calls' lock and its gate (api/amiga_api.h) */
struct SignalSemaphore syscall_gate = { {0} };
struct SignalSemaphore api_semaphore = { {0} };
struct SignalSemaphore api_gate = { {0} };

/*
 *  Protects socketBaseList and the master bases' lib_OpenCnt. Exec only
 *  Forbid()s around Open/Close, which does not exclude other CPUs.
 *  Leaf lock: take nothing else while holding it.
 */
struct SignalSemaphore baselist_semaphore = { {0} };

/*
 *  some globals.
 */
struct Library *MasterSocketBase = NULL;
struct Library *MasterMiamiBase = NULL;
struct Library *MasterNetServicesBase = NULL;
struct List	socketBaseList;	     /* list of opened socket library bases */
struct List	garbageSocketBaseList; /* list of libray bases not active
				      anymore (NOT YET IMPLEMENTED) */
struct List	releasedSocketList; /* List for sockets that are in no-one's
				       context, waiting for Obtain */

extern f_void UserLibrary_funcTable[];

/*
 * Declaration of variable to hold message format string when one
 * task tries to use other tasks' library base pointer. moved here
 * from amiga_libcallentry.h so it doens't generate code.
 */
const char wrongTaskErrorFmt[] =
    "Task %ld (%s) attempted to use library base of Task %ld (%s).";

#if !defined(__AROS__)
/*
 * Instead of using exec/initializers.h we looked it as a reference
 * and wrote InitTable by hand
 */

/*
 * OFFSET needed to be casted LONG so compiler doesn't give warning
 * about casting pointer to UWORD
 */
#undef OFFSET
#define OFFSET(structName, structEntry) \
  ((LONG)(&(((struct structName *) 0)->structEntry)))

/*
 * original initTable of only UWORD items doesn't work, since compiler
 * doesn't know address of SOCNAME and VSTRING at compile time, and
 * those are broken to 2 WORDS. therefore initTable is a structure
 * constructed by hand, and those (LONG) values are set longword aligned.
 */
#define id_byte 0xa0
#define id_word 0x90
#define id_long 0x80

struct LibInitTable Library_initTable = {
    id_byte, OFFSET(Node, ln_Type), NT_LIBRARY, 0,
    id_byte, OFFSET(Library, lib_Flags), (LIBF_SUMUSED | LIBF_CHANGED), 0,
    id_long, OFFSET(Node, ln_Name), (ULONG)SOCLIBNAME,
    id_word, OFFSET(Library, lib_Version), VERSION,
    id_word, OFFSET(Library, lib_Revision), REVISION,
    id_long, OFFSET(Library, lib_IdString), (ULONG)RELEASESTRING VSTRING,
    0x00
};

struct LibInitTable Miami_initTable = {
    id_byte, OFFSET(Node, ln_Type), NT_LIBRARY, 0,
    id_byte, OFFSET(Library, lib_Flags), (LIBF_SUMUSED | LIBF_CHANGED), 0,
    id_long, OFFSET(Node, ln_Name), (ULONG)MIAMILIBNAME,
    id_word, OFFSET(Library, lib_Version), MIAMI_VERSION,
    id_word, OFFSET(Library, lib_Revision), MIAMI_REVISION,
    id_long, OFFSET(Library, lib_IdString), (ULONG)RELEASESTRING MIAMI_VSTRING,
    0x00
};
#undef id_byte
#undef id_word
#undef id_long
#endif

/*
 * API Show and Hide functions.. during these calls system is not
 * inside Forbid()/Permit() pair
 */

enum apistate api_state = API_SCRATCH;

/*
 * Setting the following variable to FALSE just before making
 * new socket Library base prevents ELL_Expunge, the final
 * expunging function to remove library base from memory
 */
BOOL AROSTCP_FLAG_CANEXPUNGE = FALSE;

BOOL SB_Expunged = FALSE; /* boolean value set by ELL_Expunge */

/*
 * The timer tsleep() uses for timeouts. UNIT_MICROHZ: a WaitSelect() or
 * socket timeout is a wait of its own length, not rounded up to whole
 * vertical blanks.
 */
#define SLEEP_TIMER_UNIT UNIT_MICROHZ

static BOOL openSleepTimer(struct SocketWaiter *w)
{
    /*
     * allocate and initialize the timer message reply port
     */
    w->timerPort = CreateMsgPort();
    if(w->timerPort == NULL)
        return FALSE;
    /*
     * Disable signalling for now
     */
    w->timerPort->mp_Flags = PA_IGNORE;
    /*
     * allocate and initialize the timerequest
     */
    w->timer = (struct timerequest *)
               CreateIORequest(w->timerPort, sizeof(struct timerequest));
    if(w->timer == NULL)
        return FALSE;
    if(OpenDevice(TIMERNAME, SLEEP_TIMER_UNIT,
                  (struct IORequest *)w->timer, 0) != 0)
        return FALSE;
    /*
     * Initialize some fields of the IO request to common values
     */
    w->timer->tr_node.io_Command = TR_ADDREQUEST;
    w->timer->tr_node.io_Message.mn_Node.ln_Type = NT_UNKNOWN;
    return TRUE;
}

/* Wait for a timeout request still out at the timer device */
static void finishSleepTimer(struct SocketWaiter *w)
{
    if(w->timer->tr_node.io_Message.mn_Node.ln_Type != NT_UNKNOWN) {
        /* NC: must check if request has been used */
        /* tsleep_abort_timeout() may have left the port silent */
        w->timerPort->mp_Flags = PA_SIGNAL;
        AbortIO((struct IORequest *)(w->timer));
        WaitIO((struct IORequest *)(w->timer));
        w->timer->tr_node.io_Message.mn_Node.ln_Type = NT_UNKNOWN;
    }
    w->timerPort->mp_Flags = PA_IGNORE;
}

static void closeSleepTimer(struct SocketWaiter *w)
{
    if(w->timer) {
        if(w->timer->tr_node.io_Device != NULL) {
            finishSleepTimer(w);
            CloseDevice((struct IORequest *)w->timer);
        }
        DeleteIORequest((struct IORequest *)w->timer);
    }
    if(w->timerPort)
        DeleteMsgPort(w->timerPort);
    freeDataBuffer(&w->selitems);
}

/*
 * A lent waiter's port belongs to no task while it is free: it gets the
 * borrowing thread and a signal of that thread for the time of the loan.
 */
static struct SocketWaiter *newLentWaiter(void)
{
    struct SocketWaiter *w;

    if((w = AllocMem(sizeof(*w), MEMF_CLEAR | MEMF_PUBLIC)) == NULL)
        return NULL;
    if((w->timerPort = AllocMem(sizeof(struct MsgPort),
                                MEMF_CLEAR | MEMF_PUBLIC)) == NULL) {
        FreeMem(w, sizeof(*w));
        return NULL;
    }
    w->timerPort->mp_Node.ln_Type = NT_MSGPORT;
    w->timerPort->mp_Flags = PA_IGNORE;
    NEWLIST(&w->timerPort->mp_MsgList);
    w->timer = (struct timerequest *)
               CreateIORequest(w->timerPort, sizeof(struct timerequest));
    if(w->timer == NULL ||
            OpenDevice(TIMERNAME, SLEEP_TIMER_UNIT, (struct IORequest *)w->timer, 0) != 0) {
        if(w->timer)
            DeleteIORequest((struct IORequest *)w->timer);
        FreeMem(w->timerPort, sizeof(struct MsgPort));
        FreeMem(w, sizeof(*w));
        return NULL;
    }
    w->timer->tr_node.io_Command = TR_ADDREQUEST;
    w->timer->tr_node.io_Message.mn_Node.ln_Type = NT_UNKNOWN;
    return w;
}

static void deleteLentWaiter(struct SocketWaiter *w)
{
    CloseDevice((struct IORequest *)w->timer);
    DeleteIORequest((struct IORequest *)w->timer);
    FreeMem(w->timerPort, sizeof(struct MsgPort));
    freeDataBuffer(&w->selitems);
    FreeMem(w, sizeof(*w));
}

/*
 * The waiter for the calling task: the base's own for its opener, a lent
 * one for any other thread of a shared base. NULL when no lent waiter or
 * signal can be had.
 */
struct SocketWaiter *waiter_obtain(struct SocketBase *libPtr)
{
    struct Task *me = FindTask(NULL);
    struct SocketWaiter *w;
    BYTE sig;

    if(me == libPtr->thisTask)
        return &libPtr->waiter;

    if((sig = AllocSignal(-1)) == -1)
        return NULL;
    ObtainSemaphore(&libPtr->WaiterLock);
    w = (struct SocketWaiter *)RemHead((struct List *)&libPtr->freeWaiters);
    ReleaseSemaphore(&libPtr->WaiterLock);
    if(w == NULL && (w = newLentWaiter()) == NULL) {
        FreeSignal(sig);
        return NULL;
    }
    w->task = me;
    w->timerPort->mp_SigTask = me;
    w->timerPort->mp_SigBit = sig;
    ObtainSemaphore(&libPtr->WaiterLock);
    AddTail((struct List *)&libPtr->busyWaiters, (struct Node *)w);
    ReleaseSemaphore(&libPtr->WaiterLock);
    return w;
}

void waiter_release(struct SocketBase *libPtr, struct SocketWaiter *w)
{
    BYTE sig;

    if(w == NULL || w == &libPtr->waiter)
        return;

    finishSleepTimer(w);
    /* A wakeup() that lost the race with a timeout leaves the signal set */
    sig = w->timerPort->mp_SigBit;
    SetSignal(0, 1UL << sig);
    FreeSignal(sig);
    ObtainSemaphore(&libPtr->WaiterLock);
    Remove((struct Node *)w);
    w->task = NULL;
    w->timerPort->mp_SigTask = NULL;
    AddHead((struct List *)&libPtr->freeWaiters, (struct Node *)w);
    ReleaseSemaphore(&libPtr->WaiterLock);
    /* a closing base waits for its sleepers to leave (drainSharedBase()) */
    if(libPtr->closing)
        wakeup((caddr_t)libPtr);
}

/*
 * Called by the opener: from now on no task is special, as the opener may
 * end before the program closes the base. Its waiter goes now, on the task
 * whose signal it holds.
 */
VOID api_sharebase(struct SocketBase *p)
{
    ObtainSemaphore(&baselist_semaphore);
    p->shared = TRUE;
    p->thisTask = NULL;		/* FindSocketBase() no longer gives it out */
    ReleaseSemaphore(&baselist_semaphore);
    closeSleepTimer(&p->waiter);
    p->waiter.timer = NULL;
    p->waiter.timerPort = NULL;
    p->waiter.task = NULL;
    /* masks set so far keep their task; unset ones get the next setter */
    if(p->sigIOMask == 0)
        p->sigIOTask = NULL;
    if(p->sigUrgMask == 0)
        p->sigUrgTask = NULL;
    if(p->sigEventMask == 0)
        p->sigEventTask = NULL;
}

/* Set up what every base, a hook base too, needs for sharing */
static void initSharing(struct SocketBase *p)
{
    p->sigIOTask = p->sigUrgTask = p->sigEventTask = p->thisTask;
    p->waiter.task = p->thisTask;
    InitSemaphore(&p->WaiterLock);
    NewList((struct List *)&p->freeWaiters);
    NewList((struct List *)&p->busyWaiters);
    InitSemaphore(&p->ResolverLock);
}

/* The base is closing: no thread calls through it any more */
static void freeLentWaiters(struct SocketBase *p)
{
    struct SocketWaiter *w;

    /* lists not set up: Open() failed early */
    if(p->freeWaiters.mlh_Head == NULL)
        return;
    while((w = (struct SocketWaiter *)RemHead((struct List *)&p->freeWaiters)))
        deleteLentWaiter(w);
}


AROS_LH1(struct Library *, Open,
         AROS_LHA(ULONG, version, D0),
         struct Library *, libPtr, 1, ELL)
{
    AROS_LIBFUNC_INIT
    struct SocketBase *newBase;
    WORD *i;

#if defined(__AROS__)
    D(bug("[AROSTCP](amiga_api.c) ELL_Open()\n[AROSTCP](amiga_api.c) ELL_Open: version=%lu, libPtr=0x%p\n", version,
          libPtr));
#else
    D(KPrintF("ELL_Open: version=%lu, libPtr=0x%p\n", version, libPtr);)
#endif
    /*
     * One task may open socket library more than once. In that case caller
     * receives the base it has opened already.
     */
    ObtainSemaphore(&baselist_semaphore);
    if((newBase = FindSocketBase(FindTask(NULL))) != NULL) {
        /* A same-task callback must not resurrect a base being closed. */
        if(newBase->libNode.lib_OpenCnt == 0) {
            ReleaseSemaphore(&baselist_semaphore);
            return NULL;
        }
        newBase->libNode.lib_OpenCnt++;
        ReleaseSemaphore(&baselist_semaphore);
        return (struct Library *)newBase;
    }
    ReleaseSemaphore(&baselist_semaphore);
    /*
     * Create new library base.
     * All fields in the base will first be initialized to zero and then
     * modified by initializers in initTable.
     */
    newBase = (struct SocketBase *)MakeLibrary(UserLibrary_funcTable,
#if !defined(__AROS__)
              (UWORD *)&Library_initTable,
#else
              NULL,
#endif
              NULL,
              sizeof(struct SocketBase),
              BNULL);
    /*
     * Check for allocation failure before dereferencing newBase.
     */
    if(newBase == NULL)
        return NULL;
#if defined(__AROS__)

    ((struct Library *)newBase)->lib_Node.ln_Type = NT_LIBRARY;
    ((struct Library *)newBase)->lib_Node.ln_Name = (APTR)SOCLIBNAME;
    ((struct Library *)newBase)->lib_Flags = (LIBF_SUMUSED | LIBF_CHANGED);
    ((struct Library *)newBase)->lib_Version = VERSION;
    ((struct Library *)newBase)->lib_Revision = REVISION;
    ((struct Library *)newBase)->lib_IdString = (APTR)RELEASESTRING VSTRING;

    D(bug("[AROSTCP](amiga_api.c) ELL_Open: Created user library base @ 0x%p\n", newBase));
#endif
    D(__log(LOG_DEBUG, "Created user library base: 0x%p\n", newBase);)
    if(newBase == NULL)
        return NULL;

    /*
     * Hold the master's reference while the new base initializes, and
     * publish the base only once it is complete: list readers on other
     * CPUs must never see a half-built base.
     */
    newBase->libNode.lib_Node.ln_Succ = NULL;
    newBase->libNode.lib_Node.ln_Pred = NULL;
    ObtainSemaphore(&baselist_semaphore);
    libPtr->lib_OpenCnt++;		/* mark us as having another opener */
    libPtr->lib_Flags &= ~LIBF_DELEXP;	/* prevent delayed expunges */
    ReleaseSemaphore(&baselist_semaphore);

    /*
     * Initialize new library base
     */
    for(i = (WORD *)((struct Library *)newBase + 1);
            i < (WORD *)(newBase + 1);
            i++)
        *i = 0L;
    newBase->libNode.lib_OpenCnt = 1;
    newBase->errnoPtr = (VOID *)&newBase->defErrno;
    newBase->errnoSize = sizeof newBase->defErrno;
    newBase->thisTask = FindTask(NULL);
    newBase->sigIntrMask = SIGBREAKF_CTRL_C;
    initSharing(newBase);

    /* initialize syslog variables */
#if 0 /* initialization to zero is implicit */
    newBase->LogTag = NULL; /* no tag by default, old apps print a tag already */
#endif
    newBase->LogFacility = LOG_USER;
    newBase->LogMask = 0xff;

    /* initialize resolver variables */
    newBase->hErrnoPtr = &newBase->defHErrno;
    newBase->res_socket = -1;
//res_init(&newBase->res_state);

    /* Initialize events list */
    InitSemaphore(&newBase->EventLock);
    NewList((struct List *)&newBase->EventList);

    /* initialize dtable variables */
#if 0 /* initialization to zero is implicit */
    newBase->fdCallback = NULL;
#endif
    newBase->dTableSize = FD_SETSIZE;
    if((newBase->dTable =
                AllocMem(newBase->dTableSize * sizeof(struct socket *) +
                         ((newBase->dTableSize - 1) / NFDBITS + 1) * sizeof(fd_mask),
                         MEMF_CLEAR | MEMF_PUBLIC)) != NULL &&
            openSleepTimer(&newBase->waiter)) {
        ObtainSemaphore(&baselist_semaphore);
        AddTail(&socketBaseList, (struct Node *)newBase);
        ReleaseSemaphore(&baselist_semaphore);
        return (struct Library *)newBase;
    }
    /*
     * There was some error if we reached here. Call Close to clean up.
     */
    {
        extern ULONG *__UL_Close(struct SocketBase *);
        __UL_Close(newBase);
    }
    return NULL;
    AROS_LIBFUNC_EXIT
}

static void freeClosedSharedBases(void);

ULONG *__ELL_Expunge(struct Library *libPtr)
{
#if defined(__AROS__)
    D(bug("[AROSTCP](amiga_api.c) __ELL_Expunge()\n"));
#endif
    /*
     * Since every user gets her own library base, Major library base
     * can be removed immediately after
     */
    ObtainSemaphore(&baselist_semaphore);
    if(libPtr->lib_OpenCnt == 0 && AROSTCP_FLAG_CANEXPUNGE) {
        VOID *freestart;
        ULONG  size;

        if(libPtr == MasterSocketBase)
            freeClosedSharedBases();

#if 0	/* Currently done already  */
        /*
         * unlink SocketBase from System Library list
         */
        Remove((struct Node *)libPtr);
#endif

        freestart = (void *)((IPTR)libPtr - (IPTR)libPtr->lib_NegSize);
        size = libPtr->lib_NegSize + libPtr->lib_PosSize;
        FreeMem(freestart, size);

        ReleaseSemaphore(&baselist_semaphore);
        return NULL; /* no AmigaDos seglist there (for system use) */
    }
    /*
     * here if someone still has us open, or AmiTCP won't let us expunge yet
     */
    libPtr->lib_Flags |= LIBF_DELEXP;	/* set delayed expunge flag */
    SB_Expunged = FALSE;
    ReleaseSemaphore(&baselist_semaphore);
    return NULL;
}

AROS_LH0(ULONG *, Expunge, struct Library *, libPtr, 3, ELL)
{
    AROS_LIBFUNC_INIT
#if defined(__AROS__)
    D(bug("[AROSTCP](amiga_api.c) ELL_Expunge()\n"));
#endif
    return __ELL_Expunge(libPtr);
    AROS_LIBFUNC_EXIT
}

AROS_LH0I(LONG, Null, struct Library *, libPtr, 0, LIB)
{
    AROS_LIBFUNC_INIT
#if defined(__AROS__)
    D(bug("[AROSTCP](amiga_api.c) ELL_Null: WARNING!!! Null() called\n"));
#else
    D(KPrintF("WARNING!!! Null() called\n");)
#endif

    return 0L;
    AROS_LIBFUNC_EXIT
}

/*
 * A socket can name a base whose table it is not in (FIOSETOWN), and the
 * daemon signals so_pgid, so every socket forgets a base before it is freed.
 * Caller holds syscall_semaphore, which FIOGETOWN reads it under.
 */
static void forgetSocketOwner(struct SocketBase *libPtr)
{
    /*
     * The transports' PCB lists, by the names their transports registered
     * them under (net/netmodule.h): the core names no transport's
     * variable, and a list that is not registered - the transports are not
     * part of the running stack - has no socket to look at.
     */
    static const char *const pcblists[] = { "tcb", "udb" };
    const struct netvar *nv;
    struct inpcb *inp;
    struct rawcb *rp;
    struct Node *n;
    int i;
    spl_t s;

    s = splnet();
    /* Sockets with a pcb, those not accepted yet included */
    for(i = 0; i < (int)(sizeof(pcblists) / sizeof(pcblists[0])); i++) {
        if((nv = netvar_find(pcblists[i])) == NULL ||
                nv->nv_size != sizeof(struct inpcbhead))
            continue;
        for(inp = ((struct inpcbhead *)nv->nv_addr)->lh_first; inp;
                inp = inp->inp_list.le_next)
            if(inp->inp_socket && inp->inp_socket->so_pgid == libPtr)
                inp->inp_socket->so_pgid = NULL;
    }
    for(rp = rawcb.rcb_next; rp && rp != &rawcb; rp = rp->rcb_next)
        if(rp->rcb_socket && rp->rcb_socket->so_pgid == libPtr)
            rp->rcb_socket->so_pgid = NULL;

    /* Open or released sockets whose pcb is gone (a reset connection) */
    ObtainSemaphoreShared(&baselist_semaphore);
    for(n = socketBaseList.lh_Head; n->ln_Succ; n = n->ln_Succ) {
        struct SocketBase *b = (struct SocketBase *)n;

        if(b->dTable == NULL)
            continue;
        for(i = 0; i < b->dTableSize; i++)
            if(b->dTable[i] && b->dTable[i]->so_pgid == libPtr)
                b->dTable[i]->so_pgid = NULL;
    }
    ReleaseSemaphore(&baselist_semaphore);
    for(n = releasedSocketList.lh_Head; n->ln_Succ; n = n->ln_Succ)
        if(((struct SocketNode *)n)->sn_Socket->so_pgid == libPtr)
            ((struct SocketNode *)n)->sn_Socket->so_pgid = NULL;
    splx(s);
}

/*
 * Closing a base other tasks of the program may still be inside: as with
 * Roadshow, a program must not do that, but a thread asleep in the base
 * (WaitSelect(), a blocking call) would wake on freed memory. Wake every
 * sleeper but the closer and wait until they have left: from now on they
 * fail with EBADF. Bounded, so a sleeper that never leaves cannot hold the
 * close up. Caller holds the syscall semaphore and has set closing.
 */
#define DRAIN_ROUNDS 100	/* of 50 ms */
static void drainSharedBase(struct SocketBase *p)
{
    static const struct timeval round = { 0, 50000 };
    struct Task *me = FindTask(NULL);
    struct SocketWaiter *w;
    int busy, n;

    p->closer = me;
    for(n = 0; n < DRAIN_ROUNDS; n++) {
        busy = 0;
        ObtainSemaphore(&p->WaiterLock);
        for(w = (struct SocketWaiter *)p->busyWaiters.mlh_Head;
                w->node.mln_Succ; w = (struct SocketWaiter *)w->node.mln_Succ)
            if(w->task != me) {
                busy++;
                wakeup_waiter(w);
            }
        ReleaseSemaphore(&p->WaiterLock);
        if(busy == 0)
            return;
        /* drops the syscall semaphore while it waits */
        tsleep(p, (caddr_t)p, "close", &round);
    }
    __log(LOG_ERR, "Closing a shared base with %ld task(s) still asleep in it", (long)busy);
}

/*
 * A closed shared base is freed on a later close, or at expunge, not at once: a
 * sharer woken by the close may still be on its way out of a call (writing
 * errno through the base). Linked through its library node. Callers hold
 * baselist_semaphore.
 */
static struct MinList closedSharedBases = {
    (struct MinNode *)&closedSharedBases.mlh_Tail, NULL,
    (struct MinNode *)&closedSharedBases.mlh_Head
};

static void freeSocketBase(struct SocketBase *libPtr)
{
    VOID *freestart = (void *)((IPTR)libPtr - (IPTR)libPtr->libNode.lib_NegSize);
    ULONG size = libPtr->libNode.lib_NegSize + libPtr->libNode.lib_PosSize;

    bzero(freestart, size);
    FreeMem(freestart, size);
}

static void freeClosedSharedBases(void)
{
    struct SocketBase *p, *next;

    for(p = (struct SocketBase *)closedSharedBases.mlh_Head;
            (next = (struct SocketBase *)p->libNode.lib_Node.ln_Succ) != NULL; p = next) {
        ObtainSemaphore(&p->WaiterLock);
        if(IsListEmpty((struct List *)&p->busyWaiters)) {
            ReleaseSemaphore(&p->WaiterLock);
            Remove((struct Node *)p);
            freeLentWaiters(p);	/* those handed back after the close */
            freeSocketBase(p);
        } else
            ReleaseSemaphore(&p->WaiterLock);	/* a sleeper never left: keep it */
    }
}

ULONG *__UL_Close(struct SocketBase *libPtr)
{
    struct socket **table;
    LONG tableSize;
    int	 i;

    /*
     * one task may have SocketLibrary opened more than once.
     */
    ObtainSemaphore(&baselist_semaphore);
    freeClosedSharedBases();
    if(--libPtr->libNode.lib_OpenCnt > 0) {
        ReleaseSemaphore(&baselist_semaphore);
        return NULL;
    }
    ReleaseSemaphore(&baselist_semaphore);
#ifdef DEBUG
#if defined(__AROS__)
    D(bug("[AROSTCP](amiga_api.c) __UL_Close: Closing proc 0x%lx base 0x%lx\n", libPtr->thisTask, libPtr));
#endif
    /* Do not call __log here. If NETTRACE is calling CloseLibrary
       __log will call back on NETTRACE which will cause hang in close
      procedure. This was affecting normal and debug build because
      DEBUG is always defined in conf.h */
    /*__log(LOG_DEBUG, "Closing proc 0x%lx base 0x%lx\n",
      libPtr->thisTask, libPtr);*/
#endif

    /*
     * Since library base is to be closed, all sockets referenced by this
     * library base must be closed too. Next piece of code searches for open
     * sockets and calls CloseSocket() on our own library base. It is safe
     * to call since Forbid() state is broken if semaphore needs to be waited.
     *
     * Note that the close may linger. In such case the linger time will be
     * waited. The linger may be interrupted by any signal in sigIntrMask.
     */
    libPtr->fdCallback = NULL; /* don't call the callback any more */
    ObtainSyscallSemaphore(libPtr);
    /*
     * From here no other task can name the base (FIOSETOWN) or dup into
     * its table. It stays listed: a lingering close finds it for tsleep().
     */
    libPtr->closing = TRUE;
    if(libPtr->shared)
        drainSharedBase(libPtr);
    /*
     * dTable may be NULL if Open() failed before allocating it and called
     * us to clean up (dTableSize is set before dTable is allocated).
     * A linger drops the semaphore, so re-read the table every round.
     */
    if(libPtr->dTable)
        for(i = 0; i < libPtr->dTableSize; i++)
            if(FD_ISSET(i, (fd_set *)(libPtr->dTable + libPtr->dTableSize)))
                closeSocketLocked(i, libPtr);
    forgetSocketOwner(libPtr);
    /* a late caller of a shared base finds no table rather than a freed one */
    table = libPtr->dTable;
    tableSize = libPtr->dTableSize;
    libPtr->dTable = NULL;
    libPtr->dTableSize = 0;
    ReleaseSyscallSemaphore(libPtr);

    ObtainSemaphore(&baselist_semaphore);
    /* A failed Open() cleans up through here without publishing the base. */
    if(libPtr->libNode.lib_Node.ln_Succ != NULL) {
        Remove((struct Node *)libPtr);
        libPtr->libNode.lib_Node.ln_Succ = NULL;
        libPtr->libNode.lib_Node.ln_Pred = NULL;
    }
    ReleaseSemaphore(&baselist_semaphore);

    closeSleepTimer(&libPtr->waiter);
    freeLentWaiters(libPtr);

    freeDataBuffer(&libPtr->hostents);
    freeDataBuffer(&libPtr->netents);
    freeDataBuffer(&libPtr->protoents);
    freeDataBuffer(&libPtr->servents);

    if(table)
        FreeMem(table, tableSize * sizeof(struct socket *) +
                ((tableSize - 1) / NFDBITS + 1) * sizeof(fd_mask));

    res_cleanup_db(&libPtr->res_state);

    ObtainSemaphore(&baselist_semaphore);
    if(libPtr->shared)
        AddTail((struct List *)&closedSharedBases, (struct Node *)libPtr);
    else
        freeSocketBase(libPtr);
    MasterSocketBase->lib_OpenCnt--;
    /*
     * If no more libraries are open and delayed expunge is asked,
     * ELL_expunge() is called.
     */
    if(MasterSocketBase->lib_OpenCnt == 0 &&
            (MasterSocketBase->lib_Flags & LIBF_DELEXP)) {
        __ELL_Expunge(MasterSocketBase);
    }
    ReleaseSemaphore(&baselist_semaphore);

    return NULL; /* always return null */
}

AROS_LH0(ULONG *, Close, struct SocketBase *, libPtr, 2, UL)
{
    AROS_LIBFUNC_INIT
#if defined(__AROS__)
    D(bug("[AROSTCP](amiga_api.c) ELL_Close()\n"));
#endif
    return __UL_Close(libPtr);
    AROS_LIBFUNC_EXIT
}

/*
 * A base for an fd.library hook caller that has none, for one call. It only
 * sleeps: no library vectors, no descriptor table, and FIOSETOWN will not
 * name it, so closing it needs no socket or owner sweep. It is listed so the
 * socket code finds it (FindSocketBase) and a stack shutdown breaks it.
 */
struct SocketBase *api_hookbase_open(VOID)
{
    struct SocketBase *p;
    BOOL ok;

    if((p = AllocMem(sizeof(*p), MEMF_CLEAR | MEMF_PUBLIC)) == NULL)
        return NULL;
    p->errnoPtr = (VOID *)&p->defErrno;
    p->errnoSize = sizeof p->defErrno;
    p->thisTask = FindTask(NULL);
    p->sigIntrMask = SIGBREAKF_CTRL_C;
    p->hErrnoPtr = &p->defHErrno;
    p->res_socket = -1;
    p->hookBase = TRUE;
    InitSemaphore(&p->EventLock);
    NewList((struct List *)&p->EventList);
    initSharing(p);

    ok = openSleepTimer(&p->waiter);
    if(ok) {
        ObtainSemaphore(&baselist_semaphore);
        ok = MasterSocketBase != NULL &&
             (api_state == API_SHOWN || api_state == API_HIDDEN);
        if(ok) {
            AddTail(&socketBaseList, (struct Node *)p);
            MasterSocketBase->lib_OpenCnt++;	/* holds off the expunge */
        }
        ReleaseSemaphore(&baselist_semaphore);
    }
    if(!ok) {
        closeSleepTimer(&p->waiter);
        FreeMem(p, sizeof(*p));
        return NULL;
    }
    return p;
}

VOID api_hookbase_close(struct SocketBase *p)
{
    /* As in __UL_Close(), decide and run the expunge under one hold. */
    ObtainSemaphore(&baselist_semaphore);
    Remove((struct Node *)p);
    MasterSocketBase->lib_OpenCnt--;
    if(MasterSocketBase->lib_OpenCnt == 0 &&
            (MasterSocketBase->lib_Flags & LIBF_DELEXP))
        __ELL_Expunge(MasterSocketBase);
    ReleaseSemaphore(&baselist_semaphore);

    closeSleepTimer(&p->waiter);
    FreeMem(p, sizeof(*p));
}


#if defined(ENABLE_FDLIBRARY)
extern BOOL fdhooks_setup(void);        /* amiga_fdhooks.c */
extern void fdhooks_cleanup(void);
#endif

BOOL api_init()
{
    extern void select_init(void);
    extern f_void ExecLibraryList_funcTable[];
    extern ULONG Miami_InitFuncTable[];
    extern ULONG NetServices_InitFuncTable[];

#if defined(__AROS__)
    D(bug("[AROSTCP](amiga_api.c) api_init()\n"));
#endif

    if(api_state != API_SCRATCH)
        return TRUE;

    AROSTCP_FLAG_CANEXPUNGE = FALSE;

    MasterSocketBase = MakeLibrary(ExecLibraryList_funcTable,
#if !defined(__AROS__)
                                   (UWORD *)&Library_initTable,
#else
                                   NULL,
#endif
                                   NULL,
                                   sizeof(struct Library),
                                   BNULL);
    if(MasterSocketBase == NULL)
        return FALSE;
#if defined(__AROS__)
    ((struct Library *)MasterSocketBase)->lib_Node.ln_Type = NT_LIBRARY;
    ((struct Library *)MasterSocketBase)->lib_Node.ln_Name = (APTR)SOCLIBNAME;
    ((struct Library *)MasterSocketBase)->lib_Flags = (LIBF_SUMUSED | LIBF_CHANGED);
    ((struct Library *)MasterSocketBase)->lib_Version = VERSION;
    ((struct Library *)MasterSocketBase)->lib_Revision = REVISION;
    ((struct Library *)MasterSocketBase)->lib_IdString = (APTR)RELEASESTRING VSTRING;

    D(bug("[AROSTCP](amiga_api.c) api_init: Created master library base: 0x%p\n", MasterSocketBase));
#endif
    D(Printf("Created master library base: 0x%p\n", MasterSocketBase);)
    if(MasterSocketBase == NULL)
        return FALSE;

    MasterMiamiBase = MakeLibrary(Miami_InitFuncTable,
#if !defined(__AROS__)
                                  (UWORD *)&Miami_initTable,
#else
                                  NULL,
#endif
                                  NULL,
                                  sizeof(struct Library),
                                  BNULL);
    if(MasterMiamiBase == NULL)
        return FALSE;
#if defined(__AROS__)
    ((struct Library *)MasterMiamiBase)->lib_Node.ln_Type = NT_LIBRARY;
    ((struct Library *)MasterMiamiBase)->lib_Node.ln_Name = (APTR)MIAMILIBNAME;
    ((struct Library *)MasterMiamiBase)->lib_Flags = (LIBF_SUMUSED | LIBF_CHANGED);
    ((struct Library *)MasterMiamiBase)->lib_Version = MIAMI_VERSION;
    ((struct Library *)MasterMiamiBase)->lib_Revision = MIAMI_REVISION;
    ((struct Library *)MasterMiamiBase)->lib_IdString = (APTR)RELEASESTRING MIAMI_VSTRING;

    D(bug("[AROSTCP](amiga_api.c) api_init: Created MIAMI library base: 0x%p\n", MasterMiamiBase));
#endif
    D(Printf("Created master miami.library base: 0x%p\n", MasterMiamiBase);)
    if(MasterMiamiBase == NULL)
        return FALSE;

    /* netservices.library: the managed-service registry.  A conventional
     * single shared base (no per-opener MakeLibrary in its Open), holding no
     * SocketBase.  The registry data was already initialised by
     * netservice_registry_init() in init_all(). */
    MasterNetServicesBase = MakeLibrary(NetServices_InitFuncTable,
                                        NULL,
                                        NULL,
                                        sizeof(struct NetServicesBase),
                                        BNULL);
    if(MasterNetServicesBase == NULL)
        return FALSE;
    ((struct Library *)MasterNetServicesBase)->lib_Node.ln_Type = NT_LIBRARY;
    ((struct Library *)MasterNetServicesBase)->lib_Node.ln_Name = (APTR)NETSERVICESNAME;
    ((struct Library *)MasterNetServicesBase)->lib_Flags = (LIBF_SUMUSED | LIBF_CHANGED);
    ((struct Library *)MasterNetServicesBase)->lib_Version = NETSERVICES_VERSION;
    ((struct Library *)MasterNetServicesBase)->lib_Revision = NETSERVICES_REVISION;
    ((struct Library *)MasterNetServicesBase)->lib_IdString = (APTR)RELEASESTRING VSTRING;
    D(bug("[AROSTCP](amiga_api.c) api_init: Created netservices.library base: 0x%p\n", MasterNetServicesBase));

    InitSemaphore(&syscall_semaphore);
    InitSemaphore(&syscall_gate);
    InitSemaphore(&api_semaphore);
    InitSemaphore(&api_gate);
    InitSemaphore(&baselist_semaphore);
    dns_cache_init();   /* before any base exists to look names up */
    select_init(); /* initializes data Select() needs */
    NewList(&socketBaseList);
    NewList(&garbageSocketBaseList);
    NewList(&releasedSocketList);

#if defined(ENABLE_FDLIBRARY)
    /* Open fd.library and publish the network operation hooks.  Failure is
       non-fatal: sdFind() falls back to the private descriptor bitmask. */
    fdhooks_setup();
#endif

    api_state = API_INITIALIZED;
    return TRUE;
}

LONG nthLibrary = 0;

/*
 * Forbid() does not keep other CPUs out of SysBase->LibList: OpenLibrary()
 * takes execlock.resource's lock for it, so take that one too.
 */
static APTR liblist_lock(BOOL write)
{
#if defined(__AROSPLATFORM_SMP__)
    APTR ExecLockBase = OpenResource("execlock.resource");

    if(ExecLockBase) {
        ObtainSystemLock(&SysBase->LibList,
                         write ? SPINLOCK_MODE_WRITE : SPINLOCK_MODE_READ, LOCKF_FORBID);
        return ExecLockBase;
    }
#endif
    Forbid();
    return NULL;
}

static void liblist_unlock(APTR ExecLockBase)
{
#if defined(__AROSPLATFORM_SMP__)
    if(ExecLockBase) {
        ReleaseSystemLock(&SysBase->LibList, LOCKF_FORBID);
        return;
    }
#endif
    Permit();
}

BOOL api_show()
{
    struct Node *libNode;
    STRPTR libName = SOCLIBNAME;
    APTR lock;

#if defined(__AROS__)
    D(bug("[AROSTCP](amiga_api.c) api_show()\n"));
#endif

    if(api_state == API_SHOWN)
        return TRUE;
    if(api_state == API_SCRATCH)
        return FALSE;

    lock = liblist_lock(FALSE);
    for(libNode = SysBase->LibList.lh_Head; libNode->ln_Succ;
            libNode = libNode->ln_Succ) {
        if(!strncmp(libNode->ln_Name, libName, sizeof(SOCLIBNAME) - 3)) {
#ifdef DEBUG
            int i;
            if(libNode->ln_Name[sizeof(SOCLIBNAME) - 3] == '\0')
                i = 1;
            else
                i = (BYTE)(libNode->ln_Name[sizeof(SOCLIBNAME) - 2] - '0' + 1);
            if(nthLibrary < i)
                nthLibrary = i;
#else
            liblist_unlock(lock);
            return FALSE;
#endif
        }
    }
    liblist_unlock(lock);
#ifdef DEBUG
    if(nthLibrary > 8)
        return FALSE;
    if(nthLibrary) {
        libName[sizeof(SOCLIBNAME) - 3] = '.';
        libName[sizeof(SOCLIBNAME) - 2] = '0' + nthLibrary;
        libName[sizeof(SOCLIBNAME) - 1] = '\0';
        MasterSocketBase->lib_Node.ln_Name = libName;
    }
#endif
    AddLibrary(MasterSocketBase);
    AddLibrary(MasterMiamiBase);
    AddLibrary(MasterNetServicesBase);
    api_state = API_SHOWN;

    return TRUE;
}

VOID api_hide()
{
    APTR lock;

#if defined(__AROS__)
    D(bug("[AROSTCP](amiga_api.c) api_hide()\n"));
#endif

    if(api_state != API_SHOWN)
        return;
    lock = liblist_lock(TRUE);
    /* unlink Master SocketBase from System Library list */
    Remove((struct Node *)MasterSocketBase);
    Remove((struct Node *)MasterMiamiBase);
    Remove((struct Node *)MasterNetServicesBase);
    liblist_unlock(lock);
    api_state = API_HIDDEN;
}

VOID api_setfunctions() /* DOES NOTHING NOW */
{
    /*  struct Node *node2move; */

#if defined(__AROS__)
    D(bug("[AROSTCP](amiga_api.c) api_setfunctions()\n"));
#endif

    if(api_state == API_SCRATCH)
        return;
    if(api_state == API_SHOWN) {
        /* unlink Master SocketBase from System Library list */
        APTR lock = liblist_lock(TRUE);
        Remove((struct Node *)MasterNetServicesBase);
        Remove((struct Node *)MasterMiamiBase);
        Remove((struct Node *)MasterSocketBase);
        liblist_unlock(lock);
    }

    /* here SetFunction()s to patch libray calls (forbid()/permit()) */
    /*  while(node2move = RemHead(&socketBaseList))
        AddTail(&garbageSocketBaseList, node2move); */
    api_state = API_FUNCTIONPATCHED;
}

/*
 * Send CTRL_C to all tasks having socketbase open.
 */
VOID api_sendbreaktotasks()
{
    struct Node *libNode;

#if defined(__AROS__)
    D(bug("[AROSTCP](amiga_api.c) api_sendbreaktotask()\n"));
#endif

    ObtainSemaphoreShared(&baselist_semaphore);
    for(libNode = socketBaseList.lh_Head; libNode->ln_Succ;
            libNode = libNode->ln_Succ) {
        struct SocketBase *sb = (struct SocketBase *)libNode;
        struct SocketWaiter *w;

        if(sb->thisTask && sb->thisTask != Nettrace_Task)
            Signal(sb->thisTask, SIGBREAKF_CTRL_C);
        /* the tasks of a shared base asleep in the stack */
        ObtainSemaphore(&sb->WaiterLock);
        for(w = (struct SocketWaiter *)sb->busyWaiters.mlh_Head;
                w->node.mln_Succ;
                w = (struct SocketWaiter *)w->node.mln_Succ)
            Signal(w->task, SIGBREAKF_CTRL_C);
        ReleaseSemaphore(&sb->WaiterLock);
    }

    ReleaseSemaphore(&baselist_semaphore);
}

ULONG api_reconfig_state = NETRC_ONLINE;
ULONG api_reconfig_generation = 0;
ULONG api_reconfig_expected = 0;          /* subscribers signalled at reconfigure-begin */
volatile ULONG api_reconfig_acked = 0;    /* how many have acked (SBTC_RECONFIG_ACK) */

/*
 * Reconfigure notification.  Signals every open consumer that set
 * SBTC_SIG_RECONFIG_MASK (the NETTRACE task is skipped; the Master base is not
 * on socketBaseList).  begin=TRUE marks the start of an in-place reload and
 * sets the state to NETRC_RECONFIGURING; begin=FALSE marks the end, bumps the
 * generation and returns the state to NETRC_ONLINE.  A woken consumer reads
 * SBTC_RECONFIG_STATE/SBTC_RECONFIG_GENERATION to tell begin from end.
 */
VOID api_sendreconfig(BOOL begin)
{
    struct Node *libNode;

#if defined(__AROS__)
    D(bug("[AROSTCP](amiga_api.c) api_sendreconfig(begin=%ld)\n", (long)begin));
#endif

    ULONG count = 0;

    if(begin) {
        api_reconfig_state = NETRC_RECONFIGURING;
        api_reconfig_acked = 0;         /* reset the ack tally for this begin */
    } else {
        api_reconfig_generation++;
        api_reconfig_state = NETRC_ONLINE;
    }

    ObtainSemaphoreShared(&baselist_semaphore);
    for(libNode = socketBaseList.lh_Head; libNode->ln_Succ;
            libNode = libNode->ln_Succ) {
        struct SocketBase *sb = (struct SocketBase *)libNode;
        if(sb->thisTask && sb->thisTask != Nettrace_Task && sb->sigReconfigMask) {
            Signal(sb->thisTask, sb->sigReconfigMask);
            count++;
        }
    }
    ReleaseSemaphore(&baselist_semaphore);

    if(begin)
        api_reconfig_expected = count;  /* how many acks to wait for (net_reload) */
}

/*
 * Change notifications: signal every consumer subscribed to
 * SBTC_SIG_ADDRESS_CHANGE_MASK that an interface address was added or
 * removed (fired centrally from rt_newaddrmsg() on RTM_NEWADDR/RTM_DELADDR,
 * so it covers both IPv4 and IPv6), or to SBTC_SIG_HOSTNAME_CHANGE_MASK that
 * the host name changed (sethostname()). A woken consumer reads the state
 * again (SIOCGIFCONF, gethostname()).
 */
#define API_CHANGE_ADDRESS  0x1
#define API_CHANGE_HOSTNAME 0x2
static ULONG api_change_pending;        /* API_CHANGE_* not sent yet */

static VOID api_sendchange(ULONG which)
{
    struct Node *libNode;

    if(api_state != API_SHOWN)
        return;         /* no external consumers before the API is visible */

    /*
     * The stack task (SLAAC, the end of duplicate address detection) does
     * not wait for the list: a task opening or
     * closing the library holds it and may wait for the stack. Without it
     * the signal is left pending, and api_addrchange_retry() sends it from
     * the stack's next timer tick.
     */
    if(FindTask(NULL) == AROSTCP_Task) {
        if(!AttemptSemaphoreShared(&baselist_semaphore)) {
            api_change_pending |= which;
            return;
        }
    } else
        ObtainSemaphoreShared(&baselist_semaphore);
    which |= api_change_pending;
    api_change_pending = 0;
    for(libNode = socketBaseList.lh_Head; libNode->ln_Succ;
            libNode = libNode->ln_Succ) {
        struct SocketBase *sb = (struct SocketBase *)libNode;
        ULONG mask = 0;

        if(which & API_CHANGE_ADDRESS)
            mask |= sb->sigAddrChangeMask;
        if(which & API_CHANGE_HOSTNAME)
            mask |= sb->sigHostChangeMask;
        if(sb->thisTask && sb->thisTask != Nettrace_Task && mask)
            Signal(sb->thisTask, mask);
    }
    ReleaseSemaphore(&baselist_semaphore);
}

VOID api_sendaddrchange(VOID)
{
    api_sendchange(API_CHANGE_ADDRESS);
}

VOID api_sendhostchange(VOID)
{
    api_sendchange(API_CHANGE_HOSTNAME);
}

/* A change signal the stack task could not send yet (api_sendchange()). */
VOID api_addrchange_retry(VOID)
{
    if(api_change_pending)
        api_sendchange(0);
}

/*
 * Log which tasks still hold a socket base open.  Called when a CTRL-C
 * shutdown cannot complete because an opener did not close its base, so the
 * log names the culprit(s) instead of only reporting a count.  The Master
 * base and the NETTRACE task's base are the expected baseline and are skipped.
 */
VOID api_logopeners(VOID)
{
    struct Node *libNode;
    struct { struct Task *task; char name[48]; } held[8];
    int n = 0, i;

    ObtainSemaphoreShared(&baselist_semaphore);
    for(libNode = socketBaseList.lh_Head; libNode->ln_Succ && n < 8;
            libNode = libNode->ln_Succ)
    {
        struct SocketBase *sb = (struct SocketBase *)libNode;
        struct Task *t = sb->thisTask;
        const char *nm;
        int j;

        if(sb == (struct SocketBase *)MasterSocketBase || t == Nettrace_Task)
            continue;

        nm = sb->shared ? "(shared by a program)" :
             (t && t->tc_Node.ln_Name) ? t->tc_Node.ln_Name : "(unnamed)";
        held[n].task = t;
        for(j = 0; j < (int)sizeof(held[n].name) - 1 && nm[j]; j++)
            held[n].name[j] = nm[j];
        held[n].name[j] = '\0';
        n++;
    }
    ReleaseSemaphore(&baselist_semaphore);

    for(i = 0; i < n; i++)
        __log(LOG_ERR, "bsdsocket.library still held by task '%s' (0x%p)",
              held[i].name, (IPTR)held[i].task);
}


VOID api_deinit()
{
#if defined(__AROS__)
    D(bug("[AROSTCP](amiga_api.c) api_deinit()\n"));
#endif
#if DIAGNOSTIC
    if(FindTask(NULL) != AROSTCP_Task) {
#if defined(__AROS__)
        D(bug("[AROSTCP](amiga_api.c) api_deinit: The calling task of api_deinit() was not bsdsocket.library's"));
#endif
        __log(LOG_ERR,
              "The calling task of api_deinit() was not bsdsocket.library's");
    }
#endif
    if(api_state == API_SHOWN || api_state == API_HIDDEN)
        api_setfunctions();
    if(api_state == API_SCRATCH)
        return;

#if defined(ENABLE_FDLIBRARY)
    fdhooks_cleanup();
#endif

    Forbid();
    /*
     * Force the real expunge (not just a delayed-expunge mark) so the base
     * memory is actually freed instead of leaked when we drop the pointer.
     */
    AROSTCP_FLAG_CANEXPUNGE = TRUE;
    if(MasterMiamiBase) {
        __ELL_Expunge(MasterMiamiBase);
        MasterMiamiBase = NULL;
    }
    if(MasterSocketBase) {
        AROSTCP_FLAG_CANEXPUNGE = TRUE;
        __ELL_Expunge(MasterSocketBase);
        MasterSocketBase = NULL;
        SB_Expunged = TRUE;
        Signal(AROSTCP_Task, SIGBREAKF_CTRL_F);
    }
    Permit();

    /*
     * if SB_Expunged == FALSE, waiting until last UL_Close() expunges
     * our library.
     */
    while(SB_Expunged == FALSE)
        Wait(SIGBREAKF_CTRL_F);

    api_state = API_SCRATCH;
}

/* SBTC_ERROR_HOOK: the hook runs on the caller, which is the task to set */
static void callErrorHook(struct SocketBase *libPtr, ULONG action, LONG code)
{
    struct Hook *hook = libPtr->errorHook;
    struct ErrorHookMsg ehm;

    ehm.ehm_Size = sizeof(ehm);
    ehm.ehm_Action = action;
    ehm.ehm_Code = code;
    AROS_UFC3NR(void, hook->h_Entry,
                AROS_UFCA(struct Hook *, hook, A0),
                AROS_UFCA(APTR, NULL, A2),
                AROS_UFCA(struct ErrorHookMsg *, &ehm, A1));
}

VOID writeHErrnoValue(struct SocketBase *libPtr)
{
    if(libPtr->errorHook)
        callErrorHook(libPtr, EHMA_Set_h_errno, *libPtr->hErrnoPtr);
}

VOID writeErrnoValue(struct SocketBase *libPtr, int error)
{
#if defined(__AROS__)
    D(bug("[AROSTCP](amiga_api.c) writeErrnoValue()\n"));
#endif
    /*
     * errnoSize is now restricted to 1, 2 or 4
     */
    BYTE erri = libPtr->errnoSize;

    /*
     * With a hook the caller gets its errno through it. The errno pointer
     * is the opener's, which another task of a shared base must not write.
     */
    if(libPtr->errorHook) {
        callErrorHook(libPtr, EHMA_Set_errno, error);
        if(FindTask(NULL) != libPtr->thisTask)
            return;
    }

    if(erri == 4) {
        *(ULONG *)libPtr->errnoPtr = (ULONG)error;
        return;
    }
    if(erri == 2) {
        *(UWORD *)libPtr->errnoPtr = (UWORD)error;
        return;
    }
    /* size must be 1 */
    *(UBYTE *)libPtr->errnoPtr = (UBYTE)error;
    return;
}

int readErrnoValue(struct SocketBase *libPtr)
{
#if defined(__AROS__)
    D(bug("[AROSTCP](amiga_api.c) readErrnoValue()\n"));
#endif
    /*
     * errnoSize is now restricted to 1, 2 or 4
     */
    BYTE erri = libPtr->errnoSize;

    if(erri == 4) {
        return *(ULONG *)libPtr->errnoPtr;
    }
    if(erri == 2) {
        return *(UWORD *)libPtr->errnoPtr;
    }
    /* size must be 1 */
    return *(UBYTE *)libPtr->errnoPtr;
}

