/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    Desc: hidd.pwm on the Raspberry Pi 5: the two PWM controllers in RP1,
          found in the device tree and numbered as their label rp1_pwm<n>.
          Each runs from xosc; its pinctrl-0 pins are muxed at the first Set.
*/

#define DEBUG 0
#include <aros/debug.h>

#include <aros/symbolsets.h>
#include <proto/exec.h>
#include <proto/oop.h>
#include <proto/utility.h>
#include <proto/gpio.h>
#include <proto/openfirmware.h>

#include <hidd/pwm.h>
#include <utility/tagitem.h>

#include <string.h>

#include "rp1.h"
#include "rp1pwm_intern.h"

#include LC_LIBDEFS_FILE

/* RP1 clocks_main, register offsets from its clock driver */
#define CLK_PWM0_CTRL           0x74            /* PWM1 follows at +0x10 */
#define CLK_DIV_INT             0x04
#define CLK_DIV_FRAC            0x08
#define  CLK_CTRL_ENABLE        (1 << 11)
#define  CLK_CTRL_AUXSRC_MASK   (0x1f << 5)
#define  CLK_CTRL_AUX_XOSC      (2 << 5)
#define RP1_CLK_PWM0            17              /* clock specifier of pwm0 */

/* RP1 GPIO banks 1 and 2, for pins off the header */
#define RP1_IO_BASE             0x0d0000
#define RP1_PADS_BASE           0x0f0000
#define  RP1_PAD_OUT_DIS        (1 << 7)
#define  RP1_CTRL_FUNCSEL_MASK  0x1f
#define  RP1_CTRL_OVER_MASK     0x3f000         /* output, enable and input overrides */
#define RP1_BANK0_PINS          28

APTR GPIOBase;

/* The pins a controller can drive and their RP1 function */
static const struct { UBYTE pin, fsel; } pwm_pins[] =
{
    { 12, 0 }, { 13, 0 }, { 14, 0 }, { 15, 0 }, { 18, 3 }, { 19, 3 },  /* pwm0 */
    { 45, 0 },                                                          /* pwm1, the fan */
};

/* A 64-bit value from two cells */
static UQUAD of_u64(APTR OpenFirmwareBase, void *key, char *name)
{
    void *p = OF_FindProperty(key, name);
    ULONG *c;

    if (!p || OF_GetPropLen(p) < 8)
        return 0;
    c = OF_GetPropValue(p);
    return ((UQUAD)AROS_BE2LONG(c[0]) << 32) | AROS_BE2LONG(c[1]);
}

/* "<prefix><n>" -> n, else -1 */
static LONG name_num(CONST_STRPTR s, CONST_STRPTR prefix)
{
    LONG n = 0;

    while (*prefix)
        if (*s++ != *prefix++)
            return -1;
    if (*s < '0' || *s > '9')
        return -1;
    for (; *s; s++)
    {
        if (*s < '0' || *s > '9')
            return -1;
        n = n * 10 + (*s - '0');
    }
    return n;
}

/* A node's offset in BAR1: reg less its parent's ranges */
static IPTR bar1_off(APTR OpenFirmwareBase, void *node)
{
    void *parent = OF_GetParent(node);

    return parent ? (IPTR)(of_u64(OpenFirmwareBase, node, "reg") - of_u64(OpenFirmwareBase, parent, "ranges")) : 0;
}

