/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.
*/

#include <stdio.h>
#include <devices/timer.h>
#include <exec/errors.h>

#include <proto/timer.h>
#include <proto/exec.h>

struct Device *TimerBase;
static int checks, failures;

static void check(const char *name, BOOL ok)
{
    checks++;
    if (!ok)
        failures++;
    printf("%s %s\n", ok ? "PASS" : "FAIL", name);
}

static UQUAD ticks(struct EClockVal *clock)
{
    return ((UQUAD)clock->ev_hi << 32) | clock->ev_lo;
}

static void prepare(struct timerequest *tr, UQUAD value)
{
    tr->tr_node.io_Command = TR_ADDREQUEST;
    tr->tr_time.tv_secs  = (ULONG)(value >> 32);
    tr->tr_time.tv_micro = (ULONG)value;
}

static BOOL cleared(struct timerequest *tr)
{
    return tr->tr_time.tv_secs == 0 && tr->tr_time.tv_micro == 0;
}

static void testUnit(struct timerequest *tr, ULONG unit)
{
    struct IORequest *io = &tr->tr_node;
    struct EClockVal start, end;
    struct timeval t1, t2;
    UQUAD interval, target, delta;
    ULONG rate;
    LONG error;
    BOOL pending;

    if (OpenDevice(TIMERNAME, unit, io, 0))
    {
        check(unit == UNIT_ECLOCK ? "open UNIT_ECLOCK" : "open UNIT_WAITECLOCK", FALSE);
        return;
    }

    TimerBase = io->io_Device;
    GetSysTime(&t1);
    rate = ReadEClock(&start);
    interval = rate / (unit == UNIT_ECLOCK ? 2 : 4);
    if (!interval || ticks(&start) > ~(UQUAD)0 - interval)
    {
        check("representable EClock interval", FALSE);
        CloseDevice(io);
        return;
    }

    target = ticks(&start) + interval;
    prepare(tr, unit == UNIT_ECLOCK ? interval : target);
    error = DoIO(io);
    ReadEClock(&end);
    GetSysTime(&t2);
    SubTime(&t2, &t1);
    delta = ticks(&end) - ticks(&start);

    if (unit == UNIT_ECLOCK)
        check("UNIT_ECLOCK half second", !error && cleared(tr) &&
            delta >= interval && delta <= rate &&
            t2.tv_secs == 0 && t2.tv_micro >= 350000);
    else
        check("UNIT_WAITECLOCK quarter second", !error && cleared(tr) &&
            ticks(&end) >= target && delta <= rate);

    if (error == IOERR_NOCMD)
    {
        /* A separate driver may open the unit but refuse the command. */
        prepare(tr, unit == UNIT_ECLOCK ? interval : target);
        SendIO(io);
        if (CheckIO(io) == io && io->io_Message.mn_Node.ln_Type == NT_REPLYMSG)
        {
            error = AbortIO(io);
            check("refused TR_ADDREQUEST replied", WaitIO(io) == IOERR_NOCMD && error != 0 && cleared(tr));
        }
        else
            check("refused TR_ADDREQUEST replied", FALSE);
    }
    else if (unit == UNIT_ECLOCK)
    {
        /* A nonzero high word also exercises a delay wider than ULONG. */
        prepare(tr, ((UQUAD)1 << 32) + (UQUAD)rate * 10);
        SendIO(io);
        pending = CheckIO(io) == NULL;
        error = AbortIO(io);
        check("abort pending UNIT_ECLOCK", WaitIO(io) == IOERR_ABORTED &&
            pending && !error && cleared(tr));
    }
    else
    {
        prepare(tr, ticks(&start));
        SendIO(io);
        pending = CheckIO(io) == NULL;
        if (pending)
            AbortIO(io);
        error = WaitIO(io);
        check("past UNIT_WAITECLOCK completes immediately", !pending && !error &&
            io->io_Message.mn_Node.ln_Type == NT_REPLYMSG && cleared(tr));
    }

    CloseDevice(io);
}

int main(void)
{
    struct MsgPort *port = CreateMsgPort();
    struct timerequest *tr = port ? CreateIORequest(port, sizeof(*tr)) : NULL;

    if (tr)
    {
        testUnit(tr, UNIT_ECLOCK);
        testUnit(tr, UNIT_WAITECLOCK);
        DeleteIORequest(tr);
    }
    else
        check("allocate timer request and port", FALSE);
    if (port)
        DeleteMsgPort(port);

    printf("%d checks, %d failed\n", checks, failures);
    return failures ? 20 : 0;
}
