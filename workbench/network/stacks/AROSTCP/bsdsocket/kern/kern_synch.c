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

#include <conf.h>

#include <sys/param.h>
#include <sys/systm.h>
#include <sys/synch.h>
#include <sys/queue2.h>
#include <sys/syslog.h>

#include <kern/amiga_includes.h>

#include <api/amiga_api.h>
#include <kern/netdiag.h>
#include <sys/mbuf.h>

#include <proto/exec.h>

/*
 * Note about spl-functions: this implementation does NOT check for software
 * interrupts when returning to level spl 0 (not needed on AmigaOS, see the
 * bottom of this file).
 */

/*
 * Sleeping threads are hashed by 'chan' onto sleep queues.
 */

#define	SLEEP_QUEUE_SIZE	32	/* power of 2 */
#define	SLEEP_HASH(x)	(((IPTR)(x)>>5) & (SLEEP_QUEUE_SIZE - 1))

queue_head_t	sleep_queue[SLEEP_QUEUE_SIZE];

/*
 * semaphore protecting sleep queues
 */
struct SignalSemaphore sleep_semaphore;
static BOOL sleep_initialized = FALSE;

/*
 * Sleep system initialization.
 */
BOOL
sleep_init(void)
{
    register int i;

#if defined(__AROS__)
    D(bug("[AROSTCP](kern_synch.c) sleep_init()\n"));
#endif

    if(!sleep_initialized) {
        /*
         * initialize the semaphore protecting sleep queues
         */
        InitSemaphore(&sleep_semaphore);

        /*
         * initialize the sleep queues
         */
        for(i = 0; i < SLEEP_QUEUE_SIZE; i++)
            queue_init(&sleep_queue[i]);

        sleep_initialized = TRUE;
    }
    return TRUE;
}

void
tsleep_send_timeout(struct SocketWaiter *p,
                    const struct timeval *time_out)
{
#if defined(__AROS__)
    D(bug("[AROSTCP](kern_synch.c) tsleep_send_timeout()\n"));
#endif
    /*
     * A previous timeout may have left the timer port in PA_IGNORE (set by
     * tsleep_abort_timeout() to suppress a late reply). Restore PA_SIGNAL
     * before draining the aborted request so that the reply's port signal is
     * delivered and the WaitIO() below completes instead of stalling.
     */
    p->timerPort->mp_Flags = PA_SIGNAL;
    /*
     * Make sure that the timer message is back from the timer device
     */
    if(p->timer->tr_node.io_Message.mn_Node.ln_Type != NT_UNKNOWN) {
        /*
         * abort previous timeout if it has not been completed yet
         */
        if(p->timer->tr_node.io_Message.mn_Node.ln_Type != NT_REPLYMSG) {
            AbortIO((struct IORequest *)(p->timer));
        }
        /*
         * Remove timerequest from reply port.
         */
        WaitIO((struct IORequest *)p->timer);
        /*
         * Set the node type to NT_UNKNOWN to mark that it is referenced only by
         * the p->timer.
         */
        p->timer->tr_node.io_Message.mn_Node.ln_Type = NT_UNKNOWN;
#if 0
        /*
         * Make sure the signal gets cleared.
         *
         * if this is not done, the tsleep_main will do one unnecessary round
         * IF the signal was set. IS THIS WORTH OF IT?
         */
        SetSignal(0, 1 << p->timerPort->mp_SigBit);
#endif
    }
    /*
     * send timeout request if necessary
     */
    if(time_out) {
        /*
         * set the timeout
         */
        p->timer->tr_time.tv_secs = time_out->tv_sec;
        p->timer->tr_time.tv_micro = time_out->tv_usec;
        /*
         * Enable signalling again
         */
        p->timerPort->mp_Flags = PA_SIGNAL;
        /*
         * send the request to the timer device
         */
        BeginIO((struct IORequest *)(p->timer));
    }
}

