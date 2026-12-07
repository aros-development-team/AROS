/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    Desc: Use timer.device to bound polled I2C transfers.
*/

#include <exec/types.h>
#include <devices/timer.h>
#include <proto/exec.h>

static struct Device *p4i2c_timer_base;
#define TimerBase p4i2c_timer_base
#include <proto/timer.h>

#include "p4i2c_intern.h"

static struct timerequest clock_request;
static ULONG clock_rate;

BOOL p4i2c_TimePrepare(void)
{
    struct EClockVal now;

    if (TimerBase)
        return TRUE;

    clock_request.tr_node.io_Message.mn_Length = sizeof(clock_request);
    if (OpenDevice("timer.device", UNIT_VBLANK, &clock_request.tr_node, 0) != 0)
        return FALSE;

    TimerBase = clock_request.tr_node.io_Device;
    clock_rate = ReadEClock(&now);
    if (clock_rate == 0)
    {
        CloseDevice(&clock_request.tr_node);
        TimerBase = NULL;
        return FALSE;
    }
    return TRUE;
}

unsigned long p4i2c_clock_hz(void)
{
    return clock_rate;
}

uint64_t p4i2c_now(void)
{
    struct EClockVal now;

    ReadEClock(&now);
    return ((uint64_t)now.ev_hi << 32) | now.ev_lo;
}
