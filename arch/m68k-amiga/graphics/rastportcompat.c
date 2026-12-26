/* Copyright (C) 2026, The AROS Development Team. All rights reserved. */

#include <aros/symbolsets.h>
#include <graphics/gfxbase.h>
#include <proto/exec.h>
#include <defines/graphics_LVO.h>

extern void AmigaDraw(void);

static int AmigaRastPortABI_Init(struct GfxBase *GfxBase)
{
    struct ExecBase *SysBase = GfxBase->ExecBase;

    SetFunction((struct Library *)GfxBase, -6 * LVODraw,
                (APTR)AmigaDraw);
    return TRUE;
}

ADD2INITLIB(AmigaRastPortABI_Init, 0);
