/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    Desc: Private data of the Raspberry Pi 5 PWM driver.
*/

#ifndef RP1PWM_INTERN_H
#define RP1PWM_INTERN_H

#include <exec/types.h>
#include <aros/macros.h>
#include <exec/libraries.h>
#include <exec/semaphores.h>
#include <oop/oop.h>

#include "rp1pwm.h"

/* RP1 Peripherals 3.4.5 */
#define PWM_GLOBAL_CTRL         0x00
#define  PWM_GLOBAL_UPDATE      (1u << 31)
#define PWM_CHAN_CTRL(c)        (0x14 + (c) * 16)
#define  PWM_CTRL_POPMASK       (1 << 8)        /* reset value, kept */
#define  PWM_CTRL_INVERT        (1 << 3)
#define  PWM_CTRL_ZERO          0               /* mode: output 0 */
#define  PWM_CTRL_TRAILING      1               /* mode: trailing-edge mark-space */
#define PWM_CHAN_RANGE(c)       (0x18 + (c) * 16)
#define PWM_CHAN_DUTY(c)        (0x20 + (c) * 16)

#define RP1PWM_CHANNELS         4
#define RP1PWM_UNITS            2
#define RP1PWM_CLOCK            50000000        /* xosc, undivided */

struct rp1pwm_unit
{
    struct SignalSemaphore  lock;
    IPTR                    base;
    IPTR                    bar1;
    void                   *node;       /* device tree node, for the pins */
    ULONG                   rpm;        /* offset of the fan speed register, 0 if none */
    BOOL                    muxed;      /* pins given to the controller */
    char                    name[8];
};

struct rp1pwm_staticdata
{
    struct Library      *OOPBase;
    struct Library      *utilityBase;
    OOP_AttrBase         hiddPWMAB;
    OOP_Class           *pwmDrvClass;
    struct rp1pwm_unit   unit[RP1PWM_UNITS];
};

struct rp1pwmbase
{
    struct Library              pwm_LibNode;
    struct rp1pwm_staticdata    psd;
};

struct rp1pwm_data
{
    struct rp1pwm_unit  *unit;
};

#define PSD(cl) (&((struct rp1pwmbase *)cl->UserData)->psd)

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

#endif /* RP1PWM_INTERN_H */
