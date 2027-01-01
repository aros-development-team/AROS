/*
    Copyright (c) 2026, The AROS Development Team. All rights reserved.

    Desc: The interrupt controller's boot self-tests: testirq and
          testuartrx.

    Run by kernel_startup.c after the PSRAM's tests, when their words
    are on the command line.

    testirq uses the spare lines 46-51, which have no device behind
    them, and raises them through meifa, the controller's force-pending
    array:

    1  a handler is called once, with its two data arguments; the line
       is enabled while it has a handler, and the force bit is gone
    2  nothing is delivered under Disable(), and it is after Enable()
    3  two handlers on one line both run, and two lines raised together
       are served in one trap
    4  a trap that clears meicontext.mreteirq (what any other trap taken
       inside an external interrupt's trap does) loses no later one
    5  removing a line's last handler disables the line
    6  a handler's Signal() runs the woken task on the way out of the trap
    7  a soft interrupt Cause()d by a handler, running past a tick, still
       takes interrupts, and so does everything after it
    8  a line raised 70000 times in a row is throttled once and enabled
       again by a later tick; none of its interrupts is lost
    9  while a line keeps coming back, the interrupted code still runs
       between its throttled bursts
    10 a throttled line whose last handler is removed stays disabled
       after the ticks
    11 a storming line is throttled even when a lower line, which the
       controller serves first, comes between its calls

    After each case meicontext is set back to idle here, so that one
    case's failure cannot mask the cases after it.

    testuartrx needs the host on the other end of UART0: for each
    "[uartrx] send <T> <n>" line it prints, the host sends n bytes,
    byte i being 0x21 + ((i + T) % 94) with T the letter's code. Before
    each prompt the receive path is drained, so every phase starts
    empty:

    A  1 byte, not read: the receive interrupt delivers it to the ring
       (a lone byte raises only the receive timeout), then it reads back
    B  200 bytes, more than the FIFO holds, not read for 500 ms: all
       come back in order, none dropped or in error
    C  8 bytes under Disable(), read by polling: the console still
       reads with interrupts off, past the ring
    D  300 bytes, more than the ring holds, not read for 500 ms: the
       first 256 come back, the rest are counted as dropped
    E  1 byte after D: the line is not stuck
*/

#include <aros/asmcall.h>
#include <exec/execbase.h>
#include <exec/interrupts.h>
#include <exec/tasks.h>
#include <utility/tagitem.h>
#include <asm/cpu.h>
#include <proto/exec.h>

#include "kernel_intern.h"

#define __KERNEL_NOLIBBASE__
#include <kernel_base.h>
#include <kernel_globals.h>
#include <proto/kernel.h>

#define LINE_A          (RP2350_IRQ_SPARE0 + 0)         /* 46 */
#define LINE_B          (RP2350_IRQ_SPARE0 + 1)         /* 47 */
#define LINE_C          (RP2350_IRQ_SPARE0 + 2)         /* 48 */
#define LINE_S          (RP2350_IRQ_SPARE0 + 3)         /* 49 */
#define LINE_D          (RP2350_IRQ_SPARE0 + 4)         /* 50 */
#define LINE_E          (RP2350_IRQ_SPARE0 + 5)         /* 51 */

#define WAIT_US         10000   /* for an expected call */
#define QUIET_US        1000    /* to see that nothing more comes */

/* ---------------------------------------------------------------- */
/* The controller's arrays, one line at a time                       */

static void krnXh3irqForce(ULONG irq)
{
    csr_set(RP2350_CSR_MEIFA, RP2350_IRQ_WINDOW_BIT(irq));
}

static void krnXh3irqUnforce(ULONG irq)
{
    csr_clear(RP2350_CSR_MEIFA, RP2350_IRQ_WINDOW_BIT(irq));
}

/* A window read writes the window's index with the same instruction:
   a plain csrr would read window 0 whatever the line */
static ULONG krnXh3irqEnabled(ULONG irq)
{
    unsigned long v, w = irq / 16;

    asm volatile("csrrs %0, " rv_csr_name(RP2350_CSR_MEIEA) ", %1"
                 : "=r"(v) : "r"(w) : "memory");
    return (v >> (16 + irq % 16)) & 1;
}

