/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    zunegfx_bench - is a change faster or slower, and is the difference real?

    Draws fixed shape workloads through two builds of zunegfx loaded side by
    side, alternating between them sample by sample so that drift (CPU clock
    changes, other tasks) hits both alike. For each workload and target it
    reports each build's median time and the median of the paired ratios B/A
    with a bootstrap 95% confidence interval. Only an interval that excludes
    1.0 is a real difference.

    Usage: zunegfx_bench [A=<library>] [B=<library>] [SAMPLES=<n>] [CSV=<file>]
                         [BACKEND=CGX|GL|BOTH]

    A defaults to PROGDIR:zunegfxbefore.library (see tests/bench), B to
    zunegfx.library. If only one opens, its times are reported on their own.
    BACKEND picks the backend both builds draw with (CGX by default); BOTH
    measures B alone, CyberGraphics as A against OpenGL as B.
*/

#include <cybergraphx/cybergraphics.h>
#include <devices/timer.h>
#include <dos/dos.h>
#include <exec/memory.h>
#include <intuition/intuition.h>
#include <libraries/zunegfx.h>

#include <proto/dos.h>
#include <proto/exec.h>
#include <proto/graphics.h>
#include <proto/intuition.h>
#include <proto/timer.h>
#include <proto/utility.h>
#include <proto/zunegfx.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

struct Library *ZuneGfxBase = NULL;
struct IntuitionBase *IntuitionBase = NULL;
struct GfxBase *GfxBase = NULL;
struct Device *TimerBase = NULL;

#define BOARD_W     640
#define BOARD_H     400
#define WARMUP      3
#define MAX_SAMPLES 200
#define RESAMPLES   2000

/*****************************************************************************/
/* Clock                                                                     */
/*****************************************************************************/

static struct timerequest timer_io;

/* The architected counter on aarch64: constant rate, unaffected by interrupt
 * load. ReadEClock elsewhere. */
static UQUAD clock_ticks(void)
{
#if defined(__aarch64__)
    UQUAD v;

    __asm__ __volatile__("isb\n\tmrs %0, cntvct_el0" : "=r"(v) : : "memory");
    return v;
#else
    struct EClockVal ev;

    ReadEClock(&ev);
    return ((UQUAD)ev.ev_hi << 32) | ev.ev_lo;
#endif
}

static UQUAD clock_init(const char **source)
{
#if defined(__aarch64__)
    UQUAD hz;

    __asm__ __volatile__("mrs %0, cntfrq_el0" : "=r"(hz));
    *source = "CNTVCT_EL0";
    return hz;
#else
    struct EClockVal ev;

    if (OpenDevice("timer.device", UNIT_ECLOCK, (struct IORequest *)&timer_io, 0))
        return 0;
    TimerBase = timer_io.tr_node.io_Device;
    *source = "ReadEClock";
    return ReadEClock(&ev);
#endif
}

#include "zunegfx_workloads.h"


/*****************************************************************************/
/* One build of the library                                                  */
/*****************************************************************************/

enum { T_LOCKED, T_BOARD, T_WINDOW, TARGETS };
static const char *target_names[TARGETS] = { "locked", "board", "window" };

struct Build
{
    const char *name;
    ULONG backend;
    struct Library *base;
    struct RenderContext *rctx;
    struct DrawingBoard *linear;    /* locked target */
    struct DrawingBoard *plain;     /* unlocked target, drawn through its RastPort */
};

static BOOL build_open(struct Build *b, struct Window *win)
{
    b->base = OpenLibrary(b->name, 1);
    if (!b->base)
        return FALSE;

    ZuneGfxBase = b->base;
    b->rctx = ZuneCreateRenderContextForWindow(win, win->WScreen->ViewPort.ColorMap, b->backend);
    if (b->rctx)
    {
        b->linear = ZuneCreateDrawingBoardForRenderContext(b->rctx, BOARD_W, BOARD_H, ZUNE_DRAWINGBOARD_LINEARMEM);
        b->plain = ZuneCreateDrawingBoardForRenderContext(b->rctx, BOARD_W, BOARD_H, 0);
    }
    if (!b->rctx || !b->linear || !b->plain)
    {
        printf("%s: cannot create its RenderContext or DrawingBoards\n", b->name);
        return FALSE;
    }
    return TRUE;
}

static void build_close(struct Build *b)
{
    if (!b->base)
        return;
    ZuneGfxBase = b->base;
    if (b->linear)
        ZuneDestroyDrawingBoard(b->rctx, b->linear);
    if (b->plain)
        ZuneDestroyDrawingBoard(b->rctx, b->plain);
    if (b->rctx)
        ZuneDestroyRenderContext(b->rctx);
    CloseLibrary(b->base);
}

