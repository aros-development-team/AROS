/*
    Copyright (C) 2019-2027, The AROS Development Team. All rights reserved.
*/

#include <exec/execbase.h>
#include <exec/tasks.h>

#include "exec_intern.h"
#include "etask.h"

#define BILLION 1000000000L

UQUAD getIETPriv1(struct Task *task)
{
    return IntETask(task->tc_UnionETask.tc_ETask)->iet_private1;
}

void setIETPriv1(struct Task *task, UQUAD value)
{
    IntETask(task->tc_UnionETask.tc_ETask)->iet_private1 = value;
}

void setIETPrivTime(struct Task *task, UQUAD cyles, ULONG sec, ULONG nsec)
{
    /* Increase CPU Usage cycles */
    IntETask(task->tc_UnionETask.tc_ETask)->iet_private2 += cyles;

    IntETask(task->tc_UnionETask.tc_ETask)->iet_CpuTime.tv_nsec += nsec;
    IntETask(task->tc_UnionETask.tc_ETask)->iet_CpuTime.tv_sec  += sec;
    while(IntETask(task->tc_UnionETask.tc_ETask)->iet_CpuTime.tv_nsec >= BILLION)
    {
        IntETask(task->tc_UnionETask.tc_ETask)->iet_CpuTime.tv_nsec -= BILLION;
        IntETask(task->tc_UnionETask.tc_ETask)->iet_CpuTime.tv_sec++;
    }
}

/* busy / window as a fraction of 32 bits. 0xffffffff would read as -1, which
   KrnGetCPUAttr() returns for an unknown attribute on 32-bit hosts. */
ULONG cpu_LoadFraction(UQUAD busy, UQUAD window)
{
    if (!window)
        return 0;
    if (busy >= window)
        return 0xfffffffe;

    /* Keep the shifted value within 64 bits */
    while (window >> 32)
    {
        window >>= 1;
        busy >>= 1;
    }

    return (ULONG)((busy << 32) / window);
}

static void cpu_TaskUsage(struct Task *task, UQUAD running, UQUAD now)
{
    struct IntETask *iet;
    UQUAD busy;

    if (!(task->tc_Flags & TF_ETASK) || !(iet = IntETask(task->tc_UnionETask.tc_ETask)))
        return;

    busy = iet->iet_private2 + running;

    /* A task has no usage until it was there for a whole window */
    if (iet->iet_LastUsageStamp)
        iet->iet_CpuUsage = cpu_LoadFraction(busy - iet->iet_LastBusy, now - iet->iet_LastUsageStamp);

    iet->iet_LastBusy = busy;
    iet->iet_LastUsageStamp = now;
}

/*
 * Work out iet_CpuUsage of every task. 'current' is the running task or NULL,
 * and 'running' the CPU time of its slice so far, which is not in iet_private2
 * yet. All times are in nanoseconds. Call it with interrupts disabled.
 */
void cpu_UsageSweep(struct ExecBase *SysBase, struct Task *current, UQUAD running, UQUAD now)
{
    struct Node *n;

    if (current)
        cpu_TaskUsage(current, running, now);

    for (n = SysBase->TaskReady.lh_Head; n->ln_Succ; n = n->ln_Succ)
        cpu_TaskUsage((struct Task *)n, 0, now);
    for (n = SysBase->TaskWait.lh_Head; n->ln_Succ; n = n->ln_Succ)
        cpu_TaskUsage((struct Task *)n, 0, now);
}
