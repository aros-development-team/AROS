#ifndef _PC_TIMER_PLATFORM_H
#define _PC_TIMER_PLATFORM_H
/*
    Copyright (C) 2020-2026, The AROS Development Team. All rights reserved.

    Desc: PC timer device private structures and constants
*/

#include <aros/config.h>

struct PlatformTimer
{
    ULONG               tb_Flags;       /* See below..                                  */
    LONG	            tb_TimerIRQNum;	/* Timer IRQ number			                    */
    struct timeval      tb_VBlankTime;	/* Software-emulated periodic timer interval    */
    UWORD               tb_InitValue;
    UWORD               tb_ReloadValue;
    UWORD               tb_ReloadMin;
#if defined(__AROSEXEC_SMP__)
    volatile ULONG      tb_PITLock;
#endif
    UBYTE               tb_TSCMode;     /* PCTIMER_TSC_xxx                              */
    UQUAD               tb_TSCHz;       /* TSC ticks per second                         */
    UQUAD               tb_TSCBase;     /* TSC value at tb_TicksBase                    */
    UQUAD               tb_TicksBase;   /* EClock ticks at tb_TSCBase                   */
};

/* tb_TSCMode values */
#define PCTIMER_TSC_NONE        0       /* the clock is read from the PIT               */
#define PCTIMER_TSC_ACTIVE      1       /* the clock is read from the TSC               */

/* tb_Flags definitions */
#define PCTIMER_FLAGB_ENABLED   1
#define PCTIMER_FLAGF_ENABLED   (1 << PCTIMER_FLAGB_ENABLED)
/* The reset handler ran: the next timer interrupt is the last one */
#define PCTIMER_FLAGB_SHUTDOWN  2
#define PCTIMER_FLAGF_SHUTDOWN  (1 << PCTIMER_FLAGB_SHUTDOWN)

#endif /* _PC_TIMER_PLATFORM_H */
