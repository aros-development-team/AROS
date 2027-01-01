/* Copyright (C) 2026, The AROS Development Team. All rights reserved. */

#include "aros/m68k/asm.h"

    .text
    .balign 4
    .globl AmigaDraw

/* Kickstart's Draw() leaves the RastPort pointer in A1 untouched, and classic
 * software relies on it: it loads A1 once and then issues several Draw()
 * calls back to back (and, for example, calls SetAPen() or Move() with the
 * same A1). The shared implementation is C and uses A1 as a scratch register,
 * so keep A1 here. */
AmigaDraw:
    move.l %a1,%sp@-
    jsr AROS_SLIB_ENTRY(Draw,Graphics,41)
    move.l %sp@+,%a1
    rts
