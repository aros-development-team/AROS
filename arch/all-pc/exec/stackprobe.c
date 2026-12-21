/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    Desc: Report a stack overrun found by the scheduler
*/

#include <aros/debug.h>
#include <exec/alerts.h>
#include <exec/interrupts.h>
#include <exec/tasks.h>
#include <proto/exec.h>

#include "etask.h"
#include "exec_intern.h"
#include "exec_util.h"

void Alert_DisplayKrnAlert(struct Task * task, ULONG alertNum, APTR location, APTR stack, UBYTE type, APTR data,
        struct ExecBase *SysBase);

#define STACKPROBE_PENDING 8

static struct Task *StackProbeTasks[STACKPROBE_PENDING];

AROS_INTH1(Exec_StackProbeInt, struct ExecBase *, SysBase)
{
    AROS_INTFUNC_INIT

    struct IntExecBase *IntSysBase = PrivExecBase(SysBase);
    int i;

    for (i = 0; i < STACKPROBE_PENDING; i++)
    {
        struct Task *task = __atomic_exchange_n(&StackProbeTasks[i], NULL, __ATOMIC_ACQ_REL);

        if (!task)
            continue;

        if (IntSysBase->SAT.sat_IsAvailable && !IntSysBase->SAT.sat_Params[1])
        {
            IntSysBase->SAT.sat_Params[0] = AN_StackProbe;
            IntSysBase->SAT.sat_Params[1] = (IPTR)task;
            Signal(IntSysBase->SAT.sat_Task, SIGF_SINGLE);
        }
        else
        {
            struct IntETask *iet = GetIntETask(task);

            Alert_DisplayKrnAlert(task, AN_StackProbe, iet->iet_AlertLocation, iet->iet_AlertStack,
                    iet->iet_AlertType, ETaskAlertData(iet), SysBase);
        }
    }

    return FALSE;

    AROS_INTFUNC_EXIT
}

static struct Interrupt StackProbeInt =
{
    { NULL, NULL, NT_INTERRUPT, 0, "stack probe" }, NULL, (VOID_FUNC)Exec_StackProbeInt
};

/* Called by the scheduler, with no lock held, for a task it has parked */
void Exec_StackProbe(struct Task *task, struct ExecBase *SysBase)
{
    struct IntETask *iet = GetIntETask(task);
    struct ExceptionContext *ctx;
    int i;

    if (!iet)
        return;

    ctx = iet->iet_ETask.et_RegFrame;

    /* As Alert() does for this alert: a task already in an alert keeps what it has */
    if (!(iet->iet_AlertFlags & AF_Location))
    {
        iet->iet_AlertFlags   |= AF_Location;
        iet->iet_AlertLocation = (APTR)ctx->PC;
        iet->iet_AlertStack    = (APTR)ctx->FP;
    }

    if (!(iet->iet_AlertFlags & AF_Alert))
    {
        iet->iet_AlertType = AT_CPU;
        CopyMem(ctx, ETaskAlertData(iet), sizeof(struct ExceptionContext));
    }

    for (i = 0; i < STACKPROBE_PENDING; i++)
    {
        struct Task *none = NULL;

        if (__atomic_compare_exchange_n(&StackProbeTasks[i], &none, task, FALSE, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE))
        {
            StackProbeInt.is_Data = SysBase;
            Cause(&StackProbeInt);
            return;
        }
    }

    bug("[Exec] Task 0x%p '%s' went out of its stack; too many such reports are waiting, this one is not shown.\n",
        task, task->tc_Node.ln_Name ? task->tc_Node.ln_Name : "");
}
