/*
    Copyright (c) 2026, The AROS Development Team. All rights reserved.

    Desc: Machine timer tick for the machine-mode RISC-V platforms.

    A periodic M-mode timer interrupt from hart 0's mtimecmp, at the
    platform's MMODE_MTIMECMP (two 32-bit words, low half first), against
    the platform's time counter (krnReadTime()): the scheduler heartbeat
    (the quantum is counted down from VERTB by rom/exec/intserver_vblank.c
    until a timer.device claims the timer, which this image has none of).
    Adapted from the core of arch/riscv64-sbi/kernel/kernel_timer.c: no
    SBI, SMP, load accounting or platform timer for timer.device.
*/

#include <inttypes.h>

#include <exec/execbase.h>
#include <hardware/intbits.h>
#include <proto/exec.h>

#include <asm/cpu.h>

#define __KERNEL_NOLIBBASE__

#include <kernel_base.h>
#include <kernel_globals.h>
#include <kernel_interrupts.h>
#include <kernel_intr.h>

#include "kernel_intern.h"

volatile uint32_t __timer_ticks;
uint32_t __timebase_freq;

static uint64_t tick_interval;
static uint64_t next_tick;

/*
 * Write the 64-bit mtimecmp with 32-bit stores: low half to all-ones
 * first, so the compare can't match early while the halves disagree.
 */
static void mtimecmp_set(uint64_t when)
{
    volatile uint32_t *cmp = (volatile uint32_t *)MMODE_MTIMECMP;

    cmp[0] = 0xffffffff;
    cmp[1] = (uint32_t)(when >> 32);
    cmp[0] = (uint32_t)when;
}

void krnTimerInit(uint32_t timebase_hz, uint32_t tick_hz)
{
    __timebase_freq = timebase_hz;
    tick_interval = timebase_hz / tick_hz;
    next_tick = krnReadTime() + tick_interval;

    mtimecmp_set(next_tick);
    csr_set(mie, MIE_MTIE);
}

void krnTimerTick(struct ExceptionContext *ctx)
{
    uint64_t now = krnReadTime();
    uint64_t next;

    (void)ctx;

    if ((int64_t)(now - next_tick) < 0)
    {
        /* Not due yet: re-arm and leave */
        mtimecmp_set(next_tick);
        return;
    }

    __timer_ticks++;
    next = next_tick + tick_interval;
    if ((int64_t)(next - now) <= 0)
        next = now + tick_interval;
    next_tick = next;
    mtimecmp_set(next);

    /* exec's periodic interrupt: counts the running task's quantum */
    if (SysBase)
        core_Cause(INTB_VERTB, 1L << INTB_VERTB);
}
