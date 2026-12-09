/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    Desc: Public interface to the Synopsys DesignWare SSI (SPI) bus driver.

    Open DWSPI_NAME, then OOP_NewObject(NULL, CLID_Hidd_SPI_DW, tags) with
    aHidd_SPI_Unit gives a hidd.spi bus. How the units are numbered is the
    machine's: on the Raspberry Pi 5 it is the device tree alias spi<n>,
    and only buses with status "okay" exist (dtparam=spi=on enables spi0).
    Transfers are polled.
*/

#ifndef HIDD_DWSPI_H
#define HIDD_DWSPI_H

#define CLID_Hidd_SPI_DW    "hidd.spi.dw"

#define DWSPI_NAME          "dwspi.hidd"

#endif /* HIDD_DWSPI_H */