void
tsleep_abort_timeout(struct SocketWaiter *p,
                     const struct timeval *time_out)
{
#if defined(__AROS__)
    D(bug("[AROSTCP](kern_synch.c) tsleep_abort_timeout()\n"));
#endif
    if(time_out) {
        /* do not signal us any more */
        p->timerPort->mp_Flags = PA_IGNORE;
    }
}

void
tsleep_enter(struct SocketWaiter *p,
             caddr_t chan,		/* 'channel' to wait on */
             const char *wmesg)		/* reason to sleep */
{
    register queue_t	q;
#if defined(__AROS__)
    D(bug("[AROSTCP](kern_synch.c) tsleep_enter()\n"));
#endif
    /*
     * Zero is a reserved value, used to indicate
     * that we have been woken up and are no longer on
     * the sleep queues.
     */

#if DIAGNOSTIC
    if(chan == 0)
        panic("tsleep");
#endif

    /*
     * The sleep_semaphore protects the sleep queues and
     * sleep fields of the waiters.
     *
     * When the process is in a sleep queue its wchan field is nonzero.
     */
    ObtainSemaphore(&sleep_semaphore);
    p->wchan = chan;
    p->wmesg = wmesg;
    q = &sleep_queue[SLEEP_HASH(chan)];
    queue_enter(q, p, struct SocketWaiter *, sleep_link);
    ReleaseSemaphore(&sleep_semaphore);
}

int
tsleep_main(struct SocketBase *base, struct SocketWaiter *p, ULONG wakemask)
{
    ULONG sigmask, bmask, timermask;
    struct timerequest *timerReply;
    register queue_t q;
    int result, awakened;
#if defined(__AROS__)
    D(bug("[AROSTCP](kern_synch.c) tsleep_main()\n"));
#endif
    /*
     * Set the signal mask for the wait
     */
    timermask = 1 << p->timerPort->mp_SigBit;
    sigmask = timermask | base->sigIntrMask | wakemask;

    for(;;) {
        /*
         * wait for timeout, wakeup or interrupt
         */
        bmask = Wait(sigmask);

        /*
         * Check if we were interrupted
         */
        if(bmask & base->sigIntrMask & ~wakemask) {
            result = EINTR;
            break;
        }

        /*
         * Check for user signals
         */
        if(bmask & wakemask) {
            result = ERESTART;
            break;
        }

        /*
         * check if we were woken up.
         *
         * If p->wchan is zero then the wakener has removed us from
         * the sleep queue.
         *
         * Wait() may return for the timer or another signal while wakeup()
         * runs on another CPU. wakeup() clears wchan before it signals
         * p->task through p->timerPort, so read it under the same
         * semaphore: once it reads zero here, wakeup() is done with this
         * waiter and the caller may close or return it.
         */
        ObtainSemaphore(&sleep_semaphore);
        awakened = (p->wchan == 0);
        ReleaseSemaphore(&sleep_semaphore);
        if(awakened) {
            /*
             * Set back the signals which interrupted us so that user program can
             * detect them
             */
            bmask &= base->sigIntrMask | wakemask;
            if(bmask)
                SetSignal(bmask, bmask);

            return 0;			/* return success */
        }

        /*
         * check if we got the timer reply signal and message
         */
        if(bmask & timermask &&
                (timerReply = (struct timerequest *)GetMsg(p->timerPort))) {
            if(timerReply == p->timer) { /* sanity check */
                /*
                 * timeout expired.
                 *
                 * Set the node type to NT_UNKNOWN to mark that it is referenced only by
                 * the p->timer.
                 */
                timerReply->tr_node.io_Message.mn_Node.ln_Type = NT_UNKNOWN;

                result = EWOULDBLOCK;
                break;
            } else {
                /*
                 * A message that is not our timer request turned up on
                 * the port. Reply it to its real owner rather than
                 * dropping (leaking) it, then keep waiting.
                 */
                ReplyMsg((struct Message *)timerReply);
            }
        }

    } /* for */

    /* Return path when sleeper has to be removed from the sleep queue */

    /*
     * Set back the signals which interrupted us so that user program can
     * detect them
     */
    bmask &= base->sigIntrMask | wakemask;
    if(bmask)
        SetSignal(bmask, bmask);

    /*
     * remove from the sleep queue
     */
    ObtainSemaphore(&sleep_semaphore);
    /*
     * If p_chan is nonzero then we still are on the sleep queue and
     * need to be removed from there.
     */
    if(p->wchan != 0) {
        q = &sleep_queue[SLEEP_HASH(p->wchan)];
        p->wchan = (char *)0;
        queue_remove(q, p, struct SocketWaiter *, sleep_link);
    }
    ReleaseSemaphore(&sleep_semaphore);

    return result;
}

