/*
    Copyright (C) 1995-2026, The AROS Development Team. All rights reserved.

    Desc: Hardware management routines for IBM PC-AT timer
*/

#include <aros/debug.h>

#include <proto/exec.h>
#include <proto/execlock.h>
#include <proto/kernel.h>

#include <asm/io.h>
#include <resources/kernel.h>

#include "ticks.h"
#include "timer_macros.h"

/*
 * This code uses one channel of the PIT for simplicity:
 * Channel 0 - sends IRQ 0 on terminal count. We use it as alarm clock.
 */

/*
 * The math magic behind this is:
 *
 * 1. Theoretical value of microseconds is: tick * 1000000 / tb_eclock_rate.
 * 2. tb_eclock_rate is constant and equal to 1193180Hz (frequency of PIT's master quartz).
 * 3. tick2usec() is called much more frequently than usec2tick(). And multiplication is faster than division.
 *
 * So let's get rid of division:
 *
 * a) Multiply both divident and divisor of the initial equation by 0x100000000 (4294967296 in decimal). In asm this
 *    can be accomplished simply by using 64-bit math ops and using upper half instead of lower:
 *    usec = (tick * 1000000 * 0x100000000) / (1193180 * 0x100000000) = tick * (1000000 * 0x100000000 / 1193180) / 0x100000000.
 * b) Calculate the constant part in brackets: 1000000 * 4294967296 / 1193180 = 3599597124.
 * c) So: usec = tick * 3599597124 / 0x100000000 = (tick * 3599597124) >> 32.
 *
 *      (c) Michal Schulz.
 */
static const ULONG TIMER_TUCONV = (ULONG)(1000000 * 0x100000000ULL / 1193180);

static inline const ULONG tick2usec(const ULONG tick)
{
    return (ULONG)(((UQUAD)tick * TIMER_TUCONV) >> 32);
}

/*
 * So let's get rid of division once again:
 *
 * Theoretical value of ticks is: usec * tb_eclock_rate / 1000000
 * a) Multiply both divident and divisor of the initial equation by 0x100000000 (4294967296 in decimal). In asm this
 *    can be accomplished simply by using 64-bit math ops and using upper half instead of lower:
 *    tick * 0x100000000 = usec * (1193180 * 0x100000000 / 1000000)
 * b) Calculate the constant part in brackets:
 *    tick * 0x100000000 =  usec * 5124669078
 * c) Shift off the low bits
 *    tick = (usec * 5124669078) >> 32;
 * d) BUT! 5124669078 > 1<<32 , so by the communitive property we get:
 *    tick = (usec * (2^32 + (5124669078 - 2^32))) / 2^32
 *    or
 *    tick = ((usec * 2^32)) + (usec * (5124669078 - 2^32))) / 2^32
 *    or
 *    tick = ((usec * 2^32) + (usec * 829701782)) / 2^32
 *    or
 *    tick = ((usec * 2^32 / 2^32) + (usec * 829701782) / 2^32
 *    or
 *    tick = usec + ((usec * 829701782) >> 32);
 */
static const ULONG TIMER_UTCONV =  (1193180 * 0x100000000ULL / 1000000) - 0x100000000;

static inline const ULONG usec2tick(const ULONG usec)
{
    return  (ULONG)((UQUAD)usec + (((UQUAD)usec * TIMER_UTCONV) >> 32));
}

/*
 * With an invariant TSC the clock is read from it. The PIT stays the alarm,
 * and stays the clock on processors without one.
 */
static inline UQUAD tsc_read(void)
{
    ULONG lo, hi;

    asm volatile("lfence; rdtsc" : "=a"(lo), "=d"(hi));
    return ((UQUAD)hi << 32) | lo;
}

static inline void cpuid(ULONG leaf, ULONG *a, ULONG *b, ULONG *c, ULONG *d)
{
    asm volatile("cpuid" : "=a"(*a), "=b"(*b), "=c"(*c), "=d"(*d)
                         : "a"(leaf), "c"(0));
}

/* The TSC rate as the processor or the hypervisor states it, else 0 */
static UQUAD tsc_hz_from_cpuid(const char **source)
{
    ULONG eax, ebx, ecx, edx, max;

    cpuid(0, &max, &ebx, &ecx, &edx);
    if (max >= 0x15)
    {
        cpuid(0x15, &eax, &ebx, &ecx, &edx);
        if (eax && ebx && ecx)
        {
            *source = "CPUID 0x15";
            return ((UQUAD)ecx * ebx) / eax;
        }
    }

    cpuid(1, &eax, &ebx, &ecx, &edx);
    if (ecx & (1U << 31))
    {
        cpuid(0x40000000, &max, &ebx, &ecx, &edx);
        if (max >= 0x40000010)
        {
            cpuid(0x40000010, &eax, &ebx, &ecx, &edx);
            if (eax)
            {
                *source = "hypervisor";
                return (UQUAD)eax * 1000;
            }
        }
    }
    return 0;
}