/* Run the controller's clock from xosc, undivided */
static BOOL rp1pwm_clock(APTR OpenFirmwareBase, IPTR bar1, void *node)
{
    void *p = OF_FindProperty(node, "clocks"), *clk;
    ULONG *c, idx;
    IPTR reg, off;

    if (!p || OF_GetPropLen(p) < 8)
        return FALSE;
    c = OF_GetPropValue(p);
    idx = AROS_BE2LONG(c[1]);
    if (idx != RP1_CLK_PWM0 && idx != RP1_CLK_PWM0 + 1)
        return FALSE;
    if (!(clk = OF_FindNodeByPhandle(AROS_BE2LONG(c[0]))) ||
        !(off = bar1_off(OpenFirmwareBase, clk)) || off >= RP1_BAR1_SIZE)
        return FALSE;

    /* Always, as ns2cnt() assumes RP1PWM_CLOCK whatever was set before */
    reg = bar1 + off + CLK_PWM0_CTRL + (idx - RP1_CLK_PWM0) * 0x10;
    pwm_wr(reg, 0, pwm_rd(reg, 0) & ~CLK_CTRL_ENABLE);
    pwm_wr(reg, CLK_DIV_INT, 1);
    pwm_wr(reg, CLK_DIV_FRAC, 0);
    pwm_wr(reg, 0, (pwm_rd(reg, 0) & ~CLK_CTRL_AUXSRC_MASK) | CLK_CTRL_AUX_XOSC);
    pwm_wr(reg, 0, pwm_rd(reg, 0) | CLK_CTRL_ENABLE);
    return TRUE;
}

static void rp1pwm_mux(IPTR bar1, ULONG pin, ULONG fsel)
{
    ULONG bank = pin < RP1_BANK0_PINS ? 0 : pin < 34 ? 1 : 2;
    ULONG n = pin - (bank == 0 ? 0 : bank == 1 ? RP1_BANK0_PINS : 34);
    IPTR ctrl = bar1 + RP1_IO_BASE + bank * 0x4000 + n * 8 + 4;
    IPTR pad = bar1 + RP1_PADS_BASE + bank * 0x4000 + 4 + n * 4;

    if (bank == 0)
    {
        GPIOSetFunc(pin, 4 + fsel);     /* gpio.resource's ALT0-ALT3 */
        return;
    }
    pwm_wr(pad, 0, pwm_rd(pad, 0) & ~RP1_PAD_OUT_DIS);
    pwm_wr(ctrl, 0, (pwm_rd(ctrl, 0) & ~(RP1_CTRL_FUNCSEL_MASK | RP1_CTRL_OVER_MASK)) | fsel);
}

/* FALSE if the pin cannot be a PWM's */
static BOOL rp1pwm_pin(IPTR bar1, LONG pin, BOOL set)
{
    ULONG k;

    for (k = 0; k < sizeof(pwm_pins) / sizeof(pwm_pins[0]); k++)
        if (pwm_pins[k].pin == pin)
        {
            if (set)
                rp1pwm_mux(bar1, pin, pwm_pins[k].fsel);
            return TRUE;
        }
    return FALSE;
}

/*
 * The pinctrl-0 groups of this controller; FALSE if a pin cannot be its.
 * Overlays give brcm,pins groups, whose BCM2835 function codes mean
 * nothing on RP1: the pin alone says which function.
 */
static BOOL rp1pwm_pins(APTR OpenFirmwareBase, IPTR bar1, void *node, CONST_STRPTR func, BOOL set)
{
    void *p = OF_FindProperty(node, "pinctrl-0");
    ULONG *ph, i, j;

    if (!p)
        return TRUE;
    ph = OF_GetPropValue(p);
    for (i = 0; i < OF_GetPropLen(p) / 4; i++)
    {
        void *grp = OF_FindNodeByPhandle(AROS_BE2LONG(ph[i]));
        void *f = grp ? OF_FindProperty(grp, "function") : NULL;
        void *q = grp ? OF_FindProperty(grp, "pins") : NULL;
        void *b = grp ? OF_FindProperty(grp, "brcm,pins") : NULL;
        CONST_STRPTR s, end;

        if (f && q && !strcmp(OF_GetPropValue(f), func))
        {
            for (s = OF_GetPropValue(q), end = s + OF_GetPropLen(q); s < end; s += strlen(s) + 1)
                if (!rp1pwm_pin(bar1, name_num(s, "gpio"), set))
                    return FALSE;
        }
        else if (b)
        {
            ULONG *pc = OF_GetPropValue(b);

            for (j = 0; j < OF_GetPropLen(b) / 4; j++)
                if (!rp1pwm_pin(bar1, AROS_BE2LONG(pc[j]), set))
                    return FALSE;
        }
    }
    return TRUE;
}

