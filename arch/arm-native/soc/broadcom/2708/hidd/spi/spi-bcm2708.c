/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    Desc: hidd.spi driven by the BCM283x/BCM2711 SPI0-style controllers.
          The buses, their pins and chip selects come from the device
          tree; a bus is numbered as its alias spi<n>. Transfers are polled.
*/

#define DEBUG 0
#include <aros/debug.h>

#include <aros/symbolsets.h>
#include <proto/exec.h>
#include <proto/kernel.h>
#include <proto/oop.h>
#include <proto/utility.h>
#include <proto/gpio.h>
#include <proto/mbox.h>
#include <proto/openfirmware.h>

#include <hidd/spi.h>
#include <utility/tagitem.h>

#include <hardware/bcm2708.h>
#include <hardware/videocore.h>

#include "spi-bcm2708.h"

#include LC_LIBDEFS_FILE

#define GPIO_FSEL_OUT           1

/* If the firmware will not say, assume the fastest core: the bus then runs slower, not faster */
#define CORE_CLOCK_FALLBACK     500000000

APTR KernelBase __attribute__((used)) = NULL;

/* Core (VPU) clock feeds the SPI divider. The maximum, as the firmware may raise it
   under load, so the bus never runs faster than asked; 0 if the firmware won't say */
static ULONG bspi_core_clock(IPTR peri)
{
    APTR MBoxBase = OpenResource("mbox.resource");
    ULONG *raw, *msg, rate = 0;

    if (!MBoxBase)
        return 0;

    raw = AllocMem(MBOX_MSG_ALIGN + (MBOX_MSG_ALIGN - 1), MEMF_PUBLIC | MEMF_CLEAR);
    if (!raw)
        return 0;
    msg = (ULONG *)(((IPTR)raw + (MBOX_MSG_ALIGN - 1)) & ~(IPTR)(MBOX_MSG_ALIGN - 1));

    msg[0] = AROS_LONG2LE(8 * sizeof(ULONG));
    msg[1] = AROS_LONG2LE(VCTAG_REQ);
    msg[2] = AROS_LONG2LE(VCTAG_GETMAXCLKRATE);
    msg[3] = AROS_LONG2LE(2 * sizeof(ULONG));
    msg[4] = 0;
    msg[5] = AROS_LONG2LE(VCCLOCK_CORE);
    msg[6] = 0;
    msg[7] = 0;

    if (MBoxCall((void *)(peri + VCMB_OFFSET), VCMB_PROPCHAN, msg) == (volatile unsigned int *)msg &&
        (AROS_LE2LONG(msg[4]) & VCTAG_RESP))
        rate = AROS_LE2LONG(msg[6]);

    FreeMem(raw, MBOX_MSG_ALIGN + (MBOX_MSG_ALIGN - 1));
    return rate;
}

/* Chip selects to output at their inactive level, then the pinctrl-0 groups */
static void bspi_setup(struct bspi_unit *u)
{
    APTR GPIOBase = OpenResource("gpio.resource");
    APTR OpenFirmwareBase = OpenResource("openfirmware.resource");
    void *p;
    ULONG i, j;

    if (u->ready || !GPIOBase || !OpenFirmwareBase)
        return;

    for (i = 0; u->gpiocs && i < u->ncs; i++)
    {
        GPIOSet(u->cspin[i], u->cslow[i]);
        GPIOSetFunc(u->cspin[i], GPIO_FSEL_OUT);
    }

    if ((p = OF_FindProperty(u->node, "pinctrl-0")))
    {
        ULONG *ph = OF_GetPropValue(p);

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
            /* One function for the group, or one per pin */
            for (j = 0; j < OF_GetPropLen(pins) / 4; j++)
                GPIOSetFunc(AROS_BE2LONG(pc[j]), AROS_BE2LONG(fc[j < nf ? j : 0]));
        }
    }

    u->ready = TRUE;
}

