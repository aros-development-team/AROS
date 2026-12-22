#ifndef HOSTED_EXEC_STATE_H
#define HOSTED_EXEC_STATE_H
/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.
*/

/* Private Linux x86_64 bootstrap/kernel state for a secondary Exec CPU. */
struct Task;

struct HostedExecState
{
    struct Task *ThisTask;
    unsigned short Quantum;
    unsigned short Elapsed;
    unsigned short SysFlags;
    signed char IDNestCnt;
    signed char TDNestCnt;
};

/*
 * GS points at the bootstrap's record of the CPU, on both CPUs. These are
 * the offsets in it that the SMP kernel uses (host_smp.c checks them).
 *
 * A task can be moved to another CPU between any two instructions, so a
 * task may not take the address of its CPU's state and use it afterwards:
 * by then it can be another CPU's. Each access has to find the CPU and
 * touch the state in one instruction, which a GS-relative operand does.
 */
#define HOSTED_CPU_SUPERVISOR 12
#define HOSTED_CPU_EXEC       48

#if defined(__AROSEXEC_SMP__)
#ifndef __SEG_GS
#error "hosted SMP needs GS-relative accesses (__seg_gs)"
#endif
#define HOSTED_CPU_SLOT(type, offset) (*(volatile __seg_gs type *)(unsigned long)(offset))
#endif

#endif
