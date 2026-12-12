/*
    Copyright (C) 2013-2026, The AROS Development Team. All rights reserved.
*/

/*
 * RasPi timer driver.
 *
 * We use the GPU Timer #1 to handle EClock updates, since GPU Timer #3 is used for VBlank,
 * and Timers #0 and #2 are used by the GPU itself.
 *
 */

#define DEBUG 0

#include <aros/asmcall.h>
#include <aros/bootloader.h>
#include <aros/debug.h>
#include <aros/symbolsets.h>
#include <exec/execbase.h>
#include <exec/interrupts.h>
#include <hardware/intbits.h>
#include <hardware/bcm2708.h>
#include <proto/arossupport.h>
#include <proto/bootloader.h>
#include <proto/exec.h>
#include <proto/execlock.h>
#include <proto/kernel.h>


#include "timer_intern.h"
#include "timer_macros.h"
#include "systimer.h"

#include <stdlib.h>
#include <string.h>

/*
 * Advance the clock by however much the free-running system timer counter has
 * moved since we last looked, then expire whatever that made due. Reading the
 * counter rather than assuming a fixed period means it does not matter which
 * interrupt brought us here, or how punctual it was.
 */
static void timer_ProcessTick(struct TimerBase *TimerBase, struct ExecBase *SysBase)
{
    /* EClockUpdate() (ticks.c) owns the counter arithmetic. tb_ticks_total
     * is not kept here: ReadEClock() (readeclock.c) reads the counter. */
    TimerClockRead(TimerBase, TRUE, NULL, NULL);

    D(bug("[Timer] %s: Processing events.. \n", __func__));

    handleMicroHZ(TimerBase, SysBase);
//    handleEClock(TimerBase, SysBase);
}

/* Timer 1 (EClock) interrupt handler */
static void Timer1Tick(struct TimerBase *TimerBase, struct ExecBase *SysBase)
{
    D(bug("[Timer] Timer1Tick()\n"));

    if (!(TimerBase) || !(SysBase))
    {
        bug("[Timer] Timer1Tick: Bad Params!\n");
        return;
    }

    /* Aknowledge our timer interrupt */
    *((volatile unsigned int *)(SYSTIMER_CS)) = (1 << TICK_TIMER); //TimerBase->tb_Platform.tbp_cs;

    timer_ProcessTick(TimerBase, SysBase);

    D(bug("[Timer] Timer1Tick: Reconfiguring interrupt..\n"));

    Timer_Reprogram(TimerBase);

    D(bug("[Timer] Timer1Tick: Done..\n"));
}

/*
 * BCM2711 only. The system timer's compare match is not delivered here - the
 * SoC routes GPU interrupts through the GIC, and the vendor device tree marks
 * the block disabled, so nothing arms that path. The kernel already runs the
 * ARM generic timer as its heartbeat and causes INTB_VERTB from it, so take
 * the tick from there instead. The counter itself is fine and keeps the clock
 * honest; only the interrupt is missing.
 */
AROS_INTH1(MicroHZVBlankInt, struct TimerBase *, TimerBase)
{
    AROS_INTFUNC_INIT

    timer_ProcessTick(TimerBase, SysBase);

    /* exec should continue with other servers */
    return 0;

    AROS_INTFUNC_EXIT
}

/****************************************************************************************/
int vblank_Init(struct TimerBase *LIBBASE);

