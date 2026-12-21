/*
    Copyright (c) 2026, The AROS Development Team. All rights reserved.

    Desc: Boot self-tests for the machine-mode RISC-V platforms.

    Each test runs when its word is on the kernel command line, as
    riscv64-sbi's testsched and testfpu (whose krnSchedTest and
    krnFpuTest these are adapted from): testsched, testfpu,
    testdisable, testcache, testpreempt. "nomtie" switches the tick
    interrupt off first, a negative control for testpreempt.
    krnArgMatch() is adapted from riscv64-sbi's kernel_startup.c.
*/

#include <inttypes.h>

#include <exec/execbase.h>
#include <exec/memory.h>
#include <exec/tasks.h>
#include <utility/tagitem.h>
#include <aros/kernel.h>
#include <asm/cpu.h>
#include <proto/exec.h>

#include "kernel_intern.h"

#define __KERNEL_NOLIBBASE__
#include <kernel_globals.h>
#include <proto/kernel.h>

#ifndef __riscv_flen
#include "kernel_cpu.h"     /* krnRVHasFPU() */
#endif

/* "nomtie": the tick interrupt is off for the tests */
static int testNoTick;

/* "testsched": a second task signalling the boot task */
static struct Task *bootTask;
static ULONG schedSig;

/* "testfpu": FP computation interleaved across two tasks */
static ULONG fpuTaskSig;
static volatile int fpuTaskOk = -1;

static double fpuChunk(double v, double mul, double add)
{
    int i;
    for (i = 0; i < 1000; i++)
        v = v * mul + add;
    return v;
}

static void fpuTestEntry(void)
{
    double v = 1.0, check = 1.0;
    BYTE sigbit = AllocSignal(-1);
    int round;

    fpuTaskSig = 1UL << sigbit;
    Signal(bootTask, schedSig);          /* ready */

    for (round = 0; round < 4; round++)
    {
        Wait(fpuTaskSig);
        v = fpuChunk(v, 1.0009765625, 0.03125);
        Signal(bootTask, schedSig);
    }

    /* Local recompute - must match the interleaved result exactly */
    for (round = 0; round < 4; round++)
        check = fpuChunk(check, 1.0009765625, 0.03125);

    /* Publish the verdict; the boot task polls it */
    fpuTaskOk = (v == check);
    Wait(0);
}

#ifndef __riscv_flen
/*
 * A build without F on a core with F: the kernel switches the F
 * registers there (kernel_cpu.c), which programs built with F use.
 * Each of two tasks keeps its own pattern in f8-f15 across 16 switches.
 */
#define FREG_ROUNDS     8
#define FREG_PATTERN    0x3f800000UL    /* + the task: 1.0f, 1.0000001f */

static volatile int fregTaskOk = -1;

static void fregLoad(ULONG pat)
{
    asm volatile(
        ".option push\n.option arch, +f\n"
        "fmv.w.x f8, %0\n fmv.w.x f9, %0\n fmv.w.x f10, %0\n fmv.w.x f11, %0\n"
        "fmv.w.x f12, %0\n fmv.w.x f13, %0\n fmv.w.x f14, %0\n fmv.w.x f15, %0\n"
        ".option pop\n"
        : : "r"(pat));
}

/* How many of f8-f15 no longer hold pat */
static int fregCheck(ULONG pat)
{
    ULONG v[8];
    int i, bad = 0;

    asm volatile(
        ".option push\n.option arch, +f\n"
        "fmv.x.w %0, f8\n fmv.x.w %1, f9\n fmv.x.w %2, f10\n fmv.x.w %3, f11\n"
        "fmv.x.w %4, f12\n fmv.x.w %5, f13\n fmv.x.w %6, f14\n fmv.x.w %7, f15\n"
        ".option pop\n"
        : "=r"(v[0]), "=r"(v[1]), "=r"(v[2]), "=r"(v[3]),
          "=r"(v[4]), "=r"(v[5]), "=r"(v[6]), "=r"(v[7]));
    for (i = 0; i < 8; i++)
        if (v[i] != pat)
            bad++;
    return bad;
}

