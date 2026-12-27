/*
    Copyright (C) 2013-2026, The AROS Development Team. All rights reserved.
*/

#define USE_VBLANK_INT
#define TICK_TIMER            1

struct PlatformTimer
{
    APTR tbp_BootLoaderBase;
    IPTR tbp_periiobase;
    struct timeval tbp_TickRate;	/* Our periodic timer interval   */
    unsigned int tbp_CLO;
    unsigned int tbp_CHI;
    UQUAD tbp_EClockLast;		/* counter value EClockUpdate has booked */
    struct Interrupt tbp_MicroHZInt;	/* BCM2711: microhz tick off VBlank */
};

#undef KernelBase
#define KernelBase TimerBase->tb_KernelBase

#undef BootLoaderBase
#define BootLoaderBase TimerBase->tb_Platform.tbp_BootLoaderBase

#define ARM_PERIIOBASE TimerBase->tb_Platform.tbp_periiobase
#include <hardware/bcm2708.h>

/* Arm the tick compare for the earlier of the next periodic tick and the
 * head MICROHZ or EClock request. Call with interrupts disabled or from the
 * tick IRQ. */
struct TimerBase;
void Timer_Reprogram(struct TimerBase *TimerBase);
