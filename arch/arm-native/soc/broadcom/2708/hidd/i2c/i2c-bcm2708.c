/*
    Copyright (C) 2010-2026, The AROS Development Team. All rights reserved.

    Desc: hidd.i2c driven by the BCM283x/BCM2711 BSC controller.
          The BSC runs whole transactions, so only WriteRead/ProbeAddress work.
          The buses, their pins and speeds come from the device tree; a
          bus is numbered as its alias i2c<n>.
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

#include <hidd/i2c.h>
#include <utility/tagitem.h>

#include <hardware/bcm2708.h>
#include <hardware/videocore.h>

#include "i2c-bcm2708.h"

#include LC_LIBDEFS_FILE

#define GPIO_FSEL_IN            0
#define GPIO_FSEL_OUT           1

/* The camera connector's bus; unicam needs it whatever its status says */
#define CAMERA_BUS              10

APTR KernelBase __attribute__((used)) = NULL;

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

/*
 * One bus from an alias: either a BSC node, or a child of i2c0mux,
 * which is BSC0 with one of the mux's pin groups.
 */
static void bsc_add(struct bsc_staticdata *psd, APTR OpenFirmwareBase, ULONG num, CONST_STRPTR path)
{
    void *node = OF_OpenKey((char *)path), *bsc = node, *pins, *p;
    struct bsc_unit *u;
    ULONG i, *cells;
    BOOL enabled = TRUE;

    if (!node || num > 99 || psd->units >= BSC_UNITS)
        return;

    if (OF_IsCompatible(node, "brcm,bcm2835-i2c"))
    {
        if (!OF_IsAvailable(node))
            return;
        pins = OF_FindNodeByPhandle(OF_GetPropU32(node, "pinctrl-0", 0));
    }
    else
    {
        char pname[] = "pinctrl-0";
        void *mux = OF_GetParent(node);

        if (!mux || !OF_IsCompatible(mux, "i2c-mux-pinctrl"))
            return;
        /* A disabled one is kept, unusable, so its pins are let go when BSC0 takes another pair */
        enabled = num == CAMERA_BUS || OF_IsAvailable(mux);
        bsc = OF_FindNodeByPhandle(OF_GetPropU32(mux, "i2c-parent", 0));
        pname[8] += OF_GetPropU32(node, "reg", 0) & 7;
        pins = OF_FindNodeByPhandle(OF_GetPropU32(mux, pname, 0));
    }

    /* Only buses on GPIO pins: the HDMI ones have no pin group */
    p = pins ? OF_FindProperty(pins, "brcm,pins") : NULL;
    if (!bsc || !p || OF_GetPropLen(p) < 8)
        return;
    cells = OF_GetPropValue(p);

    u = &psd->unit[psd->units++];
    InitSemaphore(&u->lock);
    /* reg is a bus address, 0x7exxxxxx */
    u->base  = psd->periiobase + (OF_GetPropU32(bsc, "reg", 0) & 0x00ffffff);
    u->hz    = OF_GetPropU32(bsc, "clock-frequency", BSC_BUS_HZ);
    u->num   = num;
    u->sda   = AROS_BE2LONG(cells[0]);
    u->scl   = AROS_BE2LONG(cells[1]);
    u->func  = OF_GetPropU32(pins, "brcm,function", GPIO_FSEL_IN);
    u->ready = FALSE;
    u->enabled = enabled;
    u->first = u;
    for (i = 0; i < psd->units - 1; i++)
        if (psd->unit[i].base == u->base)
        {
            u->first = &psd->unit[i];
            break;
        }
    u->ctrl = &u->first->lock;

    u->name[0] = 'i'; u->name[1] = '2'; u->name[2] = 'c';
    i = 3;
    if (num >= 10)
        u->name[i++] = '0' + num / 10;
    u->name[i++] = '0' + num % 10;
    u->name[i] = 0;

    D(bug("[I2C-BCM2708] %s: %s @ 0x%p, %u Hz, SDA %u SCL %u func %u\n", u->name, path,
          (APTR)u->base, u->hz, u->sda, u->scl, u->func));
}

static void bsc_discover(struct bsc_staticdata *psd)
{
    APTR OpenFirmwareBase = OpenResource("openfirmware.resource");
    void *aliases, *prop = NULL;

    if (!OpenFirmwareBase || !(aliases = OF_OpenKey("/aliases")))
        return;
    while ((prop = OF_GetProperty(aliases, prop)))
    {
        LONG num = alias_num(OF_GetPropName(prop));

        if (num >= 0)
            bsc_add(psd, OpenFirmwareBase, num, OF_GetPropValue(prop));
    }
}

/* Core (VPU) clock feeds the BSC divider. The maximum, as the firmware may raise it
   under load, so the bus never runs faster than asked; 0 if the firmware won't say. */
