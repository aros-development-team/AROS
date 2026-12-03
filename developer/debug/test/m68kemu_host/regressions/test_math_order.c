/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.
    Author: Michele Dipace (@kaffeine1)

    Host regression for the m68kemu math library thunks.
*/

#include <math.h>
#include <stdio.h>
#include <string.h>

#include "m68kemu_thunks.h"

struct M68KTaskState
{
    BOOL ccr_valid;
    UBYTE ccr_val;
};

struct M68KEmuContext
{
    struct M68KTaskState state;
};

struct Registers
{
    ULONG d[4];
};

static struct M68KTaskState *m68k_ts(struct M68KEmuContext *ctx)
{
    return &ctx->state;
}

ULONG M68KEmu_GetD(void *cpu, int n)
{
    return ((struct Registers *)cpu)->d[n];
}

void M68KEmu_SetD(void *cpu, int n, ULONG val)
{
    ((struct Registers *)cpu)->d[n] = val;
}

ULONG M68KEmu_GetA(void *cpu, int n)
{
    (void)cpu;
    (void)n;
    return 0;
}

static void m68k_write32(struct M68KEmuContext *ctx, ULONG addr, ULONG val)
{
    (void)ctx;
    (void)addr;
    (void)val;
}

#include "math-under-test.inc"

enum { V = 2, Z = 4, NEG = 8 };
enum { CMP = 42, TST = 48, SUB = 72, DIV = 84, POW = 90 };

struct MathCase
{
    const char *function;
    const char *library;
    ULONG lvo;
    struct Registers input;
    ULONG d0;
    UBYTE ccr;
};

#define FFP "mathffp.library"
#define SPBASE "mathieeesingbas.library"
#define DPBASE "mathieeedoubbas.library"

