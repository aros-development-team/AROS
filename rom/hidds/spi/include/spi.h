#ifndef HIDD_SPI_H
#define HIDD_SPI_H

/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    Desc: hidd.spi, the SPI bus class.

    A controller driver subclasses it and implements Transfer. A client
    opens the driver, makes a bus object of its class and calls Transfer:

        struct TagItem tags[] = { { aHidd_SPI_Unit, 0 }, { TAG_DONE, 0 } };
        OOP_Object *bus = OOP_NewObject(NULL, <driver's CLID>, tags);

    Each Transfer selects one chip, clocks length bytes out of txBuffer
    while clocking as many into rxBuffer, and deselects it.
*/

#ifndef EXEC_TYPES_H
#include <exec/types.h>
#endif

#ifndef HIDD_HIDD_H
#include <hidd/hidd.h>
#endif

#ifndef OOP_OOP_H
#include <oop/oop.h>
#endif

#define CLID_Hidd_SPI   "hidd.spi"
#define IID_Hidd_SPI    "hidd.spi"

#define HiddSPIAttrBase __IHidd_SPI

#ifndef __OOP_NOATTRBASES__
extern OOP_AttrBase HiddSPIAttrBase;
#endif

enum
{
    moHidd_SPI_Transfer = 0,

    NUM_SPI_METHODS
};

enum
{
    aoHidd_SPI_Name,        /* [I.G] STRPTR */
    aoHidd_SPI_Unit,        /* [I.G] ULONG, which bus; the driver says how they are numbered */
    aoHidd_SPI_ChipSelects, /* [..G] ULONG, how many chips the bus can select */

    num_Hidd_SPI_Attrs
};

#define aHidd_SPI_Name          (HiddSPIAttrBase + aoHidd_SPI_Name)
#define aHidd_SPI_Unit          (HiddSPIAttrBase + aoHidd_SPI_Unit)
#define aHidd_SPI_ChipSelects   (HiddSPIAttrBase + aoHidd_SPI_ChipSelects)

#define IS_SPI_ATTR(attr, idx) \
    (((idx) = (attr) - HiddSPIAttrBase) < num_Hidd_SPI_Attrs)

/* Transfer modes: clock phase and polarity, so mode 0-3 */
#define SPI_MODE_CPHA   1
#define SPI_MODE_CPOL   2

struct pHidd_SPI_Transfer
{
    OOP_MethodID    mID;
    ULONG           chipSelect;
    ULONG           mode;       /* SPI_MODE_* */
    ULONG           speed;      /* Hz; the driver runs at this or the nearest slower rate,
                                   but not below the slowest the controller can do */
    const UBYTE    *txBuffer;   /* NULL sends zeros */
    UBYTE          *rxBuffer;   /* NULL discards what comes back */
    ULONG           length;
};

#endif /* HIDD_SPI_H */