/*
 * General sleep call.
 * NOTE: the caller is inside a library call (api/amiga_api.h): it has the
 * fence and the calls' lock, which are let go for the sleep.
 * Suspends current process until a wakeup is made on chan.
 * Sleeps at most the time specified in a time_out (NULL means no timeout).
 * Lowers the current spl-level to 0 while in sleep.
 * Returns 0 if awakened, EWOULDBLOCK if the timeout expires and
 * EINTR if interrupted.
 */
int
tsleep(struct SocketBase *p,  /* Library base through which this call came */
       caddr_t chan,	      /* 'channel' to wait on */
       const char *wmesg,	      /* reason to sleep */
       const struct timeval *time_out) /* timeout as timeval structure */
{
    return tsleep_sem(p, chan, wmesg, time_out, NULL);
}

extern struct SignalSemaphore spl_semaphore;

/*
 * tsleep() for a caller that tested what it waits for under a lock of its
 * own (a socket buffer's) and not under the stack's: sem, which it holds,
 * is let go once the caller is on the sleep queue - whoever changes the
 * condition takes it before waking, so no wakeup falls between the test
 * and the sleep - and is taken again, as often as it was held, before
 * the return. The stack's lock is let go for the sleep only if the caller
 * has it.
 */
int
tsleep_sem(struct SocketBase *p, caddr_t chan, const char *wmesg,
           const struct timeval *time_out, struct SignalSemaphore *sem)
{
    int result;
    spl_t old_spl = SPL0;
    BOOL had_spl, api_shared = FALSE;
    WORD held = 0, api_held = 0, i;
    struct Task *me = FindTask(NULL);
    struct SocketWaiter *w;
#if defined(__AROS__)
    D(bug("[AROSTCP](kern_synch.c) tsleep()\n"));
#endif

    /*
     * The stack's task must never sleep here: it would wait on another
     * base's signals with the stack's work undone, and give up a
     * syscall_semaphore it does not hold. Counted always, so that a stack
     * that stopped can be asked whether this is why (kern/netdiag.h).
     */
    if(FindTask(NULL) == AROSTCP_Task) {
        netdiag.tsleep_stack++;
        netdiag.tsleep_wmesg = wmesg;
    }

#if DIAGNOSTIC
    if(FindTask(NULL) == AROSTCP_Task) {
        log(LOG_ERR, "TCP/IP stack did tsleep() itself!");
        return (EINVAL);
    }
#endif

#if DIAGNOSTIC
    if(p == NULL) {
        log(LOG_ERR, "tsleep() called with NULL SocketBase pointer!");
        return (EINVAL);
    }
#endif


    /*
     * A shared base being closed: its threads leave rather than sleep, and
     * only the closing task sleeps in it (a lingering close).
     */
    if(p->closing && p->shared && FindTask(NULL) != p->closer)
        return (EBADF);

    /* the opener's waiter, or one lent to this thread of a shared base */
    if((w = waiter_obtain(p)) == NULL)
        return (ENOMEM);

    tsleep_send_timeout(w, time_out);

    tsleep_enter(w, chan, wmesg);

    /*
     * release spl-level while in sleep.
     *
     * NOTE: syscall_semaphore must be freed as well!
     */

    if(sem != NULL) {
        held = sem->ss_NestCount;
        for(i = 0; i < held; i++)
            ReleaseSemaphore(sem);
    }
    /* only its owner can find itself there */
    had_spl = (spl_semaphore.ss_Owner == me);
    if(had_spl)
        old_spl = spl0();
    /*
     * The calls' lock: a call that has it to itself is its owner. The
     * calls that share it are those that move data, and they sleep on a
     * socket buffer only (sem).
     */
    if(api_semaphore.ss_Owner == me) {
        api_held = api_semaphore.ss_NestCount;
        for(i = 0; i < api_held; i++)
            ReleaseSemaphore(&api_semaphore);
    } else if(sem != NULL && syscall_semaphore.ss_Owner != me) {
        api_shared = TRUE;
        ReleaseSemaphore(&api_semaphore);
    }
    ReleaseSemaphore(&syscall_semaphore);	                     /* XXX */

    result = tsleep_main(p, w, 0);

    /*
     * all of them again, in their order
     */
    syscall_fence_shared();                                      /* XXX */
    if(api_shared)
        api_semaphore_obtain(TRUE);
    else if(api_held > 0) {
        api_semaphore_obtain(FALSE);
        for(i = 1; i < api_held; i++)
            ObtainSemaphore(&api_semaphore);
    }
    if(had_spl)
        splx(old_spl);
    for(i = 0; i < held; i++)
        ObtainSemaphore(sem);

    /*
     * abort the timeout request if necessary
     */
    if(result != EWOULDBLOCK)
        tsleep_abort_timeout(w, time_out);

    waiter_release(p, w);

    return (result);
}