static void rp1pwm_add(struct rp1pwm_staticdata *psd, APTR OpenFirmwareBase, IPTR bar1,
                       ULONG unit, CONST_STRPTR path, void *fan)
{
    void *node = OF_OpenKey((char *)path);
    struct rp1pwm_unit *u;
    IPTR off;

    if (unit >= RP1PWM_UNITS || !node ||
        !OF_IsCompatible(node, "raspberrypi,rp1-pwm") || !OF_IsAvailable(node))
        return;
    off = bar1_off(OpenFirmwareBase, node);
    if (!off || off >= RP1_BAR1_SIZE)
        return;

    u = &psd->unit[unit];
    u->name[0] = 'p'; u->name[1] = 'w'; u->name[2] = 'm';
    u->name[3] = '0' + unit; u->name[4] = 0;

    if (!rp1pwm_pins(OpenFirmwareBase, bar1, node, u->name, FALSE) ||
        !rp1pwm_clock(OpenFirmwareBase, bar1, node))
        return;

    /* The fan's tachometer, if the fan node points at this controller */
    if (fan && OF_GetPropU32(fan, "rpm-regmap", 0) == OF_GetPropU32(node, "phandle", ~0))
        u->rpm = OF_GetPropU32(fan, "rpm-offset", 0);

    InitSemaphore(&u->lock);
    u->node = node;
    u->bar1 = bar1;
    u->base = bar1 + off;

    D(bug("[RP1PWM] %s: %s @ %p, rpm at +0x%x\n", u->name, path, (APTR)u->base, u->rpm));
}

/* Nanoseconds to clock counts */
static ULONG ns2cnt(ULONG ns)
{
    return ((UQUAD)ns * RP1PWM_CLOCK + 500000000) / 1000000000;
}

OOP_Object *RP1PWM__Root__New(OOP_Class *cl, OOP_Object *o, struct pRoot_New *msg)
{
    struct rp1pwm_staticdata *psd = PSD(cl);
    struct pRoot_New superMsg;
    struct TagItem superTags[2];
    struct rp1pwm_unit *u;
    IPTR n;

    n = GetTagData(aHidd_PWM_Unit, 0, msg->attrList);
    if (n >= RP1PWM_UNITS || !psd->unit[n].base)
        return NULL;
    u = &psd->unit[n];

    superTags[0].ti_Tag  = aHidd_PWM_Name;
    superTags[0].ti_Data = (IPTR)u->name;
    superTags[1].ti_Tag  = TAG_MORE;
    superTags[1].ti_Data = (IPTR)msg->attrList;
    superMsg.mID      = msg->mID;
    superMsg.attrList = superTags;

    o = (OOP_Object *)OOP_DoSuperMethod(cl, o, (OOP_Msg)&superMsg);
    if (o)
    {
        struct rp1pwm_data *data = OOP_INST_DATA(cl, o);

        data->unit = u;
    }
    return o;
}

void RP1PWM__Root__Get(OOP_Class *cl, OOP_Object *o, struct pRoot_Get *msg)
{
    struct rp1pwm_data *data = OOP_INST_DATA(cl, o);
    ULONG idx;

    if (IS_PWM_ATTR(msg->attrID, idx))
    {
        switch (idx)
        {
        case aoHidd_PWM_Channels:
            *msg->storage = RP1PWM_CHANNELS;
            return;
        case aoHidd_PWM_RPM:
            *msg->storage = data->unit->rpm ? pwm_rd(data->unit->base, data->unit->rpm) : 0;
            return;
        }
    }
    OOP_DoSuperMethod(cl, o, (OOP_Msg)msg);
}