/* The TSC rate measured against PIT channel 2 over 50 ms */
static UQUAD tsc_hz_from_pit(void)
{
    const UWORD count = 59659;
    UBYTE saved = inb(0x61);
    UQUAD t0, t1;
    ULONG spins = 0;

    outb((saved & ~0x03), 0x61);
    outb(0xB0, PIT_CONTROL);
    outb(count & 0xFF, 0x42);
    outb(count >> 8, 0x42);

    t0 = tsc_read();
    outb((saved & ~0x02) | 0x01, 0x61);
    while (!(inb(0x61) & 0x20))
    {
        if (++spins > 100000000)
        {
            outb(saved, 0x61);
            return 0;
        }
    }
    t1 = tsc_read();
    outb(saved, 0x61);

    return ((t1 - t0) * 1193180ULL) / count;
}

void EClockTSCInit(struct TimerBase *TimerBase)
{
    struct PlatformTimer *pt = &TimerBase->tb_Platform;
    const char *source = "PIT channel 2";
    ULONG eax, ebx, ecx, edx;
    UQUAD hz;

    pt->tb_TSCMode = PCTIMER_TSC_NONE;

    cpuid(0x80000000, &eax, &ebx, &ecx, &edx);
    if (eax >= 0x80000007)
        cpuid(0x80000007, &eax, &ebx, &ecx, &edx);
    else
        edx = 0;
    if (!(edx & (1 << 8)))
    {
        bug("[Timer] clock: PIT (no invariant TSC)\n");
        return;
    }

    hz = tsc_hz_from_cpuid(&source);
    if (!hz)
        hz = tsc_hz_from_pit();
    if (hz < 10000000)
    {
        bug("[Timer] clock: PIT (TSC rate %lu Hz implausible)\n", (unsigned long)hz);
        return;
    }

    pt->tb_TSCHz = hz;
    pt->tb_TSCBase = tsc_read();
    pt->tb_TicksBase = TimerBase->tb_ticks_total;
    pt->tb_TSCMode = PCTIMER_TSC_ACTIVE;
    bug("[Timer] clock: TSC %lu kHz (%s)\n", (unsigned long)(hz / 1000), source);
}

/* The base advances in whole seconds, so no rounding error accumulates */
static UQUAD EClockTSCTicks(struct TimerBase *TimerBase)
{
    struct PlatformTimer *pt = &TimerBase->tb_Platform;
    UQUAD now = tsc_read();

    if (now < pt->tb_TSCBase)
        return pt->tb_TicksBase;

    while (now - pt->tb_TSCBase >= pt->tb_TSCHz)
    {
        pt->tb_TSCBase += pt->tb_TSCHz;
        pt->tb_TicksBase += TimerBase->tb_eclock_rate;
    }
    return pt->tb_TicksBase +
           ((now - pt->tb_TSCBase) * TimerBase->tb_eclock_rate) / pt->tb_TSCHz;
}

/* The counters only move forward */
static void EClockTSCUpdate(struct TimerBase *TimerBase)
{
    UQUAD target = EClockTSCTicks(TimerBase);

    while (target > TimerBase->tb_ticks_total)
    {
        UQUAD ticks = target - TimerBase->tb_ticks_total;
        ULONG step = ticks > TimerBase->tb_eclock_rate ?
                     TimerBase->tb_eclock_rate : (ULONG)ticks;

        TimerBase->tb_ticks_total += step;
        INCTIME(TimerBase->tb_CurrentTime, TimerBase->tb_ticks_sec, step);
        INCTIME(TimerBase->tb_Elapsed, TimerBase->tb_ticks_elapsed, step);
    }
}

/*
 * Calculate difference and add it to our current EClock value.
 * PIT counters actually count backwards. This is why everything here looks reversed.
 */
static void EClockAdd(UWORD time, struct TimerBase *TimerBase)
{
    ULONG diff = (TimerBase->tb_prev_tick - time);

    D(bug("[Timer] %s(0x%p)\n", __func__, TimerBase));

    if (time > TimerBase->tb_prev_tick)
    {
        /* Handle PIT rollover through 0xFFFF */
        diff += 0x10000;
    }

    /* Increment our time counters */
    TimerBase->tb_ticks_total += diff;
    INCTIME(TimerBase->tb_CurrentTime, TimerBase->tb_ticks_sec, diff);
    INCTIME(TimerBase->tb_Elapsed, TimerBase->tb_ticks_elapsed, diff);
}

