/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    Desc: Test a hidd.spi bus. Sends BYTES and prints what came back, or
          with LOOPBACK (MOSI wired to MISO) sends a pattern and checks
          that it returns unchanged.
*/

#include <exec/types.h>
#include <dos/dos.h>
#include <oop/oop.h>
#include <hidd/spi.h>
#include <utility/tagitem.h>

#include <proto/exec.h>
#include <proto/dos.h>
#include <proto/oop.h>

#include <stdio.h>
#include <stdlib.h>

OOP_AttrBase HiddSPIAttrBase;

static const char version[] __attribute__((used)) = "$VER: SPI 1.0 (05.12.2026)";

#define TEMPLATE "UNIT/K/N,CS/K/N,MODE/K/N,SPEED/K/N,LOOPBACK/S,BYTES/M"

enum { ARG_UNIT, ARG_CS, ARG_MODE, ARG_SPEED, ARG_LOOPBACK, ARG_BYTES, ARG_COUNT };

/* The SPI drivers there are, tried in turn */
static const struct { CONST_STRPTR lib, clid; } drivers[] =
{
    { "spi-bcm2708.hidd", "hidd.spi.bcm2708" },     /* Pi 1-4 */
    { "dwspi.hidd",       "hidd.spi.dw"      },     /* Pi 5 */
};

#define MAXBYTES 256

static BOOL transfer(OOP_Object *bus, ULONG cs, ULONG mode, ULONG speed,
                     const UBYTE *tx, UBYTE *rx, ULONG len)
{
    struct pHidd_SPI_Transfer msg;

    msg.mID        = OOP_GetMethodID((STRPTR)IID_Hidd_SPI, moHidd_SPI_Transfer);
    msg.chipSelect = cs;
    msg.mode       = mode;
    msg.speed      = speed;
    msg.txBuffer   = tx;
    msg.rxBuffer   = rx;
    msg.length     = len;

    return (BOOL)OOP_DoMethod(bus, (OOP_Msg)&msg);
}

int main(void)
{
    IPTR args[ARG_COUNT] = { 0 };
    struct RDArgs *rda;
    struct Library *drv = NULL;
    OOP_Object *bus = NULL;
    UBYTE tx[MAXBYTES], rx[MAXBYTES];
    ULONG unit = 0, cs = 0, mode = 0, speed = 0, len = 0, i, bad;
    IPTR ncs = 0;
    int rc = RETURN_FAIL;

    if (!(rda = ReadArgs(TEMPLATE, args, NULL)))
    {
        PrintFault(IoErr(), "SPI");
        return RETURN_FAIL;
    }
    if (args[ARG_UNIT])
        unit = *(LONG *)args[ARG_UNIT];
    if (args[ARG_CS])
        cs = *(LONG *)args[ARG_CS];
    if (args[ARG_MODE])
        mode = *(LONG *)args[ARG_MODE] & 3;
    if (args[ARG_SPEED])
        speed = *(LONG *)args[ARG_SPEED];

    if (args[ARG_LOOPBACK])
    {
        for (len = 0; len < MAXBYTES; len++)
            tx[len] = (UBYTE)(len * 37 + 11);
    }
    else if (args[ARG_BYTES])
    {
        STRPTR *b = (STRPTR *)args[ARG_BYTES];

        for (len = 0; b[len] && len < MAXBYTES; len++)
            tx[len] = (UBYTE)strtoul(b[len], NULL, 0);
    }
    if (!len)
    {
        printf("give BYTES to send, or LOOPBACK\n");
        goto out;
    }

    if (!(HiddSPIAttrBase = OOP_ObtainAttrBase((STRPTR)IID_Hidd_SPI)))
    {
        printf("no hidd.spi\n");
        goto out;
    }

    for (i = 0; !bus && i < sizeof(drivers) / sizeof(drivers[0]); i++)
    {
        struct TagItem tags[] = { { aHidd_SPI_Unit, unit }, { TAG_DONE, 0 } };

        if (!(drv = OpenLibrary(drivers[i].lib, 0)))
            continue;
        if (!(bus = OOP_NewObject(NULL, (STRPTR)drivers[i].clid, tags)))
        {
            CloseLibrary(drv);
            drv = NULL;
        }
    }
    if (!bus)
    {
        printf("no SPI bus %u (not in the device tree, or disabled: dtparam=spi=on)\n", (unsigned)unit);
        goto out_ab;
    }

    OOP_GetAttr(bus, aHidd_SPI_ChipSelects, &ncs);
    if (cs >= ncs)
    {
        printf("spi%u has %u chip select(s)\n", (unsigned)unit, (unsigned)ncs);
        goto out_bus;
    }

    if (!transfer(bus, cs, mode, speed, tx, rx, len))
    {
        printf("spi%u: transfer failed\n", (unsigned)unit);
        rc = RETURN_ERROR;
        goto out_bus;
    }

    if (args[ARG_LOOPBACK])
    {
        for (i = 0, bad = 0; i < len; i++)
            if (rx[i] != tx[i])
            {
                if (bad++ < 8)
                    printf("byte %3u: sent %02x, got %02x\n", (unsigned)i, tx[i], rx[i]);
            }
        printf("spi%u loopback: %u of %u bytes %s\n", (unsigned)unit, (unsigned)(len - bad),
               (unsigned)len, bad ? "came back (MOSI wired to MISO?)" : "came back, OK");
        rc = bad ? RETURN_WARN : RETURN_OK;
    }
    else
    {
        for (i = 0; i < len; i++)
            printf("%s%02x", (i % 16) ? " " : (i ? "\n" : ""), rx[i]);
        printf("\n");
        rc = RETURN_OK;
    }

out_bus:
    OOP_DisposeObject(bus);
    CloseLibrary(drv);
out_ab:
    OOP_ReleaseAttrBase((STRPTR)IID_Hidd_SPI);
out:
    FreeArgs(rda);
    return rc;
}