/* One sample: the whole workload into one target, in counter ticks */
static UQUAD sample(struct Build *b, int w, int target, struct Window *win)
{
    ULONG pitch;
    UQUAD t0, t1;

    ZuneGfxBase = b->base;
    origin_x = target == T_WINDOW ? win->BorderLeft : 0;
    origin_y = target == T_WINDOW ? win->BorderTop : 0;

    ZuneSetTarget(b->rctx, target == T_LOCKED ? b->linear : target == T_BOARD ? b->plain : NULL);
    if (target == T_LOCKED)
        ZuneLockDrawingBoardPixels(b->rctx, &pitch);

    t0 = clock_ticks();
    workloads[w].draw(b->rctx);
    /* Until the target holds it: GL may still be queued */
    if (target == T_BOARD)
        ZuneSync(b->rctx);
    else if (target == T_WINDOW)
        ZunePresent(b->rctx, win->BorderLeft, win->BorderTop, win->BorderLeft, win->BorderTop,
                    BOARD_W, BOARD_H);
    WaitBlit();
    t1 = clock_ticks();

    if (target == T_LOCKED)
        ZuneUnlockDrawingBoardPixels(b->rctx);
    return t1 - t0;
}

/*****************************************************************************/
/* Statistics                                                                */
/*****************************************************************************/

static int cmp_double(const void *a, const void *b)
{
    double x = *(const double *)a, y = *(const double *)b;

    return x < y ? -1 : x > y;
}

static double median(const double *v, int n)
{
    double tmp[MAX_SAMPLES];

    memcpy(tmp, v, n * sizeof *v);
    qsort(tmp, n, sizeof *tmp, cmp_double);
    return n & 1 ? tmp[n / 2] : (tmp[n / 2 - 1] + tmp[n / 2]) / 2.0;
}

static ULONG rng = 0x2545F491;

static ULONG xorshift(void)
{
    rng ^= rng << 13;
    rng ^= rng >> 17;
    rng ^= rng << 5;
    return rng;
}

/* 95% bootstrap interval for the median of v */
static void bootstrap(const double *v, int n, double *lo, double *hi)
{
    static double meds[RESAMPLES];
    double pick[MAX_SAMPLES];
    int i, j;

    for (i = 0; i < RESAMPLES; i++)
    {
        for (j = 0; j < n; j++)
            pick[j] = v[xorshift() % n];
        meds[i] = median(pick, n);
    }
    qsort(meds, RESAMPLES, sizeof *meds, cmp_double);
    *lo = meds[RESAMPLES * 25 / 1000];
    *hi = meds[RESAMPLES * 975 / 1000];
}

/*****************************************************************************/

