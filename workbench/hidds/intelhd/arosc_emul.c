/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.
*/

#include <proto/exec.h>
#include <proto/dos.h>
#include <proto/timer.h>
#include <devices/timer.h>

/*
    The purpose of this file is to provide implementation for C functions part
    of arosnixc.library in code where one does not want to use this library.
*/

struct timezone;

static struct MsgPort *timerport;
static struct timerequest *timereq;

BOOL intelhd_timer_init(void)
{
    if (timereq)
        return TRUE;

    timerport = CreateMsgPort();
    if (!timerport)
        return FALSE;

    timereq = (struct timerequest *)CreateIORequest(timerport, sizeof(*timereq));
    if (!timereq)
    {
        DeleteMsgPort(timerport);
        timerport = NULL;
        return FALSE;
    }

    if (OpenDevice("timer.device", UNIT_VBLANK, (struct IORequest *)timereq, 0) != 0)
    {
        DeleteIORequest((struct IORequest *)timereq);
        timereq = NULL;
        DeleteMsgPort(timerport);
        timerport = NULL;
        return FALSE;
    }

    return TRUE;
}

VOID intelhd_timer_exit(void)
{
    if (timereq)
    {
        CloseDevice((struct IORequest *)timereq);
        DeleteIORequest((struct IORequest *)timereq);
        timereq = NULL;
    }

    if (timerport)
    {
        DeleteMsgPort(timerport);
        timerport = NULL;
    }
}

int gettimeofday(struct timeval *tv, struct timezone *tz)
{
    (void)tz;

    if (!tv || !timereq)
        return -1;

    #define TimerBase ((struct Device *)timereq->tr_node.io_Device)
    GetSysTime(tv);
    #undef TimerBase

    return 0;
}
