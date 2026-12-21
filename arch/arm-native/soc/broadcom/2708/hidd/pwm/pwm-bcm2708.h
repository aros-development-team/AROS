/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    Desc: Private data of the BCM283x/BCM2711 PWM driver.
*/

#ifndef PWM_BCM2708_H
#define PWM_BCM2708_H

#include <exec/types.h>
#include <aros/macros.h>
#include <exec/libraries.h>
#include <oop/oop.h>
#include <hardware/bcm2708_pwm.h>

#include "pwmbcm2708.h"

/* BCM2835 ARM Peripherals 9.6 */
#define PWM_CTL                 0x00
#define  PWM_CTL_PWEN(c)        (0x01 << ((c) * 8))
#define  PWM_CTL_POLA(c)        (0x10 << ((c) * 8))
#define  PWM_CTL_MSEN(c)        (0x80 << ((c) * 8))
#define  PWM_CTL_CHAN(c)        (0xff << ((c) * 8))
#define PWM_STA                 0x04
#define  PWM_STA_BERR           (1 << 8)
#define PWM_DMAC                0x08
#define PWM_RNG(c)              (0x10 + (c) * 0x10)
#define PWM_DAT(c)              (0x14 + (c) * 0x10)

/* Clock manager, from the peripheral base */
#define CM_PWMCTL               0x1010a0
#define CM_PWMDIV               0x1010a4
#define  CM_PASSWORD            0x5a000000
#define  CM_ENAB                (1 << 4)
#define  CM_BUSY                (1 << 7)
#define  CM_SRC_OSC             1
#define CM_PWM_DIV              2               /* 1 does not run */

/* System timer, 1 MHz */
#define ST_CLO                  0x003004

#define PWMBCM2708_CHANNELS     2

struct pwmbcm2708_staticdata
{
    struct Library          *OOPBase;
    struct Library          *utilityBase;
    OOP_AttrBase             hiddPWMAB;
    OOP_Class               *pwmDrvClass;
    struct BCM2708PWMClock   clock;         /* shared with PWM audio */
    struct SignalSemaphore   lock;
    IPTR                     periiobase;
    IPTR                     base;
    ULONG                    rate;          /* PWM clock, Hz */
    BOOL                     running;       /* clock ours and started */
    UBYTE                    muxed;         /* channels whose pins are given over */
    UBYTE                    npins;
    struct { UBYTE pin, fsel, chan; } pins[4];  /* from pinctrl-0 */
    UBYTE                    audio[4];      /* PWM audio pins, silenced while ours */
    UBYTE                    naudio;
};

struct pwmbcm2708base
{
    struct Library                  pwm_LibNode;
    struct pwmbcm2708_staticdata    psd;
};

#define PSD(cl) (&((struct pwmbcm2708base *)cl->UserData)->psd)

#undef HiddPWMAttrBase
#define HiddPWMAttrBase         (PSD(cl)->hiddPWMAB)
#define UtilityBase             (PSD(cl)->utilityBase)
#define OOPBase                 (PSD(cl)->OOPBase)

static inline ULONG pwm_rd(IPTR base, ULONG off)
{
    return AROS_LE2LONG(*(volatile ULONG *)(base + off));
}

static inline void pwm_wr(IPTR base, ULONG off, ULONG val)
{
    *(volatile ULONG *)(base + off) = AROS_LONG2LE(val);
}

#endif /* PWM_BCM2708_H */
