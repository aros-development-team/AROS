/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    Desc: Public interface to the BCM283x/BCM2711 SPI bus driver.

    Open SPIBCM2708_NAME, then OOP_NewObject(NULL, CLID_Hidd_SPI_BCM2708,
    tags) with aHidd_SPI_Unit gives a hidd.spi bus. The unit is the
    device tree alias spi<n>: 0 is GPIO 7-11 (dtparam=spi=on), 3-6 the
    extra BCM2711 buses. Only buses with status "okay" exist. Transfers
    are polled.
*/

#ifndef HIDD_SPIBCM2708_H
#define HIDD_SPIBCM2708_H

#define CLID_Hidd_SPI_BCM2708   "hidd.spi.bcm2708"

#define SPIBCM2708_NAME         "spi-bcm2708.hidd"

#endif /* HIDD_SPIBCM2708_H */