static const struct MathCase cases[] = {
    /* mathffp/spsub.c and spdiv.c: D0 is the left operand.
       FFP 8 = 0x80000044, 2 = 0x80000042, 6 = 0xc0000043. */
    { "SPSub 8 - 2", FFP, SUB, {{0x80000044, 0x80000042}}, 0xc0000043, 0 },
    { "SPSub 2 - 8", FFP, SUB, {{0x80000042, 0x80000044}}, 0xc00000c3, NEG },
    { "SPSub 2 - 2", FFP, SUB, {{0x80000042, 0x80000042}}, 0, Z },
    { "SPDiv 8 / 2", FFP, DIV, {{0x80000044, 0x80000042}}, 0x80000043, 0 },
    { "SPDiv 2 / -8", FFP, DIV, {{0x80000042, 0x800000c4}}, 0x800000bf, NEG },
    { "SPDiv 0 / 2", FFP, DIV, {{0, 0x80000042}}, 0, Z },
    { "SPDiv 2 / 0", FFP, DIV, {{0x80000042, 0}}, 0, V },
    { "SPDiv 0 / 0", FFP, DIV, {{0, 0}}, 0, Z },
    /* Recorded ZMS-KC3 operands. 50 / 255 rounds to 0xc8c8c93e in FFP. */
    { "SPDiv 50 / 255", FFP, DIV, {{0xc8000046, 0xff000048}}, 0xc8c8c93e, 0 },

    /* mathffp/spcmp.c autodoc and arch/m68k-all/mathffp/spcmp.S:
       return the D1-versus-D0 relation. N describes D0 versus D1. */
    { "SPCmp 2 > 1", FFP, CMP, {{0x80000041, 0x80000042}}, 1, NEG },
    { "SPCmp 1 < 2", FFP, CMP, {{0x80000042, 0x80000041}}, -1u, 0 },
    { "SPCmp 2 == 2", FFP, CMP, {{0x80000042, 0x80000042}}, 0, Z },
    { "SPCmp -1 > -2", FFP, CMP, {{0x800000c2, 0x800000c1}}, 1, NEG },
    /* mathffp/sptst.c and arch/m68k-all/mathffp/sptst.S: test D1. */
    { "SPTst +2", FFP, TST, {{0x800000c2, 0x80000042}}, 1, 0 },
    { "SPTst -2", FFP, TST, {{0x80000042, 0x800000c2}}, -1u, NEG },
    { "SPTst zero", FFP, TST, {{0x800000c2, 0}}, 0, Z },

    /* mathieeesingbas/ieeespcmp.c and ieeesptst.c: D0 is y, D1 is z.
       N follows a negative result, Z follows equality, V is clear. */
    { "IEEESPCmp 1 < 2", SPBASE, CMP, {{0x3f800000, 0x40000000}}, -1u, NEG },
    { "IEEESPCmp 2 > 1", SPBASE, CMP, {{0x40000000, 0x3f800000}}, 1, 0 },
    { "IEEESPCmp 2 == 2", SPBASE, CMP, {{0x40000000, 0x40000000}}, 0, Z },
    { "IEEESPCmp -2 < -1", SPBASE, CMP, {{0xc0000000, 0xbf800000}}, -1u, NEG },
    { "IEEESPTst +2", SPBASE, TST, {{0x40000000, 0xc0000000}}, 1, 0 },
    { "IEEESPTst -2", SPBASE, TST, {{0xc0000000, 0x40000000}}, -1u, NEG },
    { "IEEESPTst zero", SPBASE, TST, {{0, 0xc0000000}}, 0, Z },

    /* mathieeedoubbas/ieeedpcmp.c and ieeedptst.c: y uses D0/D1,
       z uses D2/D3. Include a difference only in the low word. */
    { "IEEEDPCmp 1 < 1 + ulp", DPBASE, CMP, {{0x3ff00000, 0, 0x3ff00000, 1}}, -1u, NEG },
    { "IEEEDPCmp 1 + ulp > 1", DPBASE, CMP, {{0x3ff00000, 1, 0x3ff00000, 0}}, 1, 0 },
    { "IEEEDPCmp 2 == 2", DPBASE, CMP, {{0x40000000, 0, 0x40000000, 0}}, 0, Z },
    { "IEEEDPCmp -2 < -1", DPBASE, CMP, {{0xc0000000, 0, 0xbff00000, 0}}, -1u, NEG },
    { "IEEEDPTst +2", DPBASE, TST, {{0x40000000, 0, 0xc0000000, 0}}, 1, 0 },
    { "IEEEDPTst -2", DPBASE, TST, {{0xc0000000, 0, 0x40000000, 0}}, -1u, NEG },
    { "IEEEDPTst zero", DPBASE, TST, {{0, 0, 0xc0000000, 0}}, 0, Z },

    /* IEEE *sub.c and *div.c: y - z and y / z, with exact results. */
    { "IEEESPSub 8 - 2", SPBASE, SUB, {{0x41000000, 0x40000000}}, 0x40c00000, 0 },
    { "IEEESPDiv 8 / 2", SPBASE, DIV, {{0x41000000, 0x40000000}}, 0x40800000, 0 },
    { "IEEEDPSub 8 - 2", DPBASE, SUB, {{0x40200000, 0, 0x40000000, 0}}, 0x40180000, 0 },
    { "IEEEDPDiv 8 / 2", DPBASE, DIV, {{0x40200000, 0, 0x40000000, 0}}, 0x40100000, 0 },

    /* mathtrans/sppow.c and IEEE *pow.c: D0 (or D0/D1) is the base. */
    { "SPPow 2 ^ 3", "mathtrans.library", POW, {{0x80000042, 0xc0000042}}, 0x80000044, 0 },
    { "IEEESPPow 2 ^ 3", "mathieeesingtrans.library", POW, {{0x40000000, 0x40400000}}, 0x41000000, 0 },
    { "IEEEDPPow 2 ^ 3", "mathieeedoubtrans.library", POW, {{0x40000000, 0, 0x40080000, 0}}, 0x40200000, 0 },
};

static const struct M68KThunkEntry *find_thunk(const struct MathCase *test)
{
    for (ULONG i = 0; i < m68kemu_math_libs_count; i++)
    {
        const struct M68KLibThunkSet *lib = &m68kemu_math_libs[i];
        if (strcmp(lib->name, test->library) != 0)
            continue;
        for (ULONG j = 0; j < lib->count; j++)
            if (lib->thunks[j].lvo == test->lvo)
                return &lib->thunks[j];
    }
    return NULL;
}

int main(void)
{
    unsigned failed = 0;

    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++)
    {
        const struct MathCase *test = &cases[i];
        const struct M68KThunkEntry *entry = find_thunk(test);
        struct M68KEmuContext ctx = { {FALSE, V | Z | NEG} };
        struct Registers cpu = test->input;
        ULONG result;

        if (!entry)
        {
            printf("FAIL %s: missing %s LVO -%u\n", test->function, test->library, test->lvo);
            failed++;
            continue;
        }
        result = (ULONG)entry->thunk(&ctx, &cpu);
        if (result != test->d0 || !ctx.state.ccr_valid || ctx.state.ccr_val != test->ccr)
        {
            printf("FAIL %s: D0=%08x CCR=%02x valid=%d, expected D0=%08x CCR=%02x\n",
                   test->function, result, (unsigned)ctx.state.ccr_val, ctx.state.ccr_valid,
                   test->d0, (unsigned)test->ccr);
            failed++;
        }
    }

    printf("%zu cases, %u failed\n", sizeof(cases) / sizeof(cases[0]), failed);
    return failed ? 1 : 0;
}
