/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    Desc: dwi2c.hidd on the Raspberry Pi 5: the DesignWare i2c controllers
          in RP1, found in the device tree. The class and the transfer code
          are in rom/hidds/dwi2c. A bus is numbered as its alias i2c<n> and
          exists only with status "okay" (dtparam=i2c_arm=on enables i2c1,
          the header bus); its pins are muxed to it at init.
*/

#define DEBUG 0
#include <aros/debug.h>

#include <aros/symbolsets.h>
#include <proto/exec.h>
#include <proto/oop.h>
#include <proto/utility.h>
#include <proto/gpio.h>
#include <proto/openfirmware.h>

#include <hidd/hidd.h>
#include <hidd/i2c.h>

#include "rp1.h"

#include LC_LIBDEFS_FILE
#include "dwi2c_intern.h"

#undef OOPBase
#undef UtilityBase

#define RP1_I2C_CLOCK       200000000   /* clk_sys */
#define RP1_BANK0_PINS      28
#define GPIO_FSEL_ALT3      7           /* RP1 function 3: i2c on bank 0 */
#define GPIO_PULL_UP        1

/* The pins of each bus */
static struct
{
    UBYTE pin[2];
    BOOL  pullup;
} rp1i2c_pins[DWI2C_MAX_CTRL];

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

/* "i2c<n>" -> n, else -1 */
static LONG alias_num(CONST_STRPTR s)
{
    LONG n = 0;

    if (s[0] != 'i' || s[1] != '2' || s[2] != 'c' || !s[3])
        return -1;
    for (s += 3; *s; s++)
    {
        if (*s < '0' || *s > '9')
            return -1;
        n = n * 10 + (*s - '0');
    }
    return n;
}

/* The two pins of an "i2c<n>" pin group, "gpio2", "gpio3" */
static void rp1i2c_getpins(APTR OpenFirmwareBase, void *grp, ULONG unit)
{
    void *p = OF_FindProperty(grp, "function"), *q = OF_FindProperty(grp, "pins");
    CONST_STRPTR s, end;
    int n = 0;

    rp1i2c_pins[unit].pin[0] = rp1i2c_pins[unit].pin[1] = 0xff;
    if (!p || !q || alias_num(OF_GetPropValue(p)) < 0)
        return;

    for (s = OF_GetPropValue(q), end = s + OF_GetPropLen(q); s < end && n < 2; n++)
    {
        ULONG pin = 0;

        if (s + 4 >= end || s[0] != 'g' || s[1] != 'p' || s[2] != 'i' || s[3] != 'o' ||
            s[4] < '0' || s[4] > '9')
            return;
        for (s += 4; s < end && *s >= '0' && *s <= '9'; s++)
            pin = pin * 10 + (*s - '0');
        rp1i2c_pins[unit].pin[n] = pin;
        while (s < end && *s++)
            ;
    }
    rp1i2c_pins[unit].pullup = OF_FindProperty(grp, "bias-pull-up") != NULL;
}

