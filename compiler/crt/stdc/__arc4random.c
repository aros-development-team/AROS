/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    Shared core for the arc4random() family.  The real work - producing
    cryptographically-strong bytes - is delegated to entropy.resource, which
    is treated as an optional library: it is opened and cached in the stdc
    base (see __entropy_available()) and only used when present.  If it is
    unavailable a self-contained fallback keeps arc4random() usable (it cannot
    report failure).  Only this file needs to know how the bytes are obtained; the three
    public entry points build on __arc4random_buf().
*/

#include <proto/exec.h>
#include <proto/entropy.h>
#include <proto/timer.h>

#include <aros/symbolsets.h>

#include <stddef.h>
#include <time.h>

#include "__stdc_intbase.h"
#include "__optionallibs.h"
#include "__arc4random.h"

/* Route entropy.resource calls through the base cached in the stdc library
   base (mirrors time.c's handling of TimerBase). */
#define EntropyBase     StdCBase->StdCEntropyBase

/*
 * Degraded, best-effort fallback used only when entropy.resource is not
 * present: xoshiro128++ 1.0 (David Blackman and Sebastiano Vigna, public
 * domain), one generator for each base, that goes on from call to call. It
 * is a good generator of numbers and nothing more: who sees enough of them
 * can tell the others, and what it starts from - the clock, the E clock, a
 * few addresses - can be guessed. Nothing here makes it fit for keys.
 */
#define ROTL(x, n)      (((x) << (n)) | ((x) >> (32 - (n))))

/* How many words are made with the state locked: the others wait for it. */
#define SLICE           16

#if defined(__AROSPLATFORM_SMP__)
#define STATE_LOCK()    ObtainSemaphore(&StdCBase->arc4_lock)
#define STATE_UNLOCK()  ReleaseSemaphore(&StdCBase->arc4_lock)
#else
#define STATE_LOCK()    Forbid()
#define STATE_UNLOCK()  Permit()
#endif

static ULONG arc4_next(unsigned int *s)
{
    ULONG sum = s[0] + s[3];
    ULONG r = ROTL(sum, 7) + s[0], t = s[1] << 9;

    s[2] ^= s[0];
    s[3] ^= s[1];
    s[1] ^= s[2];
    s[0] ^= s[3];
    s[2] ^= t;
    s[3] = ROTL(s[3], 11);

    return r;
}

/* Where the generator starts. */
static void arc4_start(struct StdCIntBase *StdCBase)
{
    struct EClockVal ev = { 0, 0 };
    unsigned int s[4];
    ULONG from[6];
    int i, j;

    from[0] = (ULONG)time(NULL);
    if (StdCBase->StdCTimerBase != NULL)        /* time() opened it */
    {
#define TimerBase StdCBase->StdCTimerBase
        ReadEClock(&ev);
#undef TimerBase
    }
    from[1] = ev.ev_lo;
    from[2] = ev.ev_hi;
    from[3] = (ULONG)(IPTR)&ev;                 /* the stack */
    from[4] = (ULONG)(IPTR)StdCBase;
    from[5] = (ULONG)(IPTR)FindTask(NULL);

    for (i = 0; i < 4; i++)
    {
        ULONG h = 0x9e3779b9UL + i;

        for (j = 0; j < 6; j++)
        {
            h += from[j];
            h += h << 10;
            h ^= h >> 6;
        }
        h += h << 3;
        h ^= h >> 11;
        h += h << 15;
        s[i] = h;
    }
    s[0] |= 1;                                  /* not all of it 0 */
    for (i = 0; i < 16; i++)
        arc4_next(s);

    STATE_LOCK();
    if (!StdCBase->arc4_started)
    {
        for (i = 0; i < 4; i++)
            StdCBase->arc4_state[i] = s[i];
        StdCBase->arc4_started = 1;
    }
    STATE_UNLOCK();
}

static void arc4_fallback(struct StdCIntBase *StdCBase, UBYTE *p, size_t n)
{
    int started;

    STATE_LOCK();
    started = StdCBase->arc4_started;
    STATE_UNLOCK();
    if (!started)
        arc4_start(StdCBase);

    while (n > 0)
    {
        int words;

        STATE_LOCK();
        for (words = 0; n > 0 && words < SLICE; words++)
        {
            ULONG w = arc4_next(StdCBase->arc4_state);
            size_t take = (n < 4) ? n : 4;
            size_t i;

            for (i = 0; i < take; i++)
                p[i] = (UBYTE)(w >> (i * 8));
            p += take;
            n -= take;
        }
        STATE_UNLOCK();
    }
}

/* Each base's own. */
static int __arc4_init(struct StdCIntBase *StdCBase)
{
    StdCBase->arc4_started = 0;
    StdCBase->arc4_calls = 0;
#if defined(__AROSPLATFORM_SMP__)
    InitSemaphore(&StdCBase->arc4_lock);
#endif
    return 1;
}

ADD2OPENLIB(__arc4_init, 0);

void __arc4random_buf(struct StdCIntBase *StdCBase, void *buf, size_t n)
{
    UBYTE *p = (UBYTE *)buf;
    int    found = 0;

    if (n == 0)
        return;

    /* Looking for a resource that is not there takes longer than the fallback:
       once that has begun, it is looked for now and then. */
    if (StdCBase->StdCEntropyBase != NULL || !StdCBase->arc4_started ||
        (++StdCBase->arc4_calls & 255) == 0)
        found = __entropy_available(StdCBase);

    if (found)
    {
        while (n > 0)
        {
            /* GetEntropy() takes a ULONG length; chunk very large requests. */
            ULONG chunk = (n > 0x40000000UL) ? 0x40000000UL : (ULONG)n;
            LONG  got   = GetEntropy(p, chunk);

            if (got <= 0)
                break;                  /* fall back for whatever remains */

            p += got;
            n -= (size_t)got;
        }
    }

    if (n > 0)
        arc4_fallback(StdCBase, p, n);
}