static ULONG bsc_core_clock(IPTR peri)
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

/* A microsecond or more; i2c has no lower speed limit. */
static void bsc_delay(IPTR base)
{
    int i;

    for (i = 0; i < 100; i++)
        (void)bsc_rd(base, BSC_S);
}

/*
 * A slave cut off mid-byte holds SDA low, and a battery-backed RTC keeps
 * doing so across reboots. Clock SCL until it lets go, then send a STOP
 * (UM10204 3.1.16).
 */
static void bsc_bus_clear(struct bsc_unit *u)
{
    APTR GPIOBase = OpenResource("gpio.resource");
    int i;

    if (!GPIOBase || GPIOGet(u->sda))
        return;

    GPIOSetFunc(u->sda, GPIO_FSEL_IN);
    GPIOSet(u->scl, 1);
    GPIOSetFunc(u->scl, GPIO_FSEL_OUT);
    for (i = 0; i < 9 && !GPIOGet(u->sda); i++)
    {
        GPIOSet(u->scl, 0);
        bsc_delay(u->base);
        GPIOSet(u->scl, 1);
        bsc_delay(u->base);
    }

    /* STOP: SDA rises while SCL is high */
    GPIOSet(u->scl, 0);
    GPIOSet(u->sda, 0);
    GPIOSetFunc(u->sda, GPIO_FSEL_OUT);
    bsc_delay(u->base);
    GPIOSet(u->scl, 1);
    bsc_delay(u->base);
    GPIOSetFunc(u->sda, GPIO_FSEL_IN);
    bsc_delay(u->base);

    D(bug("[I2C-BCM2708] SDA was stuck low; %d clocks, now %u\n",
          i, GPIOGet(u->sda)));

    GPIOSetFunc(u->sda, u->func);
    GPIOSetFunc(u->scl, u->func);
}

/* A controller shared by buses (BSC0) drives one pin pair at a time: the other goes to input */
static void bsc_pins(struct bsc_staticdata *psd, struct bsc_unit *u)
{
    APTR GPIOBase;
    struct bsc_unit *was = u->first->pinned;
    ULONG n;

    if ((was == u) || !(GPIOBase = OpenResource("gpio.resource")))
        return;
    if (was)
    {
        GPIOSetFunc(was->sda, GPIO_FSEL_IN);
        GPIOSetFunc(was->scl, GPIO_FSEL_IN);
    }
    else
    {
        /* the first use: a pair the firmware left on BSC0 */
        for (n = 0; n < psd->units; n++)
        {
            struct bsc_unit *o = &psd->unit[n];

            if ((o == u) || (o->base != u->base))
                continue;
            if (GPIOGetFunc(o->sda) == o->func)
                GPIOSetFunc(o->sda, GPIO_FSEL_IN);
            if (GPIOGetFunc(o->scl) == o->func)
                GPIOSetFunc(o->scl, GPIO_FSEL_IN);
        }
    }
    GPIOSetFunc(u->sda, u->func);
    GPIOSetFunc(u->scl, u->func);
    u->first->pinned = u;
}

static void bsc_unit_setup(struct bsc_staticdata *psd, struct bsc_unit *u)
{
    APTR GPIOBase;
    ULONG core;

    if (u->ready)
        return;

    GPIOBase = OpenResource("gpio.resource");
    bsc_pins(psd, u);
    if (GPIOBase)
    {
        GPIOSetFunc(u->sda, u->func);
        GPIOSetFunc(u->scl, u->func);
    }
    bsc_bus_clear(u);

    /* SCL = core / DIV, DIV even. Keep the firmware's value if unknown. */
    core = bsc_core_clock(psd->periiobase);
    u->div = 0;
    if (core && u->hz)
    {
        u->div = (core + u->hz - 1) / u->hz;
        u->div = (u->div + 1) & ~1;
        /* CDIV is 16 bits */
        if (u->div > 0xfffe)
            u->div = 0xfffe;
    }

    D(bug("[I2C-BCM2708] %s @ 0x%p, core %u Hz, DIV %u\n",
          u->name, (APTR)u->base, core, u->div));
    /* ALT0 on both pins = 0x24 at the pin pair's FSEL bits; idle lines read 1 */
    D(bug("[I2C-BCM2708] GPFSEL0 %08x, SDA %u SCL %u\n",
          bsc_rd(psd->periiobase + 0x200000, 0),
          GPIOBase ? GPIOGet(u->sda) : 9, GPIOBase ? GPIOGet(u->scl) : 9));

    u->ready = TRUE;
}

/*
 * The BSC has no repeated START, so a write-then-read is a write, STOP,
 * then a read. RTCs, EEPROMs and most sensors keep their register
 * pointer across the STOP.
 */
