#ifndef _TIMER_INTERN_H
#define _TIMER_INTERN_H

/*
    Copyright © 1995-2026, The AROS Development Team. All rights reserved.
    $Id$

    Desc: Internal information about the timer.device and HIDD's
    Lang: english
*/

#include <aros/config.h>

#include <exec/execbase.h>
#include <exec/lists.h>
#include <exec/interrupts.h>
#include <exec/io.h>
#include <exec/devices.h>
#include <exec/interrupts.h>
#include <devices/timer.h>
#include <dos/bptr.h>
#include <hardware/intbits.h>
#include <aros/asmcall.h>

/* Platform-specific portion */
#include <timer_platform.h>

#if defined(__AROSEXEC_SMP__)
#include <aros/types/spinlock_s.h>
#include <proto/execlock.h>
#endif

/*
 * First two of these correspond to UNIT_MICROHZ and UNIT_VBLANK.
 * This is important.
 */
#define TL_MICROHZ	0
#define TL_VBLANK	1
#define TL_WAITVBL	2
#define TL_ECLOCK       3
#define TL_OVERFLOW     4   /* Relative targets beyond the EClock range */
#define TL_WAITECLOCK   5
#define NUM_LISTS       6

/* io_Flags: completed, ReplyMsg() pending outside the list lock */
#define TIMERF_REPLYING	0x40

struct TimerBase
{
    /* Required by the system */
    struct Device	        tb_Device;		/* Our base						*/
    APTR		        tb_KernelBase;		/* kernel.resource base					*/

    /* Time counters */
    struct timeval	        tb_CurrentTime;	        /* Absolute system time. Can be set by TR_SETSYSTIME.	*/
    struct timeval	        tb_Elapsed;		/* Relative system time. Used for measuring intervals.	*/

    /* This is required for hardware-specific code */
    APTR		        tb_TimerIRQHandle;	/* Timer IRQ handle					*/
    struct Interrupt	        tb_VBlankInt;		/* Used by older implementations, needs to be removed	*/
    struct Interrupt	        tb_ResetHandler;	/* Stops interrupt generation before a reboot		*/

    /* Request queues */
    struct MinList	        tb_Lists[NUM_LISTS];

    /* EClock counter */
    UQUAD                       tb_ticks_total;	        /* Effective EClock value				*/
    UQUAD                       tb_EClockBase;          /* EClock just after EClockSet() */
    UQUAD                       tb_ElapsedBase;         /* Elapsed ticks at the same instant */
    ULONG                       tb_ticks_sec;		/* Fraction of second for CurrentTime in ticks		*/
    ULONG                       tb_ticks_elapsed;	/* Fraction of second for Elapsed in ticks		*/
    ULONG                       tb_prev_tick;		/* Hardware-specific					*/
    ULONG		        tb_eclock_rate;	        /* EClock frequency					*/

#ifdef USE_VBLANK_EMU
    struct timerequest          tb_vblank_timerequest;  /* VBlank emulation request				*/
#endif

    struct PlatformTimer        tb_Platform;		/* Platform-specific data				*/
#if defined(__AROSEXEC_SMP__)
    void                        *tb_ExecLockBase;
    void                        *tb_ListLock;
    void                        *tb_ClockLock;          /* See TimerClockLock()					*/
#endif
};

#define GetTimerBase(tb)	((struct TimerBase *)(tb))
#define GetDevice(tb)		((struct Device *)(tb))

BOOL common_BeginIO(struct timerequest *timereq, struct TimerBase *TimerBase);
void TimerProcessMicroHZ(struct TimerBase *TimerBase, struct ExecBase *SysBase, BOOL locked);
void TimerProcessVBlank(struct TimerBase *TimerBase, struct ExecBase *SysBase, BOOL locked);
#define handleMicroHZ(x,y) TimerProcessMicroHZ(x,y,FALSE)
#define handleVBlank(x,y) TimerProcessVBlank(x,y,FALSE)
void EClockUpdate(struct TimerBase *TimerBase);
void EClockSet(struct TimerBase *TimerBase);

/*
 * The clock - tb_CurrentTime, tb_Elapsed, the tick counters and whatever the
 * platform keeps about its last look at the hardware - is one state for all
 * cores, and any core may read it or bring it up to date. Disable() only
 * keeps the caller's own core out, so on SMP systems the clock has a lock.
 *
 * EClockUpdate(), EClockSet() and every access to those fields are made with
 * the lock held. The caller has interrupts disabled (the timer interrupt
 * takes the lock too). The lock is the innermost one: tb_ListLock may be
 * held when it is taken, and nothing is taken while it is held, except what
 * a platform's EClockUpdate() and EClockSet() need for the hardware.
 */
