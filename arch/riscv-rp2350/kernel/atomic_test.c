/*
    Copyright (c) 2026, The AROS Development Team. All rights reserved.

    Desc: testatomic: the atomic builtins in a build without the A
    extension.

    The kernel and everything else for this target is built without
    the A extension, so gcc turns each atomic read-modify-write, and
    each 64-bit atomic load or store, into a call to libriscvatomic
    (arch/riscv-native/mmode/atomic), which does the operation with
    interrupts off. Run by kernel_startup.c when its word is on the
    command line:

    testatomic  checks the result of a sample of the forms gcc calls
                out to (fetch-op, op-fetch, exchange, compare-exchange,
                the 64-bit load, test-and-set and two __sync forms),
                that the 1- and 2-byte forms leave the bytes around them
                alone, and that a failed compare-exchange hands back
                the value it found; then the boot task and two tasks at
                its priority add to one 32-bit and one 64-bit counter
                for 1 s of mtime while the tick preempts them, and no
                update may be lost. All of it runs on words in the SRAM,
                then again on a block in the PSRAM, memory that takes no
                AMO; without PSRAM it fails, as testpsram does.
*/

#include <exec/execbase.h>
#include <exec/tasks.h>
#include <utility/tagitem.h>
#include <proto/exec.h>

#include "kernel_intern.h"
#include "psram.h"

#define ATOMIC_SPIN_TICKS       (MMODE_TIMEBASE_HZ)     /* 1 s of mtime */
#define ATOMIC_MIN_HANDOVERS    3
#define ATOMIC_C64_START        0xffffff00ULL           /* carries into the high word */
#define AW_PATTERN              0x8877665544332211ULL

/* The words the operations work on */
struct atomicArea
{
    union
    {
        UQUAD   q;
        UWORD   w[4];
        UBYTE   b[8];
    } aw;                       /* byte 2, or the halfword at bytes 2-3,
                                   of a pattern */
    ULONG       l;
    UQUAD       q;
    ULONG       c32;            /* the race's counters */
    UQUAD       c64;
};

static struct atomicArea sramArea;

static int atomicFailed;

static void atomicCheck(int ok, const char *where, const char *what)
{
    if (ok)
        return;
    atomicFailed = 1;
    krnUartPutStr("[testatomic] FAIL (");
    krnUartPutStr(where);
    krnUartPutStr("): ");
    krnUartPutStr(what);
    krnUartPutStr("\n");
}

/* The bytes of the pattern word outside [first, first + count) kept
   their value */
static int awOthers(const volatile struct atomicArea *a, int first, int count)
{
    union { UQUAD q; UBYTE b[8]; } p = { AW_PATTERN };
    int i;

    for (i = 0; i < 8; i++)
        if ((i < first || i >= first + count) && a->aw.b[i] != p.b[i])
            return 0;
    return 1;
}