static void fregTestEntry(void)
{
    BYTE sigbit = AllocSignal(-1);
    int round, bad = 0;

    fpuTaskSig = 1UL << sigbit;
    fregLoad(FREG_PATTERN + 1);
    Signal(bootTask, schedSig);          /* ready */

    for (round = 0; round < FREG_ROUNDS; round++)
    {
        Wait(fpuTaskSig);
        bad += fregCheck(FREG_PATTERN + 1);
        Signal(bootTask, schedSig);
    }
    fregTaskOk = (bad == 0);
    Wait(0);
}

/* Called from krnFpuTest() with bootTask and schedSig set up */
static int krnFRegTest(void)
{
    struct TagItem tags[] =
    {
        { TASKTAG_NAME, (IPTR)"FRegTest"       },
        { TASKTAG_PRI,  5                      },
        { TASKTAG_PC,   (IPTR)fregTestEntry    },
        { TAG_DONE,     0                      }
    };
    struct Task *t;
    int round, bad = 0;

    t = NewCreateTaskA(tags);
    if (!t)
    {
        krnUartPutStr("[testfpu] FAIL: could not create the f register task\n");
        return 0;
    }
    Wait(schedSig);                      /* task ready, its pattern loaded */
    fregLoad(FREG_PATTERN);

    for (round = 0; round < FREG_ROUNDS; round++)
    {
        Signal(t, fpuTaskSig);
        Wait(schedSig);
        bad += fregCheck(FREG_PATTERN);
    }
    while (fregTaskOk < 0)
        asm volatile("" ::: "memory");

    if (bad || fregTaskOk != 1)
    {
        krnUartPutStr("[testfpu] FAIL: f registers (boot ");
        krnUartPutDec(bad);
        krnUartPutStr(" lost, task ");
        krnUartPutDec(fregTaskOk);
        krnUartPutStr(")\n");
        return 0;
    }
    krnUartPutStr("[testfpu] f8-f15 kept across 16 switches\n");
    return 1;
}
#endif

static int krnFpuTest(void)
{
    struct TagItem tags[] =
    {
        { TASKTAG_NAME, (IPTR)"FpuTest"        },
        { TASKTAG_PRI,  5                      },
        { TASKTAG_PC,   (IPTR)fpuTestEntry     },
        { TAG_DONE,     0                      }
    };
    struct Task *t;
    double v = 2.0, check = 2.0;
    BYTE sigbit;
    int round, bootOk, ok;

    bootTask = FindTask(NULL);
    sigbit = AllocSignal(-1);
    schedSig = 1UL << sigbit;

    krnUartPutStr("[testfpu] interleaving FP work across two tasks...\n");
    t = NewCreateTaskA(tags);
    if (!t)
    {
        krnUartPutStr("[testfpu] FAIL: could not create the task\n");
        return 0;
    }
    Wait(schedSig);                      /* task ready, fpuTaskSig set */

    for (round = 0; round < 4; round++)
    {
        Signal(t, fpuTaskSig);
        v = fpuChunk(v, 0.9990234375, 0.0625);
        Wait(schedSig);
    }
    /* The higher-priority task owns the CPU until it publishes its
       verdict and sleeps; poll for it */
    while (fpuTaskOk < 0)
        asm volatile("" ::: "memory");

    for (round = 0; round < 4; round++)
        check = fpuChunk(check, 0.9990234375, 0.0625);
    bootOk = (v == check);

    ok = bootOk && fpuTaskOk == 1;
#ifndef __riscv_flen
    /* A soft-float image: the F registers too, if this core has them */
    if (!krnRVHasFPU())
        krnUartPutStr("[testfpu] no F on this core\n");
    else if (ok && !krnFRegTest())
    {
        FreeSignal(sigbit);
        return 0;
    }
#endif
    if (ok)
        krnUartPutStr("[testfpu] PASS - FPU state preserved across switches\n");
    else
    {
        krnUartPutStr("[testfpu] FAIL: boot ");
        krnUartPutDec(bootOk);
        krnUartPutStr(" task ");
        krnUartPutDec(fpuTaskOk);
        krnUartPutStr("\n");
    }
    FreeSignal(sigbit);
    return ok;
}

