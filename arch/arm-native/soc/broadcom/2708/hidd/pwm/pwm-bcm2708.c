/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    Desc: hidd.pwm on the Raspberry Pi 2, 3 and 4: the PWM block of the
          device tree label "pwm", with status "okay" and its pins from
          pinctrl-0 (dtoverlay=pwm or pwm-2chan). Its clock runs from the
          oscillator while a channel is on, and is shared with PWM audio.
*/

#define DEBUG 0
#include <aros/debug.h>

#include <aros/symbolsets.h>
#include <proto/exec.h>
#include <proto/kernel.h>
#include <proto/oop.h>
#include <proto/utility.h>
#include <proto/gpio.h>
#include <proto/openfirmware.h>

#include <hidd/pwm.h>
#include <utility/tagitem.h>

#include "pwm-bcm2708.h"

#include LC_LIBDEFS_FILE

#define GPIO_FSEL_IN            0
#define CM_SPIN_LIMIT           100000

APTR KernelBase __attribute__((used)) = NULL;
APTR GPIOBase;

/* The channel a pin carries, -1 if none */
static LONG pin_chan(ULONG pin)
{
    switch (pin)
    {
    case 12: case 18: case 40: case 52:
        return 0;
    case 13: case 19: case 41: case 45: case 53:
        return 1;
    }
    return -1;
}

/* Give channel c's pins to the block, or back as inputs */
static void pins_mux(struct pwmbcm2708_staticdata *psd, ULONG c, BOOL on)
{
    ULONG i;

    for (i = 0; i < psd->npins; i++)
        if (psd->pins[i].chan == c)
            GPIOSetFunc(psd->pins[i].pin, on ? psd->pins[i].fsel : GPIO_FSEL_IN);
}

static void cm_wait(IPTR peri, ULONG busy)
{
    ULONG n;

    for (n = 0; n < CM_SPIN_LIMIT && (pwm_rd(peri, CM_PWMCTL) & CM_BUSY) != busy; n++)
        ;
}

static void clock_stop(IPTR peri)
{
    pwm_wr(peri, CM_PWMCTL, CM_PASSWORD | (pwm_rd(peri, CM_PWMCTL) & ~CM_ENAB));
    cm_wait(peri, 0);
}

/* The oscillator, divided by CM_PWM_DIV */
static void clock_start(IPTR peri)
{
    clock_stop(peri);
    pwm_wr(peri, CM_PWMCTL, CM_PASSWORD | CM_SRC_OSC);
    pwm_wr(peri, CM_PWMDIV, CM_PASSWORD | (CM_PWM_DIV << 12));
    pwm_wr(peri, CM_PWMCTL, CM_PASSWORD | CM_SRC_OSC | CM_ENAB);
    cm_wait(peri, CM_BUSY);
}

static void udelay(struct pwmbcm2708_staticdata *psd, ULONG us)
{
    ULONG t = pwm_rd(psd->periiobase, ST_CLO);

    while (pwm_rd(psd->periiobase, ST_CLO) - t < us)
        ;
}

/* The block syncs a write into its own clock domain; one too soon is lost */
static void pwm_wrs(struct pwmbcm2708_staticdata *psd, ULONG off, ULONG val)
{
    pwm_wr(psd->base, off, val);
    udelay(psd, 10);
}

/* The shared clock: TRUE if it is now ours */
static BOOL clock_claim(struct BCM2708PWMClock *c, BOOL claim)
{
    BOOL ok;

    ObtainSemaphore(&c->sem);
    ok = !c->owner || c->owner == BCM2708_PWMCLOCK_HIDD;
    if (ok)
        c->owner = claim ? BCM2708_PWMCLOCK_HIDD : 0;
    ReleaseSemaphore(&c->sem);
    return ok;
}

/* Nanoseconds to clock counts */
static ULONG ns2cnt(struct pwmbcm2708_staticdata *psd, ULONG ns)
{
    return ((UQUAD)ns * psd->rate + 500000000) / 1000000000;
}

