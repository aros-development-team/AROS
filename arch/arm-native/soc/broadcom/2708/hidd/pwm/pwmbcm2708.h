/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    Desc: Public interface to the BCM283x/BCM2711 PWM driver.

    Open PWMBCM2708_NAME, then OOP_NewObject(NULL, CLID_Hidd_PWM_BCM2708,
    tags) with aHidd_PWM_Unit 0 gives a hidd.pwm controller of two
    channels. It exists once config.txt has dtoverlay=pwm-2chan (channel
    0 on GPIO 18, 1 on GPIO 19) or dtoverlay=pwm. The clock is shared with
    PWM audio on the 3.5mm jack; Set fails while audio is open.
*/

#ifndef HIDD_PWMBCM2708_H
#define HIDD_PWMBCM2708_H

#define CLID_Hidd_PWM_BCM2708   "hidd.pwm.bcm2708"

#define PWMBCM2708_NAME         "pwm-bcm2708.hidd"

#endif /* HIDD_PWMBCM2708_H */