static void schedTestEntry(void)
{
    krnUartPutStr("[testsched] second task running\n");
    Signal(bootTask, schedSig);
    Wait(0);        /* sleep forever */
}

static int krnSchedTest(void)
{
    struct Task *t;
    BYTE sigbit;
    struct TagItem tags[] =
    {
        { TASKTAG_NAME, (IPTR)"SchedTest"          },
        { TASKTAG_PRI,  5                          },
        { TASKTAG_PC,   (IPTR)schedTestEntry       },
        { TAG_DONE,     0                          }
    };

    bootTask = FindTask(NULL);
    sigbit = AllocSignal(-1);
    schedSig = 1UL << sigbit;

    krnUartPutStr("[testsched] creating second task...\n");
    t = NewCreateTaskA(tags);
    if (!t)
    {
        krnUartPutStr("[testsched] FAIL: could not create the task\n");
        return 0;
    }

    krnUartPutStr("[testsched] waiting for its signal...\n");
    Wait(schedSig);
    krnUartPutStr("[testsched] PASS - signal received, context switching works\n");
    FreeSignal(sigbit);
    return 1;
}

/*
 * "testpreempt": two busy tasks at the boot task's priority, each only
 * counting in a loop - no Wait(), no Signal(), no library call. Each
 * also counts how often it finds the other's counter moved since it
 * last looked: a handover. The boot task spins on mtime meanwhile.
 * Only the quantum running out on the mtimecmp tick can move the CPU
 * between these three, so with the tick off (nomtie) the workers never
 * run at all.
 */
#define PREEMPT_SPIN_TICKS  (MMODE_TIMEBASE_HZ) /* 1 s of mtime */
#define PREEMPT_MIN_HANDOVERS 3

static volatile ULONG pCount[2], pHand[2];
static volatile int pStop;

static void preemptWorker(int me)
{
    int other = 1 - me;
    ULONG last = pCount[other];

    while (!pStop)
    {
        pCount[me]++;
        if (pCount[other] != last)
        {
            last = pCount[other];
            pHand[me]++;
        }
    }
    Wait(0);
}

static void preemptEntryA(void) { preemptWorker(0); }
static void preemptEntryB(void) { preemptWorker(1); }

static int krnPreemptTest(void)
{
    struct Task *me = FindTask(NULL);
    LONG pri = me->tc_Node.ln_Pri;
    struct TagItem tagsA[] =
    {
        { TASKTAG_NAME, (IPTR)"PreemptA"    },
        { TASKTAG_PRI,  pri                 },
        { TASKTAG_PC,   (IPTR)preemptEntryA },
        { TAG_DONE,     0                   }
    };
    struct TagItem tagsB[] =
    {
        { TASKTAG_NAME, (IPTR)"PreemptB"    },
        { TASKTAG_PRI,  pri                 },
        { TASKTAG_PC,   (IPTR)preemptEntryB },
        { TAG_DONE,     0                   }
    };
    uint32_t ticks0 = __timer_ticks;
    uint64_t start, now;
    ULONG boot = 0;
    int ok;

    krnUartPutStr("[testpreempt] two busy tasks at priority ");
    krnUartPutDec((ULONG)pri);
    krnUartPutStr(", 1 s of mtime...\n");

    pStop = 0;
    if (!NewCreateTaskA(tagsA) || !NewCreateTaskA(tagsB))
    {
        krnUartPutStr("[testpreempt] FAIL: could not create the tasks\n");
        return 0;
    }

    start = krnReadTime();
    do
    {
        boot++;
        now = krnReadTime();
    } while ((now - start) < PREEMPT_SPIN_TICKS);
    pStop = 1;

    krnUartPutStr("[testpreempt] ticks ");
    krnUartPutDec(__timer_ticks - ticks0);
    krnUartPutStr(", counts A ");
    krnUartPutDec(pCount[0]);
    krnUartPutStr(" B ");
    krnUartPutDec(pCount[1]);
    krnUartPutStr(" boot ");
    krnUartPutDec(boot);
    krnUartPutStr(", handovers A ");
    krnUartPutDec(pHand[0]);
    krnUartPutStr(" B ");
    krnUartPutDec(pHand[1]);
    krnUartPutStr("\n");

    ok = pCount[0] && pCount[1] &&
         pHand[0] >= PREEMPT_MIN_HANDOVERS && pHand[1] >= PREEMPT_MIN_HANDOVERS;
    krnUartPutStr(ok ? "[testpreempt] PASS - the tick preempts busy tasks\n"
                     : "[testpreempt] FAIL\n");
    return ok;
}