static void atomicForms(volatile struct atomicArea *a, const char *where)
{
    ULONG el;
    UQUAD eq;
    UBYTE eb;
    int set1, set2;

    a->aw.q = AW_PATTERN;
    atomicCheck(__atomic_fetch_add(&a->aw.b[2], 0xf0, __ATOMIC_SEQ_CST) == 0x33
                && a->aw.b[2] == 0x23 && awOthers(a, 2, 1), where, "fetch_add 1 byte");
    a->aw.q = AW_PATTERN;
    atomicCheck(__atomic_exchange_n(&a->aw.w[1], 0xabcd, __ATOMIC_SEQ_CST) == 0x4433
                && a->aw.w[1] == 0xabcd && awOthers(a, 2, 2), where, "exchange 2 bytes");
    a->aw.q = AW_PATTERN;
    eb = 0x33;
    atomicCheck(__atomic_compare_exchange_n(&a->aw.b[2], &eb, 0x99, 0,
                                            __ATOMIC_SEQ_CST, __ATOMIC_RELAXED)
                && a->aw.b[2] == 0x99 && awOthers(a, 2, 1), where, "compare_exchange 1 byte");
    a->aw.q = AW_PATTERN;
    atomicCheck(__sync_fetch_and_or(&a->aw.w[1], 0x0f0f) == 0x4433
                && a->aw.w[1] == 0x4f3f && awOthers(a, 2, 2), where, "__sync_fetch_and_or 2 bytes");

    a->l = 5;
    atomicCheck(__atomic_add_fetch(&a->l, 3, __ATOMIC_RELAXED) == 8 && a->l == 8,
                where, "add_fetch 4 bytes");
    el = 7;
    atomicCheck(!__atomic_compare_exchange_n(&a->l, &el, 1, 0, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST)
                && el == 8 && a->l == 8, where, "failed compare_exchange 4 bytes hands back the value");
    atomicCheck(__sync_val_compare_and_swap(&a->l, 8, 9) == 8 && a->l == 9,
                where, "__sync_val_compare_and_swap 4 bytes");
    atomicCheck(__atomic_fetch_nand(&a->l, 0xff, __ATOMIC_RELAXED) == 9 && a->l == ~(ULONG)9,
                where, "fetch_nand 4 bytes");

    a->q = 0xfffffffeULL;
    atomicCheck(__atomic_fetch_add(&a->q, 3, __ATOMIC_SEQ_CST) == 0xfffffffeULL
                && a->q == 0x100000001ULL, where, "fetch_add 8 bytes carries");
    eq = 1;
    atomicCheck(!__atomic_compare_exchange_n(&a->q, &eq, 0, 1, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)
                && eq == 0x100000001ULL, where, "failed compare_exchange 8 bytes hands back the value");
    atomicCheck(__atomic_load_n(&a->q, __ATOMIC_ACQUIRE) == 0x100000001ULL, where, "load 8 bytes");

    a->aw.q = AW_PATTERN;
    a->aw.b[2] = 0;
    set1 = __atomic_test_and_set(&a->aw.b[2], __ATOMIC_SEQ_CST);
    set2 = __atomic_test_and_set(&a->aw.b[2], __ATOMIC_SEQ_CST);
    atomicCheck(!set1 && set2 && awOthers(a, 2, 1), where, "test_and_set");
}

/* The race: every add is also counted by its task, so the area's
   counters must equal the sums */
static volatile struct atomicArea *raceArea;
static volatile ULONG n[3], hand[3], done[2];
static volatile int stop;
static volatile int last;

static void raceStep(int me)
{
    __atomic_fetch_add(&raceArea->c32, 1, __ATOMIC_RELAXED);
    __atomic_fetch_add(&raceArea->c64, 1, __ATOMIC_SEQ_CST);
    n[me]++;
    if (last != me)
    {
        last = me;
        hand[me]++;
    }
}

static void raceWorker(int me)
{
    while (!stop)
        raceStep(me);
    done[me] = 1;
    Wait(0);
}

static void raceEntryA(void) { raceWorker(0); }
static void raceEntryB(void) { raceWorker(1); }

