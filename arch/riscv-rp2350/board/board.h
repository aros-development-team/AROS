/*
    Copyright (c) 2026, The AROS Development Team. All rights reserved.

    Desc: Board profile selection for the rp2350-riscv target.

    board.mk turns RP2350_BOARD on the make command line into one
    RP2350_BOARD_* define; this picks that board's header. A board
    header names what the chip leaves to the board: the crystal and the
    pins the kernel uses.
*/

#ifndef RP2350_BOARD_H
#define RP2350_BOARD_H

#if defined(RP2350_BOARD_OLIMEX_RP2350PC) && RP2350_BOARD_OLIMEX_RP2350PC == 1
#include "olimex-rp2350pc.h"
#else
#error "No supported RP2350 board profile was selected (board.mk)"
#endif

#endif /* RP2350_BOARD_H */