/* "spi<n>" -> n, else -1 */
static LONG alias_num(CONST_STRPTR s)
{
    LONG n = 0;

    if (s[0] != 's' || s[1] != 'p' || s[2] != 'i' || !s[3])
        return -1;
    for (s += 3; *s; s++)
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

static void bspi_add(struct bspi_staticdata *psd, APTR OpenFirmwareBase, ULONG num, CONST_STRPTR path)
{
    void *node = OF_OpenKey((char *)path);
    struct bspi_unit *u;
    ULONG i;
    LONG ncs;

    if (!node || num > 99 || psd->units >= BSPI_UNITS ||
        !OF_IsCompatible(node, "brcm,bcm2835-spi") || !OF_IsAvailable(node))
        return;

    u = &psd->unit[psd->units];
    if ((ncs = parse_cs(OpenFirmwareBase, node, u->cspin, u->cslow, BSPI_MAX_CS)) < 0)
        return;
    psd->units++;

    InitSemaphore(&u->lock);
    /* reg is a bus address, 0x7exxxxxx */
    u->base  = psd->periiobase + (OF_GetPropU32(node, "reg", 0) & 0x00ffffff);
    u->node  = node;
    u->num   = num;
    u->ready = FALSE;
    u->gpiocs = ncs > 0;
    if (!u->gpiocs)
    {
        /* The controller's own CE lines */
        ncs = OF_GetPropU32(node, "num-cs", 2);
        if (ncs > 3)
            ncs = 3;
    }
    u->ncs = ncs;

    u->name[0] = 's'; u->name[1] = 'p'; u->name[2] = 'i';
    i = 3;
    if (num >= 10)
        u->name[i++] = '0' + num / 10;
    u->name[i++] = '0' + num % 10;
    u->name[i] = 0;

    D(bug("[SPI-BCM2708] %s: %s @ 0x%p, %u chip select(s)%s\n", u->name, path,
          (APTR)u->base, u->ncs, u->gpiocs ? " by GPIO" : ""));
}

static void bspi_discover(struct bspi_staticdata *psd)
{
    APTR OpenFirmwareBase = OpenResource("openfirmware.resource");
    void *aliases, *prop = NULL;

    if (!OpenFirmwareBase || !(aliases = OF_OpenKey("/aliases")))
        return;
    while ((prop = OF_GetProperty(aliases, prop)))
    {
        LONG num = alias_num(OF_GetPropName(prop));

        if (num >= 0)
            bspi_add(psd, OpenFirmwareBase, num, OF_GetPropValue(prop));
    }
}

OOP_Object *SPIBCM2708__Root__New(OOP_Class *cl, OOP_Object *o, struct pRoot_New *msg)
{
    struct bspi_staticdata *psd = PSD(cl);
    struct bspi_unit *u = NULL;
    struct pRoot_New superMsg;
    struct TagItem superTags[2];
    IPTR n;
    ULONG i;

    n = GetTagData(aHidd_SPI_Unit, 0, msg->attrList);
    for (i = 0; i < psd->units; i++)
        if (psd->unit[i].num == n)
            u = &psd->unit[i];
    if (!u)
        return NULL;

    superTags[0].ti_Tag  = aHidd_SPI_Name;
    superTags[0].ti_Data = (IPTR)u->name;
    superTags[1].ti_Tag  = TAG_MORE;
    superTags[1].ti_Data = (IPTR)msg->attrList;
    superMsg.mID      = msg->mID;
    superMsg.attrList = superTags;

    o = (OOP_Object *)OOP_DoSuperMethod(cl, o, (OOP_Msg)&superMsg);
    if (o)
    {
        struct bspi_busdata *data = OOP_INST_DATA(cl, o);

        data->unit = u;
        ObtainSemaphore(&u->lock);
        if (!psd->coreclock && !(psd->coreclock = bspi_core_clock(psd->periiobase)))
            psd->coreclock = CORE_CLOCK_FALLBACK;
        bspi_setup(u);
        ReleaseSemaphore(&u->lock);
    }
    return o;
}

void SPIBCM2708__Root__Get(OOP_Class *cl, OOP_Object *o, struct pRoot_Get *msg)
{
    struct bspi_busdata *data = OOP_INST_DATA(cl, o);
    ULONG idx;

    if (IS_SPI_ATTR(msg->attrID, idx) && idx == aoHidd_SPI_ChipSelects)
    {
        *msg->storage = data->unit->ncs;
        return;
    }
    OOP_DoSuperMethod(cl, o, (OOP_Msg)msg);
}

BOOL SPIBCM2708__Hidd_SPI__Transfer(OOP_Class *cl, OOP_Object *o, struct pHidd_SPI_Transfer *msg)
{
    struct bspi_busdata *data = OOP_INST_DATA(cl, o);
    struct bspi_unit *u = data->unit;
    APTR GPIOBase = OpenResource("gpio.resource");
    IPTR b = u->base;
    ULONG speed, cdiv, cs, tx = 0, rx = 0, spins = 0;
    BOOL ok = TRUE;

    if (!msg->length)
        return TRUE;
    /* Not set up: the pins were never muxed */
    if (msg->chipSelect >= u->ncs || !u->ready)
        return FALSE;

    /* SCLK = core / CDIV, CDIV even; rounding up never runs faster than asked */
    speed = msg->speed ? msg->speed : SPI_DEFAULT_HZ;
    cdiv = (PSD(cl)->coreclock + speed - 1) / speed;
    cdiv = (cdiv + 1) & ~1;
    if (cdiv < 2)
        cdiv = 2;
    if (cdiv > 65534)
        cdiv = 65534;

    cs = ((msg->mode & SPI_MODE_CPHA) ? SPI_CS_CPHA : 0) |
         ((msg->mode & SPI_MODE_CPOL) ? SPI_CS_CPOL : 0) |
         (u->gpiocs ? 0 : msg->chipSelect);

    ObtainSemaphore(&u->lock);

    /* The clock settles at its idle level before the chip is selected */
    bspi_wr(b, SPI_CLK, cdiv);
    bspi_wr(b, SPI_CS, cs | SPI_CS_CLEAR_TX | SPI_CS_CLEAR_RX);
    if (u->gpiocs)
        GPIOSet(u->cspin[msg->chipSelect], !u->cslow[msg->chipSelect]);
    bspi_wr(b, SPI_CS, cs | SPI_CS_TA);

    /* Keep at most a FIFO's worth in flight, so the receive FIFO cannot overflow */
    while (ok && rx < msg->length)
    {
        BOOL progress = FALSE;

        while (tx < msg->length && tx - rx < SPI_FIFO_SIZE && (bspi_rd(b, SPI_CS) & SPI_CS_TXD))
        {
            bspi_wr(b, SPI_FIFO, msg->txBuffer ? msg->txBuffer[tx] : 0);
            tx++;
            progress = TRUE;
        }
        while (rx < tx && (bspi_rd(b, SPI_CS) & SPI_CS_RXD))
        {
            UBYTE v = bspi_rd(b, SPI_FIFO);

            if (msg->rxBuffer)
                msg->rxBuffer[rx] = v;
            rx++;
            progress = TRUE;
        }
        if (progress)
            spins = 0;
        else if (++spins >= SPI_SPIN_LIMIT)
            ok = FALSE;
    }
    for (spins = 0; ok && !(bspi_rd(b, SPI_CS) & SPI_CS_DONE); )
        if (++spins >= SPI_SPIN_LIMIT)
            ok = FALSE;

    bspi_wr(b, SPI_CS, cs);
    if (u->gpiocs)
        GPIOSet(u->cspin[msg->chipSelect], u->cslow[msg->chipSelect]);

    ReleaseSemaphore(&u->lock);

    D(if (!ok) bug("[SPI-BCM2708] %s: transfer stalled at %u/%u\n", u->name, rx, msg->length));
    return ok;
}

/* Init runs without a class pointer; use the bases directly */
#undef OOPBase
#undef UtilityBase

/* The superclass must exist before the class is made */
ADD2LIBS((STRPTR)"spi.hidd", 0, static struct Library *, SPIBase);

static int SPIBCM2708_Init(LIBBASETYPEPTR LIBBASE)
{
    struct bspi_staticdata *psd = &LIBBASE->psd;
    struct Library *OOPBase = psd->OOPBase;

    KernelBase = OpenResource("kernel.resource");
    if (!KernelBase)
        return FALSE;

    /* The Pi 5 header bus is on RP1 */
    psd->periiobase = (IPTR)KrnGetSystemAttr(KATTR_PeripheralBase);
    if (!psd->periiobase || psd->periiobase == (IPTR)-1 ||
        psd->periiobase == BCM2712_PERIIOBASE)
        return FALSE;

    psd->utilityBase = TaggedOpenLibrary(TAGGEDOPEN_UTILITY);
    psd->hiddSPIAB = OOP_ObtainAttrBase(IID_Hidd_SPI);
    if (!psd->utilityBase || !psd->hiddSPIAB)
        return FALSE;

    bspi_discover(psd);

    return psd->units != 0;
}

ADD2INITLIB(SPIBCM2708_Init, 0)