static ULONG krnXh3irqForced(ULONG irq)
{
    unsigned long v, w = irq / 16;

    asm volatile("csrrs %0, " rv_csr_name(RP2350_CSR_MEIFA) ", %1"
                 : "=r"(v) : "r"(w) : "memory");
    return (v >> (16 + irq % 16)) & 1;
}

static void meicontextIdle(void)
{
    csr_write(RP2350_CSR_MEICONTEXT, RP2350_MEICONTEXT_IDLE);
}

/* ---------------------------------------------------------------- */
/* Waiting by mtime                                                  */

static void spinUs(ULONG us)
{
    UQUAD t0 = krnMTimeRead();

    while (krnMTimeRead() - t0 < us)
        ;
}

/* Until *count reaches want, for at most us microseconds */
static int waitCount(const volatile ULONG *count, ULONG want, ULONG us)
{
    UQUAD t0 = krnMTimeRead();

    while (*count < want)
        if (krnMTimeRead() - t0 >= us)
            return 0;
    return 1;
}

/* ---------------------------------------------------------------- */
/* Handlers                                                          */

static volatile ULONG callsA;
static void *volatile dataA1, *volatile dataA2;

static void handlerA(void *d1, void *d2)
{
    callsA++;
    dataA1 = d1;
    dataA2 = d2;
}

/* Counts into the ULONG its first argument points to */
static void countHandler(void *count, void *unused)
{
    (void)unused;
    (*(volatile ULONG *)count)++;
}

/* Case 4: the first call leaves meicontext as a nested trap would */
static volatile ULONG callsC;

static void handlerC(void *d1, void *d2)
{
    (void)d1; (void)d2;
    if (callsC++ == 0)
        csr_clear(RP2350_CSR_MEICONTEXT, RP2350_MEICONTEXT_MRETEIRQ);
}

/* Case 6: a task that waits for the handler's signal */
static struct Task *volatile wakeTask;
static volatile ULONG wakeSig, wakeCount;

static void wakeEntry(void)
{
    BYTE sigbit = AllocSignal(-1);

    if (sigbit >= 0)
        wakeSig = 1UL << sigbit;
    for (;;)
    {
        Wait(wakeSig);      /* 0 (no signal): sleeps for good */
        wakeCount++;
    }
}

static void signalHandler(void *d1, void *d2)
{
    (void)d1; (void)d2;
    Signal(wakeTask, wakeSig);
}

/* Case 7: a soft interrupt that runs past a tick and raises LINE_E */
static volatile ULONG callsE, softDone, callsEInSoft;
static struct Interrupt softInt;

static AROS_INTH1(softCode, APTR, unused)
{
    AROS_INTFUNC_INIT

    ULONG before;

    (void)unused;
    spinUs(15000);              /* longer than the 10 ms tick */
    before = callsE;
    krnXh3irqForce(LINE_E);
    waitCount(&callsE, before + 1, WAIT_US);
    callsEInSoft = callsE - before;
    softDone = 1;

    return 0;

    AROS_INTFUNC_EXIT
}

static void causeHandler(void *d1, void *d2)
{
    (void)d1; (void)d2;
    Cause(&softInt);
}

/* Case 8: raises its own line again on each of its first STORM_K - 1
   calls, more than the hook serves of one line in one call */
#define STORM_K         70000
static volatile ULONG callsS;

static void stormHandler(void *d1, void *d2)
{
    (void)d1; (void)d2;
    if (++callsS < STORM_K)
        krnXh3irqForce(LINE_S);
}

/* Cases 9 and 10: raises its own line again until the interrupted code
   has run; after STUCK_CAP throttles or STUCK_CALLS calls (more than
   STUCK_CAP throttled runs) it gives up, so the case ends even if the
   line is never throttled */
#define STUCK_CAP       4
#define STUCK_CALLS     300000
static volatile ULONG callsT, stuckStop, stuckBase;

