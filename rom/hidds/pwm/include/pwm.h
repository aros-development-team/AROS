#ifndef HIDD_PWM_H
#define HIDD_PWM_H

/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    Desc: hidd.pwm, the PWM controller class.

    A controller driver subclasses it and implements Set. A client opens
    the driver, makes a controller object of its class and calls Set:

        struct TagItem tags[] = { { aHidd_PWM_Unit, 1 }, { TAG_DONE, 0 } };
        OOP_Object *pwm = OOP_NewObject(NULL, <driver's CLID>, tags);

    Set gives a channel a period and a duty time in nanoseconds; a period
    of 0 holds the channel at its inactive level.
*/

#ifndef EXEC_TYPES_H
#include <exec/types.h>
#endif

#ifndef HIDD_HIDD_H
#include <hidd/hidd.h>
#endif

#ifndef OOP_OOP_H
#include <oop/oop.h>
#endif

#define CLID_Hidd_PWM   "hidd.pwm"
#define IID_Hidd_PWM    "hidd.pwm"

#define HiddPWMAttrBase __IHidd_PWM

#ifndef __OOP_NOATTRBASES__
extern OOP_AttrBase HiddPWMAttrBase;
#endif

enum
{
    moHidd_PWM_Set = 0,

    NUM_PWM_METHODS
};

enum
{
    aoHidd_PWM_Name,        /* [I.G] STRPTR */
    aoHidd_PWM_Unit,        /* [I.G] ULONG, which controller; the driver says how they are numbered */
    aoHidd_PWM_Channels,    /* [..G] ULONG, how many channels it has */
    aoHidd_PWM_RPM,         /* [..G] ULONG, speed of a fan whose tachometer the controller reads, else 0 */

    num_Hidd_PWM_Attrs
};

#define aHidd_PWM_Name          (HiddPWMAttrBase + aoHidd_PWM_Name)
#define aHidd_PWM_Unit          (HiddPWMAttrBase + aoHidd_PWM_Unit)
#define aHidd_PWM_Channels      (HiddPWMAttrBase + aoHidd_PWM_Channels)
#define aHidd_PWM_RPM           (HiddPWMAttrBase + aoHidd_PWM_RPM)

#define IS_PWM_ATTR(attr, idx) \
    (((idx) = (attr) - HiddPWMAttrBase) < num_Hidd_PWM_Attrs)

/* Set flags */
#define PWM_INVERT      1       /* active low: the duty time is spent low */

struct pHidd_PWM_Set
{
    OOP_MethodID    mID;
    ULONG           channel;
    ULONG           period;     /* ns, 0 for off; the driver rounds to its clock */
    ULONG           duty;       /* ns spent active, up to period */
    ULONG           flags;      /* PWM_* */
};

#endif /* HIDD_PWM_H */