/*
 * "testdisable": exec's Disable() must hold the tick off - it reaches
 * the CPU through riscv-all's KrnCli()/KrnSti() - and Enable() must
 * let it through again. 100 ms of mtime each way.
 */
static int krnDisableTest(void)
{
    uint32_t t0, t1, t2;
    uint64_t start;
    int ok;

    if (testNoTick)
    {
        krnUartPutStr("[testdisable] SKIP - no tick (nomtie)\n");
        return 1;
    }

    Disable();
    t0 = __timer_ticks;
    start = krnReadTime();
    while ((krnReadTime() - start) < MMODE_TIMEBASE_HZ / 10)
        ;
    t1 = __timer_ticks;
    Enable();

    start = krnReadTime();
    while ((krnReadTime() - start) < MMODE_TIMEBASE_HZ / 10)
        ;
    t2 = __timer_ticks;

    krnUartPutStr("[testdisable] ticks while disabled ");
    krnUartPutDec(t1 - t0);
    krnUartPutStr(", after Enable() ");
    krnUartPutDec(t2 - t1);
    krnUartPutStr("\n");

    ok = (t1 == t0) && (t2 - t1) >= 5;
    krnUartPutStr(ok ? "[testdisable] PASS - Disable() masks the tick\n"
                     : "[testdisable] FAIL\n");
    return ok;
}

/*
 * "testcache": code written to RAM runs after CacheClearU(), and a patch
 * to it runs after CacheClearE(CACRF_ClearI). QEMU notices code written
 * to memory by itself, so this can't catch a missing flush; it runs the
 * platform's fence.i, which traps without Zifencei. exec suspends a
 * crashed task that has no requester (the boot task here), so the
 * handler below takes that trap itself and the test counts it.
 */
#define RV_ADDI_A0_ZERO(imm)    (((ULONG)(imm) << 20) | 0x00000513)
#define RV_RET                  0x00008067
#define RV_FENCE_I              0x0000100f

/*
 * Counts and steps over an illegal fence.i; any other illegal
 * instruction is declined, so exec still gets it. Read as two halves:
 * with C, a 32-bit instruction may sit on a 2-byte boundary.
 */
static int krnCacheTestCount(void *ctx, void *data, void *data2)
{
    struct ExceptionContext *regs = ctx;
    volatile UWORD *insn = (volatile UWORD *)regs->pc;

    if ((insn[0] | ((ULONG)insn[1] << 16)) != RV_FENCE_I)
        return 0;
    (*(volatile uint32_t *)data)++;
    regs->pc += 4;
    return 1;
}

static int krnCacheTest(void)
{
    volatile ULONG *code = AllocMem(2 * sizeof(ULONG), MEMF_ANY);
    int (*fn)(void);
    int r1, r2, ok;
    volatile uint32_t traps = 0;
    void *exh = KrnAddExceptionHandler(2, krnCacheTestCount, (void *)&traps, NULL);

    if (!code)
    {
        krnUartPutStr("[testcache] FAIL: no memory\n");
        return 0;
    }
    fn = (int (*)(void))code;

    code[0] = RV_ADDI_A0_ZERO(42);
    code[1] = RV_RET;
    CacheClearU();
    r1 = fn();

    code[0] = RV_ADDI_A0_ZERO(43);
    CacheClearE((APTR)code, 2 * sizeof(ULONG), CACRF_ClearI);
    r2 = fn();

    FreeMem((APTR)code, 2 * sizeof(ULONG));
    if (exh)
        KrnRemExceptionHandler(exh);

    krnUartPutStr("[testcache] code in RAM returned ");
    krnUartPutDec(r1);
    krnUartPutStr(", patched ");
    krnUartPutDec(r2);
    krnUartPutStr(", exceptions ");
    krnUartPutDec(traps);
    krnUartPutStr("\n");

    ok = (r1 == 42) && (r2 == 43) && (traps == 0);
    krnUartPutStr(ok ? "[testcache] PASS - CacheClearU/E make stores runnable\n"
                     : "[testcache] FAIL\n");
    return ok;
}

