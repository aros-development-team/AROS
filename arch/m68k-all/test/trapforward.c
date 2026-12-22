/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    Checks that CPU and FPU exceptions reach the task's tc_TrapCode exactly
    once, with the right vector, and that the program then continues. On a
    68060, 680x0.library emulates the instructions and forwards the
    exceptions.
*/

#include <exec/execbase.h>
#include <proto/exec.h>
#include <proto/dos.h>

/* Shared with trapforward_asm.S */
volatile ULONG trap_vector, trap_count;
volatile UBYTE trap_check_fpu060, trap_fpu_exceptional;

void trap_handler(void);
void divu64_by_zero(void);
void chk2_out_of_bounds(void);
void ftrapeq_true(void);
void ftrapne_false(void);
void fmul_overflow(void);
void fetox_overflow(void);

struct trap_test
{
    const char *name;
    void (*func)(void);
    UWORD needs;        /* AttnFlags bits, any of which the test needs */
    ULONG vector;       /* expected vector, 0 for no trap */
};

#define ANY_FPU (AFF_68881 | AFF_FPU40)

/* The OVFL tests need a 68040 or 68060 FPU: a 68881/68882 takes the
   exception at the next FPU instruction, and keeps it pending until the
   handler clears it in the FPU state frame. */
static const struct trap_test tests[] =
{
    { "64-bit divu.l by zero",            divu64_by_zero,     AFF_68020,  5 },
    { "chk2 out of bounds",               chk2_out_of_bounds, AFF_68020,  6 },
    { "ftrapeq, condition true",          ftrapeq_true,       ANY_FPU,    7 },
    { "ftrapne, condition false",         ftrapne_false,      ANY_FPU,    0 },
    { "fmul overflow with OVFL enabled",  fmul_overflow,      AFF_FPU40, 53 },
    { "fetox overflow with OVFL enabled", fetox_overflow,     AFF_FPU40, 53 },
};

int main(void)
{
    struct Task *me = FindTask(NULL);
    APTR old_trapcode = me->tc_TrapCode;
    UWORD attn = SysBase->AttnFlags;
    int failed = 0, skipped = 0;
    unsigned i;

    trap_check_fpu060 = (attn & AFF_68060) && (attn & AFF_FPU40);

    for (i = 0; i < sizeof(tests) / sizeof(tests[0]); i++)
    {
        const struct trap_test *t = &tests[i];
        ULONG want_count = t->vector ? 1 : 0;

        if (!(attn & t->needs))
        {
            Printf("SKIP %s\n", t->name);
            skipped++;
            continue;
        }

        Printf("%s...\n", t->name);
        Flush(Output());

        trap_vector = trap_count = 0;
        trap_fpu_exceptional = 0;
        me->tc_TrapCode = trap_handler;
        t->func();
        me->tc_TrapCode = old_trapcode;

        if (trap_count != want_count || trap_vector != t->vector)
        {
            Printf("FAIL %s: %lu trap(s), vector %lu, expected %lu trap(s), vector %lu\n",
                t->name, trap_count, trap_vector, want_count, t->vector);
            failed++;
        }
        else if (trap_fpu_exceptional)
        {
            Printf("FAIL %s: FPU state frame left exceptional\n", t->name);
            failed++;
        }
        else
        {
            Printf("PASS %s\n", t->name);
        }
    }

    Printf("%ld failed, %ld skipped\n", (LONG)failed, (LONG)skipped);

    return failed ? RETURN_FAIL : RETURN_OK;
}
