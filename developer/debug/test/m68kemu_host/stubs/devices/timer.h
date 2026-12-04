/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.
    Author: Michele Dipace (@kaffeine1)
*/
#pragma once
#include <exec/io.h>
#define TIMERNAME "timer.device"
#define UNIT_MICROHZ 0
#define UNIT_ECLOCK 2
#define TR_ADDREQUEST CMD_NONSTD
struct EClockVal { ULONG ev_hi, ev_lo; };
struct timerequest
{
    struct IORequest tr_node;
    struct { ULONG tv_secs, tv_micro; } tr_time;
};