static BOOL bsc_transfer(struct bsc_unit *u, UBYTE addr,
                         const UBYTE *wbuf, ULONG wlen,
                         UBYTE *rbuf, ULONG rlen)
{
    IPTR b = u->base;
    ULONG s = 0, spins, got = 0;
    BOOL ok = TRUE;

    if ((wlen == 0 && rlen == 0) || wlen > 0xffff || rlen > 0xffff)
        return FALSE;

    /* A NACK leaves TA stuck; only clearing I2CEN aborts it. */
    bsc_wr(b, BSC_C, BSC_CONTROL_CLEAR);
    bsc_wr(b, BSC_S, BSC_CLEAR);
    /* Buses sharing a controller may run at different speeds */
    if (u->div)
        bsc_wr(b, BSC_DIV, u->div);
    bsc_wr(b, BSC_C, BSC_CONTROL_I2CEN | BSC_CONTROL_CLEAR);
    bsc_wr(b, BSC_A, addr);

    if (wlen)
    {
        bsc_wr(b, BSC_DLEN, wlen);
        while (wlen && (bsc_rd(b, BSC_S) & BSC_STATUS_TXD))
        {
            bsc_wr(b, BSC_FIFO, *wbuf++);
            wlen--;
        }

        bsc_wr(b, BSC_C, BSC_CONTROL_I2CEN | BSC_CONTROL_ST);
        for (spins = 0; ok; )
        {
            s = bsc_rd(b, BSC_S);
            if (s & (BSC_STATUS_ERR | BSC_STATUS_CLKT))
                ok = FALSE;
            else if (s & BSC_STATUS_DONE)
                break;
            else if (wlen && (s & BSC_STATUS_TXD))
            {
                bsc_wr(b, BSC_FIFO, *wbuf++);
                wlen--;
                spins = 0;
            }
            else if (++spins >= BSC_SPIN_LIMIT)
                ok = FALSE;
        }
        ok = ok && wlen == 0;
        bsc_wr(b, BSC_S, BSC_CLEAR);
    }

    if (ok && rlen)
    {
        bsc_wr(b, BSC_DLEN, rlen);
        bsc_wr(b, BSC_C, BSC_CONTROL_I2CEN | BSC_CONTROL_ST | BSC_CONTROL_READ);
    }

    /* DONE may come before the last bytes are drained; count them instead. */
    for (spins = 0; ok && got < rlen; )
    {
        s = bsc_rd(b, BSC_S);
        if (s & BSC_STATUS_RXD)
        {
            rbuf[got++] = (UBYTE)bsc_rd(b, BSC_FIFO);
            spins = 0;
        }
        else if (s & (BSC_STATUS_ERR | BSC_STATUS_CLKT | BSC_STATUS_DONE))
            ok = FALSE;
        else if (++spins >= BSC_SPIN_LIMIT)
            ok = FALSE;
    }

    /* The last byte comes before NACK + STOP; disabling earlier drops the STOP */
    for (spins = 0; ok && rlen; )
    {
        s = bsc_rd(b, BSC_S);
        if (s & BSC_STATUS_DONE)
            break;
        if ((s & (BSC_STATUS_ERR | BSC_STATUS_CLKT)) || ++spins >= BSC_SPIN_LIMIT)
            ok = FALSE;
    }

    /* s is the status the failing check saw */
    if (!ok)
        D(bug("[I2C-BCM2708] %02x failed: wleft %u, got %u/%u, S=%08x DLEN=%u\n",
              addr, wlen, got, rlen, s, bsc_rd(b, BSC_DLEN)));

    /* After a NACK the BSC is still sending the STOP; the next transfer would cut it off */
    for (spins = 0; !ok && spins < BSC_STOP_WAIT; spins++)
    {
        s = bsc_rd(b, BSC_S);
        if ((s & BSC_STATUS_DONE) || !(s & BSC_STATUS_TA))
            break;
        bsc_delay(b);
    }

    bsc_wr(b, BSC_C, BSC_CONTROL_CLEAR);
    bsc_wr(b, BSC_S, BSC_CLEAR);

    if (!ok)
        bsc_bus_clear(u);

    return ok;
}

OOP_Object *I2CBCM2708__Root__New(OOP_Class *cl, OOP_Object *o, struct pRoot_New *msg)
{
    struct bsc_staticdata *psd = PSD(cl);
    struct bsc_unit *u = NULL;
    struct pRoot_New superMsg;
    struct TagItem superTags[2];
    OOP_Object *bus;
    IPTR n;
    ULONG i;

    n = GetTagData(aHidd_I2C_BCM2708_Unit, 1, msg->attrList);
    for (i = 0; i < psd->units; i++)
        if (psd->unit[i].num == n && psd->unit[i].enabled)
            u = &psd->unit[i];
    if (!u)
        return NULL;

    superTags[0].ti_Tag  = aHidd_I2C_Name;
    superTags[0].ti_Data = (IPTR)u->name;
    superTags[1].ti_Tag  = TAG_MORE;
    superTags[1].ti_Data = (IPTR)msg->attrList;
    superMsg.mID      = msg->mID;
    superMsg.attrList = superTags;

    bus = (OOP_Object *)OOP_DoSuperMethod(cl, o, (OOP_Msg)&superMsg);
    if (bus)
    {
        struct bsc_busdata *data = OOP_INST_DATA(cl, bus);

        data->unit = u;

        ObtainSemaphore(data->unit->ctrl);
        bsc_unit_setup(psd, u);
        ReleaseSemaphore(data->unit->ctrl);
    }

    return bus;
}

