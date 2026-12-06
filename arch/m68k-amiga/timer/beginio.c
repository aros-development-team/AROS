/*
    Copyright (C) 1995-2026, The AROS Development Team. All rights reserved.

    Desc: BeginIO - Start up a timer.device request.
*/

#include <exec/errors.h>
#include <exec/initializers.h>
#include <devices/timer.h>
#include <proto/exec.h>
#include <proto/timer.h>
#include <devices/newstyle.h>

#include <timer_intern.h>

#define DEBUG 0
#include <aros/debug.h>

static void timer_addToWaitList(struct TimerBase *TimerBase, UWORD unit, struct timerequest *tr);

#define NEWSTYLE_DEVICE 1

#define ioStd(x)        ((struct IOStdReq *)x)

#if NEWSTYLE_DEVICE

static const UWORD SupportedCommands[] =
{
    TR_GETSYSTIME,
    TR_SETSYSTIME,
    TR_ADDREQUEST,
    NSCMD_DEVICEQUERY,
    0
};

#endif


AROS_LH1(void, BeginIO,
        AROS_LHA(struct timerequest *, timereq, A1),
        struct TimerBase *, TimerBase, 5, Timer)

{
    AROS_LIBFUNC_INIT
    
    ULONG unitNum;
    BOOL replyit = FALSE;
 
    timereq->tr_node.io_Message.mn_Node.ln_Type = NT_MESSAGE;
    timereq->tr_node.io_Error = 0;
    
    unitNum = (ULONG)timereq->tr_node.io_Unit;
    
    D(bug("timer: %d %d %x %d/%d task: '%s'\n", unitNum, timereq->tr_node.io_Command,
        timereq, timereq->tr_time.tv_secs, timereq->tr_time.tv_micro, FindTask(0)->tc_Node.ln_Name));
    
    switch(timereq->tr_node.io_Command)
    {
#if NEWSTYLE_DEVICE
        case NSCMD_DEVICEQUERY:
            if (timereq->tr_node.io_Message.mn_Length < sizeof(struct IOStdReq))
            {
                timereq->tr_node.io_Error = IOERR_BADLENGTH;
            }
            else if(ioStd(timereq)->io_Length < ((LONG)OFFSET(NSDeviceQueryResult, SupportedCommands)) + sizeof(UWORD *))
            {
                timereq->tr_node.io_Error = IOERR_BADLENGTH;
            }
            else
            {
                struct NSDeviceQueryResult *d;

                d = (struct NSDeviceQueryResult *)ioStd(timereq)->io_Data;
                
                d->DevQueryFormat        = 0;
                d->SizeAvailable         = sizeof(struct NSDeviceQueryResult);
                d->DeviceType            = NSDEVTYPE_TIMER;
                d->DeviceSubType         = 0;
                d->SupportedCommands     = (UWORD *)SupportedCommands;
    
            ioStd(timereq)->io_Actual = sizeof(struct NSDeviceQueryResult);
            }
            break;
#endif

        case TR_GETSYSTIME:
            GetSysTime(&timereq->tr_time);
            if(!(timereq->tr_node.io_Flags & IOF_QUICK)) {
                ReplyMsg((struct Message *)timereq);
            }
            replyit = FALSE; /* Because replyit will clear the timeval */
            break;
        
        case TR_SETSYSTIME:
        {
            struct timeval now, any = { 0, 0 };
            ULONG secs = timereq->tr_time.tv_secs;
            ULONG given = timereq->tr_time.tv_micro;
            LONG micro;

            while (given >= 1000000) {
                given -= 1000000;
                secs++;
            }
            micro = given;
            /*
             * GetSysTime() reads the seconds and the e-clock's fraction of
             * the current one, plus tb_CurrentTime.tv_micro: that is what
             * is set, so the time reads back as given from now on
             */
            Disable();
            ClockRead(TimerBase, 0, &now, &any, FALSE);
            micro -= ClockMicros(TimerBase, now.tv_micro);
            if (micro < 0) {
                micro += 1000000;
                secs--;
            }
            /* now.tv_secs: the e-clock's fraction a second over */
            TimerBase->tb_CurrentTime.tv_secs = secs - now.tv_secs;
            TimerBase->tb_CurrentTime.tv_micro = micro;
            /* a time set back is read back: GetSysTime() starts from here */
            TimerBase->tb_lastsystime.tv_secs = secs;
            TimerBase->tb_lastsystime.tv_micro = now.tv_micro;
            Enable();
            replyit = TRUE;
            break;
        }
        
        case TR_ADDREQUEST:
            switch(unitNum)
            {
                case UNIT_WAITUNTIL:
                {
                    /* The system time asked for becomes a deadline on the
                     * uptime clock of the VBLANK list (it used to be
                     * multiplied by the vblank rate and compared with the
                     * vblanks since boot, so it was always in the past).
                     * A time already past is replied at once. */
                    struct timeval sys, now;

                    GetSysTime(&sys);
                    if (!cmp64(&timereq->tr_time, &sys) || equ64(&timereq->tr_time, &sys)) {
                        timereq->tr_time.tv_secs = timereq->tr_time.tv_micro = 0;
                        timereq->tr_node.io_Error = 0;
                        replyit = TRUE;
                    } else {
                        if (timereq->tr_time.tv_micro < sys.tv_micro) {
                            timereq->tr_time.tv_micro += 1000000;
                            timereq->tr_time.tv_secs--;
                        }
                        timereq->tr_time.tv_secs -= sys.tv_secs;
                        timereq->tr_time.tv_micro -= sys.tv_micro;
                        convertunits(TimerBase, &timereq->tr_time, UNIT_VBLANK);
                        Disable();
                        vb_now(TimerBase, &now);
                        addticks(TimerBase, &timereq->tr_time, &now);
                        timer_addToWaitList(TimerBase, UNIT_VBLANK, timereq);
                        Enable();
                        replyit = FALSE;
                        timereq->tr_node.io_Flags &= ~IOF_QUICK;
                    }
                    break;
                }
                case UNIT_MICROHZ:
                    convertunits(TimerBase, &timereq->tr_time, UNIT_MICROHZ);
                    Disable();
                    addmicro(TimerBase, &timereq->tr_time);
                    timer_addToWaitList(TimerBase, UNIT_MICROHZ, timereq);
                    Enable();
                    timereq->tr_node.io_Flags &= ~IOF_QUICK;
                    replyit = FALSE;
                    break;
                case UNIT_VBLANK:
                {
                    struct timeval now;

                    convertunits(TimerBase, &timereq->tr_time, UNIT_VBLANK);
                    Disable();
                    vb_now(TimerBase, &now);
                    addticks(TimerBase, &timereq->tr_time, &now);
                    timer_addToWaitList(TimerBase, UNIT_VBLANK, timereq);
                    Enable();
                    timereq->tr_node.io_Flags &= ~IOF_QUICK;
                    replyit = FALSE;
                    break;
                }
                case UNIT_ECLOCK:
                    Disable();
                    addmicro(TimerBase, &timereq->tr_time);
                    timer_addToWaitList(TimerBase, UNIT_MICROHZ, timereq);
                    Enable();
                    timereq->tr_node.io_Flags &= ~IOF_QUICK;
                    replyit = FALSE;
                    break;
                case UNIT_WAITECLOCK:
                    Disable();
                    timer_addToWaitList(TimerBase, UNIT_MICROHZ, timereq);
                    Enable();
                    timereq->tr_node.io_Flags &= ~IOF_QUICK;
                    replyit = FALSE;
                    break;
                default:
                    replyit = TRUE;
                    timereq->tr_node.io_Error = IOERR_NOCMD;
                    break;
            } /* switch(unitNum) */
            break;
        
        case CMD_CLEAR:
        case CMD_FLUSH:
        case CMD_INVALID:
        case CMD_READ:
        case CMD_RESET:
        case CMD_START:
        case CMD_STOP:
        case CMD_UPDATE:
        case CMD_WRITE:
        default:
            replyit = TRUE;
            timereq->tr_node.io_Error = IOERR_NOCMD;
            break;
    } /* switch(command) */