void
wakeup(caddr_t chan)
{
    register queue_t q;
    struct SocketWaiter *p, *next;
#if defined(__AROS__)
    D(bug("[AROSTCP](kern_synch.c) wakeup()\n"));
#endif

#if DIAGNOSTIC
    if(chan == 0) {
        log(LOG_ERR, "wakeup on chan zero");
        return;
    }
#endif

    ObtainSemaphore(&sleep_semaphore);
    q = &sleep_queue[SLEEP_HASH(chan)];

    p = (struct SocketWaiter *)queue_first(q);
    while(!queue_end(q, (queue_entry_t)p)) {
        next = (struct SocketWaiter *)queue_next(&p->sleep_link);
        if(p->wchan == chan) {
            /*
             * mark sleeper as woken up
             */
            p->wchan = NULL;
            /*
             * remove sleeper from the sleep queue
             */
            queue_remove(q, p, struct SocketWaiter *, sleep_link);
            /*
             * signal process to take attention
             */
            Signal(p->task, 1 << p->timerPort->mp_SigBit);
        }
        p = next;
    }
    ReleaseSemaphore(&sleep_semaphore);
}

/*
 * Wakes one waiter, whatever it sleeps on: a shared base being closed gets
 * its threads out of their sleeps.
 */
void
wakeup_waiter(struct SocketWaiter *p)
{
    ObtainSemaphore(&sleep_semaphore);
    if(p->wchan != NULL) {
        queue_remove(&sleep_queue[SLEEP_HASH(p->wchan)], p,
                     struct SocketWaiter *, sleep_link);
        p->wchan = NULL;
        Signal(p->task, 1 << p->timerPort->mp_SigBit);
    }
    ReleaseSemaphore(&sleep_semaphore);
}

