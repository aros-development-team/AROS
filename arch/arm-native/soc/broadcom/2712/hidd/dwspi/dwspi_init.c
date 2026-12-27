/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    Desc: dwspi.hidd on the Raspberry Pi 5: the DesignWare SSI controllers
          in RP1, found in the device tree. A bus is numbered as its alias
          spi<n> and exists only with status "okay" (dtparam=spi=on enables
          spi0). Chips are selected by cs-gpios; the pins are muxed at init.
          The class and the transfer code are in rom/hidds/dwspi.
*/

#define DEBUG 0
#include <aros/debug.h>

#include <aros/symbolsets.h>
#include <proto/exec.h>
#include <proto/oop.h>
#include <proto/utility.h>
#include <proto/gpio.h>
#include <proto/openfirmware.h>

#include <hidd/spi.h>

#include <string.h>

#include "rp1.h"

#include LC_LIBDEFS_FILE
#include "dwspi_intern.h"

#undef OOPBase
#undef UtilityBase

#define RP1_SPI_CLOCK       200000000   /* clk_sys */
#define RP1_BANK0_PINS      28
#define GPIO_FSEL_OUT       1
#define GPIO_FSEL_ALT0      4           /* RP1 function 0: spi0 and spi1 on bank 0 */
#define GPIO_PULL_UP        1

APTR GPIOBase;

static void rp1spi_setcs(struct dwspi_ctrl *ctrl, ULONG cs, BOOL active)
{
    GPIOSet(ctrl->cspin[cs], active ? !ctrl->cslow[cs] : ctrl->cslow[cs]);
}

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

/*
 * cs-gpios: <phandle pin flags> per chip. A <0> entry would mean the
 * controller's own line for that chip, which is not handled: -1. Chips
 * are active low unless their child node has spi-cs-high. 0 if absent.
 */
static LONG parse_cs(APTR OpenFirmwareBase, void *node, UBYTE *pin, BOOL *low, ULONG max)
{
    void *p = OF_FindProperty(node, "cs-gpios"), *child = NULL;
    ULONG *c, n, k, i = 0;

    if (!p)
        return 0;
    c = OF_GetPropValue(p);
    n = OF_GetPropLen(p) / 4;
    for (k = 0; k + 3 <= n && i < max; k += 3, i++)
    {
        if (!c[k])
            return -1;
        pin[i] = AROS_BE2LONG(c[k + 1]);
        low[i] = TRUE;
    }
    if (k < n && i < max)
        return -1;
    while ((child = OF_GetChild(node, child)))
    {
        ULONG reg = OF_GetPropU32(child, "reg", ~0);

        if (reg < i && OF_FindProperty(child, "spi-cs-high"))
            low[reg] = FALSE;
    }
    return i;
}

static BOOL is_cs(struct dwspi_ctrl *ctrl, ULONG pin)
{
    ULONG i;

    for (i = 0; ctrl->setcs && i < ctrl->ncs; i++)
        if (ctrl->cspin[i] == pin)
            return TRUE;
    return FALSE;
}

/* The pinctrl-0 groups: chip selects become GPIO outputs, spi0/spi1 pins function 0.
   FALSE if a pin cannot be muxed, so the bus would not work */
static BOOL rp1spi_pins(APTR OpenFirmwareBase, struct dwspi_ctrl *ctrl, void *node)
{
    void *p = OF_FindProperty(node, "pinctrl-0");
    ULONG *ph, i;

    if (!p || !GPIOBase)
        return FALSE;
    ph = OF_GetPropValue(p);
    for (i = 0; i < OF_GetPropLen(p) / 4; i++)
    {
        void *grp = OF_FindNodeByPhandle(AROS_BE2LONG(ph[i]));
        void *f = grp ? OF_FindProperty(grp, "function") : NULL;
        void *q = grp ? OF_FindProperty(grp, "pins") : NULL;
        LONG func;
        BOOL pullup;
        CONST_STRPTR s, end;

        if (!f || !q)
            continue;
        func = name_num(OF_GetPropValue(f), "spi");
        pullup = OF_FindProperty(grp, "bias-pull-up") != NULL;

        for (s = OF_GetPropValue(q), end = s + OF_GetPropLen(q); s < end; s += strlen(s) + 1)
        {
            LONG pin = name_num(s, "gpio");

            if (pin < 0 || pin >= RP1_BANK0_PINS)
                return FALSE;
            if (pullup)
                GPIOSetPull(pin, GPIO_PULL_UP);
            if (is_cs(ctrl, pin))
                continue;
            if (func != 0 && func != 1)
            {
                D(bug("[RP1SPI] %s: gpio%ld, function spi%ld not handled\n", ctrl->name, (long)pin, (long)func));
                return FALSE;
            }
            GPIOSetFunc(pin, GPIO_FSEL_ALT0);
        }
    }
    return TRUE;
}

