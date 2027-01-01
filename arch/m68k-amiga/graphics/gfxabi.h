/*
    Copyright (C) 2027, The AROS Development Team. All rights reserved.

    Desc: Library entries that keep registers Kickstart keeps.
*/

#ifndef GFXABI_H
#define GFXABI_H

#include <aros/libcall.h>

#define GFXABI_STR_(x) #x
#define GFXABI_STR(x) GFXABI_STR_(x)

/*
 * Defines the graphics.library entry of function n (vector o) as a wrapper
 * that saves the registers regs, calls the generic implementation compiled
 * as function body, and restores them. Use it before the generic source is
 * included with n defined as body.
 */
#define GFXABI_WRAPPER(n, o, body, regs)                                    \
    asm (                                                                   \
        "    .text\n"                                                       \
        "    .balign 2\n"                                                   \
        "    .globl " GFXABI_STR(AROS_SLIB_ENTRY(n, Graphics, o)) "\n"      \
        GFXABI_STR(AROS_SLIB_ENTRY(n, Graphics, o)) ":\n"                   \
        "    movem.l " regs ",-(%sp)\n"                                     \
        "    jsr " GFXABI_STR(AROS_SLIB_ENTRY(body, Graphics, o)) "\n"      \
        "    movem.l (%sp)+," regs "\n"                                     \
        "    rts\n"                                                         \
    );

#endif /* GFXABI_H */
