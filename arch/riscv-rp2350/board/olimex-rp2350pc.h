/*
    Copyright (c) 2026, The AROS Development Team. All rights reserved.

    Desc: Board profile: the Olimex RP2350pc (RP2350B).

    UART0 is on the board's GPIO0/GPIO1 header pins, and the RP2350's
    crystal is the usual 12 MHz.
*/

#ifndef RP2350_BOARD_OLIMEX_RP2350PC_H
#define RP2350_BOARD_OLIMEX_RP2350PC_H

#define RP2350_BOARD_NAME               "olimex-rp2350pc"

/* The crystal, in kHz (kernel_startup.c derives no other rate yet) */
#define RP2350_BOARD_XOSC_KHZ           12000

/* The console: UART0's pins */
#define RP2350_BOARD_UART0_TX_GPIO      0
#define RP2350_BOARD_UART0_RX_GPIO      1

#endif /* RP2350_BOARD_OLIMEX_RP2350PC_H */
