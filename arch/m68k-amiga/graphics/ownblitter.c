/*
    Copyright (C) 2027, The AROS Development Team. All rights reserved.

    Desc: OwnBlitter() for amiga-m68k, keeping D0-D1/A0-A1 as Kickstart does.
*/

#include <proto/graphics.h>

#include "gfxabi.h"

/*
 * Classic callers keep blitter dimensions and pointers in the scratch
 * registers across the ownership calls.
 */
GFXABI_WRAPPER(OwnBlitter, 76, AmigaOwnBlitterBody, "%d0-%d1/%a0-%a1")

#undef OwnBlitter
#define OwnBlitter AmigaOwnBlitterBody
#include "../../../rom/graphics/ownblitter.c"