BOOL RP1PWM__Hidd_PWM__Set(OOP_Class *cl, OOP_Object *o, struct pHidd_PWM_Set *msg)
{
    struct rp1pwm_unit *u = ((struct rp1pwm_data *)OOP_INST_DATA(cl, o))->unit;
    ULONG c = msg->channel, ctrl, range = 0, duty = 0;
    APTR OpenFirmwareBase;

    if (c >= RP1PWM_CHANNELS || msg->duty > msg->period)
        return FALSE;

    ctrl = PWM_CTRL_POPMASK | ((msg->flags & PWM_INVERT) ? PWM_CTRL_INVERT : 0);
    if (msg->period)
    {
        /* The counter runs 0..RANGE and the output is active below DUTY */
        range = ns2cnt(msg->period);
        if (range < 2)
            return FALSE;
        duty = ns2cnt(msg->duty);
        range--;
        ctrl |= PWM_CTRL_TRAILING;
    }

    ObtainSemaphore(&u->lock);
    pwm_wr(u->base, PWM_CHAN_CTRL(c), ctrl);
    pwm_wr(u->base, PWM_CHAN_RANGE(c), range);
    pwm_wr(u->base, PWM_CHAN_DUTY(c), duty);
    /* Left enabled when off, so the pin holds the inactive level */
    pwm_wr(u->base, PWM_GLOBAL_CTRL,
           pwm_rd(u->base, PWM_GLOBAL_CTRL) | (1 << c) | PWM_GLOBAL_UPDATE);

    if (!u->muxed && (OpenFirmwareBase = OpenResource("openfirmware.resource")))
    {
        rp1pwm_pins(OpenFirmwareBase, u->bar1, u->node, u->name, TRUE);
        u->muxed = TRUE;
    }
    ReleaseSemaphore(&u->lock);

    return TRUE;
}

/* The superclass must exist before the class is made */
#undef OOPBase
#undef UtilityBase

ADD2LIBS((STRPTR)"pwm.hidd", 0, static struct Library *, __rp1pwm_pwmbase);

static int RP1PWM_Init(LIBBASETYPEPTR LIBBASE)
{
    struct rp1pwm_staticdata *psd = &LIBBASE->psd;
    struct Library *OOPBase = psd->OOPBase;
    struct RP1Base *rp1 = OpenResource("rp1.resource");
    APTR OpenFirmwareBase = OpenResource("openfirmware.resource");
    void *symbols, *prop = NULL, *fan = NULL, *p;
    ULONG i, n = 0;

    if (!rp1 || !rp1->rp1_Present || !OpenFirmwareBase ||
        !(symbols = OF_OpenKey("/__symbols__")) ||
        !(GPIOBase = OpenResource("gpio.resource")))
        return FALSE;

    psd->utilityBase = TaggedOpenLibrary(TAGGEDOPEN_UTILITY);
    psd->hiddPWMAB = OOP_ObtainAttrBase(IID_Hidd_PWM);
    if (!psd->utilityBase || !psd->hiddPWMAB)
        return FALSE;

    /* No aliases for these: the labels overlays use */
    if ((p = OF_FindProperty(symbols, "fan")))
        fan = OF_OpenKey((char *)OF_GetPropValue(p));

    while ((prop = OF_GetProperty(symbols, prop)))
    {
        LONG num = name_num(OF_GetPropName(prop), "rp1_pwm");

        if (num >= 0)
            rp1pwm_add(psd, OpenFirmwareBase, rp1->rp1_BAR1, num, OF_GetPropValue(prop), fan);
    }

    for (i = 0; i < RP1PWM_UNITS; i++)
        if (psd->unit[i].base)
            n++;
    return n != 0;
}

ADD2INITLIB(RP1PWM_Init, 0)