static inline void TimerClockLock(struct TimerBase *TimerBase)
{
#if defined(__AROSEXEC_SMP__)
    struct ExecLockBase *ExecLockBase = TimerBase->tb_ExecLockBase;

    if (ExecLockBase)
        ObtainLock(TimerBase->tb_ClockLock, SPINLOCK_MODE_WRITE, 0);
#endif
}

static inline void TimerClockUnlock(struct TimerBase *TimerBase)
{
#if defined(__AROSEXEC_SMP__)
    struct ExecLockBase *ExecLockBase = TimerBase->tb_ExecLockBase;

    if (ExecLockBase)
        ReleaseLock(TimerBase->tb_ClockLock, 0);
#endif
}

/*
 * Copy the system time and/or the elapsed time (either may be NULL), after
 * bringing the clock up to date from the hardware if 'update' is set. The
 * two fields of a time are only consistent with each other under the lock,
 * so code that compares against the clock works on such a copy.
 */
static inline void TimerClockRead(struct TimerBase *TimerBase, BOOL update,
                                  struct timeval *systime, struct timeval *elapsed)
{
    TimerClockLock(TimerBase);
    if (update)
        EClockUpdate(TimerBase);
    if (systime)
    {
        systime->tv_secs  = TimerBase->tb_CurrentTime.tv_secs;
        systime->tv_micro = TimerBase->tb_CurrentTime.tv_micro;
    }
    if (elapsed)
    {
        elapsed->tv_secs  = TimerBase->tb_Elapsed.tv_secs;
        elapsed->tv_micro = TimerBase->tb_Elapsed.tv_micro;
    }
    TimerClockUnlock(TimerBase);
}

static inline UQUAD TimerEClockTarget(const struct timerequest *tr)
{
    return ((UQUAD)tr->tr_time.tv_secs << 32) | tr->tr_time.tv_micro;
}

/* The bases start at zero and change only under both locks. A driver
 * whose EClockSet() leaves the counter alone needs no correction. */
static inline UQUAD TimerEClockElapsed(const struct TimerBase *TimerBase, UQUAD now)
{
    UQUAD base = TimerBase->tb_EClockBase;
    UQUAD elapsed = TimerBase->tb_ElapsedBase;
    UQUAD delta;

    /* Only a counter rollover can put now below the last set value. */
    if (now < base)
        delta = (~(UQUAD)0 - base) + 1 + now;
    else
        delta = now - base;

    if (delta > ~(UQUAD)0 - elapsed)
        return ~(UQUAD)0;
    return elapsed + delta;
}

static inline BOOL TimerEClockPending(struct TimerBase *TimerBase)
{
    return !IsMinListEmpty(&TimerBase->tb_Lists[TL_ECLOCK]) ||
           !IsMinListEmpty(&TimerBase->tb_Lists[TL_WAITECLOCK]);
}

static inline UQUAD TimerHeadDelay(struct MinList *list, UQUAD now, UQUAD delay)
{
    struct timerequest *tr = (struct timerequest *)GetHead(list);

    if (tr)
    {
        UQUAD target = TimerEClockTarget(tr);

        if (target <= now)
            return 0;
        if (target - now < delay)
            return target - now;
    }
    return delay;
}

/* With the list locked, shorten a hardware delay measured in EClock ticks. */
static inline UQUAD TimerEClockDelay(struct TimerBase *TimerBase, UQUAD now, UQUAD delay)
{
    delay = TimerHeadDelay(&TimerBase->tb_Lists[TL_WAITECLOCK], now, delay);
    return TimerHeadDelay(&TimerBase->tb_Lists[TL_ECLOCK],
                          TimerEClockElapsed(TimerBase, now), delay);
}

/* Call exec VBlank vector, if present */
static inline void vblank_Cause(struct ExecBase *SysBase)
{
    struct IntVector *iv = &SysBase->IntVects[INTB_VERTB];

    if (iv->iv_Code)
        AROS_INTC2(iv->iv_Code, iv->iv_Data, INTF_VERTB);
}

#endif /* _TIMER_INTERN_H */
