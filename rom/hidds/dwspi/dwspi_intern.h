/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    Desc: Private data and registers of the DesignWare SSI (DW_apb_ssi) driver.
*/

#ifndef DWSPI_INTERN_H
#define DWSPI_INTERN_H

#include <exec/types.h>
#include <exec/libraries.h>
#include <exec/semaphores.h>
#include <oop/oop.h>

#include "dwspi.h"

#include LC_LIBDEFS_FILE

#define SSI_CTRLR0              0x00
#define SSI_SSIENR              0x08
#define SSI_SER                 0x10
#define SSI_BAUDR               0x14
#define SSI_TXFTLR              0x18
#define SSI_TXFLR               0x20
#define SSI_RXFLR               0x24
#define SSI_SR                  0x28
#define SSI_IMR                 0x2c
#define SSI_DR                  0x60

/* CTRLR0: frame size minus one sits in DFS (3:0) or DFS_32 (20:16), as
   the block was configured; the other field ignores writes */
#define SSI_CTRLR0_DFS_8        (7 | (7 << 16))
#define SSI_CTRLR0_SCPH         (1 << 6)
#define SSI_CTRLR0_SCPOL        (1 << 7)

#define SSI_SR_BUSY             (1 << 0)
#define SSI_SR_TFNF             (1 << 1)
#define SSI_SR_RFNE             (1 << 3)

#define DWSPI_DEFAULT_HZ        500000
#define DWSPI_SPIN_LIMIT        1000000UL
#define DWSPI_MAX_CTRL          12
#define DWSPI_MAX_CS            4

struct dwspi_ctrl;

/* Selects a chip by GPIO; NULL means the controller's own select lines */
typedef void (*dwspi_setcs)(struct dwspi_ctrl *ctrl, ULONG cs, BOOL active);

struct dwspi_ctrl
{
    struct SignalSemaphore  lock;       /* one transfer at a time */
    IPTR                    base;       /* 0: no controller at this unit */
    ULONG                   inputClock; /* Hz of ssi_clk */
    ULONG                   fifo;       /* depth, found by DWSPI_HWInit() */
    UBYTE                   ncs;
    dwspi_setcs             setcs;
    UBYTE                   cspin[DWSPI_MAX_CS];    /* for setcs */
    BOOL                    cslow[DWSPI_MAX_CS];
    char                    name[8];
};

struct dwspi_staticdata
{
    struct Library      *OOPBase;
    struct Library      *utilityBase;
    OOP_AttrBase         hiddSPIAB;
    OOP_Class           *spiDrvClass;
    struct dwspi_ctrl    ctrl[DWSPI_MAX_CTRL];
    ULONG                ctrlCount;
};

struct DWSPIBase
{
    struct Library          LibNode;
    struct dwspi_staticdata psd;
};

struct dwspi_busdata
{
    struct dwspi_ctrl   *ctrl;
};

#define PSD(cl) (&((struct DWSPIBase *)cl->UserData)->psd)

#undef HiddSPIAttrBase
#define HiddSPIAttrBase         (PSD(cl)->hiddSPIAB)
#define UtilityBase             (PSD(cl)->utilityBase)
#define OOPBase                 (PSD(cl)->OOPBase)

/* The hardware, in dwspi_hw.c */
void DWSPI_HWInit(struct dwspi_ctrl *ctrl);
BOOL DWSPI_HWTransfer(struct dwspi_ctrl *ctrl, ULONG cs, ULONG mode, ULONG speed,
                      const UBYTE *tx, UBYTE *rx, ULONG len);

#endif /* DWSPI_INTERN_H */