OOP_Object *PWMBCM2708__Root__New(OOP_Class *cl, OOP_Object *o, struct pRoot_New *msg)
{
    struct pRoot_New superMsg;
    struct TagItem superTags[2];

    if (GetTagData(aHidd_PWM_Unit, 0, msg->attrList) != 0)
        return NULL;

    superTags[0].ti_Tag  = aHidd_PWM_Name;
    superTags[0].ti_Data = (IPTR)"pwm0";
    superTags[1].ti_Tag  = TAG_MORE;
    superTags[1].ti_Data = (IPTR)msg->attrList;
    superMsg.mID      = msg->mID;
    superMsg.attrList = superTags;

    return (OOP_Object *)OOP_DoSuperMethod(cl, o, (OOP_Msg)&superMsg);
}

void PWMBCM2708__Root__Get(OOP_Class *cl, OOP_Object *o, struct pRoot_Get *msg)
{
    ULONG idx;

    if (IS_PWM_ATTR(msg->attrID, idx) && idx == aoHidd_PWM_Channels)
    {
        *msg->storage = PWMBCM2708_CHANNELS;
        return;
    }
    OOP_DoSuperMethod(cl, o, (OOP_Msg)msg);
}

BOOL PWMBCM2708__Hidd_PWM__Set(OOP_Class *cl, OOP_Object *o, struct pHidd_PWM_Set *msg)
{
    struct pwmbcm2708_staticdata *psd = PSD(cl);
    ULONG c = msg->channel, ctl, rng = 2, dat = 0, i;
    BOOL ok = TRUE;

    if (c >= PWMBCM2708_CHANNELS || msg->duty > msg->period)
        return FALSE;
    if (msg->period)
    {
        /* Mark-space: active for DAT of RNG counts */
        rng = ns2cnt(psd, msg->period);
        dat = ns2cnt(psd, msg->duty);
        if (rng < 2)
            return FALSE;
    }

    ObtainSemaphore(&psd->lock);
    ctl = psd->running ? pwm_rd(psd->base, PWM_CTL) & ~PWM_CTL_CHAN(c) : 0;
    /* Off and inverted stays enabled at 0 duty, so the pin holds high */
    if (msg->period || (msg->flags & PWM_INVERT))
        ctl |= PWM_CTL_PWEN(c) | PWM_CTL_MSEN(c) |
               ((msg->flags & PWM_INVERT) ? PWM_CTL_POLA(c) : 0);

    if (ctl)
    {
        if (!psd->running)
        {
            if (!(ok = clock_claim(&psd->clock, TRUE)))
                goto out;
            clock_start(psd->periiobase);
            /* Writes are lost until the new clock has settled */
            udelay(psd, 1000);
            pwm_wrs(psd, PWM_DMAC, 0);
            pwm_wrs(psd, PWM_CTL, 0);
            /* The 3.5mm jack would play the channels too; audio muxes them back */
            for (i = 0; i < psd->naudio; i++)
                GPIOSetFunc(psd->audio[i], GPIO_FSEL_IN);
            psd->running = TRUE;
            psd->muxed = 0;
        }
        pwm_wrs(psd, PWM_RNG(c), rng);
        pwm_wrs(psd, PWM_DAT(c), dat);
        pwm_wrs(psd, PWM_CTL, ctl);
        pwm_wrs(psd, PWM_STA, PWM_STA_BERR);
        if (!(psd->muxed & (1 << c)))
        {
            pins_mux(psd, c, TRUE);
            psd->muxed |= 1 << c;
        }
    }
    else if (psd->running)
    {
        /* The last channel off: the clock is free for audio */
        pwm_wrs(psd, PWM_CTL, 0);
        /* Audio shares the block, so the header pins would play it */
        for (i = 0; i < PWMBCM2708_CHANNELS; i++)
            if (psd->muxed & (1 << i))
                pins_mux(psd, i, FALSE);
        clock_stop(psd->periiobase);
        clock_claim(&psd->clock, FALSE);
        psd->running = FALSE;
    }
out:
    ReleaseSemaphore(&psd->lock);

    D(bug("[PWM-BCM2708] ch %u: rng %u dat %u ctl %08x ok %d\n", c, rng, dat, ctl, ok));
    return ok;
}

