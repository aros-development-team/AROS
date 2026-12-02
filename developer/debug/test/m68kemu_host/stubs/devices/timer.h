/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.
    Author: Michele Dipace (@kaffeine1)
*/
#pragma once
#include <exec/io.h>
#define UNIT_ECLOCK 2
struct EClockVal { ULONG ev_hi, ev_lo; };
struct timerequest { struct IORequest tr_node; };
