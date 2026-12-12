/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    Native Amiga semaphore operations must also work in supervisor mode.
*/

#include <aros/asmcall.h>
#include <aros/debug.h>
#include <exec/execbase.h>
#include <exec/interrupts.h>
#include <exec/semaphores.h>
#include <hardware/intbits.h>
#include <proto/dos.h>
#include <proto/exec.h>

static struct SignalSemaphore sem;
static volatile ULONG checks, failures, interrupts;

/* No output or blocking operations in the supervisor/interrupt checks. */
static void check(BOOL okay)
{
    checks++;
    if (!okay)
        failures++;
}

static void exercise(void)
{
    struct Task *owner = SysBase->ThisTask;

    check(AttemptSemaphore(&sem));
    check(sem.ss_Owner == owner && sem.ss_NestCount == 1);
    ObtainSemaphore(&sem);
    check(sem.ss_Owner == owner && sem.ss_NestCount == 2);
    ReleaseSemaphore(&sem);
    check(sem.ss_NestCount == 1);
    ReleaseSemaphore(&sem);
    check(sem.ss_NestCount == 0 && sem.ss_QueueCount == -1);

    ObtainSemaphoreShared(&sem);
    check(sem.ss_Owner == NULL && sem.ss_NestCount == 1);
    check(AttemptSemaphoreShared(&sem));
    check(sem.ss_Owner == NULL && sem.ss_NestCount == 2);
    /* A shared lock cannot be upgraded by an exclusive attempt. */
    check(!AttemptSemaphore(&sem));
    check(sem.ss_NestCount == 2);
    ReleaseSemaphore(&sem);
    ReleaseSemaphore(&sem);
    check(sem.ss_NestCount == 0 && sem.ss_QueueCount == -1);
}

static AROS_INTH1(vblank_handler, APTR, data)
{
    AROS_INTFUNC_INIT

    (void)data;
    if (interrupts < 3)
    {
        exercise();
        interrupts++;
    }
    return 0;

    AROS_INTFUNC_EXIT
}

int main(void)
{
    struct Interrupt interrupt = {0};
    APTR oldstack;
    BYTE idnest = SysBase->IDNestCnt, tdnest = SysBase->TDNestCnt;
    ULONG i;

    InitSemaphore(&sem);
    exercise();

    Forbid();
    Disable();
    oldstack = SuperState();
    check(oldstack != NULL);
    if (oldstack)
    {
        exercise();
        UserState(oldstack);
    }
    Enable();
    /* Report before Permit() can dispatch an alert on an unfixed ROM. */
    bug("SUPERVISOR SEMAPHORE TASK: %lu failures, %lu checks\n",
        (unsigned long)failures, (unsigned long)checks);
    Permit();

    if (!failures)
    {
        interrupt.is_Node.ln_Type = NT_INTERRUPT;
        interrupt.is_Node.ln_Name = "Supervisor semaphore regression";
        interrupt.is_Code = (APTR)vblank_handler;
        AddIntServer(INTB_VERTB, &interrupt);
        for (i = 0; i < 50 && interrupts < 3; i++)
            Delay(1);
        RemIntServer(INTB_VERTB, &interrupt);
        check(interrupts == 3);
    }

    check(SysBase->IDNestCnt == idnest);
    check(SysBase->TDNestCnt == tdnest);
    bug("SUPERVISOR SEMAPHORE TEST: %lu failures, %lu checks, %lu interrupts\n",
        (unsigned long)failures, (unsigned long)checks,
        (unsigned long)interrupts);
    return failures ? 20 : 0;
}