/* ---------------------------------------------------------------- */

/*
 * Is word present in the command line? Matched on whole words so that
 * "testsched" does not also fire on "notestsched".
 */
int krnArgMatch(const char *args, const char *word)
{
    const char *s;

    for (s = args; *s; s++)
    {
        const char *a = s, *w = word;

        if (s != args && s[-1] != ' ')
            continue;
        while (*w && *a == *w)
        {
            a++;
            w++;
        }
        if (!*w && (!*a || *a == ' '))
            return 1;
    }
    return 0;
}

/*
 * Exec smoke test through the LVO table, run by the boot code once
 * InitCode(RTF_COLDSTART) returns: the boot task, a 64 KiB allocation,
 * free memory and utility.library. Sets FAIL_EXEC in *fail if any is
 * missing.
 */
void krnExecSmokeTest(unsigned int *fail)
{
    struct Task *me = FindTask(NULL);
    struct Library *ub;
    APTR mem;

    krnUartPutStr("exec:      ThisTask = ");
    krnUartPutStr((me && me->tc_Node.ln_Name) ? me->tc_Node.ln_Name
                                              : "(unnamed)");
    krnUartPutStr("\n");

    mem = AllocMem(64 << 10, MEMF_ANY | MEMF_CLEAR);
    krnUartPutStr("exec:      AllocMem(64K) = ");
    krnUartPutHex((IPTR)mem);
    krnUartPutStr("\n");
    if (mem)
        FreeMem(mem, 64 << 10);

    krnUartPutStr("exec:      AvailMem(MEMF_ANY) = ");
    krnUartPutDec(AvailMem(MEMF_ANY) >> 10);
    krnUartPutStr(" KiB free, largest ");
    krnUartPutDec(AvailMem(MEMF_ANY | MEMF_LARGEST) >> 10);
    krnUartPutStr(" KiB\n");

    ub = OpenLibrary("utility.library", 0);
    krnUartPutStr("exec:      OpenLibrary(utility) = ");
    krnUartPutHex((IPTR)ub);
    if (ub)
    {
        krnUartPutStr(" v");
        krnUartPutDec(ub->lib_Version);
        CloseLibrary(ub);
    }
    krnUartPutStr("\n");
    if (!me || !mem || !ub)
        *fail |= FAIL_EXEC;
}

/*
 * Run the tests whose words are on the command line, in a fixed order,
 * adding a failed test's bit to *fail. Returns how many ran.
 */
int krnRunTests(const char *cmdline, unsigned int *fail)
{
    static const struct
    {
        const char *word;
        int (*test)(void);
        unsigned int bit;
    } tests[] =
    {
        { "testsched",   krnSchedTest,   FAIL_SCHED   },
        { "testfpu",     krnFpuTest,     FAIL_FPU     },
        { "testdisable", krnDisableTest, FAIL_DISABLE },
        { "testcache",   krnCacheTest,   FAIL_CACHE   },
        { "testpreempt", krnPreemptTest, FAIL_PREEMPT },
    };
    unsigned int i;
    int ran = 0;

    if (krnArgMatch(cmdline, "nomtie"))
    {
        csr_clear(mie, MIE_MTIE);
        testNoTick = 1;
        krnUartPutStr("[tests] tick interrupt off (nomtie)\n");
    }

    for (i = 0; i < sizeof(tests) / sizeof(tests[0]); i++)
    {
        if (!krnArgMatch(cmdline, tests[i].word))
            continue;
        ran++;
        if (!tests[i].test())
            *fail |= tests[i].bit;
    }
    return ran;
}
