/*
    Copyright (c) 2026, The AROS Development Team. All rights reserved.

    Desc: The PSRAM's boot self-tests: testpsram and psramfirst.

    Run by kernel_startup.c before the shared machine-mode tests
    (kernel_tests.c), when their words are on the command line:

    psramfirst  raises the PSRAM header above the SRAM's, so that the
                shared tests' tasks and stacks are allocated from the
                PSRAM, and shows it with one task's stack address.
    testpsram   allocates a block larger than the free SRAM, so exec has
                to take it from the PSRAM, runs an address pattern
                through it and frees it again.

    A board without PSRAM (or one that failed its check) fails both:
    a missing PSRAM is a failure, not a skip.
*/

#include <exec/execbase.h>
#include <exec/memory.h>
#include <exec/tasks.h>
#include <utility/tagitem.h>
#include <proto/exec.h>

#include "kernel_intern.h"
#include "psram.h"

#define PSRAM_LOW       RP2350_PSRAM_CACHED
#define PSRAM_HIGH      (RP2350_PSRAM_CACHED + APS6404_SIZE)

static int inPSRAM(IPTR start, IPTR size)
{
    return start >= PSRAM_LOW && start + size <= PSRAM_HIGH && start + size > start;
}

static void psramFirstEntry(void)
{
    Wait(0);        /* sleep forever: only its stack matters */
}

/* "psramfirst": PSRAM ahead of SRAM for every later allocation */
static int krnPSRAMFirst(void)
{
    struct TagItem tags[] =
    {
        { TASKTAG_NAME, (IPTR)"PSRAMFirst"     },
        { TASKTAG_PRI,  0                      },
        { TASKTAG_PC,   (IPTR)psramFirstEntry  },
        { TAG_DONE,     0                      }
    };
    struct Task *t;

    if (!__rp2350_mh_psram)
    {
        krnUartPutStr("[psramfirst] FAIL: no PSRAM header\n");
        return 0;
    }

    /* Exec keeps MemList sorted by priority: take the header out and
       put it back in at its new place */
    Forbid();
    Remove(&__rp2350_mh_psram->mh_Node);
    __rp2350_mh_psram->mh_Node.ln_Pri = 10;
    Enqueue(&SysBase->MemList, &__rp2350_mh_psram->mh_Node);
    Permit();

    t = NewCreateTaskA(tags);
    if (!t)
    {
        krnUartPutStr("[psramfirst] FAIL: could not create the task\n");
        return 0;
    }
    krnUartPutStr("[psramfirst] PSRAM header at pri 10, task stack ");
    krnUartPutHex((IPTR)t->tc_SPLower);
    if (!inPSRAM((IPTR)t->tc_SPLower, (IPTR)t->tc_SPUpper - (IPTR)t->tc_SPLower))
    {
        krnUartPutStr(", FAIL: not in the PSRAM\n");
        return 0;
    }
    krnUartPutStr(", in the PSRAM\n");
    return 1;
}

/* Each word's offset XOR key, written all through, then read all
   through; returns the words that differ */
static ULONG psramPass(volatile ULONG *p, ULONG n, ULONG key)
{
    UQUAD t0, t1;
    ULONG i, bad = 0;

    t0 = krnMTimeRead();
    for (i = 0; i < n; i++)
        p[i] = (i * 4) ^ key;
    for (i = 0; i < n; i++)
        if (p[i] != ((i * 4) ^ key))
            bad++;
    t1 = krnMTimeRead();

    krnUartPutStr("[testpsram] key ");
    krnUartPutHex(key);
    krnUartPutStr(": ");
    krnUartPutDec(bad);
    krnUartPutStr(" bad words, ");
    krnUartPutDec((ULONG)((t1 - t0) / 1000));
    krnUartPutStr(" ms\n");
    return bad;
}

/* "testpsram": a block only the PSRAM can hold, pattern-tested and
   given back */
static int krnPSRAMTest(void)
{
    ULONG largest, size, before, after, bad;
    volatile ULONG *p;

    if (!__rp2350_mh_psram)
    {
        krnUartPutStr("[testpsram] FAIL: no PSRAM header\n");
        return 0;
    }

    /*
     * Ask for the largest block less a sixteenth: exec's TLSF allocator
     * rounds a request up to the next of 32 size classes per power of
     * two before it searches (rom/kernel/tlsf.c MAPPING_SEARCH), so a
     * request within a class width of the largest block finds nothing.
     */
    largest = AvailMem(MEMF_ANY | MEMF_LARGEST);
    size = (largest - (largest >> 4)) & ~7UL;
    if (size < (1UL << 20))
    {
        krnUartPutStr("[testpsram] FAIL: largest free block only ");
        krnUartPutDec(largest >> 10);
        krnUartPutStr(" KiB\n");
        return 0;
    }
    before = AvailMem(MEMF_ANY);
    p = AllocMem(size, MEMF_ANY);
    krnUartPutStr("[testpsram] AllocMem(");
    krnUartPutDec(size >> 10);
    krnUartPutStr(" KiB) = ");
    krnUartPutHex((IPTR)p);
    krnUartPutStr("\n");
    if (!p)
    {
        krnUartPutStr("[testpsram] FAIL: no block\n");
        return 0;
    }
    if (!inPSRAM((IPTR)p, size))
    {
        krnUartPutStr("[testpsram] FAIL: block not in the PSRAM\n");
        FreeMem((APTR)p, size);
        return 0;
    }

    bad = psramPass(p, size / sizeof(ULONG), 0xa5a5a5a5UL);
    bad += psramPass(p, size / sizeof(ULONG), 0x5a5a5a5aUL);

    FreeMem((APTR)p, size);
    after = AvailMem(MEMF_ANY);
    if (bad || after != before)
    {
        krnUartPutStr("[testpsram] FAIL: ");
        krnUartPutDec(bad);
        krnUartPutStr(" bad words, free ");
        krnUartPutDec(before);
        krnUartPutStr(" before, ");
        krnUartPutDec(after);
        krnUartPutStr(" after\n");
        return 0;
    }
    krnUartPutStr("[testpsram] PASS - PSRAM block allocated, tested and freed\n");
    return 1;
}

/*
 * Run the PSRAM words on the command line, adding a failed one's bit to
 * *fail; returns how many ran. psramfirst goes first so that testpsram
 * and the shared tests run with the PSRAM preferred. Its task sleeps
 * for good, so testpsram's free-memory figures don't move under it.
 */
int krnPSRAMTests(const char *cmdline, unsigned int *fail)
{
    int ran = 0;

    if (krnArgMatch(cmdline, "psramfirst"))
    {
        ran++;
        if (!krnPSRAMFirst())
            *fail |= FAIL_PSRAMFIRST;
    }
    if (krnArgMatch(cmdline, "testpsram"))
    {
        ran++;
        if (!krnPSRAMTest())
            *fail |= FAIL_PSRAM;
    }
    return ran;
}
