#ifndef PWM_INTERN_H
#define PWM_INTERN_H

/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.
*/

#include <exec/libraries.h>
#include <oop/oop.h>

struct pwm_data
{
    STRPTR  name;
    ULONG   unit;
};

struct pwm_staticdata
{
    OOP_AttrBase    hiddPWMAB;
    OOP_Class      *pwmClass;
};

struct pwmbase
{
    struct Library          LibNode;
    struct pwm_staticdata   sd;
};

#define SD(cl) (&((struct pwmbase *)(cl)->UserData)->sd)

#endif /* PWM_INTERN_H */