static void atomicRace(volatile struct atomicArea *a, const char *where)
{
    struct Task *me = FindTask(NULL);
    LONG pri = me->tc_Node.ln_Pri;
    struct TagItem tagsA[] =
    {
        { TASKTAG_NAME, (IPTR)"AtomicA"     },
        { TASKTAG_PRI,  pri                 },
        { TASKTAG_PC,   (IPTR)raceEntryA    },
        { TAG_DONE,     0                   }
    };
    struct TagItem tagsB[] =
    {
        { TASKTAG_NAME, (IPTR)"AtomicB"     },
        { TASKTAG_PRI,  pri                 },
        { TASKTAG_PC,   (IPTR)raceEntryB    },
        { TAG_DONE,     0                   }
    };
    struct Task *ta, *tb;
    uint32_t ticks0 = __timer_ticks;
    uint64_t start;
    ULONG sum;
    int i;

    a->c32 = 0;
    a->c64 = ATOMIC_C64_START;
    raceArea = a;
    for (i = 0; i < 3; i++)
        n[i] = hand[i] = 0;
    done[0] = done[1] = 0;
    stop = 0;
    last = 2;
    ta = NewCreateTaskA(tagsA);
    tb = ta ? NewCreateTaskA(tagsB) : NULL;
    if (!tb)
    {
        if (ta)
            RemTask(ta);
        atomicCheck(0, where, "could not create the tasks");
        return;
    }

    start = krnReadTime();
    while ((krnReadTime() - start) < ATOMIC_SPIN_TICKS)
        raceStep(2);
    stop = 1;
    /* The workers finish their step on their next quantum */
    start = krnReadTime();
    while (!(done[0] && done[1]) && (krnReadTime() - start) < ATOMIC_SPIN_TICKS)
        ;
    /* Remove the workers, stopped or not, which frees their stacks */
    RemTask(ta);
    RemTask(tb);

    sum = n[0] + n[1] + n[2];
    krnUartPutStr("[testatomic] ");
    krnUartPutStr(where);
    krnUartPutStr(": ticks ");
    krnUartPutDec(__timer_ticks - ticks0);
    krnUartPutStr(", adds A ");
    krnUartPutDec(n[0]);
    krnUartPutStr(" B ");
    krnUartPutDec(n[1]);
    krnUartPutStr(" boot ");
    krnUartPutDec(n[2]);
    krnUartPutStr(", handovers ");
    krnUartPutDec(hand[0] + hand[1] + hand[2]);
    krnUartPutStr(", c32 ");
    krnUartPutDec(a->c32);
    krnUartPutStr(", c64 ");
    krnUartPutHex64(a->c64);
    krnUartPutStr("\n");

    atomicCheck(done[0] && done[1], where, "the tasks did not stop");
    atomicCheck(hand[0] >= ATOMIC_MIN_HANDOVERS && hand[1] >= ATOMIC_MIN_HANDOVERS
                && hand[2] >= ATOMIC_MIN_HANDOVERS, where, "too few handovers");
    atomicCheck(a->c32 == sum, where, "32-bit counter lost an update");
    atomicCheck(a->c64 == ATOMIC_C64_START + sum, where, "64-bit counter lost an update");
}

static void atomicIn(volatile struct atomicArea *a, const char *where)
{
    krnUartPutStr("[testatomic] ");
    krnUartPutStr(where);
    krnUartPutStr(" words at ");
    krnUartPutHex((uint32_t)(IPTR)a);
    krnUartPutStr("\n");
    atomicForms(a, where);
    atomicRace(a, where);
}

/* A block from the PSRAM: its header goes ahead of the SRAM's for this
   one AllocMem */
static struct atomicArea *psramArea(void)
{
    struct MemHeader *mh = __rp2350_mh_psram;
    struct atomicArea *a;
    BYTE pri;

    Forbid();
    pri = mh->mh_Node.ln_Pri;
    Remove(&mh->mh_Node);
    mh->mh_Node.ln_Pri = 127;
    Enqueue(&SysBase->MemList, &mh->mh_Node);
    a = AllocMem(sizeof(*a), MEMF_ANY | MEMF_CLEAR);
    Remove(&mh->mh_Node);
    mh->mh_Node.ln_Pri = pri;
    Enqueue(&SysBase->MemList, &mh->mh_Node);
    Permit();

    if (a && ((APTR)a < mh->mh_Lower || (APTR)(a + 1) > mh->mh_Upper))
    {
        FreeMem(a, sizeof(*a));
        a = NULL;
    }
    return a;
}

static int krnAtomicTest(void)
{
    atomicFailed = 0;
    atomicIn(&sramArea, "SRAM");
    if (__rp2350_mh_psram)
    {
        struct atomicArea *pa = psramArea();

        atomicCheck(pa != NULL, "PSRAM", "no block from the PSRAM");
        if (pa)
        {
            atomicIn(pa, "PSRAM");
            FreeMem(pa, sizeof(*pa));
        }
    }
    else
        atomicCheck(0, "PSRAM", "no PSRAM header");
    krnUartPutStr(atomicFailed ? "[testatomic] FAIL\n"
                               : "[testatomic] PASS - atomic builtins without the A extension\n");
    return !atomicFailed;
}

int krnAtomicTests(const char *cmdline, unsigned int *fail)
{
    if (!krnArgMatch(cmdline, "testatomic"))
        return 0;
    if (!krnAtomicTest())
        *fail |= FAIL_ATOMIC;
    return 1;
}
