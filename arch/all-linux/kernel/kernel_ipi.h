#ifndef __KERNEL_IPI_H_
#define __KERNEL_IPI_H_
/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    Desc: Linux hosted SMP: the IPI calls exec makes (rom/exec/signal.c).
          They go through the port's call queues (kernel_ipicall.c), as
          on the native SMP ports.
*/

#include <utility/hooks.h>
#include <kernel_ipicall.h>

/* Run hook on the CPUs in cpu_mask (a CPU mask or a TASKAFFINITY_ value) */
int core_DoCallIPI(struct Hook *hook, void *cpu_mask, int async, int nargs, IPTR *args, APTR _KB);

/* Drop the queued asynchronous calls of hookEntry whose second argument is
   matchArg, and wait out one that is running */
void core_CancelCallIPIs(APTR hookEntry, IPTR matchArg);

#endif /* __KERNEL_IPI_H_ */