/* The PWM pins of the node's pinctrl-0 groups */
static void pins_find(struct pwmbcm2708_staticdata *psd, APTR OpenFirmwareBase, void *node)
{
    void *p = OF_FindProperty(node, "pinctrl-0");
    ULONG *ph, i, j;

    if (!p)
        return;
    ph = OF_GetPropValue(p);
    for (i = 0; i < OF_GetPropLen(p) / 4; i++)
    {
        void *grp = OF_FindNodeByPhandle(AROS_BE2LONG(ph[i]));
        void *pins = grp ? OF_FindProperty(grp, "brcm,pins") : NULL;
        void *func = grp ? OF_FindProperty(grp, "brcm,function") : NULL;
        ULONG *pc, *fc, nf;

        if (!pins || !func || !(nf = OF_GetPropLen(func) / 4))
            continue;
        pc = OF_GetPropValue(pins);
        fc = OF_GetPropValue(func);
        for (j = 0; j < OF_GetPropLen(pins) / 4 && psd->npins < 4; j++)
        {
            ULONG pin = AROS_BE2LONG(pc[j]);
            LONG chan = pin_chan(pin);

            if (chan < 0)
                continue;
            psd->pins[psd->npins].pin  = pin;
            psd->pins[psd->npins].fsel = AROS_BE2LONG(fc[j < nf ? j : 0]);
            psd->pins[psd->npins].chan = chan;
            psd->npins++;
        }
    }
}

/* Init runs without a class pointer; use the bases directly */
#undef OOPBase
#undef UtilityBase

/* The superclass must exist before the class is made */
ADD2LIBS((STRPTR)"pwm.hidd", 0, static struct Library *, PWMBase);

static int PWMBCM2708_Init(LIBBASETYPEPTR LIBBASE)
{
    struct pwmbcm2708_staticdata *psd = &LIBBASE->psd;
    struct Library *OOPBase = psd->OOPBase;
    APTR OpenFirmwareBase = OpenResource("openfirmware.resource");
    void *symbols, *p, *node = NULL, *osc = NULL, *audio;

    KernelBase = OpenResource("kernel.resource");
    GPIOBase = OpenResource("gpio.resource");
    if (!KernelBase || !GPIOBase || !OpenFirmwareBase ||
        !(symbols = OF_OpenKey("/__symbols__")))
        return FALSE;

    /* No alias: the block is the label "pwm" */
    if ((p = OF_FindProperty(symbols, "pwm")))
        node = OF_OpenKey((char *)OF_GetPropValue(p));
    if (!node || !OF_IsCompatible(node, "brcm,bcm2835-pwm") || !OF_IsAvailable(node))
        return FALSE;
    pins_find(psd, OpenFirmwareBase, node);
    if ((p = OF_FindProperty(symbols, "audio_pins")) &&
        (audio = OF_OpenKey((char *)OF_GetPropValue(p))) &&
        (p = OF_FindProperty(audio, "brcm,pins")))
    {
        ULONG *pins = OF_GetPropValue(p);

        while (psd->naudio < 4 && psd->naudio < OF_GetPropLen(p) / 4)
        {
            psd->audio[psd->naudio] = AROS_BE2LONG(pins[psd->naudio]);
            psd->naudio++;
        }
    }
    if ((p = OF_FindProperty(symbols, "clk_osc")))
        osc = OF_OpenKey((char *)OF_GetPropValue(p));
    if (!osc || !psd->npins)
        return FALSE;

    psd->periiobase = (IPTR)KrnGetSystemAttr(KATTR_PeripheralBase);
    psd->rate = OF_GetPropU32(osc, "clock-frequency", 0) / CM_PWM_DIV;
    if (!psd->periiobase || psd->periiobase == (IPTR)-1 || !psd->rate)
        return FALSE;
    /* reg is a bus address, 0x7exxxxxx */
    psd->base = psd->periiobase + (OF_GetPropU32(node, "reg", 0) & 0x00ffffff);

    psd->utilityBase = TaggedOpenLibrary(TAGGEDOPEN_UTILITY);
    psd->hiddPWMAB = OOP_ObtainAttrBase(IID_Hidd_PWM);
    if (!psd->utilityBase || !psd->hiddPWMAB)
        return FALSE;

    InitSemaphore(&psd->lock);
    psd->clock.sem.ss_Link.ln_Name = (char *)BCM2708_PWMCLOCK_NAME;
    AddSemaphore(&psd->clock.sem);

    D(bug("[PWM-BCM2708] @ %p, clock %u Hz\n", (APTR)psd->base, psd->rate));
    return TRUE;
}

ADD2INITLIB(PWMBCM2708_Init, 0)
