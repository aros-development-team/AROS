/*
    Copyright (C) 1995-2027, The AROS Development Team. All rights reserved.
*/

#include <exec/alerts.h>
#include <exec/execbase.h>
#include <hardware/intbits.h>
#include <proto/exec.h>

#include "hostinterface.h"
#include "kernel_base.h"
#include "kernel_debug.h"
#include "kernel_globals.h"
#include "kernel_intern.h"
#include "kernel_intr.h"
#include "kernel_scheduler.h"

#include <unistd.h>
#include <time.h>

#define D(x)
#define BILLION 1000000000L

extern struct HostInterface *HostIFace;
extern UQUAD getIETPriv1(struct Task *);
extern void setIETPriv1(struct Task *, UQUAD);
extern void setIETPrivTime(struct Task *, UQUAD, ULONG, ULONG);
extern ULONG cpu_LoadFraction(UQUAD, UQUAD);
extern void cpu_UsageSweep(struct ExecBase *, struct Task *, UQUAD, UQUAD);

static UQUAD cpu_GetTime(int clock)
{
    uint64_t seconds = 0, ns = 0;

    HostIFace->host_GetTime(clock, &seconds, &ns);
    AROS_HOST_BARRIER

    return seconds * BILLION + ns;
}

/*
 * Called on every timer tick. Once a second works out the load of the CPU and
 * of every task: the CPU time the host gave to AROS, against the time passed.
 */
void cpu_LoadTick(struct PlatformData *pd)
{
    UQUAD now = cpu_GetTime(CLOCK_MONOTONIC);
    UQUAD cpu, running = 0;

    if (pd->load_wall && (now - pd->load_wall < BILLION))
        return;

    cpu = cpu_GetTime(CLOCK_PROCESS_CPUTIME_ID);

    if (pd->running)
    {
        UQUAD start = getIETPriv1(pd->running);

        running = cpu - ((start >> 32) * BILLION + (start & 0xFFFFFFFF));
    }

    if (pd->load_wall)
        pd->load = cpu_LoadFraction(cpu - pd->load_cpu, now - pd->load_wall);
    pd->load_wall = now;
    pd->load_cpu = cpu;

    cpu_UsageSweep(SysBase, pd->running, running, now);
}

/*
 * Task exception handler.
 * Exceptions work in a way similar to MinGW32 port. We can't manipulate stack inside
 * UNIX signal handler, because context's SP is set to a point where it was at the moment
 * when signal was caught. Signal handler uses some processes' stack space by itself, and
 * if we try to use some space below SP, we will clobber signal handler's stack.
 * In order to overcome this we disable interrupts and jump to exception handler. Since
 * interrupts are disabled, et_RegFrame of our task still contains original context (saved
 * at the moment of task switch). In our exception handler we already left the signal handler,
 * so we can allocate some storage on stack and place our context there. After this we call
 * exec's Exception().
 * When we return, we place our saved context back into et_RegFrame and cause a SysCall (SIGUSR1)
 * with a special TS_EXCEPT state. SysCall handler will know then that it needs just to dispatch
 * the same task with the saved context (see cpu_DispatchContext() routine).
 */
static void cpu_Exception(void)
{
    struct KernelBase *KernelBase = getKernelBase();
    /* Save return context and IDNestCnt on stack */
    struct Task *task = GET_THIS_TASK;
    char nestCnt = task->tc_IDNestCnt;
    char save[KernelBase->kb_ContextSize];
    APTR savesp;

    /* Save original context */
    CopyMem(task->tc_UnionETask.tc_ETask->et_RegFrame, save, KernelBase->kb_ContextSize);
    savesp = task->tc_SPReg;

    Exception();

    /* Restore saved task state and resume it. Note that interrupts are
       disabled again here */
    task->tc_IDNestCnt = nestCnt;
    IDNESTCOUNT_SET(nestCnt);

    /* Restore saved context */
    CopyMem(save, task->tc_UnionETask.tc_ETask->et_RegFrame, KernelBase->kb_ContextSize);
    task->tc_SPReg = savesp;

    /* This tells task switcher that we are returning from the exception */
    GET_THIS_TASK->tc_State = TS_EXCEPT;

    /* System call */
    KernelBase->kb_PlatformData->iface->raise(SIGUSR1);
    AROS_HOST_BARRIER
}

void cpu_Switch(regs_t *regs)
{
    struct KernelBase *KernelBase = getKernelBase();
    struct Task *task = GET_THIS_TASK;
    struct AROSCPUContext *ctx = task->tc_UnionETask.tc_ETask->et_RegFrame;
    uint64_t seconds, ns;
    u_int64_t diff;
    UQUAD tp1;

    D(bug("[KRN] cpu_Switch(), task %p (%s)\n", task, task->tc_Node.ln_Name));
    D(PRINT_SC(regs));

    HostIFace->host_GetTime(CLOCK_PROCESS_CPUTIME_ID, &seconds, &ns);

    SAVEREGS(ctx, regs);
    ctx->errno_backup = *KernelBase->kb_PlatformData->errnoPtr;
    task->tc_SPReg = (APTR)SP(regs);

    tp1 = getIETPriv1(task);
    diff = BILLION * (seconds - (tp1 >> 32)) + ns - (tp1 & 0xFFFFFFFF);

    KernelBase->kb_PlatformData->running = NULL;
    setIETPrivTime(task, diff, diff / BILLION, diff % BILLION);

    core_Switch();
}

void cpu_Dispatch(regs_t *regs)
{
    struct KernelBase *KernelBase = getKernelBase();
    struct PlatformData *pd = KernelBase->kb_PlatformData;
    uint64_t seconds, ns;
    struct Task *task;
    sigset_t sigs;

    /* This macro relies on 'pd' being present */
    SIGEMPTYSET(&sigs);

    /* A removed task comes here without cpu_Switch() */
    pd->running = NULL;

    while (!(task = core_Dispatch()))
    {
        /* Sleep almost forever ;) */
        KernelBase->kb_PlatformData->iface->sigsuspend(&sigs);
        AROS_HOST_BARRIER

        if (SysBase->SysFlags & SFF_SoftInt)
            core_Cause(INTB_SOFTINT, 1L << INTB_SOFTINT);
    }

    D(bug("[KRN] cpu_Dispatch(), task %p (%s)\n", task, task->tc_Node.ln_Name));

    HostIFace->host_GetTime(CLOCK_PROCESS_CPUTIME_ID, &seconds, &ns);
    setIETPriv1(task, ((seconds << 32) | ns));
    pd->running = task;

    cpu_DispatchContext(task, regs, pd);
}

void cpu_DispatchContext(struct Task *task, regs_t *regs, struct PlatformData *pd)
{
    struct AROSCPUContext *ctx = task->tc_UnionETask.tc_ETask->et_RegFrame;

    RESTOREREGS(ctx, regs);
    *pd->errnoPtr = ctx->errno_backup;

    D(PRINT_SC(regs));

    if (task->tc_Flags & TF_EXCEPT)
    {
        /* Disable interrupts, otherwise we may lose saved context */
        IDNESTCOUNT_SET(0);

        /* Manipulate the current cpu context so Exec_Exception gets
           excecuted after we leave the kernel resp. the signal handler. */
        PC(regs) = (IPTR)cpu_Exception;
    }

    /*
     * Adjust user mode interrupts state.
     * Brackets MUST present, these are complex macros.
     */
    if (IDNESTCOUNT_GET < 0)
    {
        SC_ENABLE(regs);
    }
    else
    {
        SC_DISABLE(regs);
    }
}
