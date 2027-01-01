/*
    Copyright (C) 2027, The AROS Development Team. All rights reserved.

    Desc: DisownBlitter() for amiga-m68k, keeping D0-D1/A0-A1 as Kickstart
          does.
*/

#include <proto/graphics.h>

#include "gfxabi.h"

/*
 * Classic callers keep blitter dimensions and pointers in the scratch
 * registers across the ownership calls.
 */
GFXABI_WRAPPER(DisownBlitter, 77, AmigaDisownBlitterBody, "%d0-%d1/%a0-%a1")

#undef DisownBlitter
#define DisownBlitter AmigaDisownBlitterBody
#include "../../../rom/graphics/disownblitter.c"
