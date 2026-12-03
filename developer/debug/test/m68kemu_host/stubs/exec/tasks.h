/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.
    Author: Michele Dipace (@kaffeine1)
*/
#ifndef EXEC_TASKS_H
#define EXEC_TASKS_H

#include <exec/types.h>

struct Task
{
    ULONG tc_SigAlloc;
    ULONG tc_SigWait;
    ULONG tc_SigRecvd;
};

#endif