static void stuckHandler(void *d1, void *d2)
{
    (void)d1; (void)d2;
    callsT++;
    if (!stuckStop && callsT < STUCK_CALLS &&
        __rp2350_irq_throttles - stuckBase < STUCK_CAP)
        krnXh3irqForce(LINE_S);
}

/* Case 11: as case 8 on LINE_E, and every MIX_EVERY-th call also
   raises LINE_A */
#define MIX_EVERY       1000
static volatile ULONG callsM, callsMA;

static void mixHandler(void *d1, void *d2)
{
    (void)d1; (void)d2;
    if (++callsM < STORM_K)
    {
        krnXh3irqForce(LINE_E);
        if (callsM % MIX_EVERY == 0)
            krnXh3irqForce(LINE_A);
    }
}

static void mixAHandler(void *d1, void *d2)
{
    (void)d1; (void)d2;
    callsMA++;
}

/* ---------------------------------------------------------------- */

static int verdict(int n, const char *why)
{
    krnUartPutStr("testirq: ");
    krnUartPutDec(n);
    if (why)
    {
        krnUartPutStr(" FAIL ");
        krnUartPutStr(why);
        krnUartPutStr("\n");
    }
    else
        krnUartPutStr(" ok\n");
    meicontextIdle();
    return why == NULL;
}

