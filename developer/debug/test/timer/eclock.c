/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.
*/

#include <stdio.h>
#include <devices/timer.h>
#include <dos/dos.h>
#include <exec/errors.h>

#include <proto/dos.h>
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

/* Sample several tick counts that need not be whole microseconds.
 * The last reading before DoIO is a lower bound for the relative start. */
static BOOL shortWaits(struct timerequest *tr, struct IORequest *later, ULONG unit, ULONG rate)
{
    struct EClockVal start, end;
    ULONG i;

    for (i = 1; i <= (rate > 1000000 ? 16 : 1); i++)
    {
        UQUAD interval = rate / 1000 + i;
        UQUAD target;
        LONG error;

        ReadEClock(&start);
        if (ticks(&start) > ~(UQUAD)0 - interval)
            return FALSE;
        target = ticks(&start) + interval;
        prepare(tr, unit == UNIT_ECLOCK ? interval : target);
        error = DoIO(&tr->tr_node);
        ReadEClock(&end);
        if (error || ticks(&end) < target || !cleared(tr) || CheckIO(later) != NULL)
            return FALSE;
    }
    return TRUE;
}

static void testLong(struct timerequest *tr, ULONG unit, ULONG rate, UQUAD value,
                     const char *name, const char *order)
{
    struct IORequest *io = &tr->tr_node;
    struct timerequest probe = *tr;
    struct timeval up;
    BOOL pending, ordered;
    LONG error;

    /* A clamped seconds field wraps once uptime reaches one second. */
    GetUpTime(&up);
    if (!up.tv_secs)
        Delay(TICKS_PER_SECOND);

    prepare(tr, value);
    SendIO(io);
    Delay(5);
    pending = CheckIO(io) == NULL;

    /* Shorter waits must reach their targets before this one is replied. */
    ordered = shortWaits(&probe, io, unit, rate);
    error = AbortIO(io);
    check(name, WaitIO(io) == IOERR_ABORTED && pending && !error && cleared(tr));
    check(order, ordered);
}

static LONG setSysTime(struct timerequest *control, const struct timeval *tv)
{
    control->tr_node.io_Command = TR_SETSYSTIME;
    control->tr_time = *tv;
    return DoIO(&control->tr_node);
}

/* The caller restores the system time after both directions. */
static BOOL delayAcrossStep(struct timerequest *tr, struct timerequest *control,
                            ULONG rate, const struct timeval *tv)
{
    struct IORequest *io = &tr->tr_node;
    struct timeval before, elapsed, actual;
    ULONG interval = rate / 2;
    ULONG usec = (ULONG)((UQUAD)interval * 1000000 / rate);
    BOOL pending, done;
    LONG step, error;

    prepare(tr, interval);
    GetUpTime(&before);
    SendIO(io);
    Delay(TICKS_PER_SECOND / 5);
    pending = CheckIO(io) == NULL;
    step = setSysTime(control, tv);
    GetSysTime(&actual);

    /* Poll against uptime so even an hour-long extension times out. */
    do
    {
        done = CheckIO(io) != NULL;
        GetUpTime(&elapsed);
        SubTime(&elapsed, &before);
        if (done || elapsed.tv_secs || elapsed.tv_micro > usec + 150000)
            break;
        Delay(1);
    } while (TRUE);

    if (!done)
        AbortIO(io);
    error = WaitIO(io);
    return pending && !step && actual.tv_secs >= tv->tv_secs &&
        actual.tv_secs - tv->tv_secs <= 1 && done && !error && cleared(tr) &&
        !elapsed.tv_secs && elapsed.tv_micro + 50000 >= usec &&
        elapsed.tv_micro <= usec + 150000;
}

