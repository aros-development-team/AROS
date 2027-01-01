/*
    Copyright (C) 2027, The AROS Development Team. All rights reserved.

    Desc: Draw() for amiga-m68k, keeping A1 as Kickstart does.
*/

#include <proto/graphics.h>

#include "gfxabi.h"

/*
 * Classic software loads the RastPort pointer into A1 once and then calls
 * Draw() several times; Kickstart's Draw() leaves A1 untouched. The generic
 * Draw() uses A1 as a scratch register, so its entry keeps A1 around it.
 */
GFXABI_WRAPPER(Draw, 41, AmigaDrawBody, "%a1")

#undef Draw
#define Draw AmigaDrawBody
#include "../../../rom/graphics/draw.c"