static int krnIRQTest(void)
{
    void *hA, *hA2 = NULL, *h;
    volatile ULONG cntA2 = 0, cntB = 0;
    ULONG c0, c1;
    const char *why;
    int ok = 1;

    /* 1: one call, both arguments; enabled while handled */
    hA = KrnAddIRQHandler(LINE_A, handlerA, (void *)0x46a, (void *)0x46b);
    why = NULL;
    if (!hA)
        why = "no handle";
    else
    {
        c0 = callsA;
        krnXh3irqForce(LINE_A);
        if (!waitCount(&callsA, c0 + 1, WAIT_US))
            why = "no call";
        else
        {
            spinUs(QUIET_US);
            if (callsA != c0 + 1)
                why = "called more than once";
            else if (dataA1 != (void *)0x46a || dataA2 != (void *)0x46b)
                why = "wrong data arguments";
            else if (krnXh3irqForced(LINE_A))
                why = "force bit still set";
            else if (!krnXh3irqEnabled(LINE_A))
                why = "line not enabled";
        }
    }
    ok &= verdict(1, why);
    krnXh3irqUnforce(LINE_A);

    /* 2: held off by Disable(), delivered by Enable() */
    why = NULL;
    c0 = callsA;
    Disable();
    krnXh3irqForce(LINE_A);
    spinUs(QUIET_US);
    c1 = callsA;
    Enable();
    if (c1 != c0)
        why = "called under Disable()";
    else if (!waitCount(&callsA, c0 + 1, WAIT_US))
        why = "no call after Enable()";
    ok &= verdict(2, why);
    krnXh3irqUnforce(LINE_A);

    /* 3: two handlers on one line; two lines in one trap */
    why = NULL;
    hA2 = KrnAddIRQHandler(LINE_A, countHandler, (void *)&cntA2, NULL);
    h = KrnAddIRQHandler(LINE_B, countHandler, (void *)&cntB, NULL);
    if (!hA2 || !h)
        why = "no handle";
    else
    {
        c0 = callsA;
        c1 = cntA2;
        krnXh3irqForce(LINE_A);
        if (!waitCount(&callsA, c0 + 1, WAIT_US) || !waitCount(&cntA2, c1 + 1, WAIT_US))
            why = "not both handlers ran";
        else
        {
            ULONG t0, nA, nB;

            spinUs(QUIET_US);
            c0 = callsA;
            c1 = cntA2;
            nA = __rp2350_irq_counts[LINE_A];
            nB = __rp2350_irq_counts[LINE_B];
            Disable();
            krnXh3irqForce(LINE_A);
            krnXh3irqForce(LINE_B);
            t0 = __rp2350_irq_traps;
            Enable();
            waitCount(&cntB, 1, WAIT_US);
            spinUs(QUIET_US);
            if (callsA != c0 + 1 || cntA2 != c1 + 1 || cntB != 1)
                why = "lines not served";
            else if (__rp2350_irq_counts[LINE_A] != nA + 1 ||
                     __rp2350_irq_counts[LINE_B] != nB + 1)
                why = "delivery counts wrong";
            else if (__rp2350_irq_traps != t0 + 1)
                why = "two lines took more than one trap";
        }
    }
    ok &= verdict(3, why);
    if (h)
        KrnRemIRQHandler(h);
    krnXh3irqUnforce(LINE_A);
    krnXh3irqUnforce(LINE_B);

    /* 4: a cleared mreteirq loses nothing */
    why = NULL;
    callsC = 0;
    h = KrnAddIRQHandler(LINE_C, handlerC, NULL, NULL);
    if (!h)
        why = "no handle";
    else
    {
        krnXh3irqForce(LINE_C);
        if (!waitCount(&callsC, 1, WAIT_US))
            why = "first call missing";
        else
        {
            krnXh3irqForce(LINE_C);
            if (!waitCount(&callsC, 2, WAIT_US))
                why = "second call lost";
        }
    }
    ok &= verdict(4, why);
    spinUs(QUIET_US);
    if (h)
        KrnRemIRQHandler(h);
    krnXh3irqUnforce(LINE_C);

    /* 5: the last handler gone, the line is disabled */
    why = NULL;
    if (hA)
        KrnRemIRQHandler(hA);
    if (hA2)
        KrnRemIRQHandler(hA2);
    c0 = callsA;
    c1 = cntA2;
    if (krnXh3irqEnabled(LINE_A))
        why = "line still enabled";
    else
    {
        krnXh3irqForce(LINE_A);
        spinUs(QUIET_US);
        if (callsA != c0 || cntA2 != c1)
            why = "called after removal";
    }
    krnXh3irqUnforce(LINE_A);
    ok &= verdict(5, why);

    /* 6: the woken task runs before the forcing code goes on */
    why = NULL;
    {
        struct TagItem tags[] =
        {
            { TASKTAG_NAME, (IPTR)"IRQWake"   },
            { TASKTAG_PRI,  5                 },
            { TASKTAG_PC,   (IPTR)wakeEntry   },
            { TAG_DONE,     0                 }
        };

        wakeTask = NewCreateTaskA(tags);
        /* It runs at once (above the boot task) and allocates its signal */
        if (wakeTask)
        {
            UQUAD w0 = krnMTimeRead();

            while (!wakeSig && krnMTimeRead() - w0 < 2 * WAIT_US)
                ;
        }
    }
    h = NULL;
    if (!wakeTask || !wakeSig)
        why = "no task or signal";
    else if (!(h = KrnAddIRQHandler(LINE_D, signalHandler, NULL, NULL)))
        why = "no handle";
    else
    {
        c0 = wakeCount;
        krnXh3irqForce(LINE_D);
        /* Far less than the 10 ms tick: woken on the way out of the
           trap, not by the next tick */
        if (!waitCount(&wakeCount, c0 + 1, 100))
            why = "task not run on the way out of the trap";
    }
    ok &= verdict(6, why);
    if (h)
        KrnRemIRQHandler(h);
    krnXh3irqUnforce(LINE_D);

    /* 7: a soft interrupt past a tick, and after it */
    why = NULL;
    softInt.is_Node.ln_Type = NT_INTERRUPT;
    softInt.is_Node.ln_Pri = 0;
    softInt.is_Node.ln_Name = "IRQTestSoft";
    softInt.is_Data = NULL;
    softInt.is_Code = (VOID_FUNC)softCode;
    softDone = 0;
    callsEInSoft = 0;
    hA = KrnAddIRQHandler(LINE_D, causeHandler, NULL, NULL);
    h = KrnAddIRQHandler(LINE_E, countHandler, (void *)&callsE, NULL);
    if (!hA || !h)
        why = "no handle";
    else
    {
        krnXh3irqForce(LINE_D);
        if (!waitCount(&softDone, 1, 100000))
            why = "soft interrupt did not run";
        else if (!callsEInSoft)
            why = "51 not run inside the soft interrupt";
        if (softDone)
        {
            /* After the earlier force, if it is still pending */
            c0 = callsE;
            krnXh3irqForce(LINE_E);
            if (!waitCount(&callsE, c0 + 1, WAIT_US))
            {
                if (why)
                {
                    krnUartPutStr("testirq: 7 FAIL ");
                    krnUartPutStr(why);
                    krnUartPutStr("\n");
                }
                why = "force after return lost";
            }
        }
    }
    ok &= verdict(7, why);
    spinUs(QUIET_US);
    if (hA)
        KrnRemIRQHandler(hA);
    if (h)
        KrnRemIRQHandler(h);
    krnXh3irqUnforce(LINE_D);
    krnXh3irqUnforce(LINE_E);

    /* 8: a storming line is throttled once and enabled again */
    why = NULL;
    callsS = 0;
    c1 = __rp2350_irq_throttles;
    h = KrnAddIRQHandler(LINE_S, stormHandler, NULL, NULL);
    if (!h)
        why = "no handle";
    else
    {
        UQUAD s0 = krnMTimeRead(), s1;

        krnXh3irqForce(LINE_S);
        /* 70000 calls, 65537 of them in one trap, within 1 s */
        waitCount(&callsS, STORM_K, 1000000);
        s1 = krnMTimeRead();
        spinUs(30000);      /* past the next ticks: nothing more may come */
        krnUartPutStr("testirq: 8 ");
        krnUartPutDec(callsS);
        krnUartPutStr(" calls in ");
        krnUartPutDec((ULONG)(s1 - s0));
        krnUartPutStr(" us, ");
        krnUartPutDec(__rp2350_irq_throttles - c1);
        krnUartPutStr(" throttled\n");
        if (callsS != STORM_K)
            why = "call count wrong";
        else if (__rp2350_irq_throttles != c1 + 1)
            why = "not throttled once";
        else if (!krnXh3irqEnabled(LINE_S))
            why = "line not enabled again";
    }
    ok &= verdict(8, why);
    if (h)
        KrnRemIRQHandler(h);
    krnXh3irqUnforce(LINE_S);

    /* 9: the interrupted code runs after the first throttle */
    why = NULL;
    callsT = 0;
    stuckStop = 0;
    stuckBase = __rp2350_irq_throttles;
    h = KrnAddIRQHandler(LINE_S, stuckHandler, NULL, NULL);
    if (!h)
        why = "no handle";
    else
    {
        ULONG seen;
        UQUAD w0;

        krnXh3irqForce(LINE_S);
        w0 = krnMTimeRead();
        /* until the storm has begun and this code runs again */
        while (!callsT && krnMTimeRead() - w0 < WAIT_US)
            ;
        stuckStop = 1;          /* the first thing this code does after it */
        seen = __rp2350_irq_throttles - stuckBase;
        spinUs(30000);
        krnUartPutStr("testirq: 9 ran after ");
        krnUartPutDec(seen);
        krnUartPutStr(" throttles, ");
        krnUartPutDec(callsT);
        krnUartPutStr(" calls\n");
        if (!callsT)
            why = "no call";
        else if (seen != 1)
            why = "interrupted code starved";
    }
    ok &= verdict(9, why);
    if (h)
        KrnRemIRQHandler(h);
    krnXh3irqUnforce(LINE_S);

    /* 10: removing the last handler of a throttled line keeps it off */
    why = NULL;
    callsT = 0;
    stuckStop = 0;
    stuckBase = __rp2350_irq_throttles;
    h = KrnAddIRQHandler(LINE_S, stuckHandler, NULL, NULL);
    if (!h)
        why = "no handle";
    else
    {
        UQUAD w0;

        krnXh3irqForce(LINE_S);
        w0 = krnMTimeRead();
        while (!callsT && krnMTimeRead() - w0 < WAIT_US)
            ;
        stuckStop = 1;
        if (!callsT)
            why = "no call";
        else if (__rp2350_irq_throttles == stuckBase || krnXh3irqEnabled(LINE_S))
            why = "not throttled";
        KrnRemIRQHandler(h);
        h = NULL;
        krnXh3irqUnforce(LINE_S);
        spinUs(30000);      /* past the ticks that end a throttle */
        if (!why && krnXh3irqEnabled(LINE_S))
            why = "enabled again without a handler";
    }
    ok &= verdict(10, why);
    if (h)
        KrnRemIRQHandler(h);
    krnXh3irqUnforce(LINE_S);

    /* 11: a storming line is throttled with a lower line between its calls */
    why = NULL;
    callsM = 0;
    callsMA = 0;
    c1 = __rp2350_irq_throttles;
    h = KrnAddIRQHandler(LINE_E, mixHandler, NULL, NULL);
    hA = KrnAddIRQHandler(LINE_A, mixAHandler, NULL, NULL);
    if (!h || !hA)
        why = "no handle";
    else
    {
        UQUAD s0 = krnMTimeRead(), s1;

        krnXh3irqForce(LINE_E);
        waitCount(&callsM, STORM_K, 1000000);
        s1 = krnMTimeRead();
        spinUs(30000);
        krnUartPutStr("testirq: 11 ");
        krnUartPutDec(callsM);
        krnUartPutStr(" calls and ");
        krnUartPutDec(callsMA);
        krnUartPutStr(" of the lower line in ");
        krnUartPutDec((ULONG)(s1 - s0));
        krnUartPutStr(" us, ");
        krnUartPutDec(__rp2350_irq_throttles - c1);
        krnUartPutStr(" throttled\n");
        if (callsM != STORM_K)
            why = "call count wrong";
        else if (!callsMA)
            why = "lower line not served";
        else if (__rp2350_irq_throttles != c1 + 1)
            why = "not throttled once";
        else if (!krnXh3irqEnabled(LINE_E))
            why = "line not enabled again";
    }
    ok &= verdict(11, why);
    if (h)
        KrnRemIRQHandler(h);
    if (hA)
        KrnRemIRQHandler(hA);
    krnXh3irqUnforce(LINE_E);
    krnXh3irqUnforce(LINE_A);

    krnUartPutStr(ok ? "[testirq] PASS - interrupt lines delivered, masked and removed\n"
                     : "[testirq] FAIL\n");
    return ok;
}