static void rp1spi_add(struct dwspi_staticdata *psd, APTR OpenFirmwareBase,
                       IPTR bar1, ULONG unit, CONST_STRPTR path)
{
    void *node = OF_OpenKey((char *)path), *parent;
    struct dwspi_ctrl *ctrl;
    UQUAD off;
    ULONG i;
    LONG ncs;

    if (unit >= DWSPI_MAX_CTRL || !node ||
        !OF_IsCompatible(node, "snps,dw-apb-ssi") || !OF_IsAvailable(node) ||
        !(parent = OF_GetParent(node)))
        return;

    /* reg is an RP1 address; the parent's ranges says where BAR1 starts */
    off = of_u64(OpenFirmwareBase, node, "reg") - of_u64(OpenFirmwareBase, parent, "ranges");
    if (off >= RP1_BAR1_SIZE)
        return;

    ctrl = &psd->ctrl[unit];
    InitSemaphore(&ctrl->lock);
    ctrl->base       = bar1 + (IPTR)off;
    ctrl->inputClock = RP1_SPI_CLOCK;
    ctrl->name[0] = 's'; ctrl->name[1] = 'p'; ctrl->name[2] = 'i';
    i = 3;
    if (unit >= 10)
        ctrl->name[i++] = '0' + unit / 10;
    ctrl->name[i++] = '0' + unit % 10;
    ctrl->name[i] = 0;

    if (!GPIOBase || (ncs = parse_cs(OpenFirmwareBase, node, ctrl->cspin, ctrl->cslow, DWSPI_MAX_CS)) < 0)
    {
        ctrl->base = 0;
        return;
    }
    if (ncs > 0)
    {
        for (i = 0; i < (ULONG)ncs; i++)
        {
            GPIOSet(ctrl->cspin[i], ctrl->cslow[i]);
            GPIOSetFunc(ctrl->cspin[i], GPIO_FSEL_OUT);
        }
        ctrl->setcs = rp1spi_setcs;
    }
    else
    {
        ncs = OF_GetPropU32(node, "num-cs", 1);
        if (ncs > DWSPI_MAX_CS)
            ncs = DWSPI_MAX_CS;
        ctrl->setcs = NULL;
    }
    ctrl->ncs = ncs;

    if (!rp1spi_pins(OpenFirmwareBase, ctrl, node))
    {
        ctrl->base = 0;
        return;
    }
    DWSPI_HWInit(ctrl);
    if (psd->ctrlCount <= unit)
        psd->ctrlCount = unit + 1;

    D(bug("[RP1SPI] %s: %s @ %p, %u chip select(s), FIFO %u\n", ctrl->name, path,
          (APTR)ctrl->base, ctrl->ncs, ctrl->fifo));
}

/* The superclass must exist before the class is made */
ADD2LIBS((STRPTR)"spi.hidd", 0, static struct Library *, __dwspi_spibase);

static int RP1SPI_Init(LIBBASETYPEPTR LIBBASE)
{
    struct dwspi_staticdata *psd = &LIBBASE->psd;
    struct Library *OOPBase = psd->OOPBase;
    struct RP1Base *rp1 = OpenResource("rp1.resource");
    APTR OpenFirmwareBase = OpenResource("openfirmware.resource");
    void *aliases, *prop = NULL;

    if (!rp1 || !rp1->rp1_Present || !OpenFirmwareBase ||
        !(aliases = OF_OpenKey("/aliases")))
        return FALSE;

    GPIOBase = OpenResource("gpio.resource");
    psd->utilityBase = TaggedOpenLibrary(TAGGEDOPEN_UTILITY);
    psd->hiddSPIAB = OOP_ObtainAttrBase(IID_Hidd_SPI);
    if (!psd->utilityBase || !psd->hiddSPIAB)
        return FALSE;

    while ((prop = OF_GetProperty(aliases, prop)))
    {
        LONG num = name_num(OF_GetPropName(prop), "spi");

        if (num >= 0)
            rp1spi_add(psd, OpenFirmwareBase, rp1->rp1_BAR1, num, OF_GetPropValue(prop));
    }

    return psd->ctrlCount != 0;
}

ADD2INITLIB(RP1SPI_Init, 0)
