/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.
    Author: Michele Dipace (@kaffeine1)
*/
#pragma once
#include <devices/timer.h>
ULONG m68kemu_host_read_eclock(struct Device *, struct EClockVal *);
#define ReadEClock(value) m68kemu_host_read_eclock(TimerBase, value)