/* ---------------------------------------------------------------- */
/* testuartrx                                                        */

#define RX_MAX          300

static UBYTE rxBuf[RX_MAX];

static UBYTE rxPattern(char letter, ULONG i)
{
    return (UBYTE)(0x21 + ((i + (UBYTE)letter) % 94));
}

/* Throw away whatever the receive path still holds */
static void rxDrain(void)
{
    while (KrnMayGetChar() >= 0)
        ;
}

static void rxPrompt(char letter, ULONG n)
{
    char l[2] = { letter, 0 };

    rxDrain();
    krnUartPutStr("[uartrx] send ");
    krnUartPutStr(l);
    krnUartPutStr(" ");
    krnUartPutDec(n);
    krnUartPutStr("\n");
}

/* Up to n bytes into rxBuf, until the console has none */
static ULONG rxRead(ULONG n)
{
    ULONG got = 0;
    int c;

    while (got < n && (c = KrnMayGetChar()) >= 0)
        rxBuf[got++] = (UBYTE)c;
    return got;
}

/* Positions in rxBuf[0..got) that don't match letter's pattern */
static ULONG rxWrong(char letter, ULONG got)
{
    ULONG i, bad = 0;

    for (i = 0; i < got; i++)
        if (rxBuf[i] != rxPattern(letter, i))
            bad++;
    return bad;
}

