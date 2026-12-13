/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    Desc: Test a hidd.pwm controller. Sets a channel's period and duty, or
          turns it off; RPM shows the fan speed the controller reads.
          The channel keeps running after the program ends.

          PWM UNIT 1 CHANNEL 3 PERIOD 41566 DUTY 50 INVERT   the Pi 5 fan
          PWM UNIT 0 CHANNEL 2 PERIOD 20000000 PULSE 1500000 a servo on GPIO 18, Pi 5
          PWM CHANNEL 0 PERIOD 20000000 PULSE 1500000        the same, Pi 2-4

          The header PWM needs dtoverlay=pwm-2chan in config.txt.
*/

#include <exec/types.h>
#include <dos/dos.h>
#include <oop/oop.h>
#include <hidd/pwm.h>
#include <utility/tagitem.h>

#include <proto/exec.h>
#include <proto/dos.h>
#include <proto/oop.h>

#include <stdio.h>

OOP_AttrBase HiddPWMAttrBase;

static const char version[] __attribute__((used)) = "$VER: PWM 1.0 (08.12.2026)";

#define TEMPLATE "UNIT/K/N,CHANNEL/K/N,PERIOD/K/N,DUTY/K/N,PULSE/K/N,INVERT/S,OFF/S,RPM/S"

enum { ARG_UNIT, ARG_CHANNEL, ARG_PERIOD, ARG_DUTY, ARG_PULSE, ARG_INVERT, ARG_OFF, ARG_RPM, ARG_COUNT };

/* The PWM drivers there are, tried in turn */
static const struct { CONST_STRPTR lib, clid; } drivers[] =
{
    { "rp1pwm.hidd", "hidd.pwm.rp1" },      /* Pi 5 */
    { "pwm-bcm2708.hidd", "hidd.pwm.bcm2708" }, /* Pi 2-4 */
};

int main(void)
{
    IPTR args[ARG_COUNT] = { 0 };
    struct RDArgs *rda;
    struct Library *drv = NULL;
    OOP_Object *pwm = NULL;
    struct pHidd_PWM_Set msg;
    ULONG unit = 0, i;
    IPTR nch = 0, rpm;
    int rc = RETURN_FAIL;

    if (!(rda = ReadArgs(TEMPLATE, args, NULL)))
    {
        PrintFault(IoErr(), "PWM");
        return RETURN_FAIL;
    }
    if (args[ARG_UNIT])
        unit = *(LONG *)args[ARG_UNIT];

    msg.mID     = 0;
    msg.channel = args[ARG_CHANNEL] ? *(LONG *)args[ARG_CHANNEL] : 0;
    msg.period  = args[ARG_PERIOD] ? *(LONG *)args[ARG_PERIOD] : 0;
    msg.duty    = 0;
    msg.flags   = args[ARG_INVERT] ? PWM_INVERT : 0;
    if (args[ARG_PULSE])
        msg.duty = *(LONG *)args[ARG_PULSE];
    else if (args[ARG_DUTY])
        msg.duty = (UQUAD)msg.period * *(LONG *)args[ARG_DUTY] / 100;
    if (args[ARG_OFF])
        msg.period = msg.duty = 0;

    if (!args[ARG_OFF] && !msg.period && !args[ARG_RPM])
    {
        printf("give PERIOD (ns) with DUTY (%%) or PULSE (ns), OFF, or RPM\n");
        goto out;
    }

    if (!(HiddPWMAttrBase = OOP_ObtainAttrBase((STRPTR)IID_Hidd_PWM)))
    {
        printf("no hidd.pwm\n");
        goto out;
    }

    for (i = 0; !pwm && i < sizeof(drivers) / sizeof(drivers[0]); i++)
    {
        struct TagItem tags[] = { { aHidd_PWM_Unit, unit }, { TAG_DONE, 0 } };

        if (!(drv = OpenLibrary(drivers[i].lib, 0)))
            continue;
        if (!(pwm = OOP_NewObject(NULL, (STRPTR)drivers[i].clid, tags)))
        {
            CloseLibrary(drv);
            drv = NULL;
        }
    }
    if (!pwm)
    {
        printf("no PWM controller %u (not in the device tree, or disabled)\n", (unsigned)unit);
        goto out_ab;
    }

    OOP_GetAttr(pwm, aHidd_PWM_Channels, &nch);
    if (msg.channel >= nch)
    {
        printf("pwm%u has %u channel(s)\n", (unsigned)unit, (unsigned)nch);
        goto out_pwm;
    }

    rc = RETURN_OK;
    if (args[ARG_OFF] || msg.period)
    {
        msg.mID = OOP_GetMethodID((STRPTR)IID_Hidd_PWM, moHidd_PWM_Set);
        if (!OOP_DoMethod(pwm, (OOP_Msg)&msg))
        {
            printf("pwm%u: channel %u cannot do that\n", (unsigned)unit, (unsigned)msg.channel);
            rc = RETURN_ERROR;
            goto out_pwm;
        }
        if (msg.period)
            printf("pwm%u channel %u: %u ns of %u ns%s\n", (unsigned)unit, (unsigned)msg.channel,
                   (unsigned)msg.duty, (unsigned)msg.period, msg.flags ? ", inverted" : "");
        else
            printf("pwm%u channel %u: off\n", (unsigned)unit, (unsigned)msg.channel);
    }

    if (args[ARG_RPM])
    {
        for (i = 0; i < 5 && !(SetSignal(0, 0) & SIGBREAKF_CTRL_C); i++)
        {
            if (i)
                Delay(50);
            OOP_GetAttr(pwm, aHidd_PWM_RPM, &rpm);
            printf("%u rpm\n", (unsigned)rpm);
        }
    }

out_pwm:
    OOP_DisposeObject(pwm);
    CloseLibrary(drv);
out_ab:
    OOP_ReleaseAttrBase((STRPTR)IID_Hidd_PWM);
out:
    FreeArgs(rda);
    return rc;
}
