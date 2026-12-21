/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    Desc: Private data of the BCM283x/BCM2711 SPI driver.
*/

#ifndef SPI_BCM2708_H
#define SPI_BCM2708_H

#include <aros/macros.h>
#include <exec/types.h>
#include <exec/libraries.h>
#include <exec/semaphores.h>
#include <oop/oop.h>

#include "spibcm2708.h"

/* SPI0-style controller, BCM2835 ARM Peripherals 10.5 */
#define SPI_CS                  0x00
#define SPI_FIFO                0x04
#define SPI_CLK                 0x08

#define SPI_CS_CPHA             (1 << 2)
#define SPI_CS_CPOL             (1 << 3)
#define SPI_CS_CLEAR_TX         (1 << 4)
#define SPI_CS_CLEAR_RX         (1 << 5)
#define SPI_CS_TA               (1 << 7)
#define SPI_CS_DONE             (1 << 16)
#define SPI_CS_RXD              (1 << 17)
#define SPI_CS_TXD              (1 << 18)

#define SPI_FIFO_SIZE           64
#define SPI_DEFAULT_HZ          500000
#define SPI_SPIN_LIMIT          1000000UL

#define BSPI_UNITS              8
#define BSPI_MAX_CS             4

struct bspi_unit
{
    struct SignalSemaphore  lock;
    IPTR                    base;
    void                   *node;       /* device tree node, for the pins */
    UBYTE                   num;        /* bus number, as the DT alias spi<n> */
    UBYTE                   ncs;        /* chip selects */
    BOOL                    gpiocs;     /* cs-gpios: chips selected by GPIO */
    UBYTE                   cspin[BSPI_MAX_CS];
    BOOL                    cslow[BSPI_MAX_CS];     /* active low */
    BOOL                    ready;      /* pins muxed */
    char                    name[8];
};

struct bspi_staticdata
{
    struct Library      *OOPBase;
    struct Library      *utilityBase;
    OOP_AttrBase         hiddSPIAB;
    OOP_Class           *spiDrvClass;
    IPTR                 periiobase;
    ULONG                coreclock;
    struct bspi_unit     unit[BSPI_UNITS];
    ULONG                units;
};

struct spibcm2708base
{
    struct Library          spi_LibNode;
    struct bspi_staticdata  psd;
};

struct bspi_busdata
{
    struct bspi_unit    *unit;
};

#define PSD(cl) (&((struct spibcm2708base *)cl->UserData)->psd)

#undef HiddSPIAttrBase
#define HiddSPIAttrBase         (PSD(cl)->hiddSPIAB)
#define UtilityBase             (PSD(cl)->utilityBase)
#define OOPBase                 (PSD(cl)->OOPBase)

static inline ULONG bspi_rd(IPTR base, ULONG off)
{
    return AROS_LE2LONG(*(volatile ULONG *)(base + off));
}

static inline void bspi_wr(IPTR base, ULONG off, ULONG val)
{
    *(volatile ULONG *)(base + off) = AROS_LONG2LE(val);
}

#endif /* SPI_BCM2708_H */
