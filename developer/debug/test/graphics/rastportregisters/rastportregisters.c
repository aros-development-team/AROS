/* Copyright (C) 2026, The AROS Development Team. All rights reserved. */
/* Native Amiga register ABI of SetAPen(), Move() and Draw(), selected by target build rules. */
#include <aros/debug.h>
#include <graphics/gfxbase.h>
#include <graphics/rastport.h>
#include <proto/exec.h>
#include <proto/graphics.h>
#include <proto/dos.h>

struct GfxBase *GfxBase;

/* Call a graphics.library vector with the arguments in registers, as compiled
 * classic code does, and report what A1 holds afterwards. */
static APTR call(LONG offset, struct RastPort *rp, ULONG d0, ULONG d1)
{
    register ULONG r0 __asm("d0") = d0;
    register ULONG r1 __asm("d1") = d1;
    register APTR a1 __asm("a1") = rp;
    register struct GfxBase *a6 __asm("a6") = GfxBase;

    switch (offset)
    {
    case -342:
        __asm volatile("jsr %3@(-342)" : "+r"(r0), "+r"(r1), "+r"(a1) : "r"(a6) : "cc", "memory", "a0");
        break;
    case -240:
        __asm volatile("jsr %3@(-240)" : "+r"(r0), "+r"(r1), "+r"(a1) : "r"(a6) : "cc", "memory", "a0");
        break;
    default:
        __asm volatile("jsr %3@(-246)" : "+r"(r0), "+r"(r1), "+r"(a1) : "r"(a6) : "cc", "memory", "a0");
        break;
    }
    return a1;
}

int main(void)
{
    struct RastPort rp;
    struct BitMap *bm;
    unsigned failures = 0;
    APTR a1;

    GfxBase = (struct GfxBase *)OpenLibrary("graphics.library", 0);
    if (!GfxBase) return RETURN_FAIL;
    bm = AllocBitMap(64, 64, 1, BMF_CLEAR, NULL);
    if (!bm)
    {
        CloseLibrary((struct Library *)GfxBase);
        return RETURN_FAIL;
    }
    InitRastPort(&rp);
    rp.BitMap = bm;

    a1 = call(-342, &rp, 1, 0); /* SetAPen */
    bug("RASTPORT REGISTERS SetAPen: a1=%08lx expected %08lx\n", (ULONG)a1, (ULONG)&rp);
    Printf("RASTPORT REGISTERS SetAPen: a1=%08lx expected %08lx\n", (ULONG)a1, (ULONG)&rp);
    if (a1 != &rp) failures++;

    a1 = call(-240, &rp, 4, 5); /* Move */
    bug("RASTPORT REGISTERS Move: a1=%08lx expected %08lx\n", (ULONG)a1, (ULONG)&rp);
    Printf("RASTPORT REGISTERS Move: a1=%08lx expected %08lx\n", (ULONG)a1, (ULONG)&rp);
    if (a1 != &rp) failures++;

    a1 = call(-246, &rp, 20, 12); /* Draw */
    bug("RASTPORT REGISTERS Draw: a1=%08lx expected %08lx\n", (ULONG)a1, (ULONG)&rp);
    Printf("RASTPORT REGISTERS Draw: a1=%08lx expected %08lx\n", (ULONG)a1, (ULONG)&rp);
    if (a1 != &rp) failures++;

    if (ReadPixel(&rp, 20, 12) != 1)
    {
        bug("RASTPORT REGISTERS: Draw() did not set the end point\n");
        failures++;
    }

    FreeBitMap(bm);
    CloseLibrary((struct Library *)GfxBase);
    bug("RASTPORT REGISTERS TEST: %u failures\n", failures);
    Printf("RASTPORT REGISTERS TEST: %ld failures\n", (LONG)failures);
    return failures ? RETURN_FAIL : RETURN_OK;
}
