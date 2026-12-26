/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    Desc: Scheduler heartbeat from the ARM generic timer (CNTP).
*/

#ifndef KERNEL_GENTIMER_H
#define KERNEL_GENTIMER_H

#include <exec/types.h>
#include <stdint.h>

/* EL1 non-secure physical timer, banked per core */
#define GENTIMER_PPI        30

void gentimer_tick(void);
void gentimer_init_core(void);
APTR gentimer_init(APTR _kernelBase);
#if defined(__AROSEXEC_SMP__)
void gentimer_sched_tick(void);
#endif

#endif /* KERNEL_GENTIMER_H */