void EClockUpdate(struct TimerBase *TimerBase)
{
    UWORD time;
    ULONG flags;

    D(bug("[Timer] %s(0x%p)\n", __func__, TimerBase));

    if (TimerBase->tb_Platform.tb_TSCMode == PCTIMER_TSC_ACTIVE)
    {
        EClockTSCUpdate(TimerBase);
        return;
    }

    flags = PITLock(TimerBase);
    outb(CH0|ACCESS_LATCH, PIT_CONTROL);        /* Latch the current time value */
    time = ch_read(PIT_CH0);                    /* Read out current 16-bit time */

    D(bug("[Timer] %s: tick prev = %04x\n", __func__, TimerBase->tb_prev_tick));

    EClockAdd(time, TimerBase);                 /* Increment our time counters  */
    TimerBase->tb_prev_tick = time;             /* Remember last counter value as start of new interval */
    PITUnlock(flags, TimerBase);
    D(bug("[Timer] %s:      new = %04x\n", __func__, time));
}

void EClockSet(struct TimerBase *TimerBase)
{
    ULONG flags;

    D(bug("[Timer] %s(0x%p)\n", __func__, TimerBase));

    flags = PITLock(TimerBase);
    TimerBase->tb_ticks_sec   = usec2tick(TimerBase->tb_CurrentTime.tv_micro);
    TimerBase->tb_ticks_total = TimerBase->tb_ticks_sec + (UQUAD)TimerBase->tb_CurrentTime.tv_secs * TimerBase->tb_eclock_rate;

    outb(CH0|ACCESS_LATCH, PIT_CONTROL);        /* Latch the current time value */
    TimerBase->tb_prev_tick = ch_read(PIT_CH0); /* Read out current 16-bit time */
    PITUnlock(flags, TimerBase);

    if (TimerBase->tb_Platform.tb_TSCMode == PCTIMER_TSC_ACTIVE)
    {
        TimerBase->tb_Platform.tb_TSCBase = tsc_read();
        TimerBase->tb_Platform.tb_TicksBase = TimerBase->tb_ticks_total;
    }
}

void Timer0Setup(struct TimerBase *TimerBase)
{
#if defined(__AROSEXEC_SMP__)
    struct ExecLockBase *ExecLockBase = TimerBase->tb_ExecLockBase;
#endif
    UWORD delay = TimerBase->tb_Platform.tb_ReloadValue;
    UWORD current_tick;
    ULONG flags;
    struct timerequest *tr;
    struct timeval time, elapsed;

    D(bug("[Timer] %s(0x%p)\n", __func__, TimerBase));

#if defined(__AROSEXEC_SMP__)
    if (ExecLockBase)
        ObtainLock(TimerBase->tb_ListLock, SPINLOCK_MODE_READ, 0);
#endif
    if ((tr = (struct timerequest *)GetHead(&TimerBase->tb_Lists[TL_MICROHZ])) != NULL)
    {
        time.tv_micro = tr->tr_time.tv_micro;
        time.tv_secs  = tr->tr_time.tv_secs;

#if (0)
        EClockUpdate(TimerBase);
#endif
        TimerClockRead(TimerBase, FALSE, NULL, &elapsed);
        SUBTIME(&time, &elapsed);

        if ((LONG)time.tv_secs < 0)
        {
            delay = 0;
        }
        else if (time.tv_secs == 0)
        {
            if (time.tv_micro < 20000)
            {
                delay = (UWORD)usec2tick(time.tv_micro);
            }
        }
    }
#if defined(__AROSEXEC_SMP__)
    if (ExecLockBase)
        ReleaseLock(TimerBase->tb_ListLock, 0);
#endif
    if (delay < TimerBase->tb_Platform.tb_ReloadMin)
        delay = TimerBase->tb_Platform.tb_ReloadMin;

    D(bug("[Timer] %s: reloading hardware timer (delay %u)\n", __func__, delay));

    /*
     * We are going to reload the counter. By this moment, some time has passed after the last EClockUpdate()pdate.
     * In order to keep up with the precision, we pick up this time here.
     */
    TimerClockLock(TimerBase);
    flags = PITLock(TimerBase);
    outb(CH0|ACCESS_LATCH, PIT_CONTROL);        /* Latch the current time value */
    current_tick = ch_read(PIT_CH0);	    	/* Read out current 16-bit time */

    outb(CH0|ACCESS_FULL|MODE_TERMINAL, PIT_CONTROL);   /* Terminal count mode, 16-bit access */
    ch_write(delay, PIT_CH0);                           /* Activate the new delay               */

    /*
     * Now, when our new delay is already in progress, we can spend some time
     * on adding previous value to our time counters.
     */
    if (TimerBase->tb_Platform.tb_TSCMode == PCTIMER_TSC_ACTIVE)
        EClockTSCUpdate(TimerBase);
    else
        EClockAdd(current_tick, TimerBase);
    /* tb_prev_tick is used by EClockAdd(), so restore it now */
    TimerBase->tb_prev_tick = delay;
    PITUnlock(flags, TimerBase);
    TimerClockUnlock(TimerBase);
}
