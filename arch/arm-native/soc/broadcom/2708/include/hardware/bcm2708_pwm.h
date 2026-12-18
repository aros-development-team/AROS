/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    BCM283x/BCM2711 PWM clock ownership. The PWM blocks share one clock,
    and PWM audio and header PWM each need it at their own rate, so one
    user at a time holds it. The PWM hidd adds the semaphore at boot; if
    it is not there, there is no one to share with. A user claims the
    clock by setting owner while holding sem, if owner is 0 or its own.
*/

#ifndef HARDWARE_BCM2708_PWM_H
#define HARDWARE_BCM2708_PWM_H

#include <exec/semaphores.h>

#define BCM2708_PWMCLOCK_NAME   "bcm2708 pwm clock"

#define BCM2708_PWMCLOCK_AUDIO  1
#define BCM2708_PWMCLOCK_HIDD   2

struct BCM2708PWMClock
{
    struct SignalSemaphore  sem;        /* guards owner */
    ULONG                   owner;      /* 0 when free */
};

#endif /* HARDWARE_BCM2708_PWM_H */