int main(void)
{
    IPTR args[5] = { (IPTR)"PROGDIR:zunegfxbefore.library", (IPTR)"zunegfx.library", 0, 0, (IPTR)"CGX" };
    static const char *backend_names[2] = { "CyberGraphics", "OpenGL" };
    struct RDArgs *rda;
    struct Build builds[2];
    struct Window *win = NULL;
    struct Task *me = FindTask(NULL);
    BPTR csv = BNULL;
    const char *source = "?";
    double ta[MAX_SAMPLES], tb[MAX_SAMPLES], ratio[MAX_SAMPLES];
    UQUAD hz;
    LONG samples = 30;
    BYTE old_pri;
    int nb = 0, i, w, t, s, rc = RETURN_FAIL;

    rda = ReadArgs("A/K,B/K,SAMPLES/K/N,CSV/K,BACKEND/K", args, NULL);
    if (!rda)
    {
        PrintFault(IoErr(), "zunegfx_bench");
        return RETURN_FAIL;
    }
    if (args[2])
        samples = *(LONG *)args[2];
    if (samples < 5 || samples > MAX_SAMPLES)
    {
        printf("SAMPLES must be 5..%d\n", MAX_SAMPLES);
        goto out;
    }

    IntuitionBase = (struct IntuitionBase *)OpenLibrary("intuition.library", 39);
    GfxBase = (struct GfxBase *)OpenLibrary("graphics.library", 39);
    if (!IntuitionBase || !GfxBase)
        goto out;

    hz = clock_init(&source);
    if (!hz)
    {
        printf("no clock\n");
        goto out;
    }

    win = OpenWindowTags(NULL, WA_Title, (IPTR)"zunegfx_bench",
                         WA_InnerWidth, BOARD_W, WA_InnerHeight, BOARD_H,
                         WA_DragBar, TRUE, WA_DepthGadget, TRUE, WA_Activate, TRUE, TAG_DONE);
    if (!win)
        goto out;

    memset(builds, 0, sizeof builds);
    builds[0].name = (const char *)args[0];
    builds[1].name = (const char *)args[1];
    builds[0].backend = builds[1].backend = BACKEND_CYBERGFX;
    if (!Stricmp((STRPTR)args[4], "GL"))
        builds[0].backend = builds[1].backend = BACKEND_OPENGL;
    else if (!Stricmp((STRPTR)args[4], "BOTH"))
        builds[0].name = builds[1].name, builds[1].backend = BACKEND_OPENGL;
    else if (Stricmp((STRPTR)args[4], "CGX"))
    {
        printf("BACKEND must be CGX, GL or BOTH\n");
        goto out;
    }
    for (i = 0; i < 2; i++)
    {
        if (build_open(&builds[i], win))
        {
            nb++;
            continue;
        }
        /* A half-opened build must not be measured */
        printf("%s: not available\n", builds[i].name);
        build_close(&builds[i]);
        builds[i].base = NULL;
    }
    if (!nb)
        goto out;
    if (nb == 1 && !builds[0].base)
        builds[0] = builds[1], memset(&builds[1], 0, sizeof builds[1]);

    if (args[3] && !(csv = Open((STRPTR)args[3], MODE_NEWFILE)))
        printf("cannot open %s\n", (char *)args[3]);
    if (csv)
        FPuts(csv, "workload,target,build,sample,us\n");

    printf("clock %s, %lu Hz; %ld samples per build, alternating; screen depth %ld\n",
           source, (unsigned long)hz, (long)samples,
           (long)GetBitMapAttr(win->WScreen->RastPort.BitMap, BMA_DEPTH));
    for (i = 0; i < nb; i++)
        printf("%c = %s (v%d.%d), %s\n", 'A' + i, builds[i].name, builds[i].base->lib_Version,
               builds[i].base->lib_Revision, backend_names[builds[i].backend == BACKEND_OPENGL]);
    printf("\n%-26s %-7s %10s %10s %7s  %-17s %s\n", "workload", "target", "A median", "B median",
           "B/A", "95% interval", "verdict");

    old_pri = SetTaskPri(me, 5);

    /* Everything once before any timing, so first-use costs (lazy setup in
     * either build, caches, an emulator's code translation) land nowhere */
    for (w = 0; w < (int)WORKLOADS; w++)
        for (t = 0; t < TARGETS; t++)
            for (i = 0; i < nb; i++)
                sample(&builds[i], w, t, win);

    for (w = 0; w < (int)WORKLOADS; w++)
        for (t = 0; t < TARGETS; t++)
        {
            for (s = 0; s < WARMUP; s++)
                for (i = 0; i < nb; i++)
                    sample(&builds[i], w, t, win);

            for (s = 0; s < samples; s++)
            {
                /* Alternate which build goes first, so neither always follows the other */
                int first = nb == 2 ? s & 1 : 0;

                for (i = 0; i < nb; i++)
                {
                    int k = (first + i) % nb;
                    double us = sample(&builds[k], w, t, win) * 1e6 / hz;

                    (k ? tb : ta)[s] = us;
                    if (csv)
                    {
                        char line[96];

                        snprintf(line, sizeof line, "%s,%s,%c,%d,%.1f\n", workloads[w].name,
                                 target_names[t], 'A' + k, s, us);
                        FPuts(csv, line);
                    }
                }

                if (SetSignal(0, SIGBREAKF_CTRL_C) & SIGBREAKF_CTRL_C)
                {
                    printf("*** break\n");
                    SetTaskPri(me, old_pri);
                    goto out;
                }
            }

            if (nb == 2)
            {
                double lo, hi, r;
                const char *verdict;
                char pct[24];

                for (s = 0; s < samples; s++)
                    ratio[s] = tb[s] / ta[s];
                r = median(ratio, samples);
                bootstrap(ratio, samples, &lo, &hi);
                if (hi < 1.0)
                    verdict = "B faster", snprintf(pct, sizeof pct, " %.0f%%", (1.0 - r) * 100.0);
                else if (lo > 1.0)
                    verdict = "B slower", snprintf(pct, sizeof pct, " %.0f%%", (r - 1.0) * 100.0);
                else
                    verdict = "no difference", pct[0] = 0;
                printf("%-26s %-7s %8.0fus %8.0fus %7.3f  [%.3f, %.3f]   %s%s\n", workloads[w].name,
                       target_names[t], median(ta, samples), median(tb, samples), r, lo, hi, verdict, pct);
            }
            else
                printf("%-26s %-7s %8.0fus\n", workloads[w].name, target_names[t], median(ta, samples));
        }

    SetTaskPri(me, old_pri);
    rc = RETURN_OK;

out:
    for (i = 0; i < 2; i++)
        build_close(&builds[i]);
    if (csv)
        Close(csv);
    if (win)
        CloseWindow(win);
#if !defined(__aarch64__)
    if (TimerBase)
        CloseDevice((struct IORequest *)&timer_io);
#endif
    if (GfxBase)
        CloseLibrary((struct Library *)GfxBase);
    if (IntuitionBase)
        CloseLibrary((struct Library *)IntuitionBase);
    FreeArgs(rda);
    return rc;
}