static int rxVerdict(char phase, const char *why, ULONG got, ULONG bad)
{
    char p[2] = { phase, 0 };

    krnUartPutStr("testuartrx: ");
    krnUartPutStr(p);
    if (why)
    {
        krnUartPutStr(" FAIL ");
        krnUartPutStr(why);
    }
    else
        krnUartPutStr(" ok");
    krnUartPutStr(" (got ");
    krnUartPutDec(got);
    krnUartPutStr(", ");
    krnUartPutDec(bad);
    krnUartPutStr(" wrong, irq ");
    krnUartPutDec(__rp2350_rx_irq);
    krnUartPutStr(", dropped ");
    krnUartPutDec(__rp2350_rx_dropped);
    krnUartPutStr(", errors ");
    krnUartPutDec(__rp2350_rx_errors);
    krnUartPutStr(")\n");
    return why == NULL;
}

/* A and E: one byte, delivered by the interrupt before it is read */
static int rxOne(char letter)
{
    ULONG irq0, err0, got, bad = 0;
    const char *why = NULL;

    rxPrompt(letter, 1);
    irq0 = __rp2350_rx_irq;
    err0 = __rp2350_rx_errors;
    waitCount(&__rp2350_rx_irq, irq0 + 1, 1000000);
    spinUs(QUIET_US);
    if (__rp2350_rx_irq != irq0 + 1)
        why = "not delivered by the interrupt";
    got = rxRead(1);
    if (got)
        bad = rxWrong(letter, got);
    if (!why && (got != 1 || bad))
        why = "wrong byte";
    else if (!why && __rp2350_rx_errors != err0)
        why = "receive errors";
    return rxVerdict(letter, why, got, bad);
}