static void testDelaySteps(struct timerequest *tr, ULONG rate)
{
    struct timerequest control = *tr;
    struct timeval saved, shifted, before, elapsed;
    BOOL forward, back;
    LONG restore;

    GetSysTime(&saved);
    GetUpTime(&before);
    shifted = saved;
    if (saved.tv_secs >= 3600)
    {
        shifted.tv_secs -= 3600;
        back = delayAcrossStep(tr, &control, rate, &shifted);
        forward = delayAcrossStep(tr, &control, rate, &saved);
    }
    else
    {
        shifted.tv_secs += 3600;
        forward = delayAcrossStep(tr, &control, rate, &shifted);
        back = delayAcrossStep(tr, &control, rate, &saved);
    }

    GetUpTime(&elapsed);
    SubTime(&elapsed, &before);
    AddTime(&saved, &elapsed);
    restore = setSysTime(&control, &saved);
    if (restore)
        check("restore system time after UNIT_ECLOCK steps", FALSE);
    check("UNIT_ECLOCK across TR_SETSYSTIME backward", back);
    check("UNIT_ECLOCK across TR_SETSYSTIME forward", forward);
}

static void testClockStep(struct timerequest *tr, ULONG rate)
{
    struct IORequest *io = &tr->tr_node;
    struct timerequest control = *tr;
    struct timeval saved, back, before, elapsed;
    struct EClockVal start, end;
    UQUAD target;
    BOOL done, moved;
    LONG step, restore, error;

    GetSysTime(&saved);
    GetUpTime(&before);
    ReadEClock(&start);
    if (!saved.tv_secs || ticks(&start) > ~(UQUAD)0 - rate / 4)
    {
        check("UNIT_WAITECLOCK clock step in range", FALSE);
        return;
    }

    target = ticks(&start) + rate / 4;
    prepare(tr, target);
    SendIO(io);
    if (CheckIO(io))
    {
        WaitIO(io);
        check("UNIT_WAITECLOCK pending before TR_SETSYSTIME", FALSE);
        return;
    }

    back = saved;
    back.tv_secs--;
    step = setSysTime(&control, &back);
    ReadEClock(&end);
    moved = ticks(&end) < ticks(&start);
    Delay(TICKS_PER_SECOND / 2);
    done = CheckIO(io) != NULL;
    ReadEClock(&end);

    /* Restore even after an error, before reporting or waiting for the request. */
    GetUpTime(&elapsed);
    SubTime(&elapsed, &before);
    AddTime(&saved, &elapsed);
    restore = setSysTime(&control, &saved);

    if (!done)
        AbortIO(io);
    error = WaitIO(io);
    if (restore)
        check("restore system time after TR_SETSYSTIME", FALSE);
    /* Where the EClock did not move, half a second is past the target. */
    check("UNIT_WAITECLOCK across TR_SETSYSTIME", !step &&
        (moved || done) &&
        (!moved || ticks(&end) < target) && (!done || ticks(&end) >= target) &&
        (!error || (!done && error == IOERR_ABORTED)));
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
            check("refused TR_ADDREQUEST replied",
                WaitIO(io) == IOERR_NOCMD && error != 0 && cleared(tr));
        }
        else
            check("refused TR_ADDREQUEST replied", FALSE);
    }
    else if (unit == UNIT_ECLOCK)
    {
        prepare(tr, 0);
        error = DoIO(io);
        check("zero UNIT_ECLOCK completes immediately",
            !error && (io->io_Flags & IOF_QUICK) && cleared(tr));

        /* A nonzero high word also exercises a delay wider than ULONG. */
        prepare(tr, ((UQUAD)1 << 32) + (UQUAD)rate * 10);
        SendIO(io);
        pending = CheckIO(io) == NULL;
        error = AbortIO(io);
        check("abort pending UNIT_ECLOCK", WaitIO(io) == IOERR_ABORTED &&
            pending && !error && cleared(tr));

        testLong(tr, unit, rate, ((UQUAD)rate << 32) + rate,
            "UNIT_ECLOCK over 2^32 seconds", "UNIT_ECLOCK tick deadlines before long wait");
        testLong(tr, unit, rate, ~(UQUAD)0,
            "UNIT_ECLOCK target overflow", "UNIT_ECLOCK tick deadlines before overflow");
        testDelaySteps(tr, rate);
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

        testLong(tr, unit, rate, ~(UQUAD)0,
            "UNIT_WAITECLOCK maximum target", "UNIT_WAITECLOCK tick deadlines before maximum");
        testClockStep(tr, rate);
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
    return failures ? RETURN_FAIL : RETURN_OK;
}