    if(replyit)
    {
        timereq->tr_time.tv_secs = 0;
        timereq->tr_time.tv_micro = 0;
        if(!(timereq->tr_node.io_Flags & IOF_QUICK))
        {
            ReplyMsg((struct Message *)timereq);
        }
    }

    AROS_LIBFUNC_EXIT
} /* BeginIO */


static void timer_addToWaitList(struct TimerBase *TimerBase, UWORD unit, struct timerequest *iotr)
{
    /* We are disabled, so we should take as little time as possible. */
    struct timerequest *tr;
    BOOL added = FALSE, first = TRUE;
    struct MinList *list = &TimerBase->tb_Lists[unit];

    /* UNIT_VBLANK: tr_time is a deadline on the uptime clock; the VERTB
     * interrupt checks it, so a request waits at least until the next
     * refresh, as before (see lowlevel.c). */

    /* Requests normally arrive in deadline order. Avoid walking the whole
     * sorted list with interrupts disabled when the new request belongs at
     * its tail. */
    if (!IsListEmpty((struct List *)list)) {
        tr = (struct timerequest *)list->mlh_TailPred;
        if (cmp64(&iotr->tr_time, &tr->tr_time)) {
            ADDTAIL(list, iotr);
            if (unit == UNIT_VBLANK)
                TimerBase->tb_vblank_on = TRUE;
            else
                CheckTimer(TimerBase, unit);
            return;
        }
    }
 
    ForeachNode(list, tr) {
        /* If the time in the new request is less than the next request */
        if (tr->tr_time.tv_secs > iotr->tr_time.tv_secs ||
            (tr->tr_time.tv_secs == iotr->tr_time.tv_secs &&
             tr->tr_time.tv_micro > iotr->tr_time.tv_micro)) {
            /* Add the node before the next request */
            struct Node *node = (struct Node *)iotr;
            struct Node *pred = tr->tr_node.io_Message.mn_Node.ln_Pred;

            node->ln_Succ = (struct Node *)tr;
            node->ln_Pred = pred;
            pred->ln_Succ = node;
            tr->tr_node.io_Message.mn_Node.ln_Pred = node;
            added = TRUE;
            break;
        }
        first = FALSE;
    }

    /*
        This will catch the case of either an empty list, or request is
        for after all other requests
    */

    if(!added)
        ADDTAIL(list, iotr);

    /* recalculate timers, list was empty or was added to head of list */
    if (!added || first) {
        if (unit == UNIT_VBLANK)
            TimerBase->tb_vblank_on = TRUE;
        else
            CheckTimer(TimerBase, unit);
    }

    D(bug("added %x: %d/%d->%d/%d\n", iotr,
        (unit == UNIT_VBLANK ? TimerBase->tb_vb_count.tv_secs : TimerBase->tb_micro_count.tv_secs),
        (unit == UNIT_VBLANK ? TimerBase->tb_vb_count.tv_usec : TimerBase->tb_micro_count.tv_usec),
        iotr->tr_time.tv_secs, iotr->tr_time.tv_micro));

}
