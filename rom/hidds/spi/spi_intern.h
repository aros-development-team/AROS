#ifndef SPI_INTERN_H
#define SPI_INTERN_H

/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.
*/

#include <exec/libraries.h>
#include <oop/oop.h>

struct spi_data
{
    STRPTR  name;
    ULONG   unit;
};

struct spi_staticdata
{
    OOP_AttrBase    hiddSPIAB;
    OOP_Class      *spiClass;
};

struct spibase
{
    struct Library          LibNode;
    struct spi_staticdata   sd;
};

#define SD(cl) (&((struct spibase *)(cl)->UserData)->sd)

#endif /* SPI_INTERN_H */
