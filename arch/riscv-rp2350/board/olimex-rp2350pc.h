/*
    Copyright (c) 2026, The AROS Development Team. All rights reserved.

    Desc: Board profile: the Olimex RP2350pc (RP2350B).

    UART0 is on the board's GPIO0/GPIO1 header pins, the RP2350's
    crystal is the usual 12 MHz, and an 8 MB PSRAM sits on QMI
    chip-select 1.
*/

#ifndef RP2350_BOARD_OLIMEX_RP2350PC_H
#define RP2350_BOARD_OLIMEX_RP2350PC_H

#define RP2350_BOARD_NAME               "olimex-rp2350pc"

/* The crystal, in kHz (cpuclock.c's PLL setup takes 12 MHz only) */
#define RP2350_BOARD_XOSC_KHZ           12000

/* The console: UART0's pins */
#define RP2350_BOARD_UART0_TX_GPIO      0
#define RP2350_BOARD_UART0_RX_GPIO      1

/* The 8 MB APS6404L PSRAM (U10) on QMI chip-select 1 (psram_init.c);
   a board without it leaves this undefined */
#define RP2350_BOARD_PSRAM_CS_GPIO      8

#endif /* RP2350_BOARD_OLIMEX_RP2350PC_H */