static int Timer_Init(struct TimerBase *TimerBase)
{
    unsigned int timerIRQ;

    D(bug("[Timer] Timer_Init: kernel.resource @ 0x%p\n", KernelBase));

#if defined(__AROSEXEC_SMP__)
    /* Set up by rom/timer/timer_init.c, which this file replaces */
    {
        struct ExecLockBase *ExecLockBase = OpenResource("execlock.resource");

        if (ExecLockBase)
        {
            TimerBase->tb_ExecLockBase = ExecLockBase;
            TimerBase->tb_ListLock = AllocLock();
            TimerBase->tb_ClockLock = AllocLock();
        }
    }
#endif

    TimerBase->tb_Platform.tbp_periiobase = KrnGetSystemAttr(KATTR_PeripheralBase);

    /* BCM2711 and BCM2712 both present the legacy GPU interrupts through
     * the GIC at +96, and both want the VBlank-driven MicroHZ fallback:
     * the systimer compare SPI is not guaranteed to be delivered. */
    int isGIC = (TimerBase->tb_Platform.tbp_periiobase == BCM2711_PERIIOBASE ||
                 TimerBase->tb_Platform.tbp_periiobase == BCM2712_PERIIOBASE);

    /* Install timer IRQ handler */
    timerIRQ = IRQ_TIMER0 + TICK_TIMER;
    if (isGIC)
        timerIRQ += BCM271X_GPUIRQ_OFFSET;

    TimerBase->tb_TimerIRQHandle = KrnAddIRQHandler(timerIRQ, Timer1Tick, TimerBase, SysBase);
    if (!TimerBase->tb_TimerIRQHandle)
        return FALSE;

    D(bug("[Timer] Timer_Init: TimerIRQHandle @ 0x%p\n", TimerBase->tb_TimerIRQHandle));

    /* EClock is scaled from the 1MHz counter (readeclock.c) */
    TimerBase->tb_eclock_rate = SYSTIMER_RATE;

    /*
     * Since we are software-driven, we can just ask the user which
     * frequencies he wishes to use.
     */
    BootLoaderBase = OpenResource("bootloader.resource");
    if (BootLoaderBase)
    {
        struct List *args = GetBootInfo(BL_Args);

        if (args)
        {
            struct Node *node;

            for (node = args->lh_Head; node->ln_Succ; node = node->ln_Succ)
            {
                if (strncasecmp(node->ln_Name, "eclock=", 7) == 0)
                {
                    int rate = atoi(&node->ln_Name[7]);

                    /* A zero rate would stop the EClock, and the
                     * counter has nothing finer than its own rate */
                    if (rate > SYSTIMER_RATE)
                        rate = SYSTIMER_RATE;
                    if (rate > 0)
                        TimerBase->tb_eclock_rate = rate;
                    break;
                }
            }
        }
    }

    /* Set ExecBase public field. */
    SysBase->ex_EClockFrequency = TimerBase->tb_eclock_rate;
    D(bug("[Timer] Timer frequency is %d\n", TimerBase->tb_eclock_rate));

    /* 100Hz periodic tick, independent of the EClock rate */
    TimerBase->tb_Platform.tbp_TickRate.tv_secs  = 0;
    TimerBase->tb_Platform.tbp_TickRate.tv_micro = 10000;

    /* Start up GPU timer #TICK_TIMER */
    Forbid();
    TimerBase->tb_Platform.tbp_CHI = *((volatile unsigned int *)(SYSTIMER_CHI));
    TimerBase->tb_Platform.tbp_CLO = *((volatile unsigned int *)(SYSTIMER_CLO));
    /* At 0 the first EClockUpdate would book the whole uptime. */
    TimerBase->tb_Platform.tbp_EClockLast =
        ((UQUAD)TimerBase->tb_Platform.tbp_CHI << 32) | TimerBase->tb_Platform.tbp_CLO;
    *((volatile unsigned int *)(SYSTIMER_C0 + (TICK_TIMER * 4))) = (TimerBase->tb_Platform.tbp_CLO + TimerBase->tb_Platform.tbp_TickRate.tv_micro);
    Permit();

    vblank_Init(TimerBase);

    if (isGIC)
    {
        TimerBase->tb_Platform.tbp_MicroHZInt.is_Node.ln_Pri  = 0;
        TimerBase->tb_Platform.tbp_MicroHZInt.is_Node.ln_Type = NT_INTERRUPT;
        TimerBase->tb_Platform.tbp_MicroHZInt.is_Node.ln_Name = TimerBase->tb_Device.dd_Library.lib_Node.ln_Name;
        TimerBase->tb_Platform.tbp_MicroHZInt.is_Code         = (VOID_FUNC)MicroHZVBlankInt;
        TimerBase->tb_Platform.tbp_MicroHZInt.is_Data         = TimerBase;

        AddIntServer(INTB_VERTB, &TimerBase->tb_Platform.tbp_MicroHZInt);

        D(bug("[Timer] Timer_Init: microhz driven from VBlank (BCM2711/BCM2712)\n"));
    }

    D(bug("[Timer] Timer_Init: configured GPU timer %d\n", TICK_TIMER));

    return TRUE;
}

static int Timer_Expunge(struct TimerBase *TimerBase)
{
    D(bug("[Timer] Timer_Expunge()\n"));

    if (TimerBase->tb_TimerIRQHandle)
        KrnRemIRQHandler(TimerBase->tb_TimerIRQHandle);

    return TRUE;
}

ADD2INITLIB(Timer_Init, 0)
ADD2EXPUNGELIB(Timer_Expunge, 0)