/*
 * Spl-level emulation:
 *
 * In this implementation the processor priority levels are modelled
 * either with one semaphore (ifdef DEBUG) or by Exec Task switch
 * disabling feature. Semaphore is used while debugging for security (to
 * be able to single step almost everywhere). The production version uses
 * ExecBase's TDNestCnt for speed (prevent unnecessary task switches).
 *
 * Note that both ways lead to the fact that when someone sets, say, splimp()
 * he will WAIT for the holder of splnet() to finish.
 *
 * N.B. The above comments are now out-of-date. The semaphore implementation
 * is now always used.
 */

/*#ifndef DEBUG*/ /* NC */
#if 1
/*
 * spl_semaphore is used as mutex for all spl-levels
 *
 * Note that InitSemaphore() requires the signalSemaphore to be initialized
 * to zero (here done statically).
 */
struct SignalSemaphore spl_semaphore = { };

/*
 * spl_level holds the current pseudo priority level.
 * NOTE: this may be accessed only while holding the spl_semaphore.
 */
spl_t spl_level = SPL0;
static BOOL spl_initialized = FALSE;
static BOOL spl_last_stack = FALSE;     /* who had the lock last: the stack's task? */

BOOL
spl_init(void)
{
#if defined(__AROS__)
    D(bug("[AROSTCP](kern_synch.c) spl_init()\n"));
#endif
    if(!spl_initialized) {
        /*
         * Initialize spl_semaphore for use. After this call any number of
         * tasks may use spl-functions.
         */
        InitSemaphore(&spl_semaphore);
        InitSemaphore(&mb_semaphore);   /* the mbuf pool's (sys/mbuf.h) */
        spl_initialized = TRUE;
    }
    return TRUE;
}

/*
 * spl_n() for a caller that may not wait for the stack: FALSE when another
 * task has it. On TRUE *old is what splx() takes back.
 */
BOOL
spl_attempt(spl_t new_level, spl_t *old)
{
    if(spl_semaphore.ss_Owner == FindTask(NULL)) {
        *old = spl_n(new_level);        /* its holder: no waiting */
        return TRUE;
    }
    if(!AttemptSemaphore(&spl_semaphore))
        return FALSE;
    /* raised from zero, as spl_n() does it: the lock is kept */
    netdiag.lk_spl++;
    *old = spl_level;
    spl_level = new_level;
    return TRUE;
}

spl_t
spl_n(spl_t new_level)
{
    register spl_t old_level;
    BOOL waited = FALSE;
    /* Uncomment the following lines to get debug - however please note: this func runs often */
//#if defined(__AROS__)
//D(bug("[AROSTCP](kern_synch.c) spl_n()\n"));
//#endif

    if(!AttemptSemaphore(&spl_semaphore)) {
        ObtainSemaphore(&spl_semaphore);
        waited = TRUE;
    }
    /* taken, not taken again by its holder: counted (kern/netdiag.h) */
    if(spl_semaphore.ss_NestCount == 1) {
        BOOL stack = (FindTask(NULL) == AROSTCP_Task);

        netdiag.lk_spl++;
        if(waited)
            netdiag.lk_spl_wait++;
        if(stack != spl_last_stack) {
            spl_last_stack = stack;
            netdiag.lk_spl_handoff++;
        }
    }
    old_level = spl_level;
    spl_level = new_level;

    if(new_level > old_level) {	/* raise level */
        if(old_level == 0)		/* lock when raising over zero */
            /*
             * so. return without releasing the lock
             */
            return old_level;
    } else if(new_level < old_level) {	/* lower level */
        if(new_level == 0)			/* unlock when lowering to zero */
            /*
             * now release the lock kept above
             */
            ReleaseSemaphore(&spl_semaphore);
    }
    ReleaseSemaphore(&spl_semaphore);

    return old_level;
}

#else

BOOL
spl_init(void)
{
#if defined(__AROS__)
    D(bug("[AROSTCP](kern_synch.c) spl_init() VOID\n"));
#endif
    return TRUE;
}

/*
 * spl_n is defined as an inline in <sys/synch.h>
 */
#endif /* DEBUG */
