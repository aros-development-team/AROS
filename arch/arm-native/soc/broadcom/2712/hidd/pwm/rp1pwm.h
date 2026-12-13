/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    Desc: Public interface to the Raspberry Pi 5 PWM driver.

    Open RP1PWM_NAME, then OOP_NewObject(NULL, CLID_Hidd_PWM_RP1, tags)
    with aHidd_PWM_Unit gives a hidd.pwm controller of four channels. The
    unit is the device tree label rp1_pwm<n>: 1 drives the fan connector on
    channel 3 (dtparam=cooling_fan=on), active low, and reads its speed.
    0 drives GPIO 18 and 19 on channels 2 and 3 (dtoverlay=pwm-2chan).
    Only controllers with status "okay" exist.
*/

#ifndef HIDD_RP1PWM_H
#define HIDD_RP1PWM_H

#define CLID_Hidd_PWM_RP1   "hidd.pwm.rp1"

#define RP1PWM_NAME         "rp1pwm.hidd"

#endif /* HIDD_RP1PWM_H */