static void rp1i2c_add(struct dwi2c_staticdata *psd, APTR OpenFirmwareBase,
                       IPTR bar1, ULONG unit, CONST_STRPTR path)
{
    void *node = OF_OpenKey((char *)path), *parent, *grp;
    struct dwi2c_ctrl *ctrl;
    UQUAD off;
    ULONG i;

    if (unit >= DWI2C_MAX_CTRL || !node ||
        !OF_IsCompatible(node, "snps,designware-i2c") || !OF_IsAvailable(node) ||
        !(parent = OF_GetParent(node)))
        return;

    /* reg is an RP1 address; the parent's ranges says where BAR1 starts */
    off = of_u64(OpenFirmwareBase, node, "reg") - of_u64(OpenFirmwareBase, parent, "ranges");
    if (off >= RP1_BAR1_SIZE)
        return;

    ctrl = &psd->ctrl[unit];
    InitSemaphore(&ctrl->lock);
    ctrl->base       = bar1 + (IPTR)off;
    ctrl->size       = 0x1000;
    ctrl->busSpeed   = OF_GetPropU32(node, "clock-frequency", 100000);
    ctrl->inputClock = RP1_I2C_CLOCK;
    ctrl->name[0] = 'i'; ctrl->name[1] = '2'; ctrl->name[2] = 'c';
    i = 3;
    if (unit >= 10)
        ctrl->name[i++] = '0' + unit / 10;
    ctrl->name[i++] = '0' + unit % 10;
    ctrl->name[i] = 0;

    rp1i2c_pins[unit].pin[0] = rp1i2c_pins[unit].pin[1] = 0xff;
    if ((grp = OF_FindNodeByPhandle(OF_GetPropU32(node, "pinctrl-0", 0))))
        rp1i2c_getpins(OpenFirmwareBase, grp, unit);

    DWI2C_HWProbeFIFO(ctrl);
    DWI2C_HWCalcTiming(ctrl);
    if (psd->ctrlCount <= unit)
        psd->ctrlCount = unit + 1;

    D(bug("[RP1I2C] %s: %s @ %p, %u Hz, pins %u/%u, FIFO %u/%u\n", ctrl->name, path,
          (APTR)ctrl->base, ctrl->busSpeed, rp1i2c_pins[unit].pin[0], rp1i2c_pins[unit].pin[1],
          ctrl->txDepth, ctrl->rxDepth));
}

/* An enabled bus owns its pins */
static void rp1i2c_mux(struct dwi2c_staticdata *psd)
{
    APTR GPIOBase = OpenResource("gpio.resource");
    ULONG u, n;

    if (!GPIOBase)
        return;

    for (u = 0; u < psd->ctrlCount; u++)
        for (n = 0; n < 2; n++)
        {
            UBYTE pin = rp1i2c_pins[u].pin[n];

            if (!psd->ctrl[u].base || pin >= RP1_BANK0_PINS)
                continue;
            GPIOSetFunc(pin, GPIO_FSEL_ALT3);
            if (rp1i2c_pins[u].pullup)
                GPIOSetPull(pin, GPIO_PULL_UP);
        }
}

ADD2LIBS((STRPTR)"i2c.hidd", 0, static struct Library *, __dwi2c_i2cbase);

static int RP1I2C_Init(LIBBASETYPEPTR LIBBASE)
{
    struct dwi2c_staticdata *psd = &LIBBASE->psd;
    struct Library *OOPBase = psd->OOPBase;
    struct RP1Base *rp1 = OpenResource("rp1.resource");
    APTR OpenFirmwareBase = OpenResource("openfirmware.resource");
    void *aliases, *prop = NULL;

    if (!rp1 || !rp1->rp1_Present || !OpenFirmwareBase ||
        !(aliases = OF_OpenKey("/aliases")))
        return FALSE;

    psd->i2cBase = __dwi2c_i2cbase;
    psd->utilityBase = TaggedOpenLibrary(TAGGEDOPEN_UTILITY);
    if (!psd->utilityBase)
        return FALSE;

    psd->hiddAB          = OOP_ObtainAttrBase(IID_Hidd);
    psd->hiddI2CAB       = OOP_ObtainAttrBase(IID_Hidd_I2C);
    psd->hiddI2CDeviceAB = OOP_ObtainAttrBase(IID_Hidd_I2CDevice);
    psd->hiddI2CDWAB     = OOP_ObtainAttrBase(IID_Hidd_I2C_DW);
    if (!psd->hiddAB || !psd->hiddI2CAB || !psd->hiddI2CDeviceAB || !psd->hiddI2CDWAB)
        return FALSE;

    while ((prop = OF_GetProperty(aliases, prop)))
    {
        LONG num = alias_num(OF_GetPropName(prop));

        if (num >= 0)
            rp1i2c_add(psd, OpenFirmwareBase, rp1->rp1_BAR1, num, OF_GetPropValue(prop));
    }

    if (!psd->ctrlCount)
        return FALSE;
    rp1i2c_mux(psd);
    return TRUE;
}

ADD2INITLIB(RP1I2C_Init, 0)