BOOL I2CBCM2708__Hidd_I2C__WriteRead(OOP_Class *cl, OOP_Object *o, struct pHidd_I2C_WriteRead *msg)
{
    struct bsc_busdata *data = OOP_INST_DATA(cl, o);
    IPTR address = 0;
    BOOL ok;

    if (msg->device)
        OOP_GetAttr(msg->device, aHidd_I2CDevice_Address, &address);

    /* hidd.i2c carries the address with the R/W bit; the BSC wants 7 bits */
    ObtainSemaphore(data->unit->ctrl);
    bsc_pins(PSD(cl), data->unit);
    ok = bsc_transfer(data->unit, (UBYTE)((address >> 1) & 0x7f),
                      msg->writeBuffer, msg->writeLength,
                      msg->readBuffer, msg->readLength);
    ReleaseSemaphore(data->unit->ctrl);

    return ok;
}

BOOL I2CBCM2708__Hidd_I2C__ProbeAddress(OOP_Class *cl, OOP_Object *o, struct pHidd_I2C_ProbeAddress *msg)
{
    struct bsc_busdata *data = OOP_INST_DATA(cl, o);
    UBYTE dummy;
    BOOL ok;

    ObtainSemaphore(data->unit->ctrl);
    bsc_pins(PSD(cl), data->unit);
    ok = bsc_transfer(data->unit, (UBYTE)((msg->address >> 1) & 0x7f),
                      NULL, 0, &dummy, 1);
    ReleaseSemaphore(data->unit->ctrl);

    return ok;
}

/* Byte-level methods can't be expressed on the BSC. */

BOOL I2CBCM2708__Hidd_I2C__Start(OOP_Class *cl, OOP_Object *o, struct pHidd_I2C_Start *msg)
{
    return FALSE;
}

void I2CBCM2708__Hidd_I2C__Stop(OOP_Class *cl, OOP_Object *o, struct pHidd_I2C_Stop *msg)
{
}

BOOL I2CBCM2708__Hidd_I2C__Address(OOP_Class *cl, OOP_Object *o, struct pHidd_I2C_Address *msg)
{
    return FALSE;
}

BOOL I2CBCM2708__Hidd_I2C__PutByte(OOP_Class *cl, OOP_Object *o, struct pHidd_I2C_PutByte *msg)
{
    return FALSE;
}

BOOL I2CBCM2708__Hidd_I2C__GetByte(OOP_Class *cl, OOP_Object *o, struct pHidd_I2C_GetByte *msg)
{
    return FALSE;
}

/* Init runs without a class pointer; use the bases directly. */
#undef OOPBase
#undef UtilityBase

/* The superclass must exist before the class is made. */
ADD2LIBS((STRPTR)"i2c.hidd", 0, static struct Library *, I2CBase);

static int I2CBCM2708_Init(LIBBASETYPEPTR LIBBASE)
{
    struct bsc_staticdata *psd = &LIBBASE->psd;
    struct Library *OOPBase = psd->OOPBase;

    KernelBase = OpenResource("kernel.resource");
    if (!KernelBase)
        return FALSE;

    /* The Pi 5 header bus is on RP1, not a BSC. */
    psd->periiobase = (IPTR)KrnGetSystemAttr(KATTR_PeripheralBase);
    if (!psd->periiobase || psd->periiobase == (IPTR)-1 ||
        psd->periiobase == BCM2712_PERIIOBASE)
        return FALSE;

    psd->utilityBase = TaggedOpenLibrary(TAGGEDOPEN_UTILITY);
    if (!psd->utilityBase)
        return FALSE;

    psd->hiddI2CAB        = OOP_ObtainAttrBase(IID_Hidd_I2C);
    psd->hiddI2CDeviceAB  = OOP_ObtainAttrBase(IID_Hidd_I2CDevice);
    psd->hiddI2CBCM2708AB = OOP_ObtainAttrBase(IID_Hidd_I2C_BCM2708);
    if (!psd->hiddI2CAB || !psd->hiddI2CDeviceAB || !psd->hiddI2CBCM2708AB)
        return FALSE;

    bsc_discover(psd);

    return psd->units != 0;
}

ADD2INITLIB(I2CBCM2708_Init, 0)