/* B and D: n bytes not read for 500 ms; want back, the rest dropped */
static int rxBurst(char letter, ULONG n, ULONG want)
{
    ULONG irq0, drop0, err0, got, bad;
    const char *why = NULL;

    rxPrompt(letter, n);
    irq0 = __rp2350_rx_irq;
    drop0 = __rp2350_rx_dropped;
    err0 = __rp2350_rx_errors;
    spinUs(500000);
    got = rxRead(RX_MAX);
    bad = rxWrong(letter, got);
    if (got != want || bad)
        why = "bytes lost or out of order";
    else if (__rp2350_rx_irq != irq0 + want)
        why = "not all delivered by the interrupt";
    else if (__rp2350_rx_dropped != drop0 + (n - want))
        why = "dropped count wrong";
    else if (__rp2350_rx_errors != err0)
        why = "receive errors";
    return rxVerdict(letter, why, got, bad);
}

/* C: polled under Disable(), past the ring */
static int rxPolled(char letter, ULONG n)
{
    ULONG irq0, got = 0, bad;
    const char *why = NULL;
    UQUAD t0;

    Disable();
    rxPrompt(letter, n);
    irq0 = __rp2350_rx_irq;
    t0 = krnMTimeRead();
    while (got < n && krnMTimeRead() - t0 < 500000)
    {
        int c = KrnMayGetChar();

        if (c >= 0)
            rxBuf[got++] = (UBYTE)c;
    }
    Enable();
    bad = rxWrong(letter, got);
    if (got != n || bad)
        why = "bytes lost or out of order";
    else if (__rp2350_rx_irq != irq0)
        why = "delivered by the interrupt under Disable()";
    return rxVerdict(letter, why, got, bad);
}

static int krnUartRxTest(void)
{
    int ok = 1;

    ok &= rxOne('A');
    ok &= rxBurst('B', 200, 200);
    ok &= rxPolled('C', 8);
    ok &= rxBurst('D', 300, 256);
    ok &= rxOne('E');
    krnUartPutStr(ok ? "[testuartrx] PASS - console input buffered from the receive interrupt\n"
                     : "[testuartrx] FAIL\n");
    return ok;
}

/*
 * Run the interrupt words on the command line, adding a failed one's
 * bit to *fail; returns how many ran.
 */
int krnIRQTests(const char *cmdline, unsigned int *fail)
{
    int ran = 0;

    if (krnArgMatch(cmdline, "testirq"))
    {
        ran++;
        if (!krnIRQTest())
            *fail |= FAIL_IRQ;
    }
    if (krnArgMatch(cmdline, "testuartrx"))
    {
        ran++;
        if (!krnUartRxTest())
            *fail |= FAIL_UARTRX;
    }
    return ran;
}
