/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.
*/
#ifndef EXEC_TASKS_H
#define EXEC_TASKS_H

#include <exec/ports.h>

#define NT_PROCESS 13

struct Task
{
    struct Node tc_Node;
    ULONG tc_SigAlloc;
    ULONG tc_SigWait;
    ULONG tc_SigRecvd;
    APTR  tc_UserData;
};

#endif
