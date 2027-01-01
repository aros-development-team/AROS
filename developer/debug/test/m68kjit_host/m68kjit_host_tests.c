/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    Host checks of m68kjit through its interface. The
    engine is reached through the table M68KJit_GetEngineTable() returns, which
    the native M68KJit_GetEngine will return; the test seams of m68kjit_intern.h
    (compiled only with M68KJIT_TEST_SEAMS) inject allocation failures, count
    live allocations and executable memory, and preset counters.

    The stub host answers as the memory hooks of AROSMoira do for the
    canonical ranges (CIA and custom chip pages, low-memory guard, the
    bitplane mirror, out-of-bounds reads 0) and dispatches the few library
    calls the programs make, as m68kemu would through its exits. Programs
    and expected results of an earlier hosted suite of this translator,
    called the legacy suite below, are reused where their oracle is not
    Moira.

    Revision 2 adds map-change-fetch (a new map generation with no
    invalidate: no CPU of the domain runs code decoded under the old fetch
    rules) and zero-divisor-state (DIV.W/DIV.L through (A0)+ and -(A0):
    a zero divisor leaves every register and SR as before the division).

    Revision 3 adds div-host-read: a division whose divisor read would
    reach the host is declined before any host call (STOP_UNSUPPORTED,
    nothing done, an empty host log); direct divisors still divide.
*/

#define _POSIX_C_SOURCE 200809L

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "m68kemu_engine.h"
#include "m68kjit_intern.h"

#ifndef M68KJIT_TEST_SEAMS
#error "the host checks need the test seams: build with -DM68KJIT_TEST_SEAMS"
#endif

static unsigned checks, failures;
#define CHECK(x) do { checks++; if (!(x)) { failures++; \
    printf("  FAIL %s:%d: %s\n", __FILE__, __LINE__, #x); } } while (0)

static const struct M68KEngOps *ops;

/* The layout of the legacy suite. */
#define L_ENTRY       0x1000u
#define L_HOOK_CODE   0x3000u
#define L_HOOK        0x3800u
#define L_PROBE       0x4400u
#define L_UTILITY     0x4C00u
#define L_EXEC        0x5400u
#define L_ARGS        0x5C00u
#define L_BUFFER      0x6000u
#define L_SNAPSHOT    0x6800u
#define L_SCRATCH     0x8000u
#define L_SCRATCH_END 0x10000u
#define L_DATA        0x10000u
#define L_STACK       0x40000u
#define SENTINEL      0xFFDEAD00u   /* m68kemu: the program's return address */
#define NEST_SENTINEL 0xFFDEAE00u   /* m68kemu: the return of a nested call */
#define MIB           (1u << 20)

#define R_D(n) (M68KENG_REG_D0 + (n))
#define R_A(n) (M68KENG_REG_A0 + (n))

/* ---- the stub host -------------------------------------------------------- */

struct Access
{
    ULONG addr, width, value, pc;
    int write;
};

#define MAX_LOG 64

struct Host
{
    struct M68KEngHost services;   /* first: the cookie is the host */
    struct M68KEngMap map;
    UBYTE *mem;
    ULONG size;
    int low_guard;
    struct Access log[MAX_LOG];
    unsigned nlog;
    ULONG stop_addr;
    int stop_armed;
    ULONG irq_addr;
    int irq_armed, irq_pending;
    struct M68KEngCPU *probe_cpu;          /* engine calls tried from a callback */
    LONG probe_get_reg, probe_run;
    struct M68KEngFPUState *probe_fpu;
};

static int in_custom(ULONG a) { return (a & 0xFFF000u) == 0xDFF000u; }
static int in_cia(ULONG a) { return a >= 0xBFD000u && a < 0xBFF000u; }
static int in_mem(const struct Host *h, ULONG a, ULONG w) { return (uint64_t)a + w <= h->size; }

static void log_access(struct Host *h, ULONG addr, ULONG width, ULONG value, ULONG pc, int write)
{
    if (h->nlog < MAX_LOG)
    {
        struct Access *a = &h->log[h->nlog];

        a->addr = addr;
        a->width = width;
        a->value = value;
        a->pc = pc;
        a->write = write;
    }
    h->nlog++;
}

static void probe_engine(struct Host *h)
{
    if (h->probe_cpu)
    {
        struct M68KEngExit x;
        ULONG v = 0;

        memset(&x, 0, sizeof(x));
        x.size_of = sizeof(x);
        h->probe_get_reg = ops->get_reg(h->probe_cpu, R_D(0), &v);
        h->probe_run = ops->run(h->probe_cpu, 1, &x);
        if (h->probe_fpu)
        {
            CHECK(ops->fpu_get_state(h->probe_cpu, h->probe_fpu) == M68KENG_ERR_STATE);
            CHECK(ops->fpu_set_state(h->probe_cpu, h->probe_fpu) == M68KENG_ERR_STATE);
        }
    }
}

/* AROSMoira::read8/read16 for these ranges: custom registers read 0 here,
   CIA bytes 0, anything else the memory, out of bounds 0. */
static ULONG host_read(APTR host_domain, APTR host_cpu, ULONG addr, ULONG width, ULONG pc, ULONG *value)
{
    struct Host *h = host_domain;
    ULONG v = 0;

    (void)host_cpu;
    log_access(h, addr, width, 0, pc, 0);
    probe_engine(h);
    if (width == 1)
        v = (in_cia(addr) || in_custom(addr) || !in_mem(h, addr, 1)) ? 0 : h->mem[addr];
    else if (!in_custom(addr) && in_mem(h, addr, 2))
        v = (ULONG)(h->mem[addr] << 8 | h->mem[addr + 1]);
    *value = v;
    return h->stop_armed && addr == h->stop_addr;
}

/* AROSMoira::write8/write16: custom and CIA writes do not reach memory,
   the low guard drops writes below 8 and in [0x100, 0x1C0), the bitplane
   mirror writes memory (and would mirror it). */
static ULONG host_write(APTR host_domain, APTR host_cpu, ULONG addr, ULONG width, ULONG value, ULONG pc)
{
    struct Host *h = host_domain;

    (void)host_cpu;
    log_access(h, addr, width, value, pc, 1);
    probe_engine(h);
    if (h->stop_armed && addr == h->stop_addr)
        return 1;
    if (h->irq_armed && addr == h->irq_addr)
        h->irq_pending = 1;
    if (in_custom(addr) || (width == 1 && in_cia(addr)) || !in_mem(h, addr, width))
        return 0;
    if (h->low_guard && (addr < 8 || (addr >= 0x100 && addr < 0x1C0)))
        return 0;
    if (width == 1)
        h->mem[addr] = (UBYTE)value;
    else
    {
        h->mem[addr] = (UBYTE)(value >> 8);
        h->mem[addr + 1] = (UBYTE)value;
    }
    return 0;
}

static void host_init(struct Host *h, ULONG size, UBYTE fill)
{
    memset(h, 0, sizeof(*h));
    h->mem = malloc(size);
    if (!h->mem)
    {
        printf("no memory for the guest\n");
        exit(2);
    }
    memset(h->mem, fill, size);
    h->size = size;
    h->services.size_of = sizeof(h->services);
    h->services.abi_major = M68KENG_ABI_MAJOR;
    h->services.abi_minor = M68KENG_ABI_MINOR;
    h->services.read = host_read;
    h->services.write = host_write;
    h->map.size_of = sizeof(h->map);
    h->map.generation = 1;
    h->map.base = h->mem;
    h->map.size = size;
}

static void add_range(struct Host *h, ULONG lo, ULONG hi, ULONG flags)
{
    struct M68KEngRange *r = &h->map.ranges[h->map.num_ranges++];

    r->lo = lo;
    r->hi = hi;
    r->flags = flags;
}

#define RW (M68KENG_RANGE_READ_HOST | M68KENG_RANGE_WRITE_HOST)

static void canonical_ranges(struct Host *h)
{
    add_range(h, 0, 8, M68KENG_RANGE_WRITE_HOST);
    add_range(h, 0x100, 0x1C0, M68KENG_RANGE_WRITE_HOST);
    add_range(h, 0xBFD000u, 0xBFF000u, RW);
    add_range(h, 0xDFF000u, 0xE00000u, RW);
    h->low_guard = 1;
}

/* ---- a machine: the host, one domain, its root CPU ------------------------ */

struct M
{
    struct Host h;
    struct M68KEngDomain *d;
    struct M68KEngCPU *c;
    struct M68KEngCPU *nested;    /* the CPU of nested calls, made on first use */
    ULONG pc;                  /* where the next code word goes */
    struct M68KEngExit last;      /* the exit that ended the last program */
};

static void put16(struct M *m, ULONG at, ULONG v)
{
    m->h.mem[at] = (UBYTE)(v >> 8);
    m->h.mem[at + 1] = (UBYTE)v;
}

static void put32(struct M *m, ULONG at, ULONG v)
{
    put16(m, at, v >> 16);
    put16(m, at + 2, v & 0xFFFFu);
}

static ULONG get16(const struct M *m, ULONG at)
{
    return (ULONG)(m->h.mem[at] << 8 | m->h.mem[at + 1]);
}

static ULONG get32(const struct M *m, ULONG at)
{
    return get16(m, at) << 16 | get16(m, at + 2);
}

static void w(struct M *m, ULONG v) { put16(m, m->pc, v); m->pc += 2; }
static void l(struct M *m, ULONG v) { put32(m, m->pc, v); m->pc += 4; }
static void ld(struct M *m, unsigned r, ULONG v) { w(m, 0x203Cu + (r << 9)); l(m, v); }   /* MOVE.L #v,Dr */
static void la(struct M *m, unsigned r, ULONG v) { w(m, 0x207Cu + (r << 9)); l(m, v); }   /* MOVEA.L #v,Ar */
static void rts(struct M *m) { w(m, 0x4E75); }

static void words(struct M *m, const UWORD *v, unsigned n)
{
    unsigned i;

    for (i = 0; i < n; i++)
        w(m, v[i]);
}

/* MOVEM.L D0-A7,snapshot; MOVE.W SR,snapshot+64 */
static void save(struct M *m)
{
    w(m, 0x48F9); w(m, 0xFFFF); l(m, L_SNAPSHOT);
    w(m, 0x40F9); l(m, L_SNAPSHOT + 64);
}

static void jsr_lib(struct M *m, ULONG base, ULONG lvo)
{
    la(m, 6, base);
    w(m, 0x4EAE);
    w(m, (0x10000u - lvo) & 0xFFFFu);
}

/* A0 = hook, A1 = args, A2 = buffer; CallHookPkt (utility -102) */
static void hook_call(struct M *m)
{
    la(m, 0, L_HOOK);
    la(m, 1, L_ARGS);
    la(m, 2, L_BUFFER);
    jsr_lib(m, L_UTILITY, 102);
}

static ULONG reg(struct M68KEngCPU *c, ULONG r)
{
    ULONG v = 0;

    CHECK(ops->get_reg(c, r, &v) == M68KENG_OK);
    return v;
}

static void set(struct M68KEngCPU *c, ULONG r, ULONG v)
{
    CHECK(ops->set_reg(c, r, v) == M68KENG_OK);
}

static int m_open(struct M *m, ULONG size, UBYTE fill, int canonical)
{
    ULONG lib;

    memset(m, 0, sizeof(*m));
    host_init(&m->h, size, fill);
    if (canonical)
        canonical_ranges(&m->h);
    m->pc = L_ENTRY;
    /* the jump tables of the three libraries, as the legacy suite made them */
    for (lib = L_PROBE; lib <= L_EXEC; lib += 0x800)
    {
        ULONG at;

        for (at = lib - 768; at < lib; at += 2)
            put16(m, at, 0xA000);
    }
    if (ops->domain_create(&m->h.services, &m->h, &m->h.map, 0, &m->d) != M68KENG_OK)
        return 0;
    return ops->cpu_create(m->d, m, &m->c) == M68KENG_OK;
}

static void m_close(struct M *m)
{
    if (m->nested)
        CHECK(ops->cpu_destroy(m->nested) == M68KENG_OK);
    if (m->c)
        CHECK(ops->cpu_destroy(m->c) == M68KENG_OK);
    if (m->d)
        CHECK(ops->domain_destroy(m->d) == M68KENG_OK);
    free(m->h.mem);
    memset(m, 0, sizeof(*m));
}

/* The root as m68kemu sets it before the first instruction: vectors 0 and
   4, the sentinel as the return address, A6 the "SysBase", SR 0x2700. */
static void m_start(struct M *m, ULONG entry, ULONG sysbase)
{
    ULONG r, sp = L_STACK - 4;

    put32(m, 0, L_STACK);
    put32(m, 4, sysbase);
    put32(m, sp, SENTINEL);
    for (r = 0; r < 16; r++)
        set(m->c, r, 0);
    set(m->c, R_A(7), sp);
    set(m->c, R_A(6), sysbase);
    set(m->c, M68KENG_REG_SR, 0x2700);
    set(m->c, M68KENG_REG_PC, entry);
}

/* ---- the library calls the programs make, as the host completes them ---- */

struct Seen
{
    ULONG d[8], a[8], sr;
};

static struct Seen snap;
static unsigned snap_calls;

static struct M68KEngExit run_to(struct M *m, struct M68KEngCPU *c, unsigned long max_runs);

/* The canonical Call68k: a CPU of the same domain, on a stack 256 bytes
   below the caller's, returning to NEST_SENTINEL, D0 the result. */
static ULONG call_hook(struct M *m, struct M68KEngCPU *caller)
{
    struct M68KEngExit x;
    ULONG r, hook = reg(caller, R_A(0)), sp = (reg(caller, R_A(7)) - 256) & ~3u;

    if (!m->nested)
        CHECK(ops->cpu_create(m->d, m, &m->nested) == M68KENG_OK);
    for (r = 0; r < 16; r++)
        set(m->nested, r, 0);
    set(m->nested, R_A(0), hook);
    set(m->nested, R_A(1), reg(caller, R_A(1)));
    set(m->nested, R_A(2), reg(caller, R_A(2)));
    sp -= 4;
    put32(m, sp, NEST_SENTINEL);
    set(m->nested, R_A(7), sp);
    set(m->nested, M68KENG_REG_SR, 0x2000);
    set(m->nested, M68KENG_REG_PC, get32(m, hook + 8));
    x = run_to(m, m->nested, 1000000);
    CHECK(x.reason == M68KENG_STOP_PC_OUTSIDE && x.pc == NEST_SENTINEL);
    return reg(m->nested, R_D(0));
}

/* Pops the return address, acts, sets D0, returns to the caller. 0 for a
   call these checks do not know. */
static int dispatch(struct M *m, struct M68KEngCPU *c, ULONG pc)
{
    ULONG sp = reg(c, R_A(7)), ret = get32(m, sp), d0 = reg(c, R_D(0));

    if (pc == L_PROBE - 36)            /* the probe's snapshot: D0 back */
    {
        ULONG r;

        for (r = 0; r < 8; r++)
        {
            snap.d[r] = reg(c, R_D(r));
            snap.a[r] = reg(c, R_A(r));
        }
        snap.sr = reg(c, M68KENG_REG_SR);
        snap_calls++;
    }
    else if (pc == L_EXEC - 636)       /* CacheClearU() */
        CHECK(ops->invalidate(m->d, 0, M68KENG_INVALIDATE_ALL) == M68KENG_OK);
    else if (pc == L_EXEC - 642)       /* CacheClearE(A0, D0, D1) */
        CHECK(ops->invalidate(m->d, reg(c, R_A(0)), reg(c, R_D(0))) == M68KENG_OK);
    else if (pc == L_UTILITY - 102)    /* CallHookPkt() */
        d0 = call_hook(m, c);
    else
        return 0;
    set(c, R_A(7), sp + 4);
    set(c, R_D(0), d0);
    set(c, M68KENG_REG_PC, ret);
    return 1;
}

static struct M68KEngExit run_to(struct M *m, struct M68KEngCPU *c, unsigned long max_runs)
{
    struct M68KEngExit x;
    unsigned long n;

    for (n = 0; n < max_runs; n++)
    {
        memset(&x, 0, sizeof(x));
        x.size_of = sizeof(x);
        if (ops->run(c, 4096, &x) != M68KENG_OK)
        {
            x.reason = 0;
            return x;
        }
        if (x.reason == M68KENG_STOP_BUDGET)
            continue;
        if (x.reason == M68KENG_STOP_ALINE && dispatch(m, c, x.pc))
            continue;
        return x;
    }
    memset(&x, 0, sizeof(x));
    return x;
}

/* The program's result: D0 when it returns to its sentinel, else -999 with
   the exit in m->last. */
static LONG program(struct M *m)
{
    m->last = run_to(m, m->c, 1000000);
    if (m->last.reason != M68KENG_STOP_PC_OUTSIDE || m->last.pc != SENTINEL)
        return -999;
    return (LONG)reg(m->c, R_D(0));
}

static ULONG snap_word(const struct M *m, ULONG off) { return get32(m, L_SNAPSHOT + off); }

/* A few words at L_ENTRY ended by an A-line, run once from L_ENTRY with an
   empty log; the code was written by the host, so it invalidates first. */
static struct M68KEngExit one(struct M *m, const UWORD *code, unsigned n, ULONG budget)
{
    struct M68KEngExit x;

    m->pc = L_ENTRY;
    words(m, code, n);
    w(m, 0xA000);
    CHECK(ops->invalidate(m->d, L_ENTRY, 2 * n + 2) == M68KENG_OK);
    m->h.nlog = 0;
    set(m->c, M68KENG_REG_PC, L_ENTRY);
    memset(&x, 0, sizeof(x));
    x.size_of = sizeof(x);
    CHECK(ops->run(m->c, budget, &x) == M68KENG_OK);
    return x;
}

/* the run went to the A-line that ends the words of one() */
static int ended(const struct M68KEngExit *x)
{
    return x->reason == M68KENG_STOP_ALINE;
}

/* a text starts with the words expected of it */
static int starts(const char *text, const char *with)
{
    if (!text)
        return 0;
    while (*with)
    {
        if (*text++ != *with++)
            return 0;
    }
    return 1;
}

static int logged(const struct Host *h, unsigned i, int write, ULONG addr, ULONG width)
{
    return i < h->nlog && i < MAX_LOG && h->log[i].write == write && h->log[i].addr == addr && h->log[i].width == width;
}

/* ---- 1. discovery ---------------------------------------------------------- */

static void t_discovery(void)
{
    CHECK(M68KJit_GetEngineTable(1) == ops);
    CHECK(M68KJit_GetEngineTable(0) == NULL);
    CHECK(M68KJit_GetEngineTable(2) == NULL);
    CHECK(ops->size_of >= M68KENG_V11_SIZE_OPS);
    CHECK(ops->abi_major == 1 && ops->abi_minor == M68KENG_ABI_MINOR_FPU_EXC);
    CHECK(ops->caps == (M68KENG_CAP_BASE | M68KENG_CAP_FPU | M68KENG_CAP_FPU_EXC));
    if (ops->size_of >= M68KENG_V11_SIZE_OPS)
        CHECK(ops->fpu_profile == M68KENG_FPU_PROFILE_68040);
    CHECK(ops->max_block_insns == 64);
    CHECK(ops->max_block_insns >= 1 && ops->max_block_insns <= M68KENG_MAX_BLOCK_INSNS);
    CHECK(ops->name != NULL && ops->name[0] != 0);
    CHECK(ops->domain_create && ops->domain_destroy && ops->invalidate && ops->cpu_create && ops->cpu_destroy &&
          ops->get_reg && ops->set_reg && ops->run && ops->get_stats);
    printf("  %s, ABI %lu.%lu, %s\n", (const char *)ops->name, (unsigned long)ops->abi_major,
           (unsigned long)ops->abi_minor, mj_tr_exec_memory_kind());
}

/* ---- 2. size and version ----------------------------------------------------- */

struct HostPlus
{
    struct M68KEngHost s;
    ULONG extra[4];
};

struct MapPlus
{
    struct M68KEngMap m;
    ULONG extra[4];
};

/* domain_create with these arguments: its status, and on an error a NULL
   domain and nothing left allocated. */
static LONG try_create(const struct M68KEngHost *host, struct M68KEngMap *map, ULONG caps)
{
    struct M68KEngDomain *d = (struct M68KEngDomain *)(uintptr_t)1;
    long live = m68kjit_test_allocs_live, exec = m68kjit_test_exec_live;
    LONG rc = ops->domain_create(host, NULL, map, caps, &d);

    if (rc == M68KENG_OK)
        CHECK(d != NULL && ops->domain_destroy(d) == M68KENG_OK);
    else
        CHECK(d == NULL);
    CHECK(m68kjit_test_allocs_live == live && m68kjit_test_exec_live == exec);
    return rc;
}

static void t_sizes(void)
{
    struct Host h;
    struct M68KEngHost hs;
    struct M68KEngMap mp;
    struct HostPlus hp;
    struct MapPlus mpp;
    struct M68KEngDomain *d = (struct M68KEngDomain *)(uintptr_t)1;

    CHECK(M68KENG_V1_SIZE_EXIT == offsetof(struct M68KEngExit, text) + M68KENG_TEXT_SIZE);
    CHECK(M68KENG_V1_SIZE_STATS == offsetof(struct M68KEngStats, retired) + sizeof(UQUAD));
    CHECK(M68KENG_V1_SIZE_MAP == offsetof(struct M68KEngMap, ranges) + M68KENG_MAX_RANGES * sizeof(struct M68KEngRange));
    CHECK(M68KENG_V1_SIZE_HOST == offsetof(struct M68KEngHost, log) + sizeof(void (*)(APTR, CONST_STRPTR)));
    CHECK(M68KENG_V1_SIZE_OPS == offsetof(struct M68KEngOps, get_stats) + sizeof(void *));

    host_init(&h, MIB, 0);
    CHECK(ops->domain_create(NULL, NULL, &h.map, 0, &d) == M68KENG_ERR_ARG && d == NULL);
    CHECK(ops->domain_create(&h.services, NULL, NULL, 0, &d) == M68KENG_ERR_ARG && d == NULL);
    CHECK(ops->domain_create(&h.services, NULL, &h.map, 0, NULL) == M68KENG_ERR_ARG);

    hs = h.services; hs.size_of = M68KENG_V1_SIZE_HOST - 1;
    CHECK(try_create(&hs, &h.map, 0) == M68KENG_ERR_SIZE);
    hs = h.services; hs.abi_major = 2;
    CHECK(try_create(&hs, &h.map, 0) == M68KENG_ERR_VERSION);
    hs = h.services; hs.read = NULL;
    CHECK(try_create(&hs, &h.map, 0) == M68KENG_ERR_ARG);
    hs = h.services; hs.write = NULL;
    CHECK(try_create(&hs, &h.map, 0) == M68KENG_ERR_ARG);
    mp = h.map; mp.size_of = M68KENG_V1_SIZE_MAP - 1;
    CHECK(try_create(&h.services, &mp, 0) == M68KENG_ERR_SIZE);
    mp = h.map; mp.base = NULL;
    CHECK(try_create(&h.services, &mp, 0) == M68KENG_ERR_ARG);
    mp = h.map; mp.size = 0xFFF;
    CHECK(try_create(&h.services, &mp, 0) == M68KENG_ERR_ARG);
    mp = h.map; mp.num_ranges = M68KENG_MAX_RANGES + 1;
    CHECK(try_create(&h.services, &mp, 0) == M68KENG_ERR_ARG);
    mp = h.map; mp.num_ranges = 2;      /* unsorted */
    mp.ranges[0].lo = 0x2000; mp.ranges[0].hi = 0x3000; mp.ranges[0].flags = RW;
    mp.ranges[1].lo = 0x1000; mp.ranges[1].hi = 0x1800; mp.ranges[1].flags = RW;
    CHECK(try_create(&h.services, &mp, 0) == M68KENG_ERR_ARG);
    mp.ranges[0].lo = 0x1000; mp.ranges[0].hi = 0x2000;      /* overlapping */
    mp.ranges[1].lo = 0x1800; mp.ranges[1].hi = 0x3000;
    CHECK(try_create(&h.services, &mp, 0) == M68KENG_ERR_ARG);
    mp.num_ranges = 1;
    mp.ranges[0].lo = 0x1000; mp.ranges[0].hi = 0x1000;      /* empty */
    CHECK(try_create(&h.services, &mp, 0) == M68KENG_ERR_ARG);
    mp.ranges[0].hi = MIB + 2;                               /* past the size */
    CHECK(try_create(&h.services, &mp, 0) == M68KENG_ERR_ARG);
    mp.ranges[0].hi = 0x2000; mp.ranges[0].flags = 0;        /* no flag */
    CHECK(try_create(&h.services, &mp, 0) == M68KENG_ERR_ARG);
    mp.ranges[0].flags = 4;                                  /* unknown flag */
    CHECK(try_create(&h.services, &mp, 0) == M68KENG_ERR_ARG);
    CHECK(try_create(&h.services, &h.map, M68KENG_CAP_IRQ) == M68KENG_ERR_CAPS);

    /* the first failing check of the contract wins */
    hs = h.services; hs.size_of = M68KENG_V1_SIZE_HOST - 1; hs.abi_major = 2;
    CHECK(try_create(&hs, &h.map, 0) == M68KENG_ERR_SIZE);
    hs = h.services; hs.abi_major = 2; hs.read = NULL;
    CHECK(try_create(&hs, &h.map, 0) == M68KENG_ERR_VERSION);
    mp = h.map; mp.size_of = 4; mp.base = NULL;
    CHECK(try_create(&h.services, &mp, 0) == M68KENG_ERR_SIZE);
    mp = h.map; mp.base = NULL;
    CHECK(try_create(&h.services, &mp, M68KENG_CAP_IRQ) == M68KENG_ERR_ARG);

    /* exactly the v1 prefix, and an appended tail */
    hs = h.services; hs.size_of = M68KENG_V1_SIZE_HOST;
    mp = h.map; mp.size_of = M68KENG_V1_SIZE_MAP;
    CHECK(try_create(&hs, &mp, 0) == M68KENG_OK);
    memset(&hp, 0x5A, sizeof(hp));
    hp.s = h.services; hp.s.size_of = sizeof(hp);
    memset(&mpp, 0x5A, sizeof(mpp));
    mpp.m = h.map; mpp.m.size_of = sizeof(mpp);
    CHECK(try_create(&hp.s, &mpp.m, 0) == M68KENG_OK);
    CHECK(try_create(&h.services, &h.map, M68KENG_CAP_BASE) == M68KENG_OK);
    free(h.mem);
}

static void t_fpu_profile(void)
{
    struct Host h;
    struct M68KEngHost hs;
    /* An older host passes only the version 1 part of the structure. */
    void *old_host_block = malloc(M68KENG_V1_SIZE_HOST);
    struct M68KEngHost *old_host = old_host_block;
    struct M68KEngExit old_exit;
    struct M68KEngDomain *d = NULL;
    struct M68KEngCPU *c = NULL;
    const ULONG fpu = M68KENG_CAP_BASE | M68KENG_CAP_FPU;

    CHECK(old_host != NULL);
    if (old_host)
    {
        host_init(&h, 0x1000, 0);
        hs = h.services;
        hs.size_of = M68KENG_V1_SIZE_HOST;
        hs.abi_minor = M68KENG_ABI_MINOR_BASE;
        memcpy(old_host, &hs, M68KENG_V1_SIZE_HOST);
        old_exit.size_of = M68KENG_V1_SIZE_EXIT;
        h.mem[0] = 0x70; h.mem[1] = 42; /* MOVEQ #42,D0 */
        h.mem[2] = 0xF2; h.mem[4] = 0xB0; /* F-line */

        const LONG create_rc = ops->domain_create(old_host, &h, &h.map, M68KENG_CAP_BASE, &d);
        CHECK(create_rc == M68KENG_OK && d != NULL);
        if (d)
        {
            CHECK(ops->cpu_create(d, NULL, &c) == M68KENG_OK && c != NULL);
            if (c)
            {
                const LONG run_rc = ops->run(c, 16, &old_exit);
                CHECK(run_rc == M68KENG_OK && old_exit.size_of == M68KENG_V1_SIZE_EXIT &&
                      old_exit.reason == M68KENG_STOP_EXCEPTION && old_exit.vector == 11 &&
                      old_exit.pc == 2 && old_exit.retired == 1 && reg(c, R_D(0)) == 42);
                CHECK(ops->cpu_destroy(c) == M68KENG_OK);
            }
            CHECK(ops->domain_destroy(d) == M68KENG_OK);
        }

        CHECK(try_create(old_host, &h.map, fpu) == M68KENG_ERR_VERSION);
        hs.abi_minor = M68KENG_ABI_MINOR_FPU;
        memcpy(old_host, &hs, M68KENG_V1_SIZE_HOST);
        CHECK(try_create(old_host, &h.map, fpu) == M68KENG_ERR_SIZE);
        CHECK(try_create(old_host, &h.map, M68KENG_CAP_BASE) == M68KENG_OK);
        CHECK(try_create(&h.services, &h.map, fpu) == M68KENG_ERR_CAPS);
        h.services.fpu_profile = M68KENG_FPU_PROFILE_68040;
        h.services.size_of = M68KENG_V11_SIZE_HOST - 1;
        CHECK(try_create(&h.services, &h.map, fpu) == M68KENG_ERR_SIZE);
        h.services.size_of = M68KENG_V11_SIZE_HOST;
        CHECK(try_create(&h.services, &h.map, fpu) == M68KENG_OK);
        CHECK(try_create(&h.services, &h.map, M68KENG_CAP_FPU) == M68KENG_ERR_CAPS);
        CHECK(try_create(&h.services, &h.map, M68KENG_CAP_BASE) == M68KENG_OK);
        h.services.fpu_profile = 0xFFFFFFFFUL;
        CHECK(try_create(&h.services, &h.map, fpu) == M68KENG_ERR_CAPS);
        free(h.mem);
    }
    free(old_host);
}

/* The offered profile: a domain created for BASE | FPU executes FPU
   instructions in run() and fpu_step(); a BASE domain of the same engine
   keeps the LC040 Line-F stop. */
static void t_fpu_profile_domain(void)
{
    struct Host h;
    struct M68KEngDomain *d[2] = {NULL, NULL};
    struct M68KEngCPU *c[2] = {NULL, NULL};
    const ULONG caps[2] = {M68KENG_CAP_BASE, M68KENG_CAP_BASE | M68KENG_CAP_FPU};

    host_init(&h, 0x2000, 0);
    h.services.fpu_profile = M68KENG_FPU_PROFILE_68040;
    h.mem[0x1000] = 0x70; h.mem[0x1001] = 42;           /* MOVEQ #42,D0 */
    h.mem[0x1002] = 0xF2; h.mem[0x1004] = 0x00; h.mem[0x1005] = 0x80; /* FMOVE.X FP0,FP1 */
    h.mem[0x1006] = 0xA0;                               /* A-line */
    for (unsigned i = 0; i < 2; i++)
    {
        struct M68KEngExit x;
        struct M68KEngFPUStep step;

        CHECK(ops->domain_create(&h.services, &h, &h.map, caps[i], &d[i]) == M68KENG_OK && d[i]);
        if (!d[i])
            continue;
        CHECK(ops->cpu_create(d[i], NULL, &c[i]) == M68KENG_OK && c[i]);
        if (!c[i])
            continue;
        set(c[i], M68KENG_REG_PC, 0x1000);
        memset(&x, 0, sizeof(x));
        x.size_of = sizeof(x);
        CHECK(ops->run(c[i], 16, &x) == M68KENG_OK);
        if (i)
            CHECK(x.reason == M68KENG_STOP_ALINE && x.retired == 2 && x.pc == 0x1006);
        else
            CHECK(x.reason == M68KENG_STOP_EXCEPTION && x.vector == 11 && x.retired == 1 && x.pc == 0x1002);
        memset(&step, 0, sizeof(step));
        step.size_of = sizeof(step);
        step.pc = 0x1002;
        step.sr = 0x2000;
        step.opcode = 0xF200;
        step.extension = 0x0080;
        CHECK(ops->fpu_step(c[i], &step) == (i ? M68KENG_OK : M68KENG_ERR_UNSUPPORTED));
        CHECK(!i || step.next_pc == 0x1006);
        CHECK(ops->cpu_destroy(c[i]) == M68KENG_OK);
    }
    for (unsigned i = 0; i < 2; i++)
        if (d[i])
            CHECK(ops->domain_destroy(d[i]) == M68KENG_OK);
    free(h.mem);
}

static const struct M68KEngFPUState fpu_reset =
{
    .size_of = M68KENG_FPU_V1_SIZE_STATE,
    .version = M68KENG_FPU_STATE_V1,
    .internal_version = M68KENG_FPU_INTERNAL_V1
};

/* What a new CPU holds and FRESTORE of a null frame produces: the 68040
   reset image, quiet NaNs with every significand bit set. */
#define FPU_NAN {0x7FFF, 0x7FFF, 0x7FFF, 0x7FFF, 0x7FFF, 0x7FFF, 0x7FFF, 0x7FFF}
static const struct M68KEngFPUState fpu_fresh =
{
    .size_of = M68KENG_FPU_V1_SIZE_STATE,
    .version = M68KENG_FPU_STATE_V1,
    .internal_version = M68KENG_FPU_INTERNAL_V1,
    .fp_significand = {UINT64_MAX, UINT64_MAX, UINT64_MAX, UINT64_MAX,
                       UINT64_MAX, UINT64_MAX, UINT64_MAX, UINT64_MAX},
    .fp_sign_exp = FPU_NAN
};
#undef FPU_NAN

static void expect_fpu(struct M68KEngCPU *cpu, const struct M68KEngFPUState *want)
{
    struct FPUStatePlus
    {
        UQUAD head;
        struct M68KEngFPUState state;
        UBYTE tail[12];
    } buf;
    const UBYTE *bytes = (const UBYTE *)&buf;
    const size_t start = offsetof(struct FPUStatePlus, state);
    size_t i;

    memset(&buf, 0xA5, sizeof(buf));
    buf.state.size_of = sizeof(buf) - start;
    CHECK(ops->fpu_get_state(cpu, &buf.state) == M68KENG_OK);
    CHECK(buf.head == UINT64_C(0xA5A5A5A5A5A5A5A5));
    CHECK(buf.state.size_of == sizeof(buf) - start);
    for (i = start + M68KENG_FPU_V1_SIZE_STATE; i < sizeof(buf); i++)
        CHECK(bytes[i] == 0xA5);
    CHECK(buf.state.version == want->version && buf.state.internal_version == want->internal_version &&
          buf.state.internal_size == want->internal_size);
    for (i = 0; i < 8; i++)
    {
        CHECK(buf.state.fp_significand[i] == want->fp_significand[i]);
        CHECK(buf.state.fp_sign_exp[i] == want->fp_sign_exp[i]);
    }
    CHECK(buf.state.fpcr == want->fpcr && buf.state.fpsr == want->fpsr && buf.state.fpiar == want->fpiar);
}

static void t_fpu_state(void)
{
    static const struct M68KEngFPUState pattern =
    {
        .size_of = M68KENG_FPU_V1_SIZE_STATE,
        .version = M68KENG_FPU_STATE_V1,
        .internal_version = M68KENG_FPU_INTERNAL_V1,
        /* Signed zeros, low extended precision bits, infinities, small
           significand and distinct NaN payloads, kept as raw bits. */
        .fp_significand = {0, 0, UINT64_C(0x8000000000000008), UINT64_C(0x8000000000000000),
                           UINT64_C(0x8000000000000000), 1, UINT64_C(0xC0123456789ABCDE),
                           UINT64_C(0x80123456789ABCDF)},
        .fp_sign_exp = {0, 0x8000, 0x3FFF, 0x7FFF, 0xFFFF, 0, 0x7FFF, 0xFFFF},
        .fpcr = 0x12345678, .fpsr = 0x89ABCDEF, .fpiar = 0xFEDCBA98
    };
    const UWORD line_f[] = {0x702A, 0xF200, 0};  /* MOVEQ #42,D0; F-line */
    const UWORD read_data[] = {0x3010};          /* MOVE.W (A0),D0 */
    const UWORD loop[] = {0x60FE};               /* BRA.S to self */
    struct M68KEngFPUState in, saved;
    struct M68KEngExit x;
    struct M m;

    /* A short table or missing operations fail the test before any tail call. */
    CHECK(ops->size_of >= M68KENG_V11_SIZE_FPU_OPS);
    if (ops->size_of < M68KENG_V11_SIZE_FPU_OPS)
        return;
    CHECK(ops->fpu_get_state && ops->fpu_set_state);
    if (!ops->fpu_get_state || !ops->fpu_set_state)
        return;
    if (!m_open(&m, MIB, 0, 0))
    {
        CHECK(0);
        m_close(&m);
        return;
    }

    expect_fpu(m.c, &fpu_fresh);
    CHECK(ops->fpu_set_state(m.c, &pattern) == M68KENG_OK);
    in = fpu_reset;
    CHECK(ops->fpu_get_state(NULL, &in) == M68KENG_ERR_ARG);
    CHECK(ops->fpu_get_state(m.c, NULL) == M68KENG_ERR_ARG);
    CHECK(ops->fpu_set_state(NULL, &fpu_reset) == M68KENG_ERR_ARG);
    CHECK(ops->fpu_set_state(m.c, NULL) == M68KENG_ERR_ARG);
    in.size_of--;
    memcpy(&saved, &in, sizeof(in));
    CHECK(ops->fpu_get_state(m.c, &in) == M68KENG_ERR_SIZE);
    CHECK(memcmp(&in, &saved, sizeof(in)) == 0);
    CHECK(ops->fpu_set_state(m.c, &in) == M68KENG_ERR_SIZE);
    in.size_of = sizeof(in);
    in.version++;
    CHECK(ops->fpu_set_state(m.c, &in) == M68KENG_ERR_VERSION);
    in.version--;
    in.internal_version++;
    CHECK(ops->fpu_set_state(m.c, &in) == M68KENG_ERR_VERSION);
    in.internal_version--;
    in.internal_size++;
    CHECK(ops->fpu_set_state(m.c, &in) == M68KENG_ERR_SIZE);
    expect_fpu(m.c, &pattern);

    x = one(&m, loop, 1, 1);
    CHECK(x.reason == M68KENG_STOP_BUDGET && x.retired == 1);
    m.h.map.generation++;
    x = one(&m, line_f, 3, 16);
    CHECK(x.reason == M68KENG_STOP_EXCEPTION && x.vector == 11 &&
          x.pc == L_ENTRY + 2 && x.retired == 1 && reg(m.c, R_D(0)) == 42);
    expect_fpu(m.c, &pattern);

    CHECK(ops->cpu_create(m.d, &m, &m.nested) == M68KENG_OK);
    if (m.nested)
    {
        struct M68KEngFPUState outer = pattern;

        expect_fpu(m.nested, &fpu_fresh);
        put32(&m, L_HOOK + 8, L_HOOK_CODE);
        put16(&m, L_HOOK_CODE, 0x7007);      /* MOVEQ #7,D0 */
        put16(&m, L_HOOK_CODE + 2, 0x4E75);  /* RTS */
        set(m.c, R_A(0), L_HOOK);
        set(m.c, R_A(7), L_STACK);
        for (unsigned i = 0; i < 2; i++)
        {
            outer.fp_significand[2]++;
            outer.fpcr++;
            CHECK(ops->fpu_set_state(m.c, &outer) == M68KENG_OK);
            saved.size_of = M68KENG_FPU_V1_SIZE_STATE;
            CHECK(ops->fpu_get_state(m.c, &saved) == M68KENG_OK);
            CHECK(ops->fpu_set_state(m.nested, &saved) == M68KENG_OK);
            CHECK(call_hook(&m, m.c) == 7);
            expect_fpu(m.nested, &outer);
            CHECK(ops->fpu_set_state(m.nested, &pattern) == M68KENG_OK);
            expect_fpu(m.c, &outer);
        }

        /* A leaf call cannot snapshot either CPU while the domain is busy. */
        in = fpu_reset;
        memcpy(&saved, &in, sizeof(in));
        m.h.probe_cpu = m.nested;
        m.h.probe_fpu = &in;
        add_range(&m.h, L_DATA, L_DATA + 2, M68KENG_RANGE_READ_HOST);
        m.h.map.generation++;
        set(m.c, R_A(0), L_DATA);
        x = one(&m, read_data, 1, 16);
        CHECK(ended(&x) && x.retired == 1 && m.h.nlog == 1);
        m.h.probe_cpu = NULL;
        m.h.probe_fpu = NULL;
        CHECK(memcmp(&in, &saved, sizeof(in)) == 0);
        expect_fpu(m.nested, &pattern);

        /* Reuse the slot for an invocation without an outer FP context. */
        CHECK(ops->fpu_set_state(m.nested, &fpu_reset) == M68KENG_OK);
        CHECK(reg(m.nested, R_D(0)) == 7 && reg(m.nested, M68KENG_REG_PC) == NEST_SENTINEL);
        set(m.c, R_A(0), L_HOOK);
        CHECK(call_hook(&m, m.c) == 7);
        expect_fpu(m.nested, &fpu_reset);
        expect_fpu(m.c, &outer);
    }
    m_close(&m);
}

static void t_fpu_dispatch(void)
{
    const UWORD program[] = {0x702A, 0xF200, 0x0080, 0xF200, 0x0100, 0x4E71};
    struct M68KEngFPUState want = fpu_reset;
    struct M68KEngFPUStep step =
    {
        .size_of = sizeof(step), .pc = L_ENTRY + 6, .sr = 0x8000,
        .opcode = 0xF200, .next_pc = 0xABCDEF00
    };
    struct M68KEngExit x;
    struct M m;

    if (!m_open(&m, MIB, 0, 0))
    {
        CHECK(0);
        m_close(&m);
        return;
    }

    CHECK(ops->fpu_step(m.c, &step) == M68KENG_ERR_UNSUPPORTED);
    CHECK(step.next_pc == 0xABCDEF00);
    x = one(&m, program, sizeof(program) / sizeof(*program), 2);
    CHECK(x.reason == M68KENG_STOP_EXCEPTION && x.vector == 11 && x.retired == 1);
    expect_fpu(m.c, &fpu_fresh);

    /* Zero registers in place of the reset NaNs, so FP0 moves +0. */
    CHECK(ops->fpu_set_state(m.c, &want) == M68KENG_OK);
    m68kjit_test_enable_fpu(m.d);
    x = one(&m, program, sizeof(program) / sizeof(*program), 2);
    CHECK(x.reason == M68KENG_STOP_BUDGET && x.retired == 2 && x.pc == step.pc);
    CHECK(reg(m.c, R_D(0)) == 42 && reg(m.c, M68KENG_REG_PC) == step.pc);
    want.fpsr = 0x04000000;  /* FMOVE of positive zero */
    want.fpiar = L_ENTRY + 2;
    expect_fpu(m.c, &want);

    add_range(&m.h, step.pc + 2, step.pc + 4, M68KENG_RANGE_READ_HOST);
    m.h.map.generation++;
    x.size_of = sizeof(x);
    CHECK(ops->run(m.c, 2, &x) == M68KENG_OK);
    CHECK(x.reason == M68KENG_STOP_UNSUPPORTED && x.retired == 0 &&
          x.pc == step.pc && m.h.nlog == 0);
    expect_fpu(m.c, &want);

    step.size_of = M68KENG_FPU_V1_SIZE_STEP - 1;
    CHECK(ops->fpu_step(m.c, &step) == M68KENG_ERR_SIZE);
    step.size_of = sizeof(step);
    step.extension = 0x5C01; /* Undefined FMOVECR selector. */
    CHECK(ops->fpu_step(m.c, &step) == M68KENG_ERR_UNSUPPORTED);
    CHECK(step.next_pc == 0xABCDEF00);
    expect_fpu(m.c, &want);

    step.extension = 0x0026; /* FSCALE FP0,FP0 with prefetched command. */
    CHECK(ops->fpu_step(m.c, &step) == M68KENG_OK);
    CHECK(step.next_pc == step.pc + 4 && step.sr == 0x8000 && !m.h.nlog);
    want.fpiar = step.pc;
    expect_fpu(m.c, &want);

    step.extension = 0x0100;
    step.next_pc = 0xABCDEF00;
    CHECK(ops->fpu_step(m.c, &step) == M68KENG_OK);
    CHECK(step.next_pc == step.pc + 4 && step.sr == 0x8000 && !m.h.nlog);
    CHECK(reg(m.c, M68KENG_REG_PC) == step.pc && reg(m.c, R_D(0)) == 42);
    expect_fpu(m.c, &want);
    m_close(&m);
}

/* ---- 3. allocation failure ---------------------------------------------------- */

static void t_alloc_failure(void)
{
    struct Host h;
    struct M68KEngDomain *d = NULL;
    struct M68KEngCPU *c = NULL;
    long n, found = 0;

    host_init(&h, MIB, 0);
    for (n = 1; n < 32 && !found; n++)
    {
        long live = m68kjit_test_allocs_live, exec = m68kjit_test_exec_live;
        LONG rc;

        m68kjit_test_fail_alloc_at = n;
        rc = ops->domain_create(&h.services, &h, &h.map, 0, &d);
        if (rc == M68KENG_OK)
            found = n;
        else
            CHECK(rc == M68KENG_ERR_NOMEM && d == NULL && m68kjit_test_allocs_live == live && m68kjit_test_exec_live == exec);
    }
    m68kjit_test_fail_alloc_at = 0;
    printf("  domain_create: %ld allocations\n", found - 1);
    CHECK(found == 9 && d != NULL);
    found = 0;
    for (n = 1; n < 32 && !found && d; n++)
    {
        long live = m68kjit_test_allocs_live;
        LONG rc;

        m68kjit_test_fail_alloc_at = n;
        rc = ops->cpu_create(d, NULL, &c);
        if (rc == M68KENG_OK)
            found = n;
        else
            CHECK(rc == M68KENG_ERR_NOMEM && c == NULL && m68kjit_test_allocs_live == live);
    }
    m68kjit_test_fail_alloc_at = 0;
    printf("  cpu_create: %ld allocations\n", found - 1);
    CHECK(found == 4 && c != NULL);
    if (c)
        CHECK(ops->cpu_destroy(c) == M68KENG_OK);
    if (d)
        CHECK(ops->domain_destroy(d) == M68KENG_OK);
    free(h.mem);
}

/* ---- 4. lifecycle and leaks ------------------------------------------------------ */

static void t_lifecycle(void)
{
    struct Host h;
    struct M68KEngStats s;
    int round;

    host_init(&h, 2 * MIB, 0);
    CHECK(ops->domain_destroy(NULL) == M68KENG_ERR_ARG);
    CHECK(ops->cpu_destroy(NULL) == M68KENG_ERR_ARG);
    CHECK(ops->get_stats(NULL, &s) == M68KENG_ERR_ARG);
    for (round = 0; round < 3; round++)
    {
        struct M68KEngDomain *d = NULL;
        struct M68KEngCPU *c[4];
        int i;

        CHECK(ops->domain_create(&h.services, &h, &h.map, 0, &d) == M68KENG_OK);
        if (!d)
            break;
        for (i = 0; i < 4; i++)
            CHECK(ops->cpu_create(d, NULL, &c[i]) == M68KENG_OK);
        memset(&s, 0, sizeof(s));
        s.size_of = sizeof(s);
        /* a domain starts with 1 MiB of code memory */
        CHECK(ops->get_stats(d, &s) == M68KENG_OK && s.cpus == 4 && s.code_bytes == (1u << 20));
        CHECK(m68kjit_test_exec_live == (1 << 20));
        CHECK(ops->domain_destroy(d) == M68KENG_ERR_STATE);
        CHECK(ops->get_stats(d, &s) == M68KENG_OK && s.cpus == 4);
        for (i = 0; i < 4; i++)
            CHECK(ops->cpu_destroy(c[i]) == M68KENG_OK);
        CHECK(ops->get_stats(d, &s) == M68KENG_OK && s.cpus == 0);
        CHECK(ops->domain_destroy(d) == M68KENG_OK);
        CHECK(m68kjit_test_allocs_live == 0 && m68kjit_test_exec_live == 0);
    }
    free(h.mem);
}

/* ---- 5. registers ---------------------------------------------------------------- */

static void t_registers(void)
{
    struct M m;
    ULONG r, v;

    CHECK(m_open(&m, MIB, 0, 0));
    for (r = 0; r < 16; r++)
        CHECK(reg(m.c, r) == 0);
    CHECK(reg(m.c, M68KENG_REG_PC) == 0 && reg(m.c, M68KENG_REG_SR) == 0x2700);
    for (r = 0; r < 16; r++)
        set(m.c, r, 0x11110000u + r);
    set(m.c, M68KENG_REG_PC, 0x2468);
    for (r = 0; r < 16; r++)
        CHECK(reg(m.c, r) == 0x11110000u + r);
    CHECK(reg(m.c, M68KENG_REG_PC) == 0x2468);
    set(m.c, M68KENG_REG_SR, 0x2715);
    CHECK(reg(m.c, M68KENG_REG_SR) == 0x2715);
    CHECK(ops->set_reg(m.c, M68KENG_REG_SR, 0x0015) == M68KENG_ERR_UNSUPPORTED);   /* S clear */
    CHECK(ops->set_reg(m.c, M68KENG_REG_SR, 0xA715) == M68KENG_ERR_UNSUPPORTED);   /* T1 */
    CHECK(ops->set_reg(m.c, M68KENG_REG_SR, 0x6715) == M68KENG_ERR_UNSUPPORTED);   /* T0 */
    CHECK(ops->set_reg(m.c, M68KENG_REG_SR, 0x3715) == M68KENG_ERR_UNSUPPORTED);   /* M */
    CHECK(reg(m.c, M68KENG_REG_SR) == 0x2715);
    set(m.c, M68KENG_REG_SR, 0x2FFF);                                           /* reserved bits dropped */
    CHECK(reg(m.c, M68KENG_REG_SR) == 0x271F);
    CHECK(ops->get_reg(m.c, M68KENG_REG_COUNT, &v) == M68KENG_ERR_ARG);
    CHECK(ops->set_reg(m.c, M68KENG_REG_COUNT, 0) == M68KENG_ERR_ARG);
    CHECK(ops->get_reg(m.c, 0, NULL) == M68KENG_ERR_ARG);
    CHECK(ops->get_reg(NULL, 0, &v) == M68KENG_ERR_ARG);
    m_close(&m);
}

/* ---- 6. A-line ---------------------------------------------------------------------- */

static void t_aline(void)
{
    static const UWORD code[] = { 0x7005, 0x7207, 0xA123, 0x7401, 0xA124 };
    struct M m;
    struct M68KEngExit x;

    CHECK(m_open(&m, MIB, 0, 0));
    words(&m, code, 5);
    set(m.c, R_A(7), L_STACK);
    set(m.c, M68KENG_REG_PC, L_ENTRY);
    memset(&x, 0, sizeof(x));
    x.size_of = sizeof(x);
    CHECK(ops->run(m.c, 100, &x) == M68KENG_OK);
    CHECK(x.reason == M68KENG_STOP_ALINE && x.pc == L_ENTRY + 4 && x.opcode == 0xA123 && x.retired == 2);
    CHECK(reg(m.c, R_D(0)) == 5 && reg(m.c, R_D(1)) == 7 && reg(m.c, M68KENG_REG_PC) == L_ENTRY + 4);
    set(m.c, M68KENG_REG_PC, L_ENTRY + 6);
    CHECK(ops->run(m.c, 100, &x) == M68KENG_OK);
    CHECK(x.reason == M68KENG_STOP_ALINE && x.pc == L_ENTRY + 8 && x.opcode == 0xA124 && x.retired == 1);
    CHECK(reg(m.c, R_D(2)) == 1);
    m_close(&m);
}

/* ---- 7. sentinels and fetch ----------------------------------------------------------- */

static void t_fetch(void)
{
    static const UWORD jmp_custom[] = { 0x4EF9, 0x00DF, 0xF000 };
    struct M m;
    struct M68KEngExit x;
    ULONG s;

    CHECK(m_open(&m, MIB, 0, 0));
    for (s = 0; s < 2; s++)
    {
        ULONG sentinel = s ? NEST_SENTINEL : SENTINEL;

        put16(&m, L_ENTRY, 0x4E75);                      /* RTS */
        put32(&m, L_STACK - 4, sentinel);
        CHECK(ops->invalidate(m.d, L_ENTRY, 2) == M68KENG_OK);
        set(m.c, R_A(7), L_STACK - 4);
        set(m.c, M68KENG_REG_PC, L_ENTRY);
        memset(&x, 0, sizeof(x));
        x.size_of = sizeof(x);
        CHECK(ops->run(m.c, 100, &x) == M68KENG_OK);
        CHECK(x.reason == M68KENG_STOP_PC_OUTSIDE && x.pc == sentinel && x.address == sentinel && x.retired == 1);
    }
    set(m.c, M68KENG_REG_PC, L_ENTRY + 1);
    CHECK(ops->run(m.c, 100, &x) == M68KENG_OK);
    CHECK(x.reason == M68KENG_STOP_EXCEPTION && x.vector == 3 && x.pc == L_ENTRY + 1 && x.retired == 0);
    CHECK(reg(m.c, M68KENG_REG_PC) == L_ENTRY + 1);
    /* MOVE.L #imm,D0 whose second immediate word is past the end */
    put16(&m, MIB - 4, 0x203C);
    put16(&m, MIB - 2, 0x1234);
    set(m.c, M68KENG_REG_PC, MIB - 4);
    CHECK(ops->run(m.c, 100, &x) == M68KENG_OK);
    CHECK(x.reason == M68KENG_STOP_PC_OUTSIDE && x.pc == MIB - 4 && x.address == MIB && x.retired == 0);
    m_close(&m);

    CHECK(m_open(&m, 32 * MIB, 0, 1));
    set(m.c, M68KENG_REG_PC, 0xBFD000u);                     /* a READ_HOST range */
    memset(&x, 0, sizeof(x));
    x.size_of = sizeof(x);
    CHECK(ops->run(m.c, 100, &x) == M68KENG_OK);
    CHECK(x.reason == M68KENG_STOP_PC_OUTSIDE && x.pc == 0xBFD000u && x.address == 0xBFD000u);
    x = one(&m, jmp_custom, 3, 100);
    CHECK(x.reason == M68KENG_STOP_PC_OUTSIDE && x.pc == 0xDFF000u && x.retired == 1);
    CHECK(m.h.nlog == 0);                                 /* a fetch never goes to the host */
    m_close(&m);
}

/* One run of c from pc with budget 64. */
static struct M68KEngExit run_at(struct M68KEngCPU *c, ULONG pc)
{
    struct M68KEngExit x;

    set(c, M68KENG_REG_PC, pc);
    memset(&x, 0, sizeof(x));
    x.size_of = sizeof(x);
    CHECK(ops->run(c, 64, &x) == M68KENG_OK);
    return x;
}

static void mark_regs(struct M68KEngCPU *c)
{
    ULONG r;

    for (r = 0; r < 4; r++)
        set(c, R_D(r), 0xD0D0D0D0u + r);
}

/* A map change with no invalidate: the bytes stay, only the READ_HOST
   ranges and the generation change. No CPU of the domain may execute code
   decoded under the old fetch rules, the one whose run takes the new map
   or the other. */
static void t_map_change(void)
{
    const ULONG one_insn = L_ENTRY, three = L_ENTRY + 0x100;
    struct M68KEngCPU *cpu[2];
    struct M m;
    struct M68KEngExit x;
    unsigned i;

    CHECK(m_open(&m, MIB, 0, 0));
    cpu[0] = m.c;
    CHECK(ops->cpu_create(m.d, NULL, &cpu[1]) == M68KENG_OK);
    m.pc = one_insn;
    ld(&m, 0, 0x11223344u);                 /* MOVE.L #$11223344,D0: words at +2 and +4 */
    w(&m, 0xA000);
    m.pc = three;
    w(&m, 0x7201); w(&m, 0x7402);           /* MOVEQ #1,D1; MOVEQ #2,D2 */
    w(&m, 0x7603); w(&m, 0xA000);           /* MOVEQ #3,D3 at +4 */
    CHECK(ops->invalidate(m.d, L_ENTRY, 0x200) == M68KENG_OK);   /* the host wrote code */

    /* both CPUs translate and run both blocks under the first map */
    for (i = 0; i < 2; i++)
    {
        mark_regs(cpu[i]);
        x = run_at(cpu[i], one_insn);
        CHECK(x.reason == M68KENG_STOP_ALINE && x.pc == one_insn + 6 && x.retired == 1 && reg(cpu[i], R_D(0)) == 0x11223344u);
        x = run_at(cpu[i], three);
        CHECK(x.reason == M68KENG_STOP_ALINE && x.pc == three + 6 && x.retired == 3 && reg(cpu[i], R_D(3)) == 3);
    }

    /* a READ_HOST range over the second immediate word: the second CPU
       takes the new map, the first one runs after it */
    m.h.map.num_ranges = 0;
    add_range(&m.h, one_insn + 4, one_insn + 6, M68KENG_RANGE_READ_HOST);
    m.h.map.generation++;
    m.h.nlog = 0;
    for (i = 2; i-- > 0;)
    {
        mark_regs(cpu[i]);
        x = run_at(cpu[i], one_insn);
        CHECK(x.reason == M68KENG_STOP_PC_OUTSIDE && x.pc == one_insn && x.address == one_insn + 4 && x.retired == 0);
        CHECK(reg(cpu[i], R_D(0)) == 0xD0D0D0D0u && reg(cpu[i], M68KENG_REG_PC) == one_insn);
    }

    /* and one over the third opcode of the other block */
    add_range(&m.h, three + 4, three + 6, M68KENG_RANGE_READ_HOST);
    m.h.map.generation++;
    for (i = 0; i < 2; i++)
    {
        mark_regs(cpu[i]);
        x = run_at(cpu[i], three);
        CHECK(x.reason == M68KENG_STOP_PC_OUTSIDE && x.pc == three + 4 && x.address == three + 4 && x.retired == 2);
        CHECK(reg(cpu[i], R_D(1)) == 1 && reg(cpu[i], R_D(2)) == 2 && reg(cpu[i], R_D(3)) == 0xD0D0D0D3u);
    }
    CHECK(m.h.nlog == 0);                   /* a fetch never goes to the host */

    /* the ranges removed: the fetches that failed now succeed */
    m.h.map.num_ranges = 0;
    m.h.map.generation++;
    for (i = 0; i < 2; i++)
    {
        mark_regs(cpu[i]);
        x = run_at(cpu[i], three);
        CHECK(x.reason == M68KENG_STOP_ALINE && x.pc == three + 6 && x.retired == 3 && reg(cpu[i], R_D(3)) == 3);
        x = run_at(cpu[i], one_insn);
        CHECK(x.reason == M68KENG_STOP_ALINE && x.pc == one_insn + 6 && x.retired == 1 && reg(cpu[i], R_D(0)) == 0x11223344u);
    }

    /* a WRITE_HOST range over the code does not touch instruction fetch */
    add_range(&m.h, L_ENTRY, L_ENTRY + 0x200, M68KENG_RANGE_WRITE_HOST);
    m.h.map.generation++;
    for (i = 0; i < 2; i++)
    {
        mark_regs(cpu[i]);
        x = run_at(cpu[i], one_insn);
        CHECK(x.reason == M68KENG_STOP_ALINE && x.retired == 1 && reg(cpu[i], R_D(0)) == 0x11223344u);
        x = run_at(cpu[i], three);
        CHECK(x.reason == M68KENG_STOP_ALINE && x.retired == 3 && reg(cpu[i], R_D(3)) == 3);
    }
    CHECK(m.h.nlog == 0);
    CHECK(ops->cpu_destroy(cpu[1]) == M68KENG_OK);
    m_close(&m);
}

/* ---- 8. memory routing -------------------------------------------------------------- */

static void t_routing(void)
{
    static const UWORD move_b[] = { 0x1080 };            /* MOVE.B D0,(A0) */
    static const UWORD move_w_load[] = { 0x3210 };       /* MOVE.W (A0),D1 */
    static const UWORD move_l[] = { 0x2082 };            /* MOVE.L D2,(A0) */
    static const UWORD move_w[] = { 0x3082 };            /* MOVE.W D2,(A0) */
    static const UWORD guard_store[] = { 0x21C2, 0x0004 };   /* MOVE.L D2,$4.W */
    static const UWORD guard_load[] = { 0x2638, 0x0004 };    /* MOVE.L $4.W,D3 */
    static const UWORD rmw[] = { 0x5250 };               /* ADDQ.W #1,(A0) */
    static const UWORD movem[] = { 0x48D0, 0x0003 };     /* MOVEM.L D0-D1,(A0) */
    static const UWORD far_load[] = { 0x2839, 0x0200, 0x0000 };   /* MOVE.L $2000000,D4 */
    static const UWORD stop_prog[] = { 0x7001, 0x3080, 0x7002 };  /* MOVEQ #1,D0; MOVE.W D0,(A0); MOVEQ #2,D0 */
    struct M m;
    struct M68KEngExit x;

    CHECK(m_open(&m, 32 * MIB, 0, 1));
    set(m.c, R_A(7), L_STACK);
    set(m.c, R_D(0), 0x5A);
    set(m.c, R_D(1), 0x77777777u);
    set(m.c, R_D(2), 0x11223344u);

    set(m.c, R_A(0), 0xBFE001u);
    x = one(&m, move_b, 1, 64);
    CHECK(x.reason == M68KENG_STOP_ALINE && m.h.nlog == 1 && logged(&m.h, 0, 1, 0xBFE001u, 1));
    CHECK(m.h.log[0].value == 0x5A && m.h.log[0].pc == L_ENTRY);

    set(m.c, R_A(0), 0xDFF006u);
    x = one(&m, move_w_load, 1, 64);
    CHECK(ended(&x) && m.h.nlog == 1 && logged(&m.h, 0, 0, 0xDFF006u, 2) && reg(m.c, R_D(1)) == 0x77770000u);

    set(m.c, R_A(0), 0xDFF000u);
    x = one(&m, move_l, 1, 64);
    CHECK(ended(&x) && m.h.nlog == 2 && logged(&m.h, 0, 1, 0xDFF000u, 2) && logged(&m.h, 1, 1, 0xDFF002u, 2));
    CHECK(m.h.log[0].value == 0x1122 && m.h.log[1].value == 0x3344);

    set(m.c, R_A(0), 0xDFEFFEu);                          /* the first word direct */
    x = one(&m, move_l, 1, 64);
    CHECK(ended(&x) && m.h.nlog == 1 && logged(&m.h, 0, 1, 0xDFF000u, 2) && get16(&m, 0xDFEFFEu) == 0x1122);

    set(m.c, R_A(0), 0x10001u);                           /* misaligned, direct */
    x = one(&m, move_l, 1, 64);
    CHECK(ended(&x) && m.h.nlog == 0 && get32(&m, 0x10001u) == 0x11223344u);

    put32(&m, 4, 0xCAFEF00Du);
    x = one(&m, guard_store, 2, 64);
    CHECK(ended(&x) && m.h.nlog == 2 && logged(&m.h, 0, 1, 4, 2) && logged(&m.h, 1, 1, 6, 2) && get32(&m, 4) == 0xCAFEF00Du);
    x = one(&m, guard_load, 2, 64);
    CHECK(ended(&x) && m.h.nlog == 0 && reg(m.c, R_D(3)) == 0xCAFEF00Du);

    set(m.c, R_A(0), 0xDFF010u);
    x = one(&m, rmw, 1, 64);
    CHECK(ended(&x) && m.h.nlog == 2 && logged(&m.h, 0, 0, 0xDFF010u, 2) && logged(&m.h, 1, 1, 0xDFF010u, 2) &&
          m.h.log[1].value == 1);

    set(m.c, R_A(0), 0xDFF020u);
    x = one(&m, movem, 2, 64);
    CHECK(ended(&x) && m.h.nlog == 4 && logged(&m.h, 0, 1, 0xDFF020u, 2) && logged(&m.h, 1, 1, 0xDFF022u, 2) &&
          logged(&m.h, 2, 1, 0xDFF024u, 2) && logged(&m.h, 3, 1, 0xDFF026u, 2));

    x = one(&m, far_load, 3, 64);
    CHECK(ended(&x) && m.h.nlog == 2 && logged(&m.h, 0, 0, 32 * MIB, 2) && logged(&m.h, 1, 0, 32 * MIB + 2, 2) &&
          reg(m.c, R_D(4)) == 0);

    /* a bitplane range the host adds, then moves */
    m.h.map.ranges[4] = m.h.map.ranges[3];
    m.h.map.ranges[3] = m.h.map.ranges[2];
    m.h.map.ranges[2].lo = 0x200000u; m.h.map.ranges[2].hi = 0x201000u; m.h.map.ranges[2].flags = M68KENG_RANGE_WRITE_HOST;
    m.h.map.num_ranges = 5;
    m.h.map.generation++;
    set(m.c, R_A(0), 0x200000u);
    x = one(&m, move_w, 1, 64);
    CHECK(ended(&x) && m.h.nlog == 1 && logged(&m.h, 0, 1, 0x200000u, 2) && get16(&m, 0x200000u) == 0x3344);
    m.h.map.ranges[2].lo = 0x300000u; m.h.map.ranges[2].hi = 0x301000u;
    m.h.map.generation++;
    set(m.c, R_D(2), 0x55556666u);
    x = one(&m, move_w, 1, 64);
    CHECK(ended(&x) && m.h.nlog == 0 && get16(&m, 0x200000u) == 0x6666);
    set(m.c, R_A(0), 0x300000u);
    x = one(&m, move_w, 1, 64);
    CHECK(m.h.nlog == 1 && logged(&m.h, 0, 1, 0x300000u, 2));

    /* a map that changes its size is refused before anything runs */
    m.h.map.size = 16 * MIB;
    m.h.map.generation++;
    memset(&x, 0, sizeof(x));
    x.size_of = sizeof(x);
    CHECK(ops->run(m.c, 64, &x) == M68KENG_ERR_ARG && x.reason == 0);
    m.h.map.size = 32 * MIB;
    m.h.map.generation++;

    /* engine calls from a callback are refused */
    m.h.probe_cpu = m.c;
    set(m.c, R_A(0), 0xDFF006u);
    x = one(&m, move_w_load, 1, 64);
    CHECK(m.h.probe_get_reg == M68KENG_ERR_STATE && m.h.probe_run == M68KENG_ERR_STATE && x.reason == M68KENG_STOP_ALINE);
    m.h.probe_cpu = NULL;

    /* the host stops the run: terminal, PC at the accessing instruction */
    m.h.stop_addr = 0xDFF040u;
    m.h.stop_armed = 1;
    set(m.c, R_A(0), 0xDFF040u);
    x = one(&m, stop_prog, 3, 64);
    CHECK(x.reason == M68KENG_STOP_HOST && x.pc == L_ENTRY + 2 && reg(m.c, R_D(0)) == 1 && x.retired <= 1);
    m.h.stop_armed = 0;
    m_close(&m);
}

static struct M68KEngExit run_budget(struct M68KEngCPU *c, ULONG budget)
{
    struct M68KEngExit x;

    memset(&x, 0, sizeof(x));
    x.size_of = sizeof(x);
    CHECK(ops->run(c, budget, &x) == M68KENG_OK);
    return x;
}

static void mmio_yield_basic(struct M *m)
{
    /* Register-displacement: MOVE.W #$8080,$7C(A4); NOP; MOVE.W (A4),D4 */
    static const UWORD disp_seq[] = { 0x397C, 0x8080, 0x007C, 0x4E71, 0x3814 };
    /* Register-indirect: MOVE.W #$C000,(A0); NOP; MOVEQ #1,D0 */
    static const UWORD ind_seq[] = { 0x30BC, 0xC000, 0x4E71, 0x7001 };
    /* Absolute-long: MOVE.W #$8080,$00DFF09C; NOP; MOVEQ #2,D0 */
    static const UWORD abs_seq[] = { 0x33FC, 0x8080, 0x00DF, 0xF09C, 0x4E71, 0x7002 };
    /* Simulated IRQ boundary: MOVE.W #$8080,(A0); MOVE.L (A1),D0; MOVE.L D2,D3 */
    static const UWORD irq_seq[] = { 0x30BC, 0x8080, 0x2011, 0x2602 };
    /* Postincrement + dead-CCR overwrite: MOVE.W #$8080,(A0)+; MOVEQ #0,D1 */
    static const UWORD post_seq[] = { 0x30FC, 0x8080, 0x7200 };
    /* Byte write to CIA ICR: MOVE.B #$81,(A0); NOP */
    static const UWORD cia_b[] = { 0x10BC, 0x0081, 0x4E71 };
    /* Longword write spanning INTENA+INTREQ: MOVE.L #$80808080,(A0)+; NOP */
    static const UWORD long_seq[] = { 0x20FC, 0x8080, 0x8080, 0x4E71 };
    /* A7 byte postincrement: MOVE.B #$81,(A7)+; MOVEQ #0,D1 */
    static const UWORD a7b_seq[] = { 0x1EFC, 0x0081, 0x7200 };
    /* Same-register MOVE with two updates: MOVE.W (A0)+,(A0)+; MOVEQ #0,D1 */
    static const UWORD same_seq[] = { 0x30D8, 0x7200 };
    /* CLR.W (A0)+; MOVEQ #1,D0  and  CLR.W (A0)+; NOP */
    static const UWORD clr_seq[] = { 0x4258, 0x7001 };
    static const UWORD clr_nop[] = { 0x4258, 0x4E71 };
    struct M68KEngExit x;

    /* 1. Simulated IRQ boundary: MMIO write sets a pending flag in the C host,
       which patches memory and D2 at the STOP_BUDGET boundary (no 68k handler
       runs), and the very next instruction observes both updates. */
    {
        unsigned handled = 0;

        put32(m, L_DATA, 0x11111111u);
        set(m->c, R_A(0), 0xDFF09Cu);
        set(m->c, R_A(1), L_DATA);
        set(m->c, R_D(0), 0);
        set(m->c, R_D(2), 0);
        set(m->c, R_D(3), 0);
        m->h.irq_addr = 0xDFF09Cu;
        m->h.irq_armed = 1;
        m->h.irq_pending = 0;
        x = one(m, irq_seq, 4, 64);
        while (x.reason == M68KENG_STOP_BUDGET)
        {
            if (m->h.irq_pending)
            {
                m->h.irq_pending = 0;
                handled++;
                put32(m, L_DATA, 0xDEADBEEFu);
                set(m->c, R_D(2), 0xCAFEBABEu);
            }
            x = run_budget(m->c, 64);
        }
        m->h.irq_armed = 0;
        CHECK(x.reason == M68KENG_STOP_ALINE && handled == 1);
        CHECK(reg(m->c, R_D(0)) == 0xDEADBEEFu && reg(m->c, R_D(3)) == 0xCAFEBABEu);
    }

    /* 2. Register-displacement custom write exits before NOP and INTREQR read,
       materializing deferred NZVC in the stub while preserving X. */
    set(m->c, M68KENG_REG_SR, 0x2010u);
    set(m->c, R_A(4), 0xDFF01Eu);
    set(m->c, R_D(4), 0x12345678u);
    x = one(m, disp_seq, 5, 64);
    CHECK(x.reason == M68KENG_STOP_BUDGET && x.pc == L_ENTRY + 6 && x.retired == 1);
    CHECK(m->h.nlog == 1 && logged(&m->h, 0, 1, 0xDFF09Au, 2) && m->h.log[0].value == 0x8080);
    CHECK((reg(m->c, M68KENG_REG_SR) & 0x1Fu) == 0x18u && reg(m->c, R_D(4)) == 0x12345678u);
    x = run_budget(m->c, 64);
    CHECK(x.reason == M68KENG_STOP_ALINE && x.retired == 2 && m->h.nlog == 2 &&
          logged(&m->h, 1, 0, 0xDFF01Eu, 2));

    /* 3. Register-indirect and absolute-long custom writes yield before NOP */
    set(m->c, R_A(0), 0xDFF09Au);
    set(m->c, R_D(0), 0);
    x = one(m, ind_seq, 4, 64);
    CHECK(x.reason == M68KENG_STOP_BUDGET && x.pc == L_ENTRY + 4 && x.retired == 1);
    CHECK(m->h.nlog == 1 && logged(&m->h, 0, 1, 0xDFF09Au, 2) && reg(m->c, R_D(0)) == 0);
    x = run_budget(m->c, 64);
    CHECK(x.reason == M68KENG_STOP_ALINE && x.retired == 2 && reg(m->c, R_D(0)) == 1);

    set(m->c, R_D(0), 0);
    x = one(m, abs_seq, 6, 64);
    CHECK(x.reason == M68KENG_STOP_BUDGET && x.pc == L_ENTRY + 8 && x.retired == 1);
    CHECK(m->h.nlog == 1 && logged(&m->h, 0, 1, 0xDFF09Cu, 2) && reg(m->c, R_D(0)) == 0);

    /* 4. Postincrement, CIA byte, longword, A7 byte step, and same-reg MOVE */
    set(m->c, M68KENG_REG_SR, 0x2010u);
    set(m->c, R_A(0), 0xDFF09Au);
    set(m->c, R_D(1), 9);
    x = one(m, post_seq, 3, 64);
    CHECK(x.reason == M68KENG_STOP_BUDGET && x.pc == L_ENTRY + 4 && x.retired == 1);
    CHECK(reg(m->c, R_A(0)) == 0xDFF09Cu && (reg(m->c, M68KENG_REG_SR) & 0x1Fu) == 0x18u);
    CHECK(reg(m->c, R_D(1)) == 9);

    set(m->c, R_A(0), 0xBFED01u);
    x = one(m, cia_b, 3, 64);
    CHECK(x.reason == M68KENG_STOP_BUDGET && x.pc == L_ENTRY + 4 && x.retired == 1);
    CHECK(m->h.nlog == 1 && logged(&m->h, 0, 1, 0xBFED01u, 1) && m->h.log[0].value == 0x81);

    set(m->c, M68KENG_REG_SR, 0x2000u);
    set(m->c, R_A(0), 0xDFF09Au);
    x = one(m, long_seq, 4, 64);
    CHECK(x.reason == M68KENG_STOP_BUDGET && x.pc == L_ENTRY + 6 && x.retired == 1);
    CHECK(m->h.nlog == 2 && logged(&m->h, 0, 1, 0xDFF09Au, 2) &&
          logged(&m->h, 1, 1, 0xDFF09Cu, 2));
    CHECK(reg(m->c, R_A(0)) == 0xDFF09Eu && (reg(m->c, M68KENG_REG_SR) & 0x0Fu) == 0x08u);

    set(m->c, M68KENG_REG_SR, 0x2010u);
    set(m->c, R_A(7), 0xBFED01u);
    x = one(m, a7b_seq, 3, 64);
    CHECK(x.reason == M68KENG_STOP_BUDGET && x.pc == L_ENTRY + 4 && x.retired == 1);
    CHECK(reg(m->c, R_A(7)) == 0xBFED03u && (reg(m->c, M68KENG_REG_SR) & 0x1Fu) == 0x18u);
    set(m->c, R_A(7), L_STACK);

    put16(m, 0xDFEFFEu, 0x8001u);
    set(m->c, M68KENG_REG_SR, 0x2010u);
    set(m->c, R_A(0), 0xDFEFFEu);
    x = one(m, same_seq, 2, 64);
    CHECK(x.reason == M68KENG_STOP_BUDGET && x.pc == L_ENTRY + 2 && x.retired == 1);
    CHECK(m->h.nlog == 1 && logged(&m->h, 0, 1, 0xDFF000u, 2) && m->h.log[0].value == 0x8001u);
    CHECK(reg(m->c, R_A(0)) == 0xDFF002u && (reg(m->c, M68KENG_REG_SR) & 0x1Fu) == 0x18u);

    /* 5. CLR.W materializes Z on yield (keeping X), preserves CCR on abort */
    set(m->c, M68KENG_REG_SR, 0x2018u);
    set(m->c, R_A(0), 0xDFF09Cu);
    set(m->c, R_D(0), 5);
    x = one(m, clr_seq, 2, 64);
    CHECK(x.reason == M68KENG_STOP_BUDGET && x.pc == L_ENTRY + 2 && x.retired == 1);
    CHECK(reg(m->c, R_A(0)) == 0xDFF09Eu && (reg(m->c, M68KENG_REG_SR) & 0x1Fu) == 0x14u);
    CHECK(reg(m->c, R_D(0)) == 5);

    m->h.stop_addr = 0xDFF040u;
    m->h.stop_armed = 1;
    set(m->c, M68KENG_REG_SR, 0x2008u);
    set(m->c, R_A(0), 0xDFF040u);
    x = one(m, clr_nop, 2, 64);
    m->h.stop_armed = 0;
    CHECK(x.reason == M68KENG_STOP_HOST && x.pc == L_ENTRY && x.retired == 0);
    CHECK(m->h.nlog == 1 && logged(&m->h, 0, 1, 0xDFF040u, 2));
    CHECK(reg(m->c, R_A(0)) == 0xDFF040u && (reg(m->c, M68KENG_REG_SR) & 0x1Fu) == 0x08u);
}

static void mmio_yield_rmw_and_ea(struct M *m)
{
    /* K_QUICK / K_BIT: ADDQ.W #1,(A0); NOP  and  BSET #7,(A0); NOP */
    static const UWORD addq_seq[] = { 0x5250, 0x4E71 };
    static const UWORD bset_seq[] = { 0x08D0, 0x0007, 0x4E71 };
    /* K_ALUM / K_ALUI: ADD.W / OR.W D0,(A0)+ and ADDI.W / ORI.W #imm,(A0) */
    static const UWORD alum_add[] = { 0xD158, 0x7200 };
    static const UWORD alum_or[] = { 0x8158, 0x7200 };
    static const UWORD alui_add[] = { 0x0650, 0x0001, 0x7200 };
    static const UWORD alui_or[] = { 0x0050, 0x8000, 0x7200 };
    /* K_ADDX: ADDX.W -(A0),-(A1); NOP  SUBX.W -(A0),-(A1); NOP  NEGX.W (A0); NOP */
    static const UWORD addx_seq[] = { 0xD348, 0x4E71 };
    static const UWORD subx_seq[] = { 0x9348, 0x4E71 };
    static const UWORD negx_seq[] = { 0x4050, 0x4E71 };
    /* K_NEG / K_NOT / K_SHIFT / K_SCC / K_MOVEFROMSR / K_MOVEFROMCCR / K_TAS */
    static const UWORD neg_seq[] = { 0x4458, 0x7200 };
    static const UWORD not_seq[] = { 0x4658, 0x7200 };
    static const UWORD asl_seq[] = { 0xE1D8, 0x7200 };
    static const UWORD scc_seq[] = { 0x50D8, 0x7200 };
    static const UWORD mfsr_seq[] = { 0x40D8, 0x4E71 };
    static const UWORD mfccr_seq[] = { 0x42D8, 0x4E71 };
    static const UWORD tas_seq[] = { 0x4AD8, 0x7200 };
    /* K_PEA after flag producer: ADD.L D0,D1; PEA (A0); MOVEQ #0,D2 */
    static const UWORD pea_seq[] = { 0xD280, 0x4850, 0x7400 };
    /* K_CAS: CAS.W D0,D1,(A0)+; NOP */
    static const UWORD cas_seq[] = { 0x0CD8, 0x0040, 0x4E71 };
    struct M68KEngExit x;

    /* Distinct RMW and unary emitter paths: K_QUICK, K_BIT, K_ALUM, K_ALUI,
       K_ADDX (ADDX/SUBX/NEGX), K_NEG, K_NOT, K_SHIFT, K_SCC, SR/CCR, K_TAS. */
    set(m->c, R_A(0), 0xDFF09Au);
    x = one(m, addq_seq, 2, 64);
    CHECK(x.reason == M68KENG_STOP_BUDGET && x.pc == L_ENTRY + 2 &&
          x.retired == 1 && m->h.nlog == 2);
    x = one(m, bset_seq, 3, 64);
    CHECK(x.reason == M68KENG_STOP_BUDGET && x.pc == L_ENTRY + 4 &&
          x.retired == 1 && m->h.nlog == 2);

    set(m->c, M68KENG_REG_SR, 0x2000u);
    set(m->c, R_D(0), 0x8001u);
    set(m->c, R_A(0), 0xDFF09Au);
    x = one(m, alum_add, 2, 64);
    CHECK(x.reason == M68KENG_STOP_BUDGET && x.pc == L_ENTRY + 2 && x.retired == 1);
    CHECK(reg(m->c, R_A(0)) == 0xDFF09Cu && (reg(m->c, M68KENG_REG_SR) & 0x1Fu) == 0x08u);

    set(m->c, M68KENG_REG_SR, 0x2010u);
    set(m->c, R_D(0), 0x8002u);
    set(m->c, R_A(0), 0xDFF09Au);
    x = one(m, alum_or, 2, 64);
    CHECK(x.reason == M68KENG_STOP_BUDGET && x.pc == L_ENTRY + 2 && x.retired == 1);
    CHECK(reg(m->c, R_A(0)) == 0xDFF09Cu && (reg(m->c, M68KENG_REG_SR) & 0x1Fu) == 0x18u);

    set(m->c, M68KENG_REG_SR, 0x2000u);
    set(m->c, R_A(0), 0xDFF09Au);
    x = one(m, alui_add, 3, 64);
    CHECK(x.reason == M68KENG_STOP_BUDGET && x.pc == L_ENTRY + 4 && x.retired == 1);
    CHECK(m->h.nlog == 2 && m->h.log[1].value == 1);

    set(m->c, M68KENG_REG_SR, 0x2010u);
    set(m->c, R_A(0), 0xDFF09Au);
    x = one(m, alui_or, 3, 64);
    CHECK(x.reason == M68KENG_STOP_BUDGET && x.pc == L_ENTRY + 4 && x.retired == 1);
    CHECK((reg(m->c, M68KENG_REG_SR) & 0x1Fu) == 0x18u && m->h.log[1].value == 0x8000u);

    put16(m, L_DATA, 0x0002u);
    set(m->c, M68KENG_REG_SR, 0x2014u);
    set(m->c, R_A(0), L_DATA + 2);
    set(m->c, R_A(1), 0xDFF09Cu);
    x = one(m, addx_seq, 2, 64);
    CHECK(x.reason == M68KENG_STOP_BUDGET && x.pc == L_ENTRY + 2 && x.retired == 1);
    CHECK(reg(m->c, R_A(0)) == L_DATA && reg(m->c, R_A(1)) == 0xDFF09Au);
    CHECK(m->h.nlog == 2 && m->h.log[1].value == 3 && (reg(m->c, M68KENG_REG_SR) & 0x1Fu) == 0);

    set(m->c, M68KENG_REG_SR, 0x2014u);
    set(m->c, R_A(0), L_DATA + 2);
    set(m->c, R_A(1), 0xDFF09Cu);
    x = one(m, subx_seq, 2, 64);
    CHECK(x.reason == M68KENG_STOP_BUDGET && x.pc == L_ENTRY + 2 && x.retired == 1);
    CHECK(reg(m->c, R_A(1)) == 0xDFF09Au && m->h.log[1].value == 0xFFFDu);

    set(m->c, M68KENG_REG_SR, 0x2014u);
    set(m->c, R_A(0), 0xDFF09Au);
    x = one(m, negx_seq, 2, 64);
    CHECK(x.reason == M68KENG_STOP_BUDGET && x.pc == L_ENTRY + 2 && x.retired == 1);
    CHECK(m->h.nlog == 2 && m->h.log[1].value == 0xFFFFu);

    set(m->c, M68KENG_REG_SR, 0x2000u);
    set(m->c, R_A(0), 0xDFF09Au);
    x = one(m, neg_seq, 2, 64);
    CHECK(x.reason == M68KENG_STOP_BUDGET && x.pc == L_ENTRY + 2 && x.retired == 1);
    CHECK(reg(m->c, R_A(0)) == 0xDFF09Cu && (reg(m->c, M68KENG_REG_SR) & 0x1Fu) == 0x04u);

    set(m->c, M68KENG_REG_SR, 0x2010u);
    set(m->c, R_A(0), 0xDFF09Au);
    x = one(m, not_seq, 2, 64);
    CHECK(x.reason == M68KENG_STOP_BUDGET && x.pc == L_ENTRY + 2 && x.retired == 1);
    CHECK(reg(m->c, R_A(0)) == 0xDFF09Cu && m->h.log[1].value == 0xFFFFu);
    CHECK((reg(m->c, M68KENG_REG_SR) & 0x1Fu) == 0x18u);

    set(m->c, M68KENG_REG_SR, 0x2000u);
    set(m->c, R_A(0), 0xDFF09Au);
    x = one(m, asl_seq, 2, 64);
    CHECK(x.reason == M68KENG_STOP_BUDGET && x.pc == L_ENTRY + 2 && x.retired == 1);
    CHECK(reg(m->c, R_A(0)) == 0xDFF09Cu && m->h.nlog == 2);

    set(m->c, M68KENG_REG_SR, 0x2015u);
    set(m->c, R_A(0), 0xBFED01u);
    x = one(m, scc_seq, 2, 64);
    CHECK(x.reason == M68KENG_STOP_BUDGET && x.pc == L_ENTRY + 2 && x.retired == 1);
    CHECK(reg(m->c, R_A(0)) == 0xBFED02u && m->h.log[0].value == 0xFFu);
    CHECK((reg(m->c, M68KENG_REG_SR) & 0x1Fu) == 0x15u);

    set(m->c, M68KENG_REG_SR, 0x200Au);
    set(m->c, R_A(0), 0xDFF09Au);
    x = one(m, mfsr_seq, 2, 64);
    CHECK(x.reason == M68KENG_STOP_BUDGET && x.pc == L_ENTRY + 2 && x.retired == 1);
    CHECK(reg(m->c, R_A(0)) == 0xDFF09Cu && m->h.log[0].value == 0x200Au);

    set(m->c, M68KENG_REG_SR, 0x200Au);
    set(m->c, R_A(0), 0xDFF09Au);
    x = one(m, mfccr_seq, 2, 64);
    CHECK(x.reason == M68KENG_STOP_BUDGET && x.pc == L_ENTRY + 2 && x.retired == 1);
    CHECK(reg(m->c, R_A(0)) == 0xDFF09Cu && m->h.log[0].value == 0x000Au);

    set(m->c, M68KENG_REG_SR, 0x2010u);
    set(m->c, R_A(0), 0xBFED01u);
    x = one(m, tas_seq, 2, 64);
    CHECK(x.reason == M68KENG_STOP_BUDGET && x.pc == L_ENTRY + 2 && x.retired == 1);
    CHECK(reg(m->c, R_A(0)) == 0xBFED02u && m->h.nlog == 2 && m->h.log[1].value == 0x80u);
    CHECK((reg(m->c, M68KENG_REG_SR) & 0x1Fu) == 0x14u);

    /* K_PEA preserves earlier ADD.L flags across an MMIO stack push */
    set(m->c, M68KENG_REG_SR, 0x2000u);
    set(m->c, R_D(0), 0x80000000u);
    set(m->c, R_D(1), 0x80000000u);
    set(m->c, R_A(0), 0x12345678u);
    set(m->c, R_A(7), 0xDFF0A0u);
    x = one(m, pea_seq, 3, 64);
    CHECK(x.reason == M68KENG_STOP_BUDGET && x.pc == L_ENTRY + 4 && x.retired == 2);
    CHECK(reg(m->c, R_A(7)) == 0xDFF09Cu && (reg(m->c, M68KENG_REG_SR) & 0x1Fu) == 0x17u);
    CHECK(m->h.nlog == 2 && m->h.log[0].value == 0x1234u && m->h.log[1].value == 0x5678u);
    set(m->c, R_A(7), L_STACK);

    /* K_CAS: equal comparison writes MMIO and yields; mismatch writes Dc,
       does not write MMIO, and continues the slice. */
    set(m->c, R_D(0), 0);
    set(m->c, R_D(1), 0x1234u);
    set(m->c, R_A(0), 0xDFF09Au);
    x = one(m, cas_seq, 3, 64);
    CHECK(x.reason == M68KENG_STOP_BUDGET && x.pc == L_ENTRY + 4 && x.retired == 1);
    CHECK(reg(m->c, R_A(0)) == 0xDFF09Cu && m->h.nlog == 2 && m->h.log[1].value == 0x1234u);
    CHECK((reg(m->c, M68KENG_REG_SR) & 0x0Fu) == 0x04u);

    set(m->c, R_D(0), 0x5555u);
    set(m->c, R_D(1), 0x1234u);
    set(m->c, R_A(0), 0xDFF09Au);
    x = one(m, cas_seq, 3, 64);
    CHECK(x.reason == M68KENG_STOP_ALINE && x.retired == 2 && m->h.nlog == 1);
    CHECK(reg(m->c, R_D(0)) == 0 && reg(m->c, R_A(0)) == 0xDFF09Cu);
}

static void mmio_yield_multi_and_link(struct M *m)
{
    /* K_BF: 4-byte BFSET (A0){#0:#16} and 5-byte BFSET (A0){#4:#32} */
    static const UWORD bf4_seq[] = { 0xEED0, 0x0010, 0x7200 };
    static const UWORD bf5_seq[] = { 0xEED0, 0x0100, 0x7200 };
    /* Multi-write: MOVEM.L D0-D1,(A0), MOVEM.L D0-D1,-(A0), MOVEP.W D0,0(A0) */
    static const UWORD movem_seq[] = { 0x48D0, 0x0003, 0x4E71 };
    static const UWORD movem_pre[] = { 0x48E0, 0xC000, 0x4E71 };
    static const UWORD movep_seq[] = { 0x0188, 0x0000, 0x4E71 };
    /* Split longword MMIO-early + RAM-last: MOVE.L D0,(A0)+; MOVEQ #0,D1 */
    static const UWORD split_l[] = { 0x20C0, 0x7200 };
    /* K_LINK: LINK.W A5,#-8, LINK.W A7,#-8, LINK.L A5,#-$10000 */
    static const UWORD link_seq[] = { 0x4E55, 0xFFF8, 0x4E71 };
    static const UWORD link_a7[] = { 0x4E57, 0xFFF8, 0x4E71 };
    static const UWORD link_l[] = { 0x480D, 0xFFFF, 0x0000, 0x4E71 };
    struct M68KEngExit x;

    /* K_BF: 4-byte MMIO, 5-byte MMIO-early + RAM-last (5th byte clears or
       keeps Z), and 5-byte RAM-early + MMIO-5th-byte. */
    set(m->c, R_A(0), 0xDFF09Au);
    x = one(m, bf4_seq, 3, 64);
    CHECK(x.reason == M68KENG_STOP_BUDGET && x.pc == L_ENTRY + 4 && x.retired == 1);
    CHECK(m->h.nlog == 4 && logged(&m->h, 2, 1, 0xDFF09Au, 2));

    m->h.mem[0xE00000u] = 0x80u;
    set(m->c, M68KENG_REG_SR, 0x2000u);
    set(m->c, R_A(0), 0xDFFFFCu);
    x = one(m, bf5_seq, 3, 64);
    CHECK(x.reason == M68KENG_STOP_BUDGET && x.pc == L_ENTRY + 4 && x.retired == 1);
    CHECK(m->h.mem[0xE00000u] == 0xF0u && (reg(m->c, M68KENG_REG_SR) & 0x04u) == 0);

    m->h.mem[0xE00000u] = 0x00u;
    set(m->c, M68KENG_REG_SR, 0x2000u);
    set(m->c, R_A(0), 0xDFFFFCu);
    x = one(m, bf5_seq, 3, 64);
    CHECK(x.reason == M68KENG_STOP_BUDGET && x.pc == L_ENTRY + 4 && x.retired == 1);
    CHECK(m->h.mem[0xE00000u] == 0xF0u && (reg(m->c, M68KENG_REG_SR) & 0x04u) == 0x04u);

    put32(m, 0xDFEFFCu, 0);
    set(m->c, R_A(0), 0xDFEFFCu);
    x = one(m, bf5_seq, 3, 64);
    CHECK(x.reason == M68KENG_STOP_BUDGET && x.pc == L_ENTRY + 4 && x.retired == 1);
    CHECK(m->h.nlog == 2 && logged(&m->h, 1, 1, 0xDFF000u, 1));

    /* Check retirement at the store boundary for MOVEM, MOVEP, split
       longword stores and LINK. The cases check host accesses, RAM results
       and register or CCR updates where applicable. */
    set(m->c, R_D(0), 0x11223344u);
    set(m->c, R_D(1), 0x55667788u);
    set(m->c, R_A(0), 0xDFF09Au);
    x = one(m, movem_seq, 3, 64);
    CHECK(x.reason == M68KENG_STOP_BUDGET && x.pc == L_ENTRY + 4 &&
          x.retired == 1 && m->h.nlog == 4);

    put32(m, 0xE00000u, 0);
    set(m->c, R_A(0), 0xDFFFFCu);
    x = one(m, movem_seq, 3, 64);
    CHECK(x.reason == M68KENG_STOP_BUDGET && x.pc == L_ENTRY + 4 && x.retired == 1);
    CHECK(m->h.nlog == 2 && get32(m, 0xE00000u) == 0x55667788u);

    put32(m, 0xDFEFFCu, 0);
    set(m->c, R_A(0), 0xDFF004u);
    x = one(m, movem_pre, 3, 64);
    CHECK(x.reason == M68KENG_STOP_BUDGET && x.pc == L_ENTRY + 4 && x.retired == 1);
    CHECK(reg(m->c, R_A(0)) == 0xDFEFFCu && get32(m, 0xDFEFFCu) == 0x11223344u);
    CHECK(m->h.nlog == 2 && logged(&m->h, 0, 1, 0xDFF000u, 2));

    set(m->c, R_A(0), 0xBFE001u);
    x = one(m, movep_seq, 3, 64);
    CHECK(x.reason == M68KENG_STOP_BUDGET && x.pc == L_ENTRY + 4 &&
          x.retired == 1 && m->h.nlog == 2);

    m->h.mem[0xBFF001u] = 0;
    set(m->c, R_D(0), 0x0000A55Au);
    set(m->c, R_A(0), 0xBFEFFFu);
    x = one(m, movep_seq, 3, 64);
    CHECK(x.reason == M68KENG_STOP_BUDGET && x.pc == L_ENTRY + 4 && x.retired == 1);
    CHECK(m->h.nlog == 1 && logged(&m->h, 0, 1, 0xBFEFFFu, 1) && m->h.mem[0xBFF001u] == 0x5Au);

    put16(m, 0xE00000u, 0);
    set(m->c, M68KENG_REG_SR, 0x2010u);
    set(m->c, R_D(0), 0x800155AAu);
    set(m->c, R_A(0), 0xDFFFFEu);
    x = one(m, split_l, 2, 64);
    CHECK(x.reason == M68KENG_STOP_BUDGET && x.pc == L_ENTRY + 2 && x.retired == 1);
    CHECK(reg(m->c, R_A(0)) == 0xE00002u && get16(m, 0xE00000u) == 0x55AAu);
    CHECK((reg(m->c, M68KENG_REG_SR) & 0x1Fu) == 0x18u);

    set(m->c, R_A(5), 0xCAFEBABEu);
    set(m->c, R_A(7), 0xDFF0A0u);
    x = one(m, link_seq, 3, 64);
    CHECK(x.reason == M68KENG_STOP_BUDGET && x.pc == L_ENTRY + 4 &&
          x.retired == 1 && m->h.nlog == 2);
    CHECK(reg(m->c, R_A(5)) == 0xDFF09Cu && reg(m->c, R_A(7)) == 0xDFF094u);

    set(m->c, R_A(7), 0xDFF0A0u);
    x = one(m, link_a7, 3, 64);
    CHECK(x.reason == M68KENG_STOP_BUDGET && x.pc == L_ENTRY + 4 && x.retired == 1);
    CHECK(reg(m->c, R_A(7)) == 0xDFF094u && m->h.nlog == 2);

    set(m->c, R_A(5), 0xCAFEBABEu);
    set(m->c, R_A(7), 0xDFF0A0u);
    x = one(m, link_l, 4, 64);
    CHECK(x.reason == M68KENG_STOP_BUDGET && x.pc == L_ENTRY + 6 && x.retired == 1);
    CHECK(reg(m->c, R_A(5)) == 0xDFF09Cu && reg(m->c, R_A(7)) == 0xDEF09Cu);
    set(m->c, R_A(7), L_STACK);
}

static void mmio_yield_boundaries(struct M *m)
{
    /* Register-indirect: MOVE.W #$C000,(A0); NOP; MOVEQ #1,D0 */
    static const UWORD ind_seq[] = { 0x30BC, 0xC000, 0x4E71, 0x7001 };
    /* Boundary cases: store + A-line, store + ILLEGAL, budget 2, BSR, JSR */
    static const UWORD lone_al[] = { 0x30BC, 0x8080 };
    static const UWORD ill_seq[] = { 0x30BC, 0x8080, 0x4AFC };
    static const UWORD bud2_seq[] = { 0x4E71, 0x30BC, 0x8080, 0x4E71 };
    static const UWORD bsr_seq[] = { 0x6102, 0x4E71, 0x7003 };
    static const UWORD jsr_seq[] = { 0x4E91, 0x7004 };
    /* Negative controls: MMIO read; STOP_HOST on second word */
    static const UWORD mmio_rd[] = { 0x3210, 0x4E71, 0x7005 };
    static const UWORD abort2_seq[] = { 0x2082, 0x4E71 };
    struct M68KEngExit x;

    /* Block-end and exit-reason boundaries: lone store at 64-insn block end,
       store before A-line (budget 64 vs 1), store before ILLEGAL, exact
       budget limit, BSR/JSR MMIO push, and code change + invalidate(). */
    {
        UWORD blk64[67];
        unsigned i;

        for (i = 0; i < 63; i++)
            blk64[i] = 0x4E71u;
        blk64[63] = 0x30BCu;
        blk64[64] = 0x8080u;
        blk64[65] = 0x7007u;
        blk64[66] = 0xA000u;
        set(m->c, R_A(0), 0xDFF09Au);
        set(m->c, R_D(0), 0);
        x = one(m, blk64, 66, 128);
        CHECK(x.reason == M68KENG_STOP_BUDGET && x.retired == 64 && reg(m->c, R_D(0)) == 0);
    }

    set(m->c, R_A(0), 0xDFF09Au);
    x = one(m, lone_al, 2, 64);
    CHECK(x.reason == M68KENG_STOP_ALINE && x.pc == L_ENTRY + 4 && x.retired == 1);
    x = one(m, lone_al, 2, 1);
    CHECK(x.reason == M68KENG_STOP_ALINE && x.pc == L_ENTRY + 4 && x.retired == 1);

    set(m->c, R_A(0), 0xDFF09Au);
    x = one(m, ill_seq, 3, 64);
    CHECK(x.reason == M68KENG_STOP_EXCEPTION && x.vector == 4 &&
          x.pc == L_ENTRY + 4 && x.retired == 1);

    set(m->c, R_A(0), 0xDFF09Au);
    x = one(m, bud2_seq, 4, 2);
    CHECK(x.reason == M68KENG_STOP_BUDGET && x.pc == L_ENTRY + 6 && x.retired == 2);

    set(m->c, R_A(7), 0xDFF0A0u);
    set(m->c, R_D(0), 0);
    x = one(m, bsr_seq, 3, 64);
    CHECK(x.reason == M68KENG_STOP_BUDGET && x.pc == L_ENTRY + 4 &&
          x.retired == 1 && reg(m->c, R_A(7)) == 0xDFF09Cu && reg(m->c, R_D(0)) == 0);

    set(m->c, R_A(7), 0xDFF0A0u);
    set(m->c, R_A(1), L_ENTRY + 2);
    set(m->c, R_D(0), 0);
    x = one(m, jsr_seq, 2, 64);
    CHECK(x.reason == M68KENG_STOP_BUDGET && x.pc == L_ENTRY + 2 &&
          x.retired == 1 && reg(m->c, R_A(7)) == 0xDFF09Cu && reg(m->c, R_D(0)) == 0);
    set(m->c, R_A(7), L_STACK);

    {
        const ULONG tgt = L_ENTRY + 0x40u;
        const UWORD call_seq[] = { 0x30BC, 0x8080, 0x4EB9, 0x0000, (UWORD)tgt };

        put16(m, tgt, 0x7001u);
        put16(m, tgt + 2, 0xA000u);
        CHECK(ops->invalidate(m->d, 0, m->h.size) == M68KENG_OK);
        set(m->c, R_D(0), 0);
        set(m->c, M68KENG_REG_PC, tgt);
        x = run_budget(m->c, 64);
        CHECK(x.reason == M68KENG_STOP_ALINE && reg(m->c, R_D(0)) == 1);

        set(m->c, R_A(0), 0xDFF09Au);
        set(m->c, R_D(0), 0);
        x = one(m, call_seq, 5, 64);
        CHECK(x.reason == M68KENG_STOP_BUDGET && x.pc == L_ENTRY + 4 && x.retired == 1);
        put16(m, tgt, 0x7002u);
        CHECK(ops->invalidate(m->d, 0, m->h.size) == M68KENG_OK);
        x = run_budget(m->c, 64);
        CHECK(x.reason == M68KENG_STOP_ALINE && reg(m->c, R_D(0)) == 2);
    }

    /* The MMIO case stops at the store boundary. Direct RAM and write-only
       cases reach A-line with the expected D0 and host access counts. */
    m->h.map.ranges[4] = m->h.map.ranges[3];
    m->h.map.ranges[3] = m->h.map.ranges[2];
    m->h.map.ranges[2].lo = 0x200000u;
    m->h.map.ranges[2].hi = 0x201000u;
    m->h.map.ranges[2].flags = M68KENG_RANGE_WRITE_HOST;
    m->h.map.num_ranges = 5;
    m->h.map.generation++;
    set(m->c, R_A(0), L_DATA);
    set(m->c, R_D(0), 0);
    x = one(m, ind_seq, 4, 64);
    CHECK(x.reason == M68KENG_STOP_ALINE && x.retired == 3 &&
          reg(m->c, R_D(0)) == 1 && m->h.nlog == 0);

    m->h.nlog = 0;
    set(m->c, R_A(0), 0xDFF09Au);
    set(m->c, R_D(0), 0);
    set(m->c, M68KENG_REG_PC, L_ENTRY);
    x = run_budget(m->c, 64);
    CHECK(x.reason == M68KENG_STOP_BUDGET && x.pc == L_ENTRY + 4 &&
          x.retired == 1 && reg(m->c, R_D(0)) == 0);

    m->h.nlog = 0;
    set(m->c, R_A(0), 0x200000u);
    set(m->c, R_D(0), 0);
    set(m->c, M68KENG_REG_PC, L_ENTRY);
    x = run_budget(m->c, 64);
    CHECK(x.reason == M68KENG_STOP_ALINE && x.retired == 3 &&
          reg(m->c, R_D(0)) == 1 && m->h.nlog == 1);

    /* Negative controls: MMIO read does not yield; second-word STOP_HOST
       beats yield from the first word (proving the first word reached host). */
    set(m->c, R_A(0), 0xDFF01Eu);
    set(m->c, R_D(0), 0);
    x = one(m, mmio_rd, 3, 64);
    CHECK(x.reason == M68KENG_STOP_ALINE && x.retired == 3 &&
          reg(m->c, R_D(0)) == 5 && m->h.nlog == 1);

    m->h.stop_addr = 0xDFF042u;
    m->h.stop_armed = 1;
    set(m->c, R_A(0), 0xDFF040u);
    set(m->c, R_D(2), 0x11223344u);
    x = one(m, abort2_seq, 2, 64);
    m->h.stop_armed = 0;
    CHECK(x.reason == M68KENG_STOP_HOST && x.pc == L_ENTRY && x.retired == 0);
    CHECK(m->h.nlog == 2 && logged(&m->h, 0, 1, 0xDFF040u, 2) &&
          logged(&m->h, 1, 1, 0xDFF042u, 2));
}

static void mmio_yield_fpu(struct M *m)
{
    /* Register-indirect: MOVE.W #$C000,(A0); NOP; MOVEQ #1,D0 */
    static const UWORD ind_seq[] = { 0x30BC, 0xC000, 0x4E71, 0x7001 };
    /* FPU stores: FMOVE.W, FMOVEM.X FP0,(A0), FSAVE (A0), FST (A0), FMOVE+Aline */
    static const UWORD fmove_seq[] = { 0xF210, 0x7000, 0x4E71, 0x7009 };
    static const UWORD fmove_al[] = { 0xF210, 0x7000 };
    static const UWORD fmovem_seq[] = { 0xF210, 0xF080, 0x4E71 };
    static const UWORD fsave_seq[] = { 0xF310, 0x4E71 };
    static const UWORD fscc_seq[] = { 0xF250, 0x000F, 0x4E71 };
    struct M68KEngExit x;

    /* Check FPU store exits, including budget precedence before A-line.
       A prefetched fpu_step advances PC and logs a host write. A subsequent
       RAM run reaches A-line without a host access. */
    m68kjit_test_enable_fpu(m->d);
    {
        struct M68KEngFPUState fs = fpu_reset;

        fs.fp_sign_exp[0] = 0x4001u;
        fs.fp_significand[0] = UINT64_C(0xA000000000000000);  /* 5.0 */
        CHECK(ops->fpu_set_state(m->c, &fs) == M68KENG_OK);
    }
    set(m->c, R_A(0), 0xDFF09Au);
    set(m->c, R_D(0), 0);
    x = one(m, fmove_seq, 4, 64);
    CHECK(x.reason == M68KENG_STOP_BUDGET && x.pc == L_ENTRY + 4 && x.retired == 1);
    CHECK(m->h.nlog == 1 && logged(&m->h, 0, 1, 0xDFF09Au, 2) && m->h.log[0].value == 5);
    CHECK(reg(m->c, R_D(0)) == 0);

    set(m->c, R_A(0), 0xDFF09Au);
    x = one(m, fmove_al, 2, 64);
    CHECK(x.reason == M68KENG_STOP_ALINE && x.pc == L_ENTRY + 4 && x.retired == 1);
    x = one(m, fmove_al, 2, 1);
    CHECK(x.reason == M68KENG_STOP_BUDGET && x.pc == L_ENTRY + 4 && x.retired == 1);

    set(m->c, R_A(0), 0xDFF09Au);
    x = one(m, fmovem_seq, 3, 64);
    CHECK(x.reason == M68KENG_STOP_BUDGET && x.pc == L_ENTRY + 4 &&
          x.retired == 1 && m->h.nlog == 6);

    set(m->c, R_A(0), 0xDFF09Au);
    x = one(m, fsave_seq, 2, 64);
    CHECK(x.reason == M68KENG_STOP_BUDGET && x.pc == L_ENTRY + 2 &&
          x.retired == 1 && m->h.nlog == 2);

    set(m->c, R_A(0), 0xBFED01u);
    x = one(m, fscc_seq, 3, 64);
    CHECK(x.reason == M68KENG_STOP_BUDGET && x.pc == L_ENTRY + 4 && x.retired == 1);
    CHECK(m->h.nlog == 1 && logged(&m->h, 0, 1, 0xBFED01u, 1) && m->h.log[0].value == 0xFFu);

    {
        struct M68KEngFPUStep step;

        memset(&step, 0, sizeof(step));
        step.size_of = sizeof(step);
        step.pc = L_ENTRY;
        step.a[0] = 0xDFF09Au;
        step.sr = 0x2000u;
        step.opcode = 0xF210u;
        step.extension = 0x7000u;
        m->h.nlog = 0;
        CHECK(ops->fpu_step(m->c, &step) == M68KENG_OK);
        CHECK(step.next_pc == L_ENTRY + 4 && m->h.nlog == 1 &&
              logged(&m->h, 0, 1, 0xDFF09Au, 2));
        set(m->c, R_A(0), L_DATA);
        set(m->c, R_D(0), 0);
        x = one(m, ind_seq, 4, 64);
        CHECK(x.reason == M68KENG_STOP_ALINE && x.retired == 3 &&
              reg(m->c, R_D(0)) == 1 && m->h.nlog == 0);
    }
}

static void mmio_yield_fpu_exc(void)
{
    static const UWORD fmove_seq[] = { 0xF210, 0x7000, 0x4E71, 0x7009 };
    struct M mf;
    struct M68KEngFPUState fs = fpu_reset;
    struct M68KEngExit x;

    /* Enabled FPU arithmetic exception on an MMIO move-out takes precedence
       over yield and reports the synchronous format-3 exception. */
    memset(&mf, 0, sizeof(mf));
    host_init(&mf.h, 32 * MIB, 0);
    canonical_ranges(&mf.h);
    mf.h.services.fpu_profile = M68KENG_FPU_PROFILE_68040;
    mf.h.services.abi_minor = M68KENG_ABI_MINOR;
    mf.pc = L_ENTRY;
    CHECK(ops->domain_create(&mf.h.services, &mf.h, &mf.h.map,
                             M68KENG_CAP_BASE | M68KENG_CAP_FPU |
                             M68KENG_CAP_FPU_EXC, &mf.d) == M68KENG_OK);
    CHECK(ops->cpu_create(mf.d, &mf, &mf.c) == M68KENG_OK);
    fs.fpcr = 0x2000u;                                    /* OPERR enabled */
    fs.fp_sign_exp[0] = 0x4013u;
    fs.fp_significand[0] = UINT64_C(0x8000000000000000);  /* 2^20 -> OPERR */
    CHECK(ops->fpu_set_state(mf.c, &fs) == M68KENG_OK);
    set(mf.c, R_A(0), 0xDFF09Au);
    x = one(&mf, fmove_seq, 4, 64);
    CHECK(x.reason == M68KENG_STOP_EXCEPTION && x.vector == 52 &&
          x.format == 3 && x.ea == 0xDFF09Au && x.retired == 1);
    CHECK(mf.h.nlog == 1 && logged(&mf.h, 0, 1, 0xDFF09Au, 2));
    m_close(&mf);
}

/* Architectural 68040 CCR (bits 4..0 = X N Z V C) for binary/unary
   arithmetic stores, derived directly from the M68000 PRM definitions:
   - ADD/ADDX: wide = dst + src + X_in; C = X = carry out of bit W-1;
     V = (dst^res) & (src^res) & MSB.
   - SUB/SUBX/NEG/NEGX (NEG uses dst = 0, src = operand):
     wide = dst - src - X_in; C = X = borrow (dst < src + X_in);
     V = (dst^src) & (dst^res) & MSB.
   - N = MSB(res); Z = (res == 0) for ADD/SUB/NEG, or (Z_in && res == 0)
     for ADDX/SUBX/NEGX. */
static ULONG ref_arith_ccr(int sub, int size, ULONG dst, ULONG src, int use_x,
                           ULONG init_ccr, ULONG *out_res)
{
    unsigned bits = (unsigned)(8 * size);
    uint64_t mask = bits == 32 ? UINT64_C(0xFFFFFFFF) : ((UINT64_C(1) << bits) - 1u);
    uint64_t msb = UINT64_C(1) << (bits - 1);
    uint64_t d = (uint64_t)dst & mask;
    uint64_t s = (uint64_t)src & mask;
    uint64_t xin = use_x ? ((init_ccr >> 4) & 1u) : 0u;
    uint64_t wide = sub ? (d - s - xin) : (d + s + xin);
    uint64_t r = wide & mask;
    ULONG c = (ULONG)((wide >> bits) & 1u);
    ULONG v = sub ? ((((d ^ s) & (d ^ r)) & msb) != 0)
                  : ((((d ^ r) & (s ^ r)) & msb) != 0);
    ULONG n = (r & msb) != 0;
    ULONG z = use_x ? ((r == 0) && ((init_ccr & 4u) != 0)) : (r == 0);

    *out_res = (ULONG)r;
    return (c << 4) | (n << 3) | (z << 2) | (v << 1) | c;
}

static ULONG scale_corner(int size, uint8_t tag)
{
    /* Expand canonical 8-bit corner patterns to 8 / 16 / 32 bits:
       0 -> 0, 1 -> 1, 2 -> 2, 7 -> 7, 8 -> 8,
       0x7E -> max-1, 0x7F -> max positive, 0x80 -> sign bit,
       0xF8 -> all ones - 7, 0xFE -> all ones - 1, 0xFF -> all ones. */
    if (size == 1)
        return tag;
    if (size == 2)
    {
        switch (tag)
        {
        case 0x7Eu: return 0x7FFEu;
        case 0x7Fu: return 0x7FFFu;
        case 0x80u: return 0x8000u;
        case 0xF8u: return 0xFFF8u;
        case 0xFEu: return 0xFFFEu;
        case 0xFFu: return 0xFFFFu;
        default:    return tag;
        }
    }
    switch (tag)
    {
    case 0x7Eu: return 0x7FFFFFFEu;
    case 0x7Fu: return 0x7FFFFFFFu;
    case 0x80u: return 0x80000000u;
    case 0xF8u: return 0xFFFFFFF8u;
    case 0xFEu: return 0xFFFFFFFEu;
    case 0xFFu: return 0xFFFFFFFFu;
    default:    return tag;
    }
}

static void put_sized(struct M *m, ULONG addr, int size, ULONG v)
{
    if (size == 1)
        m->h.mem[addr] = (UBYTE)v;
    else if (size == 2)
        put16(m, addr, (UWORD)v);
    else
        put32(m, addr, v);
}

static ULONG get_sized(const struct M *m, ULONG addr, int size)
{
    if (size == 1)
        return m->h.mem[addr];
    if (size == 2)
        return ((ULONG)m->h.mem[addr] << 8) | m->h.mem[addr + 1];
    return ((ULONG)m->h.mem[addr] << 24) | ((ULONG)m->h.mem[addr + 1] << 16) |
           ((ULONG)m->h.mem[addr + 2] << 8) | m->h.mem[addr + 3];
}

static void check_arith_tuple(int cond, const char *op, int size, ULONG dst, ULONG src,
                              ULONG init_ccr, const char *what, ULONG got, ULONG exp)
{
    checks++;
    if (!cond)
    {
        failures++;
        printf("  FAIL %s.%c dst=0x%x src=0x%x init_ccr=0x%02x %s: got=0x%x exp=0x%x\n",
               op, size == 1 ? 'B' : size == 2 ? 'W' : 'L',
               dst, src, init_ccr, what, got, exp);
    }
}

/* Yield-arm CCR matrix over all ten deferred arithmetic memory-store ops
   (ADD, SUB, ADDI, SUBI, ADDQ, SUBQ, NEG, ADDX, SUBX, NEGX), sizes B/W/L,
   need=0 (SUBQ trail) and need=HJF_X (MOVEQ trail), and corner operands. */
static void mmio_yield_arith_flags(void)
{
    /* Corner (dst, src) pairs covering 0, 1, sign bit, max positive, all ones,
       carry without overflow, overflow without carry, overflow with carry, and
       swapped operand values. */
    static const struct { uint8_t d, s; } bin_cases[] = {
        { 0x00u, 0x00u }, { 0x00u, 0x01u }, { 0x01u, 0x00u },
        { 0x01u, 0x01u }, { 0x7Fu, 0x01u }, { 0x01u, 0x7Fu },
        { 0x80u, 0x01u }, { 0x01u, 0x80u }, { 0xFFu, 0x01u },
        { 0x01u, 0xFFu }, { 0x7Fu, 0x7Fu }, { 0x80u, 0x80u },
        { 0x80u, 0x7Fu }, { 0x7Fu, 0x80u }, { 0xFFu, 0xFFu },
        { 0xFFu, 0x80u }, { 0x80u, 0xFFu }, { 0xFEu, 0x01u },
        { 0x7Eu, 0x02u }, { 0x00u, 0x80u }, { 0x00u, 0xFFu },
    };
    static const struct { uint8_t d, q; } quick_cases[] = {
        { 0x00u, 1u }, { 0x01u, 1u }, { 0x7Fu, 1u }, { 0x80u, 1u },
        { 0xFFu, 1u }, { 0x7Eu, 7u }, { 0x80u, 7u }, { 0x07u, 7u },
        { 0xFEu, 7u }, { 0x7Fu, 8u }, { 0x80u, 8u }, { 0x08u, 8u },
        { 0xF8u, 8u }, { 0xFFu, 8u },
    };
    static const uint8_t unary_cases[] = {
        0x00u, 0x01u, 0x02u, 0x7Eu, 0x7Fu, 0x80u, 0xFEu, 0xFFu
    };
    static const int sizes[3] = { 1, 2, 4 };
    static const UWORD sc[3] = { 0x0000u, 0x0040u, 0x0080u };
    /* Trailing instruction: SUBQ.L #1,D1 (need=0, all dead) and
       MOVEQ #0,D2 (need=HJF_X, only X live). */
    static const UWORD trails[2] = { 0x5381u, 0x7400u };
    const ULONG mmio_addr = 0x040000u;
    const ULONG src_ram = L_DATA;
    struct M mr;
    struct M68KEngExit x;
    unsigned si, ci, ti, sub, xi;

    /* Dedicated RW host range over backing RAM so host_read/host_write carry
       arbitrary 8/16/32-bit operand values while still triggering MMIO yield. */
    memset(&mr, 0, sizeof(mr));
    host_init(&mr.h, 1 * MIB, 0);
    add_range(&mr.h, mmio_addr, mmio_addr + 0x1000u, RW);
    mr.pc = L_ENTRY;
    CHECK(ops->domain_create(&mr.h.services, &mr.h, &mr.h.map, M68KENG_CAP_BASE, &mr.d) ==
          M68KENG_OK);
    CHECK(ops->cpu_create(mr.d, &mr, &mr.c) == M68KENG_OK);

    for (si = 0; si < 3; si++)
    {
        int sz = sizes[si];

        for (ti = 0; ti < 2; ti++)
        {
            /* ADD / SUB Dn, (A0)+ with non-zero upper bits in D0 on B/W. */
            for (sub = 0; sub < 2; sub++)
            {
                const char *op = sub ? (ti ? "SUB/moveq" : "SUB/subq")
                                     : (ti ? "ADD/moveq" : "ADD/subq");
                UWORD seq[2];

                seq[0] = (UWORD)((sub ? 0x9118u : 0xD118u) | sc[si]);
                seq[1] = trails[ti];
                for (ci = 0; ci < sizeof(bin_cases) / sizeof(bin_cases[0]); ci++)
                {
                    ULONG dv = scale_corner(sz, bin_cases[ci].d);
                    ULONG sv = scale_corner(sz, bin_cases[ci].s);
                    ULONG exp_res = 0, exp_ccr, init_ccr, got_mem, got_ccr, got_a0;
                    ULONG d0_in = sz == 4 ? sv : (0xA55A0000u | (sz == 1 ? (0x5A00u | sv) : sv));

                    exp_ccr = ref_arith_ccr((int)sub, sz, dv, sv, 0, 0, &exp_res);
                    init_ccr = (~exp_ccr) & 0x1Fu;
                    put_sized(&mr, mmio_addr, sz, dv);
                    set(mr.c, R_D(0), d0_in);
                    set(mr.c, R_A(0), mmio_addr);
                    set(mr.c, M68KENG_REG_SR, 0x2000u | init_ccr);
                    x = one(&mr, seq, 2, 64);
                    got_a0 = reg(mr.c, R_A(0));
                    got_mem = get_sized(&mr, mmio_addr, sz);
                    got_ccr = reg(mr.c, M68KENG_REG_SR) & 0x1Fu;
                    check_arith_tuple(x.reason == M68KENG_STOP_BUDGET && x.pc == L_ENTRY + 2 &&
                                      x.retired == 1, op, sz, dv, sv, init_ccr,
                                      "exit", x.reason, M68KENG_STOP_BUDGET);
                    check_arith_tuple(got_a0 == mmio_addr + (ULONG)sz, op, sz, dv, sv, init_ccr,
                                      "A0", got_a0, mmio_addr + (ULONG)sz);
                    check_arith_tuple(got_mem == exp_res, op, sz, dv, sv, init_ccr,
                                      "mem", got_mem, exp_res);
                    check_arith_tuple(got_ccr == exp_ccr, op, sz, dv, sv, init_ccr,
                                      "ccr", got_ccr, exp_ccr);
                }
            }

            /* ADDI / SUBI #imm, (A0) */
            for (sub = 0; sub < 2; sub++)
            {
                const char *op = sub ? (ti ? "SUBI/moveq" : "SUBI/subq")
                                     : (ti ? "ADDI/moveq" : "ADDI/subq");

                for (ci = 0; ci < sizeof(bin_cases) / sizeof(bin_cases[0]); ci++)
                {
                    UWORD seq[4];
                    unsigned nw;
                    ULONG dv = scale_corner(sz, bin_cases[ci].d);
                    ULONG sv = scale_corner(sz, bin_cases[ci].s);
                    ULONG exp_res = 0, exp_ccr, init_ccr, got_mem, got_ccr;

                    seq[0] = (UWORD)((sub ? 0x0410u : 0x0610u) | sc[si]);
                    if (sz == 4)
                    {
                        seq[1] = (UWORD)(sv >> 16);
                        seq[2] = (UWORD)sv;
                        seq[3] = trails[ti];
                        nw = 4;
                    }
                    else
                    {
                        seq[1] = (UWORD)sv;
                        seq[2] = trails[ti];
                        nw = 3;
                    }
                    exp_ccr = ref_arith_ccr((int)sub, sz, dv, sv, 0, 0, &exp_res);
                    init_ccr = (~exp_ccr) & 0x1Fu;
                    put_sized(&mr, mmio_addr, sz, dv);
                    set(mr.c, R_A(0), mmio_addr);
                    set(mr.c, M68KENG_REG_SR, 0x2000u | init_ccr);
                    x = one(&mr, seq, nw, 64);
                    got_mem = get_sized(&mr, mmio_addr, sz);
                    got_ccr = reg(mr.c, M68KENG_REG_SR) & 0x1Fu;
                    check_arith_tuple(x.reason == M68KENG_STOP_BUDGET &&
                                      x.pc == L_ENTRY + 2u * (nw - 1u) && x.retired == 1,
                                      op, sz, dv, sv, init_ccr,
                                      "exit", x.reason, M68KENG_STOP_BUDGET);
                    check_arith_tuple(got_mem == exp_res, op, sz, dv, sv, init_ccr,
                                      "mem", got_mem, exp_res);
                    check_arith_tuple(got_ccr == exp_ccr, op, sz, dv, sv, init_ccr,
                                      "ccr", got_ccr, exp_ccr);
                }
            }

            /* ADDQ / SUBQ #q, (A0) */
            for (sub = 0; sub < 2; sub++)
            {
                const char *op = sub ? (ti ? "SUBQ/moveq" : "SUBQ/subq")
                                     : (ti ? "ADDQ/moveq" : "ADDQ/subq");

                for (ci = 0; ci < sizeof(quick_cases) / sizeof(quick_cases[0]); ci++)
                {
                    UWORD seq[2];
                    ULONG dv = scale_corner(sz, quick_cases[ci].d);
                    ULONG q = quick_cases[ci].q;
                    ULONG exp_res = 0, exp_ccr, init_ccr, got_mem, got_ccr;

                    seq[0] = (UWORD)((sub ? 0x5110u : 0x5010u) | ((q & 7u) << 9) | sc[si]);
                    seq[1] = trails[ti];
                    exp_ccr = ref_arith_ccr((int)sub, sz, dv, q, 0, 0, &exp_res);
                    init_ccr = (~exp_ccr) & 0x1Fu;
                    put_sized(&mr, mmio_addr, sz, dv);
                    set(mr.c, R_A(0), mmio_addr);
                    set(mr.c, M68KENG_REG_SR, 0x2000u | init_ccr);
                    x = one(&mr, seq, 2, 64);
                    got_mem = get_sized(&mr, mmio_addr, sz);
                    got_ccr = reg(mr.c, M68KENG_REG_SR) & 0x1Fu;
                    check_arith_tuple(x.reason == M68KENG_STOP_BUDGET && x.pc == L_ENTRY + 2 &&
                                      x.retired == 1, op, sz, dv, q, init_ccr,
                                      "exit", x.reason, M68KENG_STOP_BUDGET);
                    check_arith_tuple(got_mem == exp_res, op, sz, dv, q, init_ccr,
                                      "mem", got_mem, exp_res);
                    check_arith_tuple(got_ccr == exp_ccr, op, sz, dv, q, init_ccr,
                                      "ccr", got_ccr, exp_ccr);
                }
            }

            /* NEG (A0) */
            {
                const char *op = ti ? "NEG/moveq" : "NEG/subq";
                UWORD seq[2];

                seq[0] = (UWORD)(0x4410u | sc[si]);
                seq[1] = trails[ti];
                for (ci = 0; ci < sizeof(unary_cases) / sizeof(unary_cases[0]); ci++)
                {
                    ULONG dv = scale_corner(sz, unary_cases[ci]);
                    ULONG exp_res = 0, exp_ccr, init_ccr, got_mem, got_ccr;

                    exp_ccr = ref_arith_ccr(1, sz, 0, dv, 0, 0, &exp_res);
                    init_ccr = (~exp_ccr) & 0x1Fu;
                    put_sized(&mr, mmio_addr, sz, dv);
                    set(mr.c, R_A(0), mmio_addr);
                    set(mr.c, M68KENG_REG_SR, 0x2000u | init_ccr);
                    x = one(&mr, seq, 2, 64);
                    got_mem = get_sized(&mr, mmio_addr, sz);
                    got_ccr = reg(mr.c, M68KENG_REG_SR) & 0x1Fu;
                    check_arith_tuple(x.reason == M68KENG_STOP_BUDGET && x.pc == L_ENTRY + 2 &&
                                      x.retired == 1, op, sz, dv, 0, init_ccr,
                                      "exit", x.reason, M68KENG_STOP_BUDGET);
                    check_arith_tuple(got_mem == exp_res, op, sz, dv, 0, init_ccr,
                                      "mem", got_mem, exp_res);
                    check_arith_tuple(got_ccr == exp_ccr, op, sz, dv, 0, init_ccr,
                                      "ccr", got_ccr, exp_ccr);
                }
            }

            /* ADDX / SUBX -(A0), -(A1) across all 4 (X_in, Z_in) combinations. */
            for (sub = 0; sub < 2; sub++)
            {
                const char *op = sub ? (ti ? "SUBX/moveq" : "SUBX/subq")
                                     : (ti ? "ADDX/moveq" : "ADDX/subq");
                UWORD seq[2];

                seq[0] = (UWORD)((sub ? 0x9308u : 0xD308u) | sc[si]);
                seq[1] = trails[ti];
                for (ci = 0; ci < sizeof(bin_cases) / sizeof(bin_cases[0]); ci++)
                {
                    ULONG dv = scale_corner(sz, bin_cases[ci].d);
                    ULONG sv = scale_corner(sz, bin_cases[ci].s);

                    for (xi = 0; xi < 4; xi++)
                    {
                        ULONG exp_res = 0, exp_ccr, init_ccr, got_mem, got_ccr;
                        ULONG xz = ((xi & 1u) << 4) | ((xi & 2u) << 1);

                        exp_ccr = ref_arith_ccr((int)sub, sz, dv, sv, 1, xz, &exp_res);
                        init_ccr = xz | ((~exp_ccr) & 0x0Bu);
                        put_sized(&mr, src_ram, sz, sv);
                        put_sized(&mr, mmio_addr, sz, dv);
                        set(mr.c, R_A(0), src_ram + (ULONG)sz);
                        set(mr.c, R_A(1), mmio_addr + (ULONG)sz);
                        set(mr.c, M68KENG_REG_SR, 0x2000u | init_ccr);
                        x = one(&mr, seq, 2, 64);
                        got_mem = get_sized(&mr, mmio_addr, sz);
                        got_ccr = reg(mr.c, M68KENG_REG_SR) & 0x1Fu;
                        check_arith_tuple(x.reason == M68KENG_STOP_BUDGET && x.pc == L_ENTRY + 2 &&
                                          x.retired == 1, op, sz, dv, sv, init_ccr,
                                          "exit", x.reason, M68KENG_STOP_BUDGET);
                        check_arith_tuple(reg(mr.c, R_A(0)) == src_ram &&
                                          reg(mr.c, R_A(1)) == mmio_addr, op, sz, dv, sv, init_ccr,
                                          "A1", reg(mr.c, R_A(1)), mmio_addr);
                        check_arith_tuple(got_mem == exp_res, op, sz, dv, sv, init_ccr,
                                          "mem", got_mem, exp_res);
                        check_arith_tuple(got_ccr == exp_ccr, op, sz, dv, sv, init_ccr,
                                          "ccr", got_ccr, exp_ccr);
                    }
                }
            }

            /* NEGX (A0) across all 4 (X_in, Z_in) combinations. */
            {
                const char *op = ti ? "NEGX/moveq" : "NEGX/subq";
                UWORD seq[2];

                seq[0] = (UWORD)(0x4010u | sc[si]);
                seq[1] = trails[ti];
                for (ci = 0; ci < sizeof(unary_cases) / sizeof(unary_cases[0]); ci++)
                {
                    ULONG dv = scale_corner(sz, unary_cases[ci]);

                    for (xi = 0; xi < 4; xi++)
                    {
                        ULONG exp_res = 0, exp_ccr, init_ccr, got_mem, got_ccr;
                        ULONG xz = ((xi & 1u) << 4) | ((xi & 2u) << 1);

                        exp_ccr = ref_arith_ccr(1, sz, 0, dv, 1, xz, &exp_res);
                        init_ccr = xz | ((~exp_ccr) & 0x0Bu);
                        put_sized(&mr, mmio_addr, sz, dv);
                        set(mr.c, R_A(0), mmio_addr);
                        set(mr.c, M68KENG_REG_SR, 0x2000u | init_ccr);
                        x = one(&mr, seq, 2, 64);
                        got_mem = get_sized(&mr, mmio_addr, sz);
                        got_ccr = reg(mr.c, M68KENG_REG_SR) & 0x1Fu;
                        check_arith_tuple(x.reason == M68KENG_STOP_BUDGET && x.pc == L_ENTRY + 2 &&
                                          x.retired == 1, op, sz, dv, 0, init_ccr,
                                          "exit", x.reason, M68KENG_STOP_BUDGET);
                        check_arith_tuple(got_mem == exp_res, op, sz, dv, 0, init_ccr,
                                          "mem", got_mem, exp_res);
                        check_arith_tuple(got_ccr == exp_ccr, op, sz, dv, 0, init_ccr,
                                          "ccr", got_ccr, exp_ccr);
                    }
                }
            }
        }
    }
    m_close(&mr);
}

/* Continuation without yield under partial flag liveness (write-only host
   range and wholly out-of-memory slow path), paired with RW yield twins and
   block-end / A-line / ILLEGAL boundaries on arithmetic stores. Proves live
   Z and X survive non-yielding slow stores while RW ranges still yield with
   full CCR before executing the suffix. */
static void mmio_yield_arith_continuation(void)
{
    /* ADD.B D0,(A0)+; SNE D2; SUBQ.L #1,D1 (only Z live after ADD) */
    static const UWORD add_sne[] = { 0xD118u, 0x56C2u, 0x5381u };
    /* ADD.B D0,(A0)+; MOVEQ #0,D2 (only X live after ADD) */
    static const UWORD add_mq[] = { 0xD118u, 0x7400u };
    /* ADD.B D0,(A0)+; ADDX.L D3,D2; SUBQ.L #1,D1 (only X live after ADD) */
    static const UWORD add_addx[] = { 0xD118u, 0xD583u, 0x5381u };
    /* SUB.B D0,(A0)+; ROXL.L #1,D2; SUBQ.L #1,D1 (only X live after SUB) */
    static const UWORD sub_roxl[] = { 0x9118u, 0xE392u, 0x5381u };
    /* SUB.B D0,(A0)+; MOVEQ #0,D2 (only X live after SUB) */
    static const UWORD sub_mq[] = { 0x9118u, 0x7400u };
    /* Arithmetic boundary sequences: lone ADD before A-line, ADD before ILLEGAL */
    static const UWORD add_lone[] = { 0xD118u };
    static const UWORD add_ill[] = { 0xD118u, 0x4AFCu };
    const ULONG rw_addr = 0x040000u;
    const ULONG wo_addr = 0x050000u;
    const ULONG oob_addr = 0x200000u;
    struct M mr;
    struct M68KEngExit x;
    ULONG exp_res = 0, exp_ccr, got_ccr, got_d2;

    memset(&mr, 0, sizeof(mr));
    host_init(&mr.h, 1 * MIB, 0);
    add_range(&mr.h, rw_addr, rw_addr + 0x1000u, RW);
    add_range(&mr.h, wo_addr, wo_addr + 0x1000u, M68KENG_RANGE_WRITE_HOST);
    mr.pc = L_ENTRY;
    CHECK(ops->domain_create(&mr.h.services, &mr.h, &mr.h.map, M68KENG_CAP_BASE, &mr.d) ==
          M68KENG_OK);
    CHECK(ops->cpu_create(mr.d, &mr, &mr.c) == M68KENG_OK);

    /* Partial-live Z: write-only continues so SNE clears D2 low byte on Z=1
       and sets it to 0xFF on Z=0; RW twin yields with full CCR before SNE. */
    put_sized(&mr, wo_addr, 1, 0xFFu);
    set(mr.c, R_D(0), 0xA55A5A01u);
    set(mr.c, R_D(1), 5u);
    set(mr.c, R_D(2), 0x123456FFu);
    set(mr.c, R_A(0), wo_addr);
    set(mr.c, M68KENG_REG_SR, 0x2000u);
    x = one(&mr, add_sne, 3, 64);
    got_d2 = reg(mr.c, R_D(2));
    check_arith_tuple(x.reason == M68KENG_STOP_ALINE && x.retired == 3 && mr.h.nlog == 1,
                      "ADD/wo+SNE(Z=1)", 1, 0xFFu, 0x01u, 0x00u, "exit", x.reason,
                      M68KENG_STOP_ALINE);
    check_arith_tuple(get_sized(&mr, wo_addr, 1) == 0x00u && reg(mr.c, R_A(0)) == wo_addr + 1 &&
                      got_d2 == 0x12345600u && reg(mr.c, R_D(1)) == 4u,
                      "ADD/wo+SNE(Z=1)", 1, 0xFFu, 0x01u, 0x00u, "D2", got_d2, 0x12345600u);

    put_sized(&mr, wo_addr, 1, 0x01u);
    set(mr.c, R_D(0), 0xA55A5A01u);
    set(mr.c, R_D(1), 5u);
    set(mr.c, R_D(2), 0x12345600u);
    set(mr.c, R_A(0), wo_addr);
    set(mr.c, M68KENG_REG_SR, 0x2004u);
    x = one(&mr, add_sne, 3, 64);
    got_d2 = reg(mr.c, R_D(2));
    check_arith_tuple(x.reason == M68KENG_STOP_ALINE && x.retired == 3 && got_d2 == 0x123456FFu,
                      "ADD/wo+SNE(Z=0)", 1, 0x01u, 0x01u, 0x04u, "D2", got_d2, 0x123456FFu);

    exp_ccr = ref_arith_ccr(0, 1, 0xFFu, 0x01u, 0, 0x00u, &exp_res);
    put_sized(&mr, rw_addr, 1, 0xFFu);
    set(mr.c, R_D(0), 0xA55A5A01u);
    set(mr.c, R_D(1), 5u);
    set(mr.c, R_D(2), 0x123456FFu);
    set(mr.c, R_A(0), rw_addr);
    set(mr.c, M68KENG_REG_SR, 0x2000u);
    x = one(&mr, add_sne, 3, 64);
    got_ccr = reg(mr.c, M68KENG_REG_SR) & 0x1Fu;
    check_arith_tuple(x.reason == M68KENG_STOP_BUDGET && x.pc == L_ENTRY + 2 && x.retired == 1 &&
                      reg(mr.c, R_D(2)) == 0x123456FFu && reg(mr.c, R_D(1)) == 5u,
                      "ADD/rw+SNE", 1, 0xFFu, 0x01u, 0x00u, "exit", x.reason,
                      M68KENG_STOP_BUDGET);
    check_arith_tuple(get_sized(&mr, rw_addr, 1) == exp_res && got_ccr == exp_ccr,
                      "ADD/rw+SNE", 1, 0xFFu, 0x01u, 0x00u, "ccr", got_ccr, exp_ccr);

    /* Partial-live X through MOVEQ #0,D2 on write-only range: X=1 from ADD
       survives the non-yielding slow store and reaches A-line with CCR 0x14. */
    put_sized(&mr, wo_addr, 1, 0xFFu);
    set(mr.c, R_D(0), 0xA55A5A01u);
    set(mr.c, R_D(2), 0xCAFEBABEu);
    set(mr.c, R_A(0), wo_addr);
    set(mr.c, M68KENG_REG_SR, 0x2000u);
    x = one(&mr, add_mq, 2, 64);
    got_ccr = reg(mr.c, M68KENG_REG_SR) & 0x1Fu;
    check_arith_tuple(x.reason == M68KENG_STOP_ALINE && x.retired == 2 && reg(mr.c, R_D(2)) == 0 &&
                      got_ccr == 0x14u, "ADD/wo+MOVEQ", 1, 0xFFu, 0x01u, 0x00u,
                      "ccr", got_ccr, 0x14u);

    /* Partial-live X consumed in-block by ADDX.L D3,D2: both X=1 and X=0 on
       write-only range continue with inline X; RW twin yields before ADDX. */
    put_sized(&mr, wo_addr, 1, 0xFFu);
    set(mr.c, R_D(0), 0xA55A5A01u);
    set(mr.c, R_D(1), 5u);
    set(mr.c, R_D(2), 0x10u);
    set(mr.c, R_D(3), 0x20u);
    set(mr.c, R_A(0), wo_addr);
    set(mr.c, M68KENG_REG_SR, 0x2000u);
    x = one(&mr, add_addx, 3, 64);
    got_d2 = reg(mr.c, R_D(2));
    check_arith_tuple(x.reason == M68KENG_STOP_ALINE && x.retired == 3 && got_d2 == 0x31u,
                      "ADD/wo+ADDX(X=1)", 1, 0xFFu, 0x01u, 0x00u, "D2", got_d2, 0x31u);

    put_sized(&mr, wo_addr, 1, 0x01u);
    set(mr.c, R_D(0), 0xA55A5A01u);
    set(mr.c, R_D(1), 5u);
    set(mr.c, R_D(2), 0x10u);
    set(mr.c, R_D(3), 0x20u);
    set(mr.c, R_A(0), wo_addr);
    set(mr.c, M68KENG_REG_SR, 0x201Fu);
    x = one(&mr, add_addx, 3, 64);
    got_d2 = reg(mr.c, R_D(2));
    check_arith_tuple(x.reason == M68KENG_STOP_ALINE && x.retired == 3 && got_d2 == 0x30u,
                      "ADD/wo+ADDX(X=0)", 1, 0x01u, 0x01u, 0x1Fu, "D2", got_d2, 0x30u);

    put_sized(&mr, rw_addr, 1, 0xFFu);
    set(mr.c, R_D(0), 0xA55A5A01u);
    set(mr.c, R_D(1), 5u);
    set(mr.c, R_D(2), 0x10u);
    set(mr.c, R_D(3), 0x20u);
    set(mr.c, R_A(0), rw_addr);
    set(mr.c, M68KENG_REG_SR, 0x2000u);
    x = one(&mr, add_addx, 3, 64);
    got_ccr = reg(mr.c, M68KENG_REG_SR) & 0x1Fu;
    check_arith_tuple(x.reason == M68KENG_STOP_BUDGET && x.pc == L_ENTRY + 2 && x.retired == 1 &&
                      reg(mr.c, R_D(2)) == 0x10u && got_ccr == exp_ccr,
                      "ADD/rw+ADDX", 1, 0xFFu, 0x01u, 0x00u, "ccr", got_ccr, exp_ccr);

    /* Partial-live X consumed by ROXL.L #1,D2 on write-only and wholly
       out-of-memory slow paths, plus SUB.B + MOVEQ #0,D2 out-of-memory. */
    put_sized(&mr, wo_addr, 1, 0x00u);
    set(mr.c, R_D(0), 0xA55A5A01u);
    set(mr.c, R_D(1), 5u);
    set(mr.c, R_D(2), 0x04u);
    set(mr.c, R_A(0), wo_addr);
    set(mr.c, M68KENG_REG_SR, 0x2000u);
    x = one(&mr, sub_roxl, 3, 64);
    got_d2 = reg(mr.c, R_D(2));
    check_arith_tuple(x.reason == M68KENG_STOP_ALINE && x.retired == 3 && got_d2 == 0x09u,
                      "SUB/wo+ROXL", 1, 0x00u, 0x01u, 0x00u, "D2", got_d2, 0x09u);

    set(mr.c, R_D(0), 0xA55A5A01u);
    set(mr.c, R_D(1), 5u);
    set(mr.c, R_D(2), 0x04u);
    set(mr.c, R_A(0), oob_addr);
    set(mr.c, M68KENG_REG_SR, 0x2000u);
    x = one(&mr, sub_roxl, 3, 64);
    got_d2 = reg(mr.c, R_D(2));
    check_arith_tuple(x.reason == M68KENG_STOP_ALINE && x.retired == 3 && got_d2 == 0x09u,
                      "SUB/oob+ROXL", 1, 0x00u, 0x01u, 0x00u, "D2", got_d2, 0x09u);

    set(mr.c, R_D(0), 0xA55A5A01u);
    set(mr.c, R_D(2), 0x11111111u);
    set(mr.c, R_A(0), oob_addr);
    set(mr.c, M68KENG_REG_SR, 0x2000u);
    x = one(&mr, sub_mq, 2, 64);
    got_ccr = reg(mr.c, M68KENG_REG_SR) & 0x1Fu;
    check_arith_tuple(x.reason == M68KENG_STOP_ALINE && x.retired == 2 && reg(mr.c, R_D(2)) == 0 &&
                      got_ccr == 0x14u, "SUB/oob+MOVEQ", 1, 0x00u, 0x01u, 0x00u,
                      "ccr", got_ccr, 0x14u);

    /* Arithmetic store at block end (64th insn), directly before A-line, and
       directly before ILLEGAL: all five flags are live inline and match 0x15. */
    {
        UWORD blk64[66];
        unsigned i;

        for (i = 0; i < 63; i++)
            blk64[i] = 0x4E71u;
        blk64[63] = 0xD118u;
        blk64[64] = 0x7407u;
        blk64[65] = 0xA000u;
        put_sized(&mr, rw_addr, 1, 0xFFu);
        set(mr.c, R_D(0), 0xA55A5A01u);
        set(mr.c, R_D(2), 0u);
        set(mr.c, R_A(0), rw_addr);
        set(mr.c, M68KENG_REG_SR, 0x2000u);
        x = one(&mr, blk64, 65, 128);
        got_ccr = reg(mr.c, M68KENG_REG_SR) & 0x1Fu;
        check_arith_tuple(x.reason == M68KENG_STOP_BUDGET && x.retired == 64 &&
                          reg(mr.c, R_D(2)) == 0u && get_sized(&mr, rw_addr, 1) == 0x00u &&
                          got_ccr == exp_ccr, "ADD/blk64", 1, 0xFFu, 0x01u, 0x00u,
                          "ccr", got_ccr, exp_ccr);
    }

    put_sized(&mr, rw_addr, 1, 0xFFu);
    set(mr.c, R_D(0), 0xA55A5A01u);
    set(mr.c, R_A(0), rw_addr);
    set(mr.c, M68KENG_REG_SR, 0x2000u);
    x = one(&mr, add_lone, 1, 64);
    got_ccr = reg(mr.c, M68KENG_REG_SR) & 0x1Fu;
    check_arith_tuple(x.reason == M68KENG_STOP_ALINE && x.pc == L_ENTRY + 2 && x.retired == 1 &&
                      get_sized(&mr, rw_addr, 1) == 0x00u && got_ccr == exp_ccr,
                      "ADD/before-ALINE", 1, 0xFFu, 0x01u, 0x00u, "ccr", got_ccr, exp_ccr);

    put_sized(&mr, rw_addr, 1, 0xFFu);
    set(mr.c, R_D(0), 0xA55A5A01u);
    set(mr.c, R_A(0), rw_addr);
    set(mr.c, M68KENG_REG_SR, 0x2000u);
    x = one(&mr, add_ill, 2, 64);
    got_ccr = reg(mr.c, M68KENG_REG_SR) & 0x1Fu;
    check_arith_tuple(x.reason == M68KENG_STOP_EXCEPTION && x.vector == 4 &&
                      x.pc == L_ENTRY + 2 && x.retired == 1 &&
                      get_sized(&mr, rw_addr, 1) == 0x00u && got_ccr == exp_ccr,
                      "ADD/before-ILLEGAL", 1, 0xFFu, 0x01u, 0x00u, "ccr", got_ccr, exp_ccr);

    m_close(&mr);
}

/* Source/addressing corners (D7 indexed, predecrement, shared-register ADDX
   including A7 byte step over RW memory), in-block X/Z producer-to-extend
   chains (ADDQ -> NEGX and ADDQ -> SUBX), and mixed RW/RAM split longword
   ADDI.L stores in both boundary orders. */
static void mmio_yield_arith_corners(void)
{
    /* ADD.B D7,(0,A0,D7.W); SUBQ.L #1,D1 */
    static const UWORD add_d7_idx[] = { 0xDF30u, 0x7000u, 0x5381u };
    /* ADD.B D0,-(A0); SUBQ.L #1,D1 */
    static const UWORD add_pre[] = { 0xD120u, 0x5381u };
    /* ADDX.B -(A7),-(A7); SUBQ.L #1,D1 */
    static const UWORD addx_a7_b[] = { 0xDF0Fu, 0x5381u };
    /* ADDX.L -(A0),-(A0); SUBQ.L #1,D1 */
    static const UWORD addx_a0_l[] = { 0xD188u, 0x5381u };
    /* ADDQ.B #1,(A1); NEGX.B (A0); SUBQ.L #1,D1 */
    static const UWORD addq_negx[] = { 0x5211u, 0x4010u, 0x5381u };
    /* ADDQ.B #1,(A1); SUBX.B -(A2),-(A0); SUBQ.L #1,D1 */
    static const UWORD addq_subx[] = { 0x5211u, 0x910Au, 0x5381u };
    /* ADDI.L #1,(A0); SUBQ.L #1,D1 */
    static const UWORD addi_l[] = { 0x0690u, 0x0000u, 0x0001u, 0x5381u };
    const ULONG rw_lo = 0x040000u;
    const ULONG rw_hi = 0x041000u;
    const ULONG ram_a = L_DATA;
    const ULONG ram_b = L_DATA + 0x100u;
    struct M mr;
    struct M68KEngExit x;
    ULONG exp_res = 0, exp_ccr, got_ccr, got_mem;

    memset(&mr, 0, sizeof(mr));
    host_init(&mr.h, 1 * MIB, 0);
    add_range(&mr.h, rw_lo, rw_hi, RW);
    mr.pc = L_ENTRY;
    CHECK(ops->domain_create(&mr.h.services, &mr.h, &mr.h.map, M68KENG_CAP_BASE, &mr.d) ==
          M68KENG_OK);
    CHECK(ops->cpu_create(mr.d, &mr, &mr.c) == M68KENG_OK);

    /* ADD.B D7,(0,A0,D7.W): D7 is both source and index register; D7 survives
       intact into the yield stub and is not altered by EA evaluation. */
    exp_ccr = ref_arith_ccr(0, 1, 0x7Fu, 0x01u, 0, 0x15u, &exp_res);
    put_sized(&mr, rw_lo, 1, 0x7Fu);
    set(mr.c, R_D(7), 0xA55A0001u);
    set(mr.c, R_A(0), rw_lo - 1u);
    set(mr.c, M68KENG_REG_SR, 0x2015u);
    x = one(&mr, add_d7_idx, 3, 64);
    got_mem = get_sized(&mr, rw_lo, 1);
    got_ccr = reg(mr.c, M68KENG_REG_SR) & 0x1Fu;
    check_arith_tuple(x.reason == M68KENG_STOP_BUDGET && x.pc == L_ENTRY + 4 && x.retired == 1 &&
                      reg(mr.c, R_D(7)) == 0xA55A0001u && reg(mr.c, R_A(0)) == rw_lo - 1u,
                      "ADD(d0,A0,D7.W)", 1, 0x7Fu, 0x01u, 0x15u, "D7",
                      reg(mr.c, R_D(7)), 0xA55A0001u);
    check_arith_tuple(got_mem == exp_res && got_ccr == exp_ccr,
                      "ADD(d0,A0,D7.W)", 1, 0x7Fu, 0x01u, 0x15u, "ccr", got_ccr, exp_ccr);

    /* ADD.B D0,-(A0): predecrement commits before the yield boundary. */
    put_sized(&mr, rw_lo, 1, 0x7Fu);
    set(mr.c, R_D(0), 0xA55A5A01u);
    set(mr.c, R_A(0), rw_lo + 1u);
    set(mr.c, M68KENG_REG_SR, 0x2015u);
    x = one(&mr, add_pre, 2, 64);
    got_mem = get_sized(&mr, rw_lo, 1);
    got_ccr = reg(mr.c, M68KENG_REG_SR) & 0x1Fu;
    check_arith_tuple(x.reason == M68KENG_STOP_BUDGET && x.pc == L_ENTRY + 2 && x.retired == 1 &&
                      reg(mr.c, R_A(0)) == rw_lo, "ADD-(A0)", 1, 0x7Fu, 0x01u, 0x15u,
                      "A0", reg(mr.c, R_A(0)), rw_lo);
    check_arith_tuple(got_mem == exp_res && got_ccr == exp_ccr,
                      "ADD-(A0)", 1, 0x7Fu, 0x01u, 0x15u, "ccr", got_ccr, exp_ccr);

    /* ADDX.B -(A7),-(A7): both operands in RW memory, slow source read then
       slow dest read then slow write, A7 byte step of 2 twice, same register. */
    {
        static const ULONG init_list[2] = { 0x14u, 0x10u };
        unsigned k;

        for (k = 0; k < 2; k++)
        {
            exp_ccr = ref_arith_ccr(0, 1, 0x00u, 0xFFu, 1, init_list[k], &exp_res);
            put_sized(&mr, rw_lo + 2u, 1, 0xFFu);
            put_sized(&mr, rw_lo, 1, 0x00u);
            set(mr.c, R_A(7), rw_lo + 4u);
            set(mr.c, M68KENG_REG_SR, 0x2000u | init_list[k]);
            x = one(&mr, addx_a7_b, 2, 64);
            got_mem = get_sized(&mr, rw_lo, 1);
            got_ccr = reg(mr.c, M68KENG_REG_SR) & 0x1Fu;
            check_arith_tuple(x.reason == M68KENG_STOP_BUDGET && x.pc == L_ENTRY + 2 &&
                              x.retired == 1 && reg(mr.c, R_A(7)) == rw_lo && mr.h.nlog == 3 &&
                              logged(&mr.h, 0, 0, rw_lo + 2u, 1) &&
                              logged(&mr.h, 1, 0, rw_lo, 1) &&
                              logged(&mr.h, 2, 1, rw_lo, 1),
                              "ADDX-(A7),-(A7)", 1, 0x00u, 0xFFu, init_list[k],
                              "A7", reg(mr.c, R_A(7)), rw_lo);
            check_arith_tuple(got_mem == exp_res && got_ccr == exp_ccr,
                              "ADDX-(A7),-(A7)", 1, 0x00u, 0xFFu, init_list[k],
                              "ccr", got_ccr, exp_ccr);
        }
    }

    /* ADDX.L -(A0),-(A0): shared address register in RW memory, 32-bit carry
       wrap and signed overflow corners. */
    {
        static const struct { ULONG d, s, iccr; } lcases[2] = {
            { 0x00000000u, 0xFFFFFFFFu, 0x14u },
            { 0x00000001u, 0x7FFFFFFFu, 0x14u },
        };
        unsigned k;

        for (k = 0; k < 2; k++)
        {
            exp_ccr = ref_arith_ccr(0, 4, lcases[k].d, lcases[k].s, 1, lcases[k].iccr, &exp_res);
            put_sized(&mr, rw_lo + 4u, 4, lcases[k].s);
            put_sized(&mr, rw_lo, 4, lcases[k].d);
            set(mr.c, R_A(0), rw_lo + 8u);
            set(mr.c, M68KENG_REG_SR, 0x2000u | lcases[k].iccr);
            x = one(&mr, addx_a0_l, 2, 64);
            got_mem = get_sized(&mr, rw_lo, 4);
            got_ccr = reg(mr.c, M68KENG_REG_SR) & 0x1Fu;
            check_arith_tuple(x.reason == M68KENG_STOP_BUDGET && x.pc == L_ENTRY + 2 &&
                              x.retired == 1 && reg(mr.c, R_A(0)) == rw_lo,
                              "ADDX-(A0),-(A0)", 4, lcases[k].d, lcases[k].s, lcases[k].iccr,
                              "A0", reg(mr.c, R_A(0)), rw_lo);
            check_arith_tuple(got_mem == exp_res && got_ccr == exp_ccr,
                              "ADDX-(A0),-(A0)", 4, lcases[k].d, lcases[k].s, lcases[k].iccr,
                              "ccr", got_ccr, exp_ccr);
        }
    }

    /* In-block X and Z producer -> NEGX consumer: ADDQ.B #1,(A1) in RAM must
       materialize X and Z backward-live for NEGX.B (A0) in RW memory. */
    {
        static const struct { ULONG a1, a0, iccr; } ncases[2] = {
            { 0xFFu, 0xFFu, 0x00u },  /* ADDQ produces X=1,Z=1 -> NEGX gives 0x00, CCR 0x15 */
            { 0xFEu, 0x00u, 0x1Fu },  /* ADDQ produces X=0,Z=0 -> NEGX gives 0x00, CCR 0x00 */
        };
        unsigned k;

        for (k = 0; k < 2; k++)
        {
            ULONG mid_res = 0, mid_ccr;

            mid_ccr = ref_arith_ccr(0, 1, ncases[k].a1, 1u, 0, ncases[k].iccr, &mid_res);
            exp_ccr = ref_arith_ccr(1, 1, 0u, ncases[k].a0, 1, mid_ccr, &exp_res);
            put_sized(&mr, ram_a, 1, ncases[k].a1);
            put_sized(&mr, rw_lo, 1, ncases[k].a0);
            set(mr.c, R_A(1), ram_a);
            set(mr.c, R_A(0), rw_lo);
            set(mr.c, M68KENG_REG_SR, 0x2000u | ncases[k].iccr);
            x = one(&mr, addq_negx, 3, 64);
            got_mem = get_sized(&mr, rw_lo, 1);
            got_ccr = reg(mr.c, M68KENG_REG_SR) & 0x1Fu;
            check_arith_tuple(x.reason == M68KENG_STOP_BUDGET && x.pc == L_ENTRY + 4 &&
                              x.retired == 2 && get_sized(&mr, ram_a, 1) == mid_res,
                              "ADDQ+NEGX", 1, ncases[k].a0, ncases[k].a1, ncases[k].iccr,
                              "exit", x.reason, M68KENG_STOP_BUDGET);
            check_arith_tuple(got_mem == exp_res && got_ccr == exp_ccr,
                              "ADDQ+NEGX", 1, ncases[k].a0, ncases[k].a1, ncases[k].iccr,
                              "ccr", got_ccr, exp_ccr);
        }
    }

    /* In-block X and Z producer -> SUBX twin: ADDQ.B #1,(A1) in RAM supplies
       both X and Z to SUBX.B -(A2),-(A0) writing into RW memory. */
    {
        static const struct { ULONG a1, dst, src, iccr; } scases[3] = {
            { 0xFFu, 0x02u, 0x01u, 0x00u },  /* X=1,Z=1 -> 2-1-1=0, sticky Z kept: CCR 0x04 */
            { 0xFFu, 0x00u, 0x00u, 0x00u },  /* X=1,Z=1 -> 0-0-1=FF, borrow: CCR 0x19 */
            { 0xFEu, 0x01u, 0x01u, 0x1Fu },  /* X=0,Z=0 -> 1-1-0=0, sticky Z stays 0: CCR 0x00 */
        };
        unsigned k;

        for (k = 0; k < 3; k++)
        {
            ULONG mid_res = 0, mid_ccr;

            mid_ccr = ref_arith_ccr(0, 1, scases[k].a1, 1u, 0, scases[k].iccr, &mid_res);
            exp_ccr = ref_arith_ccr(1, 1, scases[k].dst, scases[k].src, 1, mid_ccr, &exp_res);
            put_sized(&mr, ram_a, 1, scases[k].a1);
            put_sized(&mr, ram_b, 1, scases[k].src);
            put_sized(&mr, rw_lo, 1, scases[k].dst);
            set(mr.c, R_A(1), ram_a);
            set(mr.c, R_A(2), ram_b + 1u);
            set(mr.c, R_A(0), rw_lo + 1u);
            set(mr.c, M68KENG_REG_SR, 0x2000u | scases[k].iccr);
            x = one(&mr, addq_subx, 3, 64);
            got_mem = get_sized(&mr, rw_lo, 1);
            got_ccr = reg(mr.c, M68KENG_REG_SR) & 0x1Fu;
            check_arith_tuple(x.reason == M68KENG_STOP_BUDGET && x.pc == L_ENTRY + 4 &&
                              x.retired == 2 && get_sized(&mr, ram_a, 1) == mid_res &&
                              reg(mr.c, R_A(2)) == ram_b && reg(mr.c, R_A(0)) == rw_lo,
                              "ADDQ+SUBX", 1, scases[k].dst, scases[k].src, scases[k].iccr,
                              "exit", x.reason, M68KENG_STOP_BUDGET);
            check_arith_tuple(got_mem == exp_res && got_ccr == exp_ccr,
                              "ADDQ+SUBX", 1, scases[k].dst, scases[k].src, scases[k].iccr,
                              "ccr", got_ccr, exp_ccr);
        }
    }

    /* Split longword ADDI.L #1,(A0) straddling RW range and direct RAM in both
       orders: (1) hi word RW / lo word RAM at rw_hi - 2; (2) hi word RAM / lo
       word RW at rw_lo - 2. Only the RW half hits the host callback; both
       halves complete and yield with the exact 32-bit CCR. */
    {
        static const struct { const char *name; ULONG addr, rw_half; } splits[2] = {
            { "ADDI/split-rw-ram", rw_hi - 2u, rw_hi - 2u },
            { "ADDI/split-ram-rw", rw_lo - 2u, rw_lo },
        };
        static const struct { ULONG dst, iccr; } vals[2] = {
            { 0xFFFFFFFFu, 0x00u },
            { 0x7FFFFFFFu, 0x15u },
        };
        unsigned si, vi;

        for (si = 0; si < 2; si++)
        {
            for (vi = 0; vi < 2; vi++)
            {
                exp_ccr = ref_arith_ccr(0, 4, vals[vi].dst, 1u, 0, vals[vi].iccr, &exp_res);
                put_sized(&mr, splits[si].addr, 4, vals[vi].dst);
                set(mr.c, R_A(0), splits[si].addr);
                set(mr.c, M68KENG_REG_SR, 0x2000u | vals[vi].iccr);
                x = one(&mr, addi_l, 4, 64);
                got_mem = get_sized(&mr, splits[si].addr, 4);
                got_ccr = reg(mr.c, M68KENG_REG_SR) & 0x1Fu;
                check_arith_tuple(x.reason == M68KENG_STOP_BUDGET && x.pc == L_ENTRY + 6 &&
                                  x.retired == 1 && mr.h.nlog == 2 &&
                                  logged(&mr.h, 0, 0, splits[si].rw_half, 2) &&
                                  logged(&mr.h, 1, 1, splits[si].rw_half, 2),
                                  splits[si].name, 4, vals[vi].dst, 1u, vals[vi].iccr,
                                  "nlog", mr.h.nlog, 2u);
                check_arith_tuple(got_mem == exp_res, splits[si].name, 4,
                                  vals[vi].dst, 1u, vals[vi].iccr, "mem", got_mem, exp_res);
                check_arith_tuple(got_ccr == exp_ccr, splits[si].name, 4,
                                  vals[vi].dst, 1u, vals[vi].iccr, "ccr", got_ccr, exp_ccr);
            }
        }
    }

    m_close(&mr);
}

static void t_mmio_write_yield(void)
{
    struct M m;

    CHECK(m_open(&m, 32 * MIB, 0, 1));
    set(m.c, R_A(7), L_STACK);
    mmio_yield_basic(&m);
    mmio_yield_rmw_and_ea(&m);
    mmio_yield_multi_and_link(&m);
    mmio_yield_boundaries(&m);
    mmio_yield_fpu(&m);
    m_close(&m);
    mmio_yield_fpu_exc();
    mmio_yield_arith_flags();
    mmio_yield_arith_continuation();
    mmio_yield_arith_corners();
}

/* The legacy endian program: explicit expectations; its accesses outside
   memory now go to the host, and exactly these six do. */
static void t_endian(void)
{
    struct M m;
    const ULONG end = MIB;
    const UWORD code[] = {
        0x20BC, 0x1122, 0x3344,         /* MOVE.L #$11223344,(A0) */
        0x317C, 0x5566, 0x0004,         /* MOVE.W #$5566,4(A0) */
        0x117C, 0x0077, 0x0006,         /* MOVE.B #$77,6(A0) */
        0x2228, 0x0001,                 /* MOVE.L 1(A0),D1: misaligned */
        0x3428, 0x0003,                 /* MOVE.W 3(A0),D2: misaligned */
        0x1628, 0x0005,                 /* MOVE.B 5(A0),D3 */
        0x2811,                         /* MOVE.L (A1),D4 */
        0x2A28, 0x0003,                 /* MOVE.L 3(A0),D5 */
        0x24BC, 0xDEAD, 0xBEEF,         /* MOVE.L #$DEADBEEF,(A2): last long */
        0x2C12,                         /* MOVE.L (A2),D6 */
        0x2E2B, 0xFFFE,                 /* MOVE.L -2(A3),D7: one word inside */
        0x23C4, 0xFFFF, 0xFFF0,         /* MOVE.L D4,$FFFFFFF0 */
        0x2A79, 0xFFFF, 0xFFF0,         /* MOVEA.L $FFFFFFF0,A5 */
        0x377C, 0x1234, 0xFFFF,         /* MOVE.W #$1234,-1(A3) */
        0x4EAE, 0xFFDC,                 /* JSR -36(A6) */
        0x4E75
    };
    static const UBYTE want[] = { 0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77 };

    CHECK(m_open(&m, MIB, 0xA5, 0));
    la(&m, 0, L_SCRATCH);
    la(&m, 1, L_SCRATCH + 0x100);
    la(&m, 2, end - 4);
    la(&m, 3, end);
    words(&m, code, sizeof(code) / sizeof(code[0]));
    put32(&m, L_SCRATCH + 0x100, 0xCAFEBABEu);
    m_start(&m, L_ENTRY, L_PROBE);
    snap_calls = 0;
    CHECK(program(&m) == 0 && snap_calls == 1);
    CHECK(memcmp(m.h.mem + L_SCRATCH, want, sizeof(want)) == 0);
    CHECK(snap.d[1] == 0x22334455u && (snap.d[2] & 0xFFFF) == 0x4455 && (snap.d[3] & 0xFF) == 0x66);
    CHECK(snap.d[4] == 0xCAFEBABEu && snap.d[5] == 0x44556677u);
    CHECK(snap.d[6] == 0xDEADBEEFu && snap.d[7] == 0xBEEF0000u && snap.a[5] == 0);
    CHECK(get32(&m, end - 4) == 0xDEADBEEFu);
    CHECK(m.h.nlog == 6 && logged(&m.h, 0, 0, end, 2) && logged(&m.h, 1, 1, 0xFFFFFFF0u, 2) &&
          logged(&m.h, 2, 1, 0xFFFFFFF2u, 2) && logged(&m.h, 3, 0, 0xFFFFFFF0u, 2) &&
          logged(&m.h, 4, 0, 0xFFFFFFF2u, 2) && logged(&m.h, 5, 1, end - 1, 2));
    m_close(&m);
}

/* The legacy custom-page program, with the host as AROSMoira's hooks. */
static void t_custom_page(void)
{
    struct M m;
    static const UWORD code[] = {
        0x2639, 0x00DF, 0xEFFE,         /* MOVE.L $DFEFFE,D3 */
        0x2839, 0x00DF, 0xFFFE,         /* MOVE.L $DFFFFE,D4 */
        0x3A39, 0x00DF, 0xEFFF,         /* MOVE.W $DFEFFF,D5: one access */
        0x243C, 0x1122, 0x3344,         /* MOVE.L #$11223344,D2 */
        0x23C2, 0x00DF, 0xEFFE,         /* MOVE.L D2,$DFEFFE */
        0x23C2, 0x00DF, 0xFFFE,         /* MOVE.L D2,$DFFFFE */
        0x4EAE, 0xFFDC,                 /* JSR -36(A6) */
        0x4E75
    };

    CHECK(m_open(&m, 16 * MIB, 0xA5, 0));
    add_range(&m.h, 0xDFF000u, 0xE00000u, RW);
    m.h.map.generation++;
    words(&m, code, sizeof(code) / sizeof(code[0]));
    put32(&m, 0xDFEFFCu, 0xA1A2A3A4u);
    put32(&m, 0xDFF000u, 0xB1B2B3B4u);
    put32(&m, 0xDFFFFCu, 0xC1C2C3C4u);
    put32(&m, 0xE00000u, 0xD1D2D3D4u);
    m_start(&m, L_ENTRY, L_PROBE);
    CHECK(program(&m) == 0);
    CHECK(snap.d[3] == 0xA3A40000u && snap.d[4] == 0x0000D1D2u && (snap.d[5] & 0xFFFF) == 0xA4B1);
    CHECK(get32(&m, 0xDFEFFCu) == 0xA1A21122u && get32(&m, 0xDFF000u) == 0xB1B2B3B4u);
    CHECK(get32(&m, 0xDFFFFCu) == 0xC1C2C3C4u && get32(&m, 0xE00000u) == 0x3344D3D4u);
    CHECK(m.h.nlog == 5 && logged(&m.h, 0, 0, 0xDFF000u, 2) && logged(&m.h, 1, 0, 0xDFFFFEu, 2) &&
          logged(&m.h, 2, 0, 0xDFEFFFu, 2) && logged(&m.h, 3, 1, 0xDFF000u, 2) && logged(&m.h, 4, 1, 0xDFFFFEu, 2));
    m_close(&m);
}

/* ---- 9. budget ---------------------------------------------------------------------------- */

static void t_budget(void)
{
    static const UWORD block4[] = { 0x7001, 0x5281, 0x5282, 0x60F8 };   /* MOVEQ; ADDQ.L D1; ADDQ.L D2; BRA.S start */
    static const UWORD two[] = { 0x7001, 0x7202 };
    static const UWORD spin[] = { 0x60FE };                             /* BRA.S * */
    static const ULONG bad[] = { 0, M68KENG_MAX_BUDGET + 1, 0xFFFFFFFFu };
    struct M m;
    struct M68KEngExit x, before;
    struct M68KEngStats s0, s1;
    ULONG i;

    CHECK(m_open(&m, MIB, 0, 0));
    set(m.c, R_A(7), L_STACK);
    set(m.c, M68KENG_REG_PC, L_ENTRY);
    memset(&s0, 0, sizeof(s0));
    s0.size_of = sizeof(s0);
    s1 = s0;
    CHECK(ops->get_stats(m.d, &s0) == M68KENG_OK);
    for (i = 0; i < 3; i++)
    {
        memset(&x, 0x5C, sizeof(x));
        x.size_of = sizeof(x);
        before = x;
        CHECK(ops->run(m.c, bad[i], &x) == M68KENG_ERR_ARG);
        CHECK(memcmp(&x, &before, sizeof(x)) == 0 && reg(m.c, M68KENG_REG_PC) == L_ENTRY);
    }
    CHECK(ops->get_stats(m.d, &s1) == M68KENG_OK && s1.runs == s0.runs && s1.retired == s0.retired);

    m.pc = L_ENTRY;
    words(&m, block4, 4);
    {
        const ULONG budgets[] = { 1, 3, 4, 5 }, want[] = { 4, 4, 4, 8 };

        for (i = 0; i < 4; i++)
        {
            set(m.c, M68KENG_REG_PC, L_ENTRY);
            set(m.c, R_D(1), 0);
            memset(&x, 0, sizeof(x));
            x.size_of = sizeof(x);
            CHECK(ops->run(m.c, budgets[i], &x) == M68KENG_OK);
            CHECK(x.reason == M68KENG_STOP_BUDGET && x.retired == want[i] && x.pc == L_ENTRY);
            CHECK(x.retired <= budgets[i] + ops->max_block_insns - 1);
            CHECK(reg(m.c, R_D(1)) == want[i] / 4);
        }
    }
    x = one(&m, two, 2, M68KENG_MAX_BUDGET);
    CHECK(x.reason == M68KENG_STOP_ALINE && x.retired == 2);
    m.pc = L_ENTRY;
    words(&m, spin, 1);
    CHECK(ops->invalidate(m.d, L_ENTRY, 2) == M68KENG_OK);
    set(m.c, M68KENG_REG_PC, L_ENTRY);
    memset(&x, 0, sizeof(x));
    x.size_of = sizeof(x);
    CHECK(ops->run(m.c, 1000, &x) == M68KENG_OK);
    CHECK(x.reason == M68KENG_STOP_BUDGET && x.retired == 1000 && x.pc == L_ENTRY);
    m_close(&m);
}

/* The legacy block limits: a block cut at 64 instructions whose X is read
   in the next, and a loop of 200000 back edges. */
static void t_block_limits(void)
{
    struct M m;
    struct M68KEngStats s;
    int i;
    static const UWORD loop[] = { 0x5280, 0x5381, 0x6AFA, 0x4E75 };   /* ADDQ.L #1,D0; SUBQ.L #1,D1; BPL.S; RTS */

    CHECK(m_open(&m, MIB, 0xA5, 0));
    ld(&m, 1, 0xFFFFFFFFu);
    w(&m, 0x7401);                          /* MOVEQ #1,D2 */
    for (i = 0; i < 61; i++)
        w(&m, 0x4E71);
    w(&m, 0xD481);                          /* ADD.L D1,D2: Z, C and X */
    w(&m, 0x40C3);                          /* MOVE SR,D3 */
    w(&m, 0x7800);                          /* MOVEQ #0,D4: X stays */
    w(&m, 0x40C5);                          /* MOVE SR,D5 */
    jsr_lib(&m, L_PROBE, 36);
    rts(&m);
    m_start(&m, L_ENTRY, L_PROBE);
    /* jsr_lib loads A6 itself; the legacy program had A6 = probe already */
    CHECK(program(&m) == 0);
    CHECK((snap.d[3] & 0x1F) == 0x15 && (snap.d[5] & 0x1F) == 0x14);
    memset(&s, 0, sizeof(s));
    s.size_of = sizeof(s);
    CHECK(ops->get_stats(m.d, &s) == M68KENG_OK);
    printf("  64-instruction block: %lu instructions translated in %lu blocks\n",
           (unsigned long)s.insns_translated, (unsigned long)s.blocks_translated);
    CHECK(s.insns_translated == 64 + 5 + 1 + 1);
    m_close(&m);

    CHECK(m_open(&m, MIB, 0xA5, 0));
    ld(&m, 1, 199999);
    words(&m, loop, 4);
    m_start(&m, L_ENTRY, L_PROBE);
    CHECK(program(&m) == 200000);
    m_close(&m);
}

/* ---- 10. output buffers and counters -------------------------------------------------------- */

struct ExitPlus
{
    struct M68KEngExit x;
    ULONG tail[8];
};

struct StatsPlus
{
    struct M68KEngStats s;
    ULONG tail[8];
};

static int all_bytes(const void *p, size_t n, UBYTE v)
{
    const UBYTE *b = p;
    size_t i;

    for (i = 0; i < n; i++)
        if (b[i] != v)
            return 0;
    return 1;
}

static void t_outputs(void)
{
    static const UWORD two[] = { 0x7001, 0x7202 };
    struct M m;
    struct M68KEngExit x, copy;
    struct ExitPlus xp;
    struct M68KEngStats s, scopy;
    struct StatsPlus sp;
    int i;

    CHECK(m_open(&m, MIB, 0, 0));
    set(m.c, R_A(7), L_STACK);
    set(m.c, M68KENG_REG_PC, L_ENTRY);
    memset(&x, 0x3C, sizeof(x));
    x.size_of = M68KENG_V1_SIZE_EXIT - 1;
    copy = x;
    CHECK(ops->run(m.c, 10, &x) == M68KENG_ERR_SIZE && memcmp(&x, &copy, sizeof(x)) == 0);
    CHECK(reg(m.c, M68KENG_REG_PC) == L_ENTRY);
    CHECK(ops->run(NULL, 10, &x) == M68KENG_ERR_ARG);
    CHECK(ops->run(m.c, 10, NULL) == M68KENG_ERR_ARG);
    CHECK(ops->run(m.c, 0, &x) == M68KENG_ERR_SIZE);         /* size before budget */

    m.pc = L_ENTRY;
    words(&m, two, 2);
    w(&m, 0xA000);
    CHECK(ops->invalidate(m.d, L_ENTRY, 6) == M68KENG_OK);
    memset(&xp, 0xA5, sizeof(xp));
    xp.x.size_of = sizeof(xp);
    CHECK(ops->run(m.c, 10, &xp.x) == M68KENG_OK);
    CHECK(xp.x.size_of == sizeof(xp) && xp.x.reason == M68KENG_STOP_ALINE && xp.x.retired == 2);
    CHECK(all_bytes(xp.tail, sizeof(xp.tail), 0xA5));
    /* the 1.2 members are written for a caller with room for them */
    CHECK(xp.x.format == 0 && xp.x.ea == 0);
    CHECK(all_bytes((const UBYTE *)&xp.x + M68KENG_V12_SIZE_EXIT, sizeof(xp.x) - M68KENG_V12_SIZE_EXIT, 0xA5));

    memset(&s, 0x3C, sizeof(s));
    s.size_of = M68KENG_V1_SIZE_STATS - 1;
    scopy = s;
    CHECK(ops->get_stats(m.d, &s) == M68KENG_ERR_SIZE && memcmp(&s, &scopy, sizeof(s)) == 0);
    CHECK(ops->get_stats(m.d, NULL) == M68KENG_ERR_ARG);
    memset(&sp, 0xA5, sizeof(sp));
    sp.s.size_of = sizeof(sp);
    CHECK(ops->get_stats(m.d, &sp.s) == M68KENG_OK && sp.s.size_of == sizeof(sp) && sp.s.runs == 1 && sp.s.retired == 2);
    CHECK(all_bytes(sp.tail, sizeof(sp.tail), 0xA5));

    /* saturation, by a preset only the host checks compile in */
    m68kjit_test_preset_counters(m.d, 0xFFFFFFFEu, UINT64_MAX - 2);
    for (i = 0; i < 2; i++)
    {
        set(m.c, M68KENG_REG_PC, L_ENTRY);
        memset(&x, 0, sizeof(x));
        x.size_of = sizeof(x);
        CHECK(ops->run(m.c, 10, &x) == M68KENG_OK && x.retired == 2);
    }
    memset(&s, 0, sizeof(s));
    s.size_of = sizeof(s);
    CHECK(ops->get_stats(m.d, &s) == M68KENG_OK);
    CHECK(s.runs == 0xFFFFFFFFu && s.retired == UINT64_MAX);
    CHECK(s.blocks_translated == 0xFFFFFFFEu && s.insns_translated == 0xFFFFFFFEu);   /* nothing new translated */
    CHECK(s.invalidations == 0xFFFFFFFEu && s.code_resets == 0xFFFFFFFEu);
    CHECK(ops->invalidate(m.d, 0, M68KENG_INVALIDATE_ALL) == M68KENG_OK);
    CHECK(ops->invalidate(m.d, 0, M68KENG_INVALIDATE_ALL) == M68KENG_OK);
    CHECK(ops->get_stats(m.d, &s) == M68KENG_OK && s.invalidations == 0xFFFFFFFFu);
    m_close(&m);
}

/* ---- 11. invalidation ------------------------------------------------------------------------- */

static void t_invalidation(void)
{
    struct M m;
    struct M68KEngCPU *c2 = NULL;
    struct M68KEngExit x;
    struct M68KEngStats s;
    ULONG before;

    CHECK(m_open(&m, MIB, 0, 0));
    CHECK(ops->cpu_create(m.d, NULL, &c2) == M68KENG_OK);
    put16(&m, L_ENTRY, 0x7001);                 /* MOVEQ #1,D0 */
    put16(&m, L_ENTRY + 2, 0xA000);
    memset(&x, 0, sizeof(x));
    x.size_of = sizeof(x);
    set(m.c, M68KENG_REG_PC, L_ENTRY);
    CHECK(ops->run(m.c, 10, &x) == M68KENG_OK && reg(m.c, R_D(0)) == 1);
    /* The first CPU patches the shared routine before the second runs it. */
    m.pc = L_HOOK_CODE;
    w(&m, 0x33FC); w(&m, 0x7002); l(&m, L_ENTRY);  /* MOVE.W #$7002,L_ENTRY */
    w(&m, 0xA000);
    set(m.c, M68KENG_REG_PC, L_HOOK_CODE);
    CHECK(ops->run(m.c, 10, &x) == M68KENG_OK && ended(&x) && get16(&m, L_ENTRY) == 0x7002);
    set(c2, M68KENG_REG_PC, L_ENTRY);
    CHECK(ops->run(c2, 10, &x) == M68KENG_OK && ended(&x) && reg(c2, R_D(0)) == 2);
    uint32_t epoch = m.d->epoch;

    CHECK(ops->invalidate(m.d, L_ENTRY, 2) == M68KENG_OK);
    CHECK(m.d->epoch == epoch + 1);
    set(m.c, M68KENG_REG_PC, L_ENTRY);
    CHECK(ops->run(m.c, 10, &x) == M68KENG_OK && reg(m.c, R_D(0)) == 2);
    set(c2, M68KENG_REG_PC, L_ENTRY);
    CHECK(ops->run(c2, 10, &x) == M68KENG_OK && reg(c2, R_D(0)) == 2);

    memset(&s, 0, sizeof(s));
    s.size_of = sizeof(s);
    CHECK(ops->get_stats(m.d, &s) == M68KENG_OK);
    before = s.invalidations;
    epoch = m.d->epoch;
    CHECK(ops->invalidate(m.d, L_ENTRY, 0) == M68KENG_OK);
    CHECK(ops->get_stats(m.d, &s) == M68KENG_OK && s.invalidations == before);
    CHECK(m.d->epoch == epoch);
    CHECK(ops->invalidate(m.d, 0xFFFFFFF0u, 0x100) == M68KENG_OK);
    CHECK(m.d->epoch == epoch + 1);
    CHECK(ops->invalidate(m.d, 0, M68KENG_INVALIDATE_ALL) == M68KENG_OK);
    CHECK(m.d->epoch == epoch + 2);
    CHECK(ops->get_stats(m.d, &s) == M68KENG_OK && s.invalidations == before + 2);
    CHECK(ops->invalidate(NULL, 0, 4) == M68KENG_ERR_ARG);
    CHECK(ops->cpu_destroy(c2) == M68KENG_OK);
    m_close(&m);
}

/* Each patch takes effect on the next JSR, before either cache call.
   Restore the original opcode after the last flush. */
static void t_code_changes(void)
{
    struct M m;
    struct M68KEngStats s;
    const ULONG sub = L_HOOK_CODE, same = sub + 0x10, results = L_BUFFER;
    static const ULONG want[] = { 1, 2, 2, 3, 3, 1 };
    unsigned slot;

    CHECK(m_open(&m, MIB, 0xA5, 0));
    put16(&m, sub, 0x7001); put16(&m, sub + 2, 0x4E75);      /* MOVEQ #1,D0; RTS */
    put16(&m, same, 0x7205); put16(&m, same + 2, 0x4E75);    /* MOVEQ #5,D1; RTS */
    for (slot = 0; slot < sizeof(want) / sizeof(want[0]); slot++)
    {
        w(&m, 0x4EB9); l(&m, sub);                          /* JSR sub */
        w(&m, 0x23C0); l(&m, results + 4 * slot);           /* MOVE.L D0,results+n */
        w(&m, 0x4EB9); l(&m, same);                         /* JSR same */
        if (slot % 2 == 0)
        {
            static const UWORD patch[] = { 0x7002, 0x7003, 0x7001 };

            w(&m, 0x33FC); w(&m, patch[slot / 2]); l(&m, sub);  /* MOVE.W #,sub */
        }
        if (slot == 1)
            jsr_lib(&m, L_EXEC, 636);                       /* CacheClearU() */
        if (slot == 3)
        {
            la(&m, 0, sub); ld(&m, 0, 2); ld(&m, 1, 0x0808);
            jsr_lib(&m, L_EXEC, 642);                       /* CacheClearE(sub, 2, I|D) */
        }
    }
    rts(&m);
    m_start(&m, L_ENTRY, L_EXEC);
    CHECK(program(&m) != -999);
    for (slot = 0; slot < sizeof(want) / sizeof(want[0]); slot++)
        CHECK(get32(&m, results + 4 * slot) == want[slot]);
    memset(&s, 0, sizeof(s));
    s.size_of = sizeof(s);
    CHECK(ops->get_stats(m.d, &s) == M68KENG_OK && s.invalidations == 2);
    m_close(&m);
}

/* Change only the last word of the immediate, then repeat the call
   without changing any bytes. Only the patch needs a new translation. */
static void t_immediate_patch(void)
{
    struct M m;
    struct M68KEngStats patched = { .size_of = sizeof(patched) };
    struct M68KEngStats again = { .size_of = sizeof(again) };

    CHECK(m_open(&m, MIB, 0, 0));
    ld(&m, 0, 0x11223344);
    rts(&m);
    m_start(&m, L_ENTRY, L_EXEC);
    CHECK(program(&m) == 0x11223344);
    put16(&m, L_ENTRY + 4, 0x5566);
    m_start(&m, L_ENTRY, L_EXEC);
    CHECK(program(&m) == 0x11225566);
    CHECK(m.d->epoch == 2 && m.d->comparisons == 1);
    CHECK(ops->get_stats(m.d, &patched) == M68KENG_OK);
    m_start(&m, L_ENTRY, L_EXEC);
    CHECK(program(&m) == 0x11225566);
    CHECK(ops->get_stats(m.d, &again) == M68KENG_OK);
    CHECK(m.d->epoch == 3 && m.d->comparisons == 2);
    CHECK(patched.blocks_translated == 2 && again.blocks_translated == patched.blocks_translated &&
          again.insns_translated == patched.insns_translated && again.invalidations == 0);
    m_close(&m);
}

/* A read callback can change code at an unrelated address. */
static ULONG patch_read(APTR domain, APTR cpu, ULONG addr, ULONG width, ULONG pc, ULONG *value)
{
    struct Host *h = domain;

    h->mem[L_HOOK_CODE + 1] = 2;
    return host_read(domain, cpu, addr, width, pc, value);
}

/* Two calls on each side of the patch, all in one run. The second
   call in each pair must skip the comparison. */
static void patch_calls(struct M *m, struct M68KEngCPU *c, ULONG sub, ULONG addr,
                        ULONG value, UWORD op, unsigned callbacks)
{
    struct M68KEngExit x = { .size_of = sizeof(x) };
    unsigned long before = m->d->comparisons;
    uint32_t epoch = m->d->epoch;

    w(m, 0x4E91); w(m, 0x4E91);             /* JSR (A1) twice */
    w(m, 0x2400);                            /* MOVE.L D0,D2 */
    if (op == 0xF201)
    {
        w(m, op); w(m, 0x4000);              /* FMOVE.L D1,FP0 */
        w(m, 0xF210); w(m, 0x7000);          /* FMOVE.W FP0,(A0) */
    }
    else
        w(m, op);
    w(m, 0x4E91); w(m, 0x4E91);
    w(m, 0xA000);
    set(c, M68KENG_REG_PC, L_ENTRY);
    set(c, R_A(7), L_STACK);
    set(c, R_A(0), addr);
    set(c, R_A(1), sub);
    set(c, R_D(1), value);
    CHECK(ops->run(c, 64, &x) == M68KENG_OK && ended(&x));
    CHECK(reg(c, R_D(2)) == 1 && reg(c, R_D(0)) == 2);
    CHECK(m->h.nlog == callbacks && m->d->epoch == epoch + 2);
    /* A second CPU also has one stale hit on its first call. */
    CHECK(m->d->comparisons == before + 1 + (c != m->c));
}

static void patch_target(struct M *m, ULONG sub)
{
    put16(m, sub, 0x7001);                   /* MOVEQ #1,D0 */
    put16(m, sub + 2, 0x4E75);               /* RTS */
}

static void t_patch_stores(void)
{
    struct M m;
    const ULONG sub = L_HOOK_CODE;

    CHECK(m_open(&m, MIB, 0, 0));
    patch_target(&m, L_ENTRY + 64);
    patch_calls(&m, m.c, L_ENTRY + 64, L_ENTRY + 64, 0x7002, 0x3081, 0);
    m_close(&m);

    CHECK(m_open(&m, MIB, 0, 0));
    patch_target(&m, sub);
    patch_calls(&m, m.c, sub, sub + 1, 2, 0x1081, 0);   /* MOVE.B D1,(A0) */
    m_close(&m);

    CHECK(m_open(&m, MIB, 0, 0));
    patch_target(&m, sub);
    patch_calls(&m, m.c, sub, sub - 2, 0xABCD7002, 0x2081, 0); /* second word only */
    m_close(&m);

    CHECK(m_open(&m, MIB, 0, 0));
    put16(&m, sub + 2, 0x4E75);
    put16(&m, sub, 0x7802);                  /* MOVEQ #2,D4 */
    set(m.c, R_D(0), 1);
    patch_calls(&m, m.c, sub, sub - 1, 0x0070, 0x3081, 0); /* odd word across pages */
    m_close(&m);
}

static void t_patch_extension(void)
{
    struct M m;
    const ULONG jump = L_BUFFER - 4;

    CHECK(m_open(&m, MIB, 0, 0));
    put16(&m, jump, 0x4EF9);                 /* JMP abs.l, last word alone on next page */
    put32(&m, jump + 2, L_HOOK_CODE);
    patch_target(&m, L_HOOK_CODE);
    put16(&m, L_HOOK_CODE + 16, 0x7002);
    put16(&m, L_HOOK_CODE + 18, 0x4E75);
    patch_calls(&m, m.c, jump, L_BUFFER, L_HOOK_CODE + 16, 0x3081, 0);
    m_close(&m);
}

static void t_patch_helpers(void)
{
    struct M m;
    const ULONG sub = L_HOOK_CODE;

    CHECK(m_open(&m, MIB, 0, 0));
    m68kjit_test_enable_fpu(m.d);
    patch_target(&m, sub);
    patch_calls(&m, m.c, sub, sub, 0x7002, 0xF201, 0);
    m_close(&m);

    CHECK(m_open(&m, MIB, 0, 0));
    add_range(&m.h, sub, sub + 2, M68KENG_RANGE_WRITE_HOST);
    m.h.map.generation++;
    patch_target(&m, sub);
    patch_calls(&m, m.c, sub, sub, 0x7002, 0x3081, 1);
    m_close(&m);

    CHECK(m_open(&m, MIB, 0, 0));
    m.h.services.read = patch_read;
    add_range(&m.h, L_DATA, L_DATA + 2, M68KENG_RANGE_READ_HOST);
    m.h.map.generation++;
    patch_target(&m, sub);
    patch_calls(&m, m.c, sub, L_DATA, 0, 0x3210, 1); /* MOVE.W (A0),D1 */
    m_close(&m);
}

/* Keep two words between the store and the changed opcode, beyond
   either prefetch word. Each result must come from the new MOVEQ. */
static void patch_opcodes(void)
{
    static const struct
    {
        UWORD op, ext, old;
        unsigned words, offset;
        ULONG d1, want;
    } cases[] = {
        { 0x1081, 0,      0x7401, 1, 1, 2,          2 },           /* MOVE.B D1,(A0) */
        { 0x4210, 0,      0x7401, 1, 1, 0,          0 },           /* CLR.B (A0) */
        { 0x50D0, 0,      0x7401, 1, 1, 0,          0xFFFFFFFFu }, /* ST (A0) */
        { 0x4AD0, 0,      0x7401, 1, 1, 0,          0xFFFFFF81u }, /* TAS (A0) */
        { 0x0AD0, 0x0040, 0x7401, 2, 1, 2,          2 },           /* CAS.B D0,D1,(A0) */
        { 0x08D0, 1,      0x7401, 2, 1, 0,          3 },           /* BSET #1,(A0) */
        { 0xEED0, 0x0208, 0x7401, 2, 0, 0,          0xFFFFFFFFu }, /* BFSET (A0){8:8} */
        { 0xEFD0, 0x1100, 0x7401, 2, 0, 0x402A000B, 2 },           /* BFINS D1,(A0){4:32} */
        { 0x5250, 0,      0x7401, 1, 0, 0,          2 },           /* ADDQ.W #1,(A0) */
        { 0x0010, 2,      0x7401, 2, 1, 0,          3 },           /* ORI.B #2,(A0) */
        { 0xE3D0, 0,      0x3A01, 1, 0, 0,          2 },           /* LSL.W (A0) */
        { 0x0388, 0,      0x7401, 2, 1, 0x0200,     2 }            /* MOVEP.W D1,0(A0) */
    };
    struct M m;
    struct M68KEngExit x;

    for (unsigned i = 0; i < sizeof(cases) / sizeof(cases[0]); i++)
    {
        unsigned before = failures;

        CHECK(m_open(&m, MIB, 0, 0));
        w(&m, cases[i].op);
        if (cases[i].words == 2)
            w(&m, cases[i].ext);
        w(&m, 0x4E71); w(&m, 0x4E71);
        set(m.c, R_A(0), m.pc + cases[i].offset);
        w(&m, cases[i].old); w(&m, 0xA000);
        set(m.c, R_D(0), 1);
        set(m.c, R_D(1), cases[i].d1);
        set(m.c, R_D(2), 42);
        x = run_at(m.c, L_ENTRY);
        CHECK(ended(&x) && x.retired == 4 && reg(m.c, R_D(2)) == cases[i].want &&
              (cases[i].op != 0xEFD0 || m.h.mem[m.pc] == 0xB0));
        if (failures != before)
            printf("  store %04x, D2 %08lx, expected %08lx\n", (unsigned)cases[i].op,
                   (unsigned long)reg(m.c, R_D(2)), (unsigned long)cases[i].want);
        m_close(&m);
    }
}

/* MOVE from memory to absolute long fetches both following words after
   writing. Replace an exit itself, including through a write-only range. */
static void patch_exit(UWORD old, int host)
{
    struct M m;
    struct M68KEngExit x;

    CHECK(m_open(&m, MIB, 0, 0));
    w(&m, 0x33D1); l(&m, L_ENTRY + 6);       /* MOVE.W (A1),next.L */
    w(&m, old); w(&m, 0xA000);
    if (host)
    {
        add_range(&m.h, L_ENTRY + 6, L_ENTRY + 8, M68KENG_RANGE_WRITE_HOST);
        m.h.map.generation++;
    }
    put16(&m, L_DATA, 0x7402);
    set(m.c, R_A(1), L_DATA);
    x = run_at(m.c, L_ENTRY);
    CHECK(ended(&x) && x.pc == L_ENTRY + 8 && x.retired == 2 && reg(m.c, R_D(2)) == 2 &&
          m.h.nlog == (unsigned)host && m.d->epoch == 2);
    m_close(&m);
}

/* The new call itself writes code. Its push must finish at the call
   target, with the return address on the stack. */
static void patch_call(UWORD call, int abort_push)
{
    struct M m;
    struct M68KEngExit x;

    CHECK(m_open(&m, MIB, 0, 0));
    w(&m, 0x3081);                           /* MOVE.W D1,(A0) */
    w(&m, 0x4E71); w(&m, 0x4E71);
    set(m.c, R_A(0), m.pc);
    w(&m, 0x4E71); w(&m, 0xA000);
    put16(&m, L_ENTRY + 16, 0xA001);
    set(m.c, R_D(1), call);
    set(m.c, R_A(1), L_ENTRY + 16);
    set(m.c, R_A(7), L_ENTRY + 4);
    if (abort_push)
    {
        add_range(&m.h, L_ENTRY + 2, L_ENTRY + 4, M68KENG_RANGE_WRITE_HOST);
        m.h.map.generation++;
        m.h.stop_armed = 1;
        m.h.stop_addr = L_ENTRY + 2;
    }
    x = run_at(m.c, L_ENTRY);
    if (abort_push)
        CHECK(x.reason == M68KENG_STOP_HOST && x.pc == L_ENTRY + 6 && x.retired == 3 &&
              get32(&m, L_ENTRY) == 0x00004E71 && m.h.nlog == 1);
    else
        CHECK(ended(&x) && x.pc == L_ENTRY + 16 && x.retired == 4 &&
              reg(m.c, R_A(7)) == L_ENTRY && get32(&m, L_ENTRY) == L_ENTRY + 8);
    m_close(&m);
}

/* Both pushes replace MOVEQ and the A-line. LINK must also set the
   frame pointer and apply its displacement before returning to lookup. */
static void patch_stack(int link)
{
    struct M m;
    struct M68KEngExit x;
    ULONG target;

    CHECK(m_open(&m, MIB, 0, 0));
    if (link)
    {
        w(&m, 0x4E51); w(&m, 0xFFF0);        /* LINK A1,#-16 */
    }
    else
        w(&m, 0x4851);                       /* PEA (A1) */
    w(&m, 0x4E71); w(&m, 0x4E71);
    target = m.pc;
    w(&m, 0x7401); w(&m, 0xA000);
    set(m.c, R_A(1), 0x7402A000);
    set(m.c, R_A(7), target + 4);
    x = run_at(m.c, L_ENTRY);
    CHECK(ended(&x) && x.retired == 4 && reg(m.c, R_D(2)) == 2 &&
          reg(m.c, R_A(1)) == (link ? target : 0x7402A000u) &&
          reg(m.c, R_A(7)) == (link ? target - 16 : target));
    m_close(&m);
}

/* Turn a NOP into FMOVE.W FP0,(A0). It overwrites the first instruction
   and either continues or reports the enabled exception after the store. */
static void patch_fmove(int trap)
{
    struct M m;
    struct M68KEngExit x;
    struct M68KEngFPUState fs = fpu_reset;

    CHECK(m_open(&m, MIB, 0, 0));
    m68kjit_test_enable_fpu(m.d);
    fs.fpcr = trap ? 0x2000 : 0;             /* OPERR */
    fs.fp_sign_exp[0] = 0x4013;
    fs.fp_significand[0] = UINT64_C(0x8000000000000000);  /* 2^20 */
    CHECK(ops->fpu_set_state(m.c, &fs) == M68KENG_OK);
    w(&m, 0x3281);                           /* MOVE.W D1,(A1) */
    w(&m, 0x4E71); w(&m, 0x4E71);
    set(m.c, R_A(1), m.pc);
    w(&m, 0x4E71); w(&m, 0x7000);
    w(&m, 0x4E71); w(&m, 0xA000);
    set(m.c, R_D(1), 0xF210);
    set(m.c, R_A(0), L_ENTRY);
    x = run_at(m.c, L_ENTRY);
    if (trap)
        CHECK(x.reason == M68KENG_STOP_EXCEPTION && x.vector == 52 && x.format == 3 &&
              x.pc == L_ENTRY + 6 && x.address == L_ENTRY + 10 && x.ea == L_ENTRY &&
              x.retired == 4 && get16(&m, L_ENTRY) == 0x7FFF);
    else
        CHECK(ended(&x) && x.retired == 5 && get16(&m, L_ENTRY) == 0x7FFF);
    m_close(&m);
}

static void t_patch_running(void)
{
    struct M m;
    struct M68KEngExit x;

    /* Pass k adds k to D2, including the first pass. */
    CHECK(m_open(&m, MIB, 0, 0));
    w(&m, 0x41FA); w(&m, 10);                /* LEA .p+2(PC),A0 */
    w(&m, 0x5241);                           /* ADDQ.W #1,D1 */
    w(&m, 0x3081);                           /* MOVE.W D1,(A0) */
    w(&m, 0x7800);                           /* MOVEQ #0,D4 */
    w(&m, 0xD47C); w(&m, 0);                 /* .p: ADD.W #0,D2 */
    w(&m, 0x51CB); w(&m, 0xFFF0);            /* DBF D3,start */
    w(&m, 0xA000);
    set(m.c, R_D(3), 3);
    x = run_at(m.c, L_ENTRY);
    CHECK(ended(&x) && x.pc == L_ENTRY + 18 && x.retired == 24 && reg(m.c, R_D(2)) == 10 &&
          reg(m.c, R_D(1)) == 4 && get16(&m, L_ENTRY + 12) == 4 &&
          m.d->epoch == 5 && m.d->comparisons == 6);
    m_close(&m);

    patch_opcodes();
    patch_exit(0xA001, 0);
    patch_exit(0x4AFC, 1);                   /* ILLEGAL */
    patch_call(0x6108, 0);                   /* BSR.S */
    patch_call(0x4E91, 0);                   /* JSR (A1) */
    patch_call(0x4E91, 1);                   /* host stops the second word */
    patch_stack(0);
    patch_stack(1);
    patch_fmove(0);
    patch_fmove(1);

    /* A code hit on the first word and MMIO on the second. Return to
       the host before executing the new opcode or reporting the old one. */
    CHECK(m_open(&m, MIB, 0, 0));
    w(&m, 0x23D1); l(&m, L_ENTRY + 6);       /* MOVE.L (A1),next.L */
    w(&m, 0xA001);
    add_range(&m.h, m.pc, m.pc + 2, RW);
    m.h.map.generation++;
    put32(&m, L_DATA, 0x74021234);
    set(m.c, R_A(1), L_DATA);
    x = run_at(m.c, L_ENTRY);
    CHECK(x.reason == M68KENG_STOP_BUDGET && x.retired == 1 && x.pc == L_ENTRY + 6 &&
          get32(&m, x.pc) == 0x74021234 && m.h.nlog == 1 && reg(m.c, R_D(2)) == 0);
    m_close(&m);

    /* The odd long spans the last NOP, the MOVEQ and the next MOVE.
       The data store after lookup must have its fast path back. */
    CHECK(m_open(&m, MIB, 0, 0));
    m.pc = L_HOOK_CODE - 6;
    w(&m, 0x2081);                           /* MOVE.L D1,(A0) */
    w(&m, 0x4E71); w(&m, 0x4E71);
    w(&m, 0x7401); w(&m, 0x3282);            /* MOVEQ #1,D2 / MOVE.W D2,(A1) */
    w(&m, 0xA000);
    set(m.c, R_D(1), 0x71740232);
    set(m.c, R_A(0), L_HOOK_CODE - 1);
    set(m.c, R_A(1), L_DATA);
    x = run_at(m.c, L_HOOK_CODE - 6);
    CHECK(ended(&x) && x.retired == 5 && get16(&m, L_DATA) == 2 &&
          m68kjit_test_slow_accesses(m.d) == 1);
    m_close(&m);

    /* The first transfer hits code. The last must still write the data
       past the A-line and take the exit even though its bitmap bit is clear. */
    CHECK(m_open(&m, MIB, 0, 0));
    w(&m, 0x48D0); w(&m, 3);                 /* MOVEM.L D0-D1,(A0) */
    w(&m, 0x4E71); w(&m, 0x4E71);
    set(m.c, R_A(0), m.pc);
    w(&m, 0x7401); w(&m, 0xA000);
    set(m.c, R_D(0), 0x7402A000);
    set(m.c, R_D(1), 0x12345678);
    x = run_at(m.c, L_ENTRY);
    CHECK(ended(&x) && x.retired == 4 && reg(m.c, R_D(2)) == 2 &&
          get32(&m, m.pc) == 0x12345678 && m68kjit_test_slow_accesses(m.d) == 2);
    m_close(&m);

    /* Data beside the block must not split it. The next store replaces
       itself. Stop there with the postincrement and the deferred CCR. */
    CHECK(m_open(&m, MIB, 0, 0));
    w(&m, 0x3280);                           /* MOVE.W D0,(A1) */
    set(m.c, R_A(0), m.pc);
    w(&m, 0x30C1);                           /* MOVE.W D1,(A0)+ */
    w(&m, 0x7800); w(&m, 0xA000);
    set(m.c, R_A(1), m.pc);
    set(m.c, R_D(0), 42);
    set(m.c, R_D(1), 0x8000);
    set(m.c, M68KENG_REG_SR, 0x2710);
    set(m.c, M68KENG_REG_PC, L_ENTRY);
    x = run_budget(m.c, 2);
    CHECK(x.reason == M68KENG_STOP_BUDGET && x.retired == 2 && x.pc == L_ENTRY + 4 &&
          reg(m.c, R_A(0)) == L_ENTRY + 4 && reg(m.c, M68KENG_REG_SR) == 0x2718 &&
          get16(&m, m.pc) == 42 && get16(&m, L_ENTRY + 2) == 0x8000 &&
          m.d->counters.blocks == 1 && m68kjit_test_slow_accesses(m.d) == 1);
    m_close(&m);
}

/* A CPU that already exists when the page is marked, and one created
   later. The first call refreshes the stamp before the second CPU writes. */
static void patch_cpu(int late)
{
    struct M m;
    struct M68KEngExit x = { .size_of = sizeof(x) };

    CHECK(m_open(&m, MIB, 0, 0));
    if (!late)
        CHECK(ops->cpu_create(m.d, NULL, &m.nested) == M68KENG_OK);
    patch_target(&m, L_HOOK_CODE);
    m_start(&m, L_HOOK_CODE, L_EXEC);
    CHECK(ops->run(m.c, 16, &x) == M68KENG_OK && x.pc == SENTINEL);
    if (late)
        CHECK(ops->cpu_create(m.d, NULL, &m.nested) == M68KENG_OK);
    patch_calls(&m, m.nested, L_HOOK_CODE, L_HOOK_CODE, 0x7002, 0x3081, 0);
    CHECK(m.d->comparisons == 2);
    m_close(&m);
}

static void t_patch_cpus(void)
{
    patch_cpu(0);
    patch_cpu(1);
}

static void t_patch_wrap(void)
{
    struct M m;
    struct M68KEngExit x = { .size_of = sizeof(x) };

    CHECK(m_open(&m, MIB, 0, 0));
    patch_target(&m, L_HOOK_CODE);
    m_start(&m, L_HOOK_CODE, L_EXEC);
    CHECK(ops->run(m.c, 16, &x) == M68KENG_OK && x.pc == SENTINEL);
    CHECK(m.d->epoch == 1);
    m.d->epoch = UINT32_MAX - 1;
    w(&m, 0x33FC); w(&m, 0x7002); l(&m, L_HOOK_CODE);
    w(&m, 0x4EF9); l(&m, L_HOOK_CODE);       /* JMP to a block stamped 1 */
    m_start(&m, L_ENTRY, L_EXEC);
    CHECK(ops->run(m.c, 16, &x) == M68KENG_OK && x.pc == SENTINEL);
    CHECK(reg(m.c, R_D(0)) == 2 && m.d->epoch == 1);
    CHECK(m.d->comparisons == 1 && m.d->counters.code_resets == 0);
    m_close(&m);
}

/* Only the final store touches code, at the first word of the next
   bitmap byte. The preceding long ends just short of that word. */
static void shared_window(UWORD op, ULONG at)
{
    struct M m;
    struct M68KEngExit x = { .size_of = sizeof(x) };
    const ULONG start = L_ENTRY + 32;

    CHECK(m_open(&m, MIB, 0, 0));
    m.pc = start;
    w(&m, 0x1080);                           /* MOVE.B D0,(A0) */
    w(&m, 0x3280);                           /* MOVE.W D0,(A1) */
    w(&m, 0x2480);                           /* MOVE.L D0,(A2) */
    w(&m, 0x2680);                           /* MOVE.L D0,(A3) */
    w(&m, op);                               /* MOVE.W or MOVE.L D1,(A4) */
    w(&m, 0xA000);
    set(m.c, R_A(0), L_ENTRY + 4095);        /* last bitmap byte */
    set(m.c, R_A(1), L_ENTRY + 15);
    set(m.c, R_A(2), L_ENTRY + 63);
    set(m.c, R_A(3), start - 4);
    set(m.c, R_A(4), start - at);
    set(m.c, R_D(0), 0x11223344);
    set(m.c, R_D(1), 0xAABBCCDD);
    set(m.c, M68KENG_REG_PC, start);
    CHECK(ops->run(m.c, 8, &x) == M68KENG_OK && ended(&x) && x.retired == 5 &&
          m.h.mem[L_ENTRY + 4095] == 0x44 && get16(&m, L_ENTRY + 15) == 0x3344 &&
          get32(&m, L_ENTRY + 63) == 0x11223344 && m.h.mem[start - 4] == 0x11 &&
          get16(&m, start - at + ((at == 1) ? 0 : 2)) == 0xCCDD &&
          m.d->epoch == 2 && m68kjit_test_slow_accesses(m.d) == 1 && !m.h.nlog);
    m_close(&m);
}

static void t_shared_data(void)
{
    struct M m;
    struct M68KEngExit x = { .size_of = sizeof(x) };

    shared_window(0x3881, 1);                /* odd word, second word marked */
    shared_window(0x2881, 2);                /* even long, second word marked */
    shared_window(0x2881, 3);                /* odd long, third word marked */

    CHECK(m_open(&m, MIB, 0, 0));
    w(&m, 0x3080);                           /* MOVE.W D0,(A0) */
    w(&m, 0x60FC);                           /* BRA.S start */
    set(m.c, R_A(0), m.pc);
    set(m.c, M68KENG_REG_PC, L_ENTRY);
    for (unsigned i = 0; i < 2; i++)
    {
        set(m.c, R_D(0), 42 + i);
        CHECK(ops->run(m.c, 8, &x) == M68KENG_OK && x.reason == M68KENG_STOP_BUDGET);
        CHECK(get16(&m, m.pc) == 42 + i && x.pc == L_ENTRY && x.retired == 8);
        CHECK(m.d->counters.blocks == 1 && m.d->comparisons == i && m.d->epoch == i + 1);
        CHECK(m68kjit_test_slow_accesses(m.d) == 0 && !m.h.nlog);
    }
    /* Drop the old code marks. Only the new host range must stay slow. */
    add_range(&m.h, L_DATA, L_DATA + 2, M68KENG_RANGE_WRITE_HOST);
    m.h.map.generation++;
    m.pc = L_DATA + 64;
    w(&m, 0x3080); w(&m, 0x3280); w(&m, 0xA000); /* MOVE.W D0,(A0) and (A1) */
    set(m.c, R_A(0), L_ENTRY);
    set(m.c, R_A(1), L_DATA);
    set(m.c, M68KENG_REG_PC, L_DATA + 64);
    CHECK(ops->run(m.c, 8, &x) == M68KENG_OK && ended(&x));
    CHECK(m68kjit_test_slow_accesses(m.d) == 1 && m.h.nlog == 1);
    CHECK(m.h.log[0].addr == L_DATA && get16(&m, L_ENTRY) == 43 && m.d->epoch == 4);

    /* Translate the original loop again. Its page must be marked anew. */
    put16(&m, L_ENTRY, 0x3080);
    set(m.c, R_D(0), 0x3080);                /* same-value store to the opcode */
    set(m.c, R_A(0), L_ENTRY);
    set(m.c, M68KENG_REG_PC, L_ENTRY);
    CHECK(ops->run(m.c, 2, &x) == M68KENG_OK && x.pc == L_ENTRY);
    CHECK(m68kjit_test_slow_accesses(m.d) == 2 && m.h.nlog == 1 && m.d->epoch == 6);
    m_close(&m);
}

/* The legacy code reset, now through a nested call on a second CPU: more
   blocks than the code memory keeps, and a cache flush inside the call
   while the caller waits between runs. */
static void t_code_reset(void)
{
    struct M m;
    struct M68KEngStats s;
    const unsigned units = 40000;
    unsigned i;

    CHECK(m_open(&m, MIB, 0xA5, 0));
    m.pc = 0x50000;
    for (i = 0; i < units; i++)
    {
        w(&m, 0x5280);                      /* ADDQ.L #1,D0 */
        w(&m, 0x6002); w(&m, 0x4E71);       /* BRA.S +2; NOP */
    }
    w(&m, 0x2E00);                          /* MOVE.L D0,D7 */
    jsr_lib(&m, L_EXEC, 636);               /* CacheClearU() */
    w(&m, 0x2007);                          /* MOVE.L D7,D0 */
    rts(&m);
    put32(&m, L_HOOK + 8, 0x50000);         /* h_Entry */
    m.pc = L_ENTRY;
    w(&m, 0x7000);                          /* MOVEQ #0,D0 */
    hook_call(&m);
    w(&m, 0x5A80);                          /* ADDQ.L #5,D0 */
    rts(&m);
    m_start(&m, L_ENTRY, L_EXEC);
    CHECK(program(&m) == (LONG)units + 5);
    memset(&s, 0, sizeof(s));
    s.size_of = sizeof(s);
    CHECK(ops->get_stats(m.d, &s) == M68KENG_OK && s.code_resets >= 1 && s.invalidations == 1 && s.cpus == 2);
    printf("  %u chained blocks in a nested call: %lu blocks, %lu code resets\n", units,
           (unsigned long)s.blocks_translated, (unsigned long)s.code_resets);
    m_close(&m);
}

/* The code memory, the block table and the guest-byte store double
   together when one of them is full, up to 16 MiB of code: here the block
   table fills first, four times before it has its largest size and once
   more at that size, where nothing grows any more. A failed allocation of
   the next size leaves the sizes as they are, and the program still gives
   its result. fail_at: which allocation of the first growth fails (the
   code memory, the block table, the guest bytes), 0 for none. */
static void growth_run(long fail_at)
{
    struct M m;
    struct M68KEngStats s;
    const unsigned units = 70000;
    unsigned i;
    long live;

    CHECK(m_open(&m, MIB, 0xA5, 0));
    m.pc = 0x50000;
    w(&m, 0x7000);                          /* MOVEQ #0,D0 */
    for (i = 0; i < units; i++)
    {
        w(&m, 0x5280);                      /* ADDQ.L #1,D0 */
        w(&m, 0x6002); w(&m, 0x4E71);       /* BRA.S +2; NOP */
    }
    w(&m, 0x2080);                          /* MOVE.L D0,(A0) after growth */
    rts(&m);
    m_start(&m, 0x50000, L_EXEC);
    set(m.c, R_A(0), m.pc);                 /* data immediately after RTS */
    memset(&s, 0, sizeof(s));
    s.size_of = sizeof(s);
    CHECK(ops->get_stats(m.d, &s) == M68KENG_OK && s.code_bytes == (1u << 20) && s.code_resets == 0);
    live = m68kjit_test_allocs_live;
    m68kjit_test_fail_alloc_at = fail_at;
    CHECK(program(&m) == (LONG)units);
    CHECK(get32(&m, m.pc) == units && m68kjit_test_slow_accesses(m.d) == 0);
    CHECK(m68kjit_test_fail_alloc_at == 0);                 /* the allocation that was to fail was made */
    m68kjit_test_fail_alloc_at = 0;
    CHECK(ops->get_stats(m.d, &s) == M68KENG_OK && s.code_bytes == (16u << 20));
    /* a code reset at each of the four growths and one at the largest size, and one more where the first try failed */
    CHECK(s.code_resets == (fail_at ? 6u : 5u));
    CHECK(m68kjit_test_exec_live == (16 << 20) && m68kjit_test_allocs_live == live);
    printf("  %u blocks, first growth %s: %lu bytes of code memory, %lu code resets\n", units,
           fail_at ? "failed" : "made", (unsigned long)s.code_bytes, (unsigned long)s.code_resets);
    m_close(&m);
    CHECK(m68kjit_test_allocs_live == 0 && m68kjit_test_exec_live == 0);
}

/* A program that changes the same code again and again fills the block
   table with blocks nothing finds any more: the table is emptied, twice
   in 5000 turns, and nothing grows. */
static void growth_retranslate(void)
{
    struct M m;
    struct M68KEngStats s;
    unsigned i, bad = 0;

    CHECK(m_open(&m, MIB, 0xA5, 0));
    m_start(&m, L_ENTRY, L_EXEC);
    for (i = 0; i < 5000; i++)
    {
        m.pc = L_ENTRY;
        w(&m, 0x7000 + (i & 0x7F));          /* MOVEQ #i,D0 */
        rts(&m);
        /* the stack and the PC as m_start() left them: the RTS only reads the sentinel */
        if (ops->invalidate(m.d, L_ENTRY, 4) != M68KENG_OK || ops->set_reg(m.c, R_A(7), L_STACK - 4) != M68KENG_OK ||
            ops->set_reg(m.c, M68KENG_REG_PC, L_ENTRY) != M68KENG_OK)
            bad++;
        if (program(&m) != (LONG)(i & 0x7F))
            bad++;
    }
    CHECK(bad == 0);
    memset(&s, 0, sizeof(s));
    s.size_of = sizeof(s);
    CHECK(ops->get_stats(m.d, &s) == M68KENG_OK && s.code_bytes == (1u << 20) && s.code_resets == 2 &&
          s.invalidations == 5000 && s.blocks_translated == 5000);
    printf("  5000 translations of the same code: %lu bytes of code memory, %lu code resets\n",
           (unsigned long)s.code_bytes, (unsigned long)s.code_resets);
    m_close(&m);
}

static void t_growth(void)
{
    long n;

    for (n = 0; n <= 3; n++)
        growth_run(n);
    growth_retranslate();
}

/* ---- 12. exceptions and unsupported ------------------------------------------------------------- */

struct ExceptionCase
{
    UWORD code[3];
    unsigned n;
    ULONG reason, vector;
    const char *text;
};

static void t_exceptions(void)
{
    static const struct ExceptionCase cases[] = {
        { { 0x4AFC }, 1, M68KENG_STOP_EXCEPTION, 4, "ILLEGAL" },
        { { 0xF200, 0xB000 }, 2, M68KENG_STOP_EXCEPTION, 11, "Line-F" },          /* an FPU opcode */
        { { 0x4E43 }, 1, M68KENG_STOP_EXCEPTION, 35, "TRAP" },                     /* TRAP #3 */
        { { 0x80C1 }, 1, M68KENG_STOP_EXCEPTION, 5, "divide by zero" },            /* DIVU.W D1,D0, D1 = 0 */
        { { 0x4181 }, 1, M68KENG_STOP_UNSUPPORTED, 0, "opcode outside the subset" },   /* CHK.W D1,D0 */
        { { 0x46C0 }, 1, M68KENG_STOP_UNSUPPORTED, 0, "full SR write" },           /* MOVE D0,SR */
        { { 0x4E73 }, 1, M68KENG_STOP_UNSUPPORTED, 0, "opcode outside the subset" },   /* RTE */
        { { 0x4E72, 0x2000 }, 2, M68KENG_STOP_UNSUPPORTED, 0, "opcode outside the subset" },   /* STOP */
        { { 0x4E7A, 0x0801 }, 2, M68KENG_STOP_UNSUPPORTED, 0, "opcode outside the subset" },   /* MOVEC VBR,D0 */
        { { 0xF4D8 }, 1, M68KENG_STOP_UNSUPPORTED, 0, "Line-F" },                  /* CINVA */
        { { 0xF620, 0x8000 }, 2, M68KENG_STOP_UNSUPPORTED, 0, "Line-F" }          /* MOVE16 (A0)+,(A0)+ */
    };
    struct M m;
    unsigned i;

    CHECK(m_open(&m, MIB, 0xA5, 0));
    for (i = 0; i < sizeof(cases) / sizeof(cases[0]); i++)
    {
        const struct ExceptionCase *e = &cases[i];
        UWORD code[4];
        struct M68KEngExit x;

        code[0] = 0x7005;                   /* MOVEQ #5,D0 */
        memcpy(code + 1, e->code, e->n * sizeof(UWORD));
        set(m.c, R_D(1), 0);
        set(m.c, R_A(0), L_SCRATCH);
        set(m.c, R_A(7), L_STACK);
        x = one(&m, code, e->n + 1, 64);
        CHECK(x.reason == e->reason && x.pc == L_ENTRY + 2 && x.opcode == e->code[0] && x.retired == 1);
        if (e->reason == M68KENG_STOP_EXCEPTION)
            CHECK(x.vector == e->vector);
        CHECK(starts(x.text, e->text));
        CHECK(reg(m.c, R_D(0)) == 5 && reg(m.c, M68KENG_REG_PC) == L_ENTRY + 2 && reg(m.c, R_A(0)) == L_SCRATCH);
        CHECK(reg(m.c, M68KENG_REG_SR) == 0x2700);
        if (x.reason != e->reason)
            printf("  case %u: reason %lu, text \"%s\"\n", i, (unsigned long)x.reason, x.text);
    }
    m_close(&m);
}

/* DIV.W and DIV.L through (A0)+ and -(A0), after one retired instruction.
   A zero divisor in direct memory is STOP_EXCEPTION vector 5 at the
   division with nothing of it done: A0, the destination, every other
   register and SR as before it. A divisor of 7 still executes. */
struct ZeroDivCase
{
    UWORD op, ext;              /* ext 0: a word division (no extension) */
    int pre, quad;
    ULONG q, r;                 /* 100 / 7: the destination words, or Dq and Dr */
};

static void t_zero_divisor(void)
{
    static const struct ZeroDivCase cases[] = {
        { 0x80D8, 0, 0, 0, 0x0002000Eu, 0 },        /* DIVU.W (A0)+,D0 */
        { 0x80E0, 0, 1, 0, 0x0002000Eu, 0 },        /* DIVU.W -(A0),D0 */
        { 0x81D8, 0, 0, 0, 0x0002000Eu, 0 },        /* DIVS.W (A0)+,D0 */
        { 0x81E0, 0, 1, 0, 0x0002000Eu, 0 },        /* DIVS.W -(A0),D0 */
        { 0x4C58, 0x1001, 0, 0, 14, 0 },            /* DIVU.L (A0)+,D1 */
        { 0x4C60, 0x1001, 1, 0, 14, 0 },            /* DIVU.L -(A0),D1 */
        { 0x4C58, 0x1801, 0, 0, 14, 0 },            /* DIVS.L (A0)+,D1 */
        { 0x4C60, 0x1801, 1, 0, 14, 0 },            /* DIVS.L -(A0),D1 */
        { 0x4C58, 0x1402, 0, 1, 14, 2 },            /* DIVU.L (A0)+,D2:D1 */
        { 0x4C60, 0x1C02, 1, 1, 14, 2 }             /* DIVS.L -(A0),D2:D1 */
    };
    struct M m;
    unsigned i, zero;

    CHECK(m_open(&m, MIB, 0xA5, 0));
    for (i = 0; i < sizeof(cases) / sizeof(cases[0]); i++)
        for (zero = 0; zero < 2; zero++)
        {
            const struct ZeroDivCase *c = &cases[i];
            const ULONG size = c->ext ? 4 : 2, a0 = L_SCRATCH + (c->pre ? size : 0);
            const unsigned dst = c->ext ? 1 : 0;
            UWORD code[3];
            struct M68KEngExit x;
            ULONG r;

            code[0] = 0x7EFD;                   /* MOVEQ #-3,D7 */
            code[1] = c->op;
            code[2] = c->ext;
            put32(&m, L_SCRATCH, 0);
            if (!zero)
            {
                if (size == 2)
                    put16(&m, L_SCRATCH, 7);
                else
                    put32(&m, L_SCRATCH, 7);
            }
            for (r = 0; r < 7; r++)
                set(m.c, R_D(r), 0xD0000000u + r);
            for (r = 1; r < 7; r++)
                set(m.c, R_A(r), 0xA0000000u + r);
            set(m.c, R_D(dst), 100);
            if (c->quad)
                set(m.c, R_D(2), 0);
            set(m.c, R_A(0), a0);
            set(m.c, R_A(7), L_STACK);
            set(m.c, M68KENG_REG_SR, 0x2710);      /* X set */
            x = one(&m, code, c->ext ? 3 : 2, 64);
            CHECK(reg(m.c, R_D(7)) == 0xFFFFFFFDu && m.h.nlog == 0);
            for (r = 1; r < 7; r++)
                CHECK(reg(m.c, R_A(r)) == 0xA0000000u + r);
            CHECK(reg(m.c, R_A(7)) == L_STACK);
            if (zero)
            {
                CHECK(x.reason == M68KENG_STOP_EXCEPTION && x.vector == 5 && x.pc == L_ENTRY + 2 && x.opcode == c->op &&
                      x.retired == 1 && x.address == 0 && strcmp(x.text, "divide by zero") == 0);
                CHECK(reg(m.c, M68KENG_REG_PC) == L_ENTRY + 2 && reg(m.c, M68KENG_REG_SR) == 0x2718);
                CHECK(reg(m.c, R_A(0)) == a0 && reg(m.c, R_D(dst)) == 100);
                for (r = 0; r < 7; r++)
                    if (r != dst && !(c->quad && r == 2))
                        CHECK(reg(m.c, R_D(r)) == 0xD0000000u + r);
                if (c->quad)
                    CHECK(reg(m.c, R_D(2)) == 0);
                CHECK(get32(&m, L_SCRATCH) == 0);
            }
            else
            {
                CHECK(x.reason == M68KENG_STOP_ALINE && x.pc == L_ENTRY + 2 + 2 * (c->ext ? 2 : 1) && x.retired == 2);
                CHECK(reg(m.c, R_A(0)) == (c->pre ? L_SCRATCH : L_SCRATCH + size));
                CHECK(reg(m.c, R_D(dst)) == c->q && reg(m.c, M68KENG_REG_SR) == 0x2710);
                if (c->quad)
                    CHECK(reg(m.c, R_D(2)) == c->r);
            }
            if (x.reason != (zero ? M68KENG_STOP_EXCEPTION : M68KENG_STOP_ALINE))
                printf("  case %u, divisor %s: reason %lu, text \"%s\"\n", i, zero ? "0" : "7", (unsigned long)x.reason, x.text);
        }
    m_close(&m);
}

/* The legacy faults, each after MOVEQ #5,D0, with their new outcomes. */
static void t_faults(void)
{
    static const struct ExceptionCase cases[] = {
        { { 0x4AFC }, 1, M68KENG_STOP_EXCEPTION, 4, "ILLEGAL" },
        { { 0x80C8 }, 1, M68KENG_STOP_UNSUPPORTED, 0, "DIV.W mode" },
        { { 0x4C00, 0x8000 }, 2, M68KENG_STOP_UNSUPPORTED, 0, "MUL.L extension" },
        { { 0x4C40, 0x8000 }, 2, M68KENG_STOP_UNSUPPORTED, 0, "DIV.L extension" },
        { { 0xE9C0, 0x8000 }, 2, M68KENG_STOP_UNSUPPORTED, 0, "bitfield extension" },
        { { 0x0AD0, 0x8000 }, 2, M68KENG_STOP_UNSUPPORTED, 0, "CAS extension" },
        { { 0xF200, 0xB000 }, 2, M68KENG_STOP_EXCEPTION, 11, "Line-F" },
        { { 0x4E73 }, 1, M68KENG_STOP_UNSUPPORTED, 0, "opcode outside the subset" }
    };
    static const UWORD divl_zero[] = { 0x7005, 0x4C7C, 0x0000, 0x0000, 0x0000 };   /* DIVU.L #0,D0 */
    struct M m;
    struct M68KEngExit x;
    struct M68KEngStats s;
    unsigned i;
    ULONG ext;

    CHECK(m_open(&m, MIB, 0xA5, 0));
    set(m.c, R_A(7), L_STACK);
    for (i = 0; i < sizeof(cases) / sizeof(cases[0]); i++)
    {
        UWORD code[3];

        code[0] = 0x7005;
        memcpy(code + 1, cases[i].code, cases[i].n * sizeof(UWORD));
        x = one(&m, code, cases[i].n + 1, 64);
        CHECK(x.reason == cases[i].reason && x.pc == L_ENTRY + 2 && x.retired == 1);
        CHECK(starts(x.text, cases[i].text));
        if (cases[i].reason == M68KENG_STOP_EXCEPTION)
            CHECK(x.vector == cases[i].vector);
    }
    x = one(&m, divl_zero, 5, 64);
    CHECK(x.reason == M68KENG_STOP_EXCEPTION && x.vector == 5 && x.pc == L_ENTRY + 2 && x.retired == 1);
    m_close(&m);

    /* The extension words of an unsupported instruction count when a
       flush checks its block: with a brief extension word instead of a
       full one, the same MOVE.L runs on the next start. */
    CHECK(m_open(&m, MIB, 0xA5, 0));
    put32(&m, L_SCRATCH, 0x12345678u);
    jsr_lib(&m, L_EXEC, 636);                 /* CacheClearU() */
    la(&m, 0, L_SCRATCH);
    w(&m, 0x7000);                            /* MOVEQ #0,D0 */
    ext = m.pc + 2;
    w(&m, 0x2030); w(&m, 0x0100);             /* MOVE.L (0,A0,D0.W),D0, full format */
    rts(&m);
    m_start(&m, L_ENTRY, L_EXEC);
    CHECK(program(&m) == -999 && m.last.reason == M68KENG_STOP_UNSUPPORTED && m.last.pc == ext - 2);
    CHECK(strncmp(m.last.text, "MOVE source", 11) == 0);
    put16(&m, ext, 0x0000);                   /* the brief format */
    m_start(&m, L_ENTRY, L_EXEC);
    CHECK(program(&m) == 0x12345678);
    memset(&s, 0, sizeof(s));
    s.size_of = sizeof(s);
    CHECK(ops->get_stats(m.d, &s) == M68KENG_OK && s.invalidations == 2);
    m_close(&m);
}

/* ---- 13. instruction semantics -------------------------------------------------------------------- */

static void t_encoder(void)
{
    char message[160];

    CHECK(mj_tr_encoder_self_test(message, sizeof(message)) == 0);
    printf("  %s\n", message);
}

static int cmp_uword(const void *a, const void *b)
{
    UWORD x = *(const UWORD *)a, y = *(const UWORD *)b;

    return x < y ? -1 : x > y;
}

/* The legacy checksum (independent C oracle) and bubble sort (qsort). */
static void t_program(void)
{
    static const UWORD loop[] = { 0x2418, 0xEB98, 0xB580, 0xD081, 0x51C9, 0xFFF6, 0x4E75 };
    static const UWORD cmpswap[] = { 0x48E7, 0xC000, 0x3018, 0x3210, 0xB041, 0x6306, 0x3080, 0x3141, 0xFFFE,
                                     0x4CDF, 0x0003, 0x4E75 };
    struct M m;
    struct M68KEngStats s;
    ULONG i, d0 = 0, d1 = 1023, outer, inner, bsr_at;
    UWORD values[64];

    CHECK(m_open(&m, MIB, 0xA5, 0));
    w(&m, 0x41F9); l(&m, L_DATA);           /* LEA data,A0 */
    ld(&m, 1, 1023);
    w(&m, 0x7000);
    words(&m, loop, 7);
    for (i = 0; i < 1024; i++)
        put32(&m, L_DATA + 4 * i, i * 0x9E3779B9u ^ 0x5A5AA5A5u);
    for (i = 0; i < 1024; i++, d1--)
    {
        d0 = (d0 << 5) | (d0 >> 27);
        d0 ^= get32(&m, L_DATA + 4 * i);
        d0 += d1;
    }
    m_start(&m, L_ENTRY, L_PROBE);
    CHECK((ULONG)program(&m) == d0);
    memset(&s, 0, sizeof(s));
    s.size_of = sizeof(s);
    CHECK(ops->get_stats(m.d, &s) == M68KENG_OK && s.blocks_translated == 3);
    m_close(&m);

    CHECK(m_open(&m, MIB, 0xA5, 0));
    w(&m, 0x7E3E);                          /* MOVEQ #62,D7 */
    outer = m.pc;
    w(&m, 0x41F9); l(&m, L_DATA);           /* LEA data,A0 */
    w(&m, 0x3C07);                          /* MOVE.W D7,D6 */
    inner = m.pc;
    w(&m, 0x6100); bsr_at = m.pc; w(&m, 0); /* BSR.W cmpswap */
    w(&m, 0x51CE); w(&m, (inner - m.pc) & 0xFFFFu);   /* DBRA D6,inner */
    w(&m, 0x51CF); w(&m, (outer - m.pc) & 0xFFFFu);   /* DBRA D7,outer */
    w(&m, 0x4EAE); w(&m, 0xFFDC);           /* JSR -36(A6) */
    rts(&m);
    put16(&m, bsr_at, (m.pc - bsr_at) & 0xFFFFu);
    words(&m, cmpswap, 12);
    for (i = 0; i < 64; i++)
    {
        values[i] = (UWORD)((i * 0x9E37u) ^ 0x5A5Au);
        put16(&m, L_DATA + 2 * i, values[i]);
    }
    qsort(values, 64, sizeof(values[0]), cmp_uword);
    m_start(&m, L_ENTRY, L_PROBE);
    CHECK(program(&m) != -999);
    for (i = 0; i < 64; i++)
        CHECK(get16(&m, L_DATA + 2 * i) == values[i]);
    m_close(&m);
}

/* The legacy DBcc targets, with their explicit expectations. */
static void t_dbcc_targets(void)
{
    static const UWORD simple[] = { 0x7000, 0x7201, 0x5240, 0x51C9, 0xFFFC, 0x4E75 };
    struct M m;
    unsigned form;

    CHECK(m_open(&m, MIB, 0xA5, 0));
    words(&m, simple, 6);
    m_start(&m, L_ENTRY, L_PROBE);
    CHECK(program(&m) == 2);
    m_close(&m);
    for (form = 0; form < 3; form++)
    {
        CHECK(m_open(&m, MIB, 0xA5, 0));
        ld(&m, 0, form == 2 ? 3 : 0);
        ld(&m, 1, 0xC0DE0001u);
        ld(&m, 2, 0x87650000u);
        if (form == 0)
        {
            ULONG loop = m.pc;

            w(&m, 0x5240);                  /* ADDQ.W #1,D0 */
            w(&m, 0x44FC); w(&m, 0x001F);   /* MOVE #$1F,CCR */
            w(&m, 0x51C9);                  /* DBF D1,loop */
            w(&m, (loop - m.pc) & 0xFFFFu);
        }
        else
        {
            ULONG extension, target;

            w(&m, 0x44FC); w(&m, 0x001F);
            w(&m, form == 1 ? 0x51C9 : 0x57C9);   /* DBF / DBEQ D1,target */
            extension = m.pc;
            w(&m, 0);
            if (form == 1)
            {
                w(&m, 0x70FF);              /* fallthrough: MOVEQ #-1,D0 */
                w(&m, 0x6006);              /* BRA.S finish */
                w(&m, 0x4E71);
                target = m.pc;
                w(&m, 0x42C2);              /* target: MOVE CCR,D2 */
                w(&m, 0x7007);              /* MOVEQ #7,D0 */
            }
            else
            {
                w(&m, 0x6004);              /* fallthrough: BRA.S finish */
                target = m.pc;
                w(&m, 0x70FF);              /* wrongly taken: MOVEQ #-1,D0 */
                w(&m, 0x4E71);
            }
            put16(&m, extension, (target - extension) & 0xFFFFu);
        }
        save(&m);
        rts(&m);
        m_start(&m, L_ENTRY, L_PROBE);
        CHECK(program(&m) == (form == 0 ? 2 : form == 1 ? 7 : 3));
        CHECK(snap_word(&m, 4) == (form == 0 ? 0xC0DEFFFFu : form == 1 ? 0xC0DE0000u : 0xC0DE0001u));
        CHECK(snap_word(&m, 8) == (form == 1 ? 0x8765001Fu : 0x87650000u));
        CHECK((get16(&m, L_SNAPSHOT + 64) & 0x1F) == (form == 1 ? 0x10u : 0x1Fu));
        m_close(&m);
    }
}

/* The legacy word division against its independent ISA oracle. */
struct DivCase
{
    int sign;
    ULONG dividend;
    UWORD divisor;
    unsigned form, dst, flags;
};

static void div_case(const struct DivCase *c, unsigned *executed)
{
    struct M m;
    UWORD divisor = c->form == 5 ? (UWORD)c->dividend : c->divisor;
    int64_t numerator, denominator, quotient, remainder;
    int overflow;
    ULONG expected, data = L_SCRATCH;
    UWORD mask, expected_flags;
    unsigned source = (c->dst + 1) & 7, index = (c->dst + 2) & 7;
    unsigned ea = c->form == 0 ? source : c->form == 1 ? 0x3C : c->form == 2 ? 0x39 : c->form == 3 ? 0x18 :
                  c->form == 4 ? 0x20 : c->form == 5 ? c->dst : c->form == 6 ? 0x3A : 0x30;

    if (!divisor)
        return;
    ++*executed;
    numerator = c->sign ? (int64_t)(int32_t)c->dividend : (int64_t)c->dividend;
    denominator = c->sign ? (int64_t)(int16_t)divisor : (int64_t)divisor;
    quotient = numerator / denominator;
    remainder = numerator % denominator;
    overflow = quotient < (c->sign ? -32768 : 0) || quotient > (c->sign ? 32767 : 65535);
    expected = overflow ? c->dividend : (ULONG)(UWORD)remainder << 16 | (UWORD)quotient;
    mask = overflow ? 0x13 : 0x1F;
    expected_flags = (UWORD)((c->flags & 0x10) | (overflow ? 2 : ((quotient & 0x8000) ? 8 : 0) | (quotient == 0 ? 4 : 0)));

    CHECK(m_open(&m, MIB, 0xA5, 0));
    ld(&m, source, 0xC0DE0000u | divisor);
    ld(&m, index, 0xC0DE0004u);
    ld(&m, c->dst, c->dividend);
    la(&m, 0, c->form == 4 ? data + 2 : c->form == 7 ? data - 4 : data);
    put16(&m, data, divisor);
    w(&m, 0x44FC); w(&m, c->flags);         /* MOVE #flags,CCR */
    w(&m, (c->sign ? 0x81C0u : 0x80C0u) | (c->dst << 9) | ea);
    if (c->form == 1) w(&m, divisor);
    if (c->form == 2) l(&m, data);
    if (c->form == 6) w(&m, (data - m.pc) & 0xFFFFu);
    if (c->form == 7) w(&m, index << 12);
    save(&m);
    rts(&m);
    m_start(&m, L_ENTRY, L_PROBE);
    CHECK(program(&m) != -999);
    CHECK(snap_word(&m, 4 * c->dst) == expected);
    CHECK((get16(&m, L_SNAPSHOT + 64) & mask) == expected_flags);
    if (c->form == 3 || c->form == 4)
        CHECK(snap_word(&m, 32) == L_SCRATCH + (c->form == 3 ? 2 : 0));
    CHECK(m.h.mem[L_SCRATCH] == (UBYTE)(divisor >> 8) && m.h.mem[L_SCRATCH + 1] == (UBYTE)divisor);
    m_close(&m);
}

/* DIVU.L and DIVS.L against an oracle worked out here: a dividend of 32
   and of 64 bits, the remainder in a register of its own or dropped. On
   overflow the registers, X, N and Z stay as they were, V is set and C
   cleared; among the cases is 0x80000000 / -1 with a dividend of 32 bits,
   whose quotient does not fit. */
static void t_long_division(void)
{
    static const ULONG lows[] = { 0, 1, 2, 0x7FFFFFFFu, 0x80000000u, 0x80000001u, 0xFFFFFFFFu, 0x12345678u };
    static const ULONG highs[] = { 0, 1, 0x7FFFFFFFu, 0x80000000u, 0xFFFFFFFFu, 0x00000123u };
    static const ULONG divisors[] = { 1, 2, 3, 0x7FFFFFFFu, 0x80000000u, 0xFFFFFFFFu, 0xFFFFFFFEu, 0x00010000u };
    /* the extension word of each form: Dq is D0, Dr is D2 or D0 */
    static const UWORD ext[6] = { 0x0002, 0x0802, 0x0402, 0x0C02, 0x0000, 0x0800 };
    const unsigned table = 8 * 6 * 8 * 6, random = 4096;
    struct M m;
    ULONG seed = 0x4C444956u;
    unsigned k, form, overflows = 0, bad = 0;

    CHECK(m_open(&m, MIB, 0xA5, 0));
    for (form = 0; form < 6; form++)
    {
        m.pc = L_ENTRY + 16 * form;
        w(&m, 0x4C41);                      /* DIVU.L or DIVS.L D1 into D2:D0 or D0 */
        w(&m, ext[form]);
        rts(&m);
    }
    m_start(&m, L_ENTRY, L_EXEC);
    for (k = 0; k < table + random; k++)
    {
        ULONG lo, hi, divisor, flags, q = 0, r = 0, want0, want2, wantccr, sp = L_STACK - 4;
        int is_signed, quad, split, overflow = 0;

        if (k < table)
        {
            lo = lows[k % 8]; hi = highs[(k / 8) % 6]; divisor = divisors[(k / 48) % 8]; form = (k / 384) % 6;
            flags = (k * 11) & 31;
        }
        else
        {
            seed ^= seed << 13; seed ^= seed >> 17; seed ^= seed << 5; lo = seed;
            seed ^= seed << 13; seed ^= seed >> 17; seed ^= seed << 5; hi = (seed & 3) ? seed : (ULONG)((LONG)lo < 0 ? -1 : 0);
            seed ^= seed << 13; seed ^= seed >> 17; seed ^= seed << 5; divisor = (seed & 4) ? seed : seed >> 16;
            if (!divisor)
                divisor = 1;
            seed ^= seed << 13; seed ^= seed >> 17; seed ^= seed << 5; form = (seed >> 8) % 6; flags = seed & 31;
        }
        is_signed = (ext[form] & 0x0800) != 0;
        quad = (ext[form] & 0x0400) != 0;
        split = (ext[form] & 7) != 0;
        if (is_signed)
        {
            int64_t num = quad ? (int64_t)(((uint64_t)hi << 32) | lo) : (int64_t)(LONG)lo;
            int64_t den = (int64_t)(LONG)divisor;

            if (num == INT64_MIN && den == -1)
                overflow = 1;
            else if (num / den < INT32_MIN || num / den > INT32_MAX)
                overflow = 1;
            else
            {
                q = (ULONG)(num / den);
                r = (ULONG)(num % den);
            }
        }
        else
        {
            uint64_t num = quad ? (((uint64_t)hi << 32) | lo) : (uint64_t)lo;

            if (num / divisor > 0xFFFFFFFFu)
                overflow = 1;
            else
            {
                q = (ULONG)(num / divisor);
                r = (ULONG)(num % divisor);
            }
        }
        want0 = overflow ? lo : q;
        want2 = (overflow || !split) ? hi : r;
        wantccr = overflow ? ((flags & 0x1C) | 0x02) : ((flags & 0x10) | ((q & 0x80000000u) ? 8u : 0u) | (q ? 0u : 4u));
        overflows += (unsigned)overflow;

        if (ops->set_reg(m.c, R_D(0), lo) != M68KENG_OK || ops->set_reg(m.c, R_D(1), divisor) != M68KENG_OK ||
            ops->set_reg(m.c, R_D(2), hi) != M68KENG_OK || ops->set_reg(m.c, R_A(7), sp) != M68KENG_OK ||
            ops->set_reg(m.c, M68KENG_REG_SR, 0x2700 | flags) != M68KENG_OK ||
            ops->set_reg(m.c, M68KENG_REG_PC, L_ENTRY + 16 * form) != M68KENG_OK)
            bad++;
        else if ((ULONG)program(&m) != want0 || reg(m.c, R_D(2)) != want2 || reg(m.c, R_D(1)) != divisor ||
                 (reg(m.c, M68KENG_REG_SR) & 0x1F) != wantccr)
        {
            if (!bad++)
                printf("  form %u: %08lx:%08lx / %08lx, flags %02lx: D0 %08lx D2 %08lx CCR %02lx; the oracle has %08lx %08lx %02lx\n",
                       form, (unsigned long)hi, (unsigned long)lo, (unsigned long)divisor, (unsigned long)flags,
                       (unsigned long)reg(m.c, R_D(0)), (unsigned long)reg(m.c, R_D(2)),
                       (unsigned long)(reg(m.c, M68KENG_REG_SR) & 0x1F), (unsigned long)want0, (unsigned long)want2,
                       (unsigned long)wantccr);
        }
    }
    CHECK(bad == 0);
    CHECK(overflows > 100);
    printf("  %u long-division cases against the oracle, %u of them an overflow\n", table + random, overflows);
    m_close(&m);
}

static void t_word_division(void)
{
    static const ULONG dividends[] = { 0, 1, 2, 0x7F, 0x80, 0xFF, 0x100, 0x7FFF,
        0x8000, 0xFFFF, 0x10000, 0x1FFFF, 0x7FFFFFFF, 0x80000000u, 0x80000001u, 0xFFFFFFFFu };
    static const UWORD divisors[] = { 1, 2, 3, 0x7F, 0x80, 0xFF, 0x100, 0x7FFF, 0x8000, 0x8001, 0xFFFE, 0xFFFF };
    unsigned serial = 0, executed = 0, i, j, sign;
    ULONG seed = 0xD1706802u;
    struct DivCase c;

    for (sign = 0; sign < 2; sign++)
        for (i = 0; i < 16; i++)
            for (j = 0; j < 12; j++)
            {
                unsigned k = serial++;

                c.sign = (int)sign; c.dividend = dividends[i]; c.divisor = divisors[j];
                c.form = k % 8; c.dst = (k / 8) % 8; c.flags = (k * 7) & 31;
                div_case(&c, &executed);
            }
    for (i = 0; i < 512; i++)
    {
        ULONG dividend, divisor;

        seed ^= seed << 13; seed ^= seed >> 17; seed ^= seed << 5; dividend = seed;
        seed ^= seed << 13; seed ^= seed >> 17; seed ^= seed << 5; divisor = seed;
        c.sign = (int)(i & 1); c.dividend = dividend; c.divisor = (UWORD)((divisor & 0xFFFF) ? divisor : 1);
        c.form = i % 8; c.dst = (i / 8) % 8;
        seed ^= seed << 13; seed ^= seed >> 17; seed ^= seed << 5; c.flags = seed & 31;
        div_case(&c, &executed);
    }
    printf("  %u word-division cases against the independent oracle\n", executed);
    for (sign = 0; sign < 2; sign++)
    {
        struct M m;

        CHECK(m_open(&m, MIB, 0xA5, 0));
        ld(&m, 0, 0x12345678u);
        ld(&m, 1, 0xC0DE0000u);
        w(&m, sign ? 0x81C1 : 0x80C1);
        w(&m, 0x23FC); l(&m, 0xBAD); l(&m, L_DATA);
        rts(&m);
        m_start(&m, L_ENTRY, L_PROBE);
        CHECK(program(&m) == -999 && m.last.reason == M68KENG_STOP_EXCEPTION && m.last.vector == 5);
        CHECK(get32(&m, L_DATA) == 0xA5A5A5A5u);
        m_close(&m);
    }
}

/* The legacy full-index checks against the independent integer address
   oracle; a read outside memory reads 0 through the host. */
static void fi_seed(struct M *m)
{
    unsigned i;

    for (i = 0; i < 8; i++) ld(m, i, 0xD0000000u + i);
    for (i = 0; i < 7; i++) la(m, i, 0xA0000000u + i);
}

static ULONG fi_word(const struct M *m, ULONG at)
{
    return (uint64_t)at + 2 <= MIB ? get16(m, at) : 0;
}

static void t_full_index(void)
{
    static const ULONG targets[] = { L_SCRATCH + 3696 + 7 * 4, MIB - 1, MIB };
    static const UWORD reserved[] = { 0x0100, 0x0118, 0x0111, 0x0112, 0x0113, 0x0114, 0x0115, 0x0116, 0x0117 };
    unsigned t, pcrel, bd_size, suppress, long_index, scale, address_index, i;
    struct M m;

    for (t = 0; t < 3; t++)
    {
        CHECK(m_open(&m, MIB, 0xA5, 0));
        fi_seed(&m);
        la(&m, 0, 7);
        la(&m, 2, targets[t] - 3696 - 7 * 4);
        w(&m, 0x44FC); w(&m, 0x001F);
        w(&m, 0x4232); w(&m, 0x8D20); w(&m, 0x0E70);    /* CLR.B (3696,A2,A0.L*4), full format */
        save(&m);
        rts(&m);
        m_start(&m, L_ENTRY, L_PROBE);
        CHECK(program(&m) != -999);
        CHECK(targets[t] >= MIB || m.h.mem[targets[t]] == 0);
        CHECK((get16(&m, L_SNAPSHOT + 64) & 0x1F) == 0x14);
        m_close(&m);
    }
    for (pcrel = 0; pcrel < 2; pcrel++)
        for (bd_size = 1; bd_size <= 3; bd_size++)
            for (suppress = 0; suppress < 4; suppress++)
                for (long_index = 0; long_index < 2; long_index++)
                    for (scale = 0; scale < 4; scale++)
                        for (address_index = 0; address_index < 2; address_index++)
                        {
                            const int bs = suppress & 1, is = (suppress & 2) != 0;
                            const ULONG index = long_index ? ((scale & 1) ? 0xFFFFFFFDu : 3u) :
                                ((scale & 1) ? 0xCAFEFFFDu : 0xCAFE0003u);
                            const LONG disp = bd_size == 1 ? 0 : bd_size == 2 ?
                                ((scale & 1) ? -3696 : 3696) : ((scale & 1) ? INT32_MIN : INT32_MAX);
                            const ULONG scaled = (long_index ? index : (ULONG)(LONG)(int16_t)index) << scale;
                            const ULONG base = bs ? 0xBAD00002u : L_SCRATCH - (ULONG)disp - (is ? 0 : scaled);
                            const ULONG ext = (address_index ? 0x8000u : 0x1000u) | (long_index ? 0x0800u : 0) |
                                (scale << 9) | 0x0100u | (bs ? 0x0080u : 0) | (is ? 0x0040u : 0) | (bd_size << 4);
                            ULONG expected_address, read_address, expected_value, pcbase;

                            CHECK(m_open(&m, MIB, 0xA5, 0));
                            fi_seed(&m);
                            la(&m, 2, base);
                            if (address_index) la(&m, 0, index); else ld(&m, 1, index);
                            w(&m, 0x44FC); w(&m, 0x001F);
                            w(&m, pcrel ? 0x49FB : 0x49F2);             /* LEA <ea>,A4 */
                            pcbase = m.pc;
                            expected_address = (bs ? 0 : pcrel ? pcbase : base) + (ULONG)disp + (is ? 0 : scaled);
                            w(&m, ext);
                            if (bd_size == 2) w(&m, (ULONG)disp & 0xFFFFu);
                            if (bd_size == 3) l(&m, (ULONG)disp);
                            w(&m, pcrel ? 0x263B : 0x2632);             /* MOVE.L <ea>,D3 */
                            pcbase = m.pc;
                            read_address = (bs ? 0 : pcrel ? pcbase : base) + (ULONG)disp + (is ? 0 : scaled);
                            w(&m, ext);
                            if (bd_size == 2) w(&m, (ULONG)disp & 0xFFFFu);
                            if (bd_size == 3) l(&m, (ULONG)disp);
                            save(&m);
                            rts(&m);
                            m_start(&m, L_ENTRY, L_PROBE);
                            /* both entry vectors are in place, as the legacy adapters left them */
                            expected_value = fi_word(&m, read_address) << 16 | fi_word(&m, read_address + 2);
                            CHECK(program(&m) != -999);
                            CHECK(snap_word(&m, 48) == expected_address);
                            CHECK(snap_word(&m, 12) == expected_value);
                            CHECK((get16(&m, L_SNAPSHOT + 64) & 0x1F) ==
                                  (0x10u | (expected_value == 0 ? 4u : (expected_value & 0x80000000u) ? 8u : 0u)));
                            m_close(&m);
                        }
    for (i = 0; i < 9; i++)
    {
        static const UWORD prefix[] = { 0x207C, 0x0000, 0x8000, 0x203C, 0x1234, 0x5678 };   /* A0, D0 */
        UWORD code[9];
        struct M68KEngExit x;

        CHECK(m_open(&m, MIB, 0xA5, 0));
        memcpy(code, prefix, sizeof(prefix));
        code[6] = 0x4232; code[7] = reserved[i]; code[8] = 0x4E75;
        set(m.c, R_A(2), L_SCRATCH);
        set(m.c, R_A(7), L_STACK);
        x = one(&m, code, 9, 64);
        CHECK(x.reason == M68KENG_STOP_UNSUPPORTED && strstr(x.text, "unary mode") != NULL);
        CHECK(all_bytes(m.h.mem + L_SCRATCH, L_SCRATCH_END - L_SCRATCH, 0xA5));
        m_close(&m);
    }
    for (i = 0; i < 2; i++)
    {
        ULONG bytes = i ? 6 : 4, entry = MIB - bytes;
        struct M68KEngExit x;

        CHECK(m_open(&m, MIB, 0xA5, 0));
        put16(&m, entry, 0x4AB2);
        put16(&m, entry + 2, 0x0130);
        if (bytes == 6)
            put16(&m, MIB - 2, 0x1234);
        set(m.c, M68KENG_REG_PC, entry);
        memset(&x, 0, sizeof(x));
        x.size_of = sizeof(x);
        CHECK(ops->run(m.c, 64, &x) == M68KENG_OK);
        CHECK(x.reason == M68KENG_STOP_PC_OUTSIDE && x.pc == entry && x.address == MIB);
        m_close(&m);
    }
}

/* ---- the run ------------------------------------------------------------------------------------- */

static void group(const char *name, void (*fn)(void))
{
    unsigned before = failures;

    printf("RUN: %s\n", name);
    fn();
    CHECK(m68kjit_test_allocs_live == 0 && m68kjit_test_exec_live == 0);   /* nothing left behind */
    printf("%s: %s\n", name, failures == before ? "PASS" : "FAIL");
}

/* ---- 26. a divisor that the host would read (revision 3) ------------------- */

/* A division whose divisor read would reach the host (a READ_HOST range,
   either word of a longword, or outside guest memory) is declined before
   any host call: STOP_UNSUPPORTED at the division, nothing of it done, the
   host log empty, whatever the divisor's value. Divisors read directly
   still divide: next to the range, on its page, across a page boundary,
   under a range that only sends writes to the host. */
#define DH_LO 0x9000u
#define DH_HI 0x9010u
#define DH_FIRST_DIRECT 16      /* the cases before it are declined */

struct DivHostCase
{
    UWORD op[3];
    unsigned n;          /* words of the division */
    ULONG a0, a1;        /* address registers before */
    ULONG target;        /* where the divisor is */
    int wide, quad;      /* DIV.L, and its 64-bit form (D2:D1) */
    int host;            /* 1: declined */
    ULONG a0_after;      /* A0 after an executed division */
};

static const struct DivHostCase div_host_cases[] = {
    /* declined: the divisor read would reach the host */
    { { 0x80D0 }, 1, DH_LO, 0xA0000001u, DH_LO, 0, 0, 1, 0 },                       /* DIVU.W (A0),D0 */
    { { 0x81D0 }, 1, DH_LO + 4, 0xA0000001u, DH_LO + 4, 0, 0, 1, 0 },               /* DIVS.W (A0),D0 */
    { { 0x80D8 }, 1, DH_LO + 2, 0xA0000001u, DH_LO + 2, 0, 0, 1, 0 },               /* DIVU.W (A0)+,D0 */
    { { 0x81E0 }, 1, DH_LO + 6, 0xA0000001u, DH_LO + 4, 0, 0, 1, 0 },               /* DIVS.W -(A0),D0 */
    { { 0x80E8, 0x0008 }, 2, DH_LO - 8, 0xA0000001u, DH_LO, 0, 0, 1, 0 },           /* DIVU.W 8(A0),D0 */
    { { 0x80F0, 0x9002 }, 2, DH_LO, 4, DH_LO + 6, 0, 0, 1, 0 },                     /* DIVU.W 2(A0,A1.W),D0 */
    { { 0x80F9, 0x0000, 0x9000 }, 3, 0, 0xA0000001u, DH_LO, 0, 0, 1, 0 },           /* DIVU.W $9000.L,D0 */
    { { 0x80FA, 0x7FFC }, 2, 0, 0xA0000001u, DH_LO, 0, 0, 1, 0 },                   /* DIVU.W $9000(PC),D0 */
    { { 0x80D0 }, 1, DH_LO - 1, 0xA0000001u, DH_LO - 1, 0, 0, 1, 0 },               /* word ending in the range */
    { { 0x80D0 }, 1, MIB - 1, 0xA0000001u, MIB - 1, 0, 0, 1, 0 },                   /* word past the end */
    { { 0x4C50, 0x1001 }, 2, DH_LO - 2, 0xA0000001u, DH_LO - 2, 1, 0, 1, 0 },       /* DIVU.L (A0),D1: second word */
    { { 0x4C58, 0x1801 }, 2, DH_LO + 12, 0xA0000001u, DH_LO + 12, 1, 0, 1, 0 },     /* DIVS.L (A0)+,D1 */
    { { 0x4C60, 0x1402 }, 2, DH_HI, 0xA0000001u, DH_HI - 4, 1, 1, 1, 0 },           /* DIVU.L -(A0),D2:D1 */
    { { 0x4C60, 0x1C02 }, 2, DH_LO + 4, 0xA0000001u, DH_LO, 1, 1, 1, 0 },           /* DIVS.L -(A0),D2:D1 */
    { { 0x4C50, 0x1001 }, 2, MIB - 2, 0xA0000001u, MIB - 2, 1, 0, 1, 0 },           /* DIVU.L, second word past the end */
    { { 0x4C50, 0x1001 }, 2, 0xFFFFFFFEu, 0xA0000001u, 0, 1, 0, 1, 0 },             /* DIVU.L at the top: wraps */
    /* executed: the divisor is read directly */
    { { 0x80D0 }, 1, DH_LO - 2, 0xA0000001u, DH_LO - 2, 0, 0, 0, DH_LO - 2 },       /* just below the range */
    { { 0x80D0 }, 1, DH_HI, 0xA0000001u, DH_HI, 0, 0, 0, DH_HI },                   /* just past it */
    { { 0x81D0 }, 1, DH_LO + 0x100, 0xA0000001u, DH_LO + 0x100, 0, 0, 0, DH_LO + 0x100 },  /* its page, outside it */
    { { 0x4C50, 0x1001 }, 2, DH_LO - 4, 0xA0000001u, DH_LO - 4, 1, 0, 0, DH_LO - 4 },      /* DIVU.L below it */
    { { 0x80D8 }, 1, 0x10FFFu, 0xA0000001u, 0x10FFFu, 0, 0, 0, 0x11001u },          /* across a page, (A0)+ */
    { { 0x4C60, 0x1C02 }, 2, 0x11002u, 0xA0000001u, 0x10FFEu, 1, 1, 0, 0x10FFEu },  /* across a page, -(A0), 64-bit */
    { { 0x80F8, 0x0004 }, 2, 0xA0000000u, 0xA0000001u, 4, 0, 0, 0, 0xA0000000u }    /* $4.W: a write-only range */
};

static struct M68KEngExit div_host_one(struct M *m, const struct DivHostCase *c, ULONG divisor)
{
    UWORD code[4];
    ULONG r;

    code[0] = 0x7EFD;                       /* MOVEQ #-3,D7 */
    memcpy(code + 1, c->op, c->n * sizeof(UWORD));
    if ((uint64_t)c->target + (c->wide ? 4u : 2u) <= MIB)   /* none past the end */
    {
        if (c->wide)
            put32(m, c->target, divisor);
        else
            put16(m, c->target, divisor);
    }
    for (r = 0; r < 7; r++)
        set(m->c, R_D(r), 0xD0000000u + r);
    for (r = 2; r < 7; r++)
        set(m->c, R_A(r), 0xA0000000u + r);
    set(m->c, R_D(c->wide ? 1 : 0), 100);
    if (c->quad)
        set(m->c, R_D(2), 0);
    set(m->c, R_A(0), c->a0);
    set(m->c, R_A(1), c->a1);
    set(m->c, R_A(7), L_STACK);
    set(m->c, M68KENG_REG_SR, 0x2710);         /* X set */
    return one(m, code, c->n + 1, 64);
}

/* What every declined division leaves: the exit, the registers, the memory,
   the empty host log. */
static void div_host_declined(struct M *m, const struct DivHostCase *c, const struct M68KEngExit *x, ULONG divisor)
{
    unsigned dst = c->wide ? 1 : 0;
    ULONG r;

    CHECK(x->reason == M68KENG_STOP_UNSUPPORTED && x->pc == L_ENTRY + 2 && x->retired == 1 && x->opcode == c->op[0] &&
          strcmp(x->text, "divisor read through the host") == 0);
    CHECK(m->h.nlog == 0);
    CHECK(reg(m->c, M68KENG_REG_PC) == L_ENTRY + 2 && reg(m->c, M68KENG_REG_SR) == 0x2718);
    CHECK(reg(m->c, R_D(7)) == 0xFFFFFFFDu && reg(m->c, R_D(dst)) == 100);
    for (r = 0; r < 7; r++)
        if (r != dst && !(c->quad && r == 2))
            CHECK(reg(m->c, R_D(r)) == 0xD0000000u + r);
    if (c->quad)
        CHECK(reg(m->c, R_D(2)) == 0);
    CHECK(reg(m->c, R_A(0)) == c->a0 && reg(m->c, R_A(1)) == c->a1);
    for (r = 2; r < 7; r++)
        CHECK(reg(m->c, R_A(r)) == 0xA0000000u + r);
    CHECK(reg(m->c, R_A(7)) == L_STACK);
    if ((uint64_t)c->target + (c->wide ? 4u : 2u) <= MIB)
        CHECK((c->wide ? get32(m, c->target) : get16(m, c->target)) == divisor);
}

static void t_div_host_read(void)
{
    static const UWORD indirect[] = { 0x7EFD, 0x80F0, 0x0111 };   /* DIVU.W ([A0,D0.W]),D0: memory indirect */
    static const UWORD ill[] = { 0x7EFD, 0x4AFC };                /* ILLEGAL */
    static const UWORD load[] = { 0x3210 };                       /* MOVE.W (A0),D1 */
    const unsigned ncases = sizeof(div_host_cases) / sizeof(div_host_cases[0]);
    const struct DivHostCase *host = &div_host_cases[0], *direct = &div_host_cases[DH_FIRST_DIRECT];
    struct M68KEngCPU *other = NULL;
    struct M68KEngExit x;
    struct M m;
    unsigned i, value;

    CHECK(m_open(&m, MIB, 0, 0));
    add_range(&m.h, 0, 8, M68KENG_RANGE_WRITE_HOST);
    add_range(&m.h, DH_LO, DH_HI, M68KENG_RANGE_READ_HOST);
    m.h.map.generation++;

    /* each case with a zero divisor and with 7 */
    for (i = 0; i < ncases; i++)
        for (value = 0; value < 2; value++)
        {
            const struct DivHostCase *c = &div_host_cases[i];
            const ULONG divisor = value ? 7 : 0;

            x = div_host_one(&m, c, divisor);
            if (c->host)
                div_host_declined(&m, c, &x, divisor);
            else if (!divisor)
            {
                CHECK(x.reason == M68KENG_STOP_EXCEPTION && x.vector == 5 && x.pc == L_ENTRY + 2 && x.retired == 1 && m.h.nlog == 0);
                CHECK(reg(m.c, R_A(0)) == c->a0);
            }
            else
            {
                CHECK(x.reason == M68KENG_STOP_ALINE && x.pc == L_ENTRY + 2 + 2 * c->n && x.retired == 2 && m.h.nlog == 0);
                CHECK(reg(m.c, R_A(0)) == c->a0_after && reg(m.c, M68KENG_REG_SR) == 0x2710);
                CHECK(reg(m.c, R_D(c->wide ? 1 : 0)) == (c->wide ? 14u : 0x0002000Eu));
                if (c->quad)
                    CHECK(reg(m.c, R_D(2)) == 2);
            }
            if (c->host ? x.reason != M68KENG_STOP_UNSUPPORTED : x.reason != (divisor ? M68KENG_STOP_ALINE : M68KENG_STOP_EXCEPTION))
                printf("  case %u, divisor %lu: reason %lu, text \"%s\"\n", i, (unsigned long)divisor, (unsigned long)x.reason, x.text);
        }

    /* a memory indirect address is outside the subset: no pointer is read */
    set(m.c, R_A(0), DH_LO);
    set(m.c, R_D(0), 0);
    x = one(&m, indirect, 3, 64);
    CHECK(x.reason == M68KENG_STOP_UNSUPPORTED && x.pc == L_ENTRY + 2 && strcmp(x.text, "DIV.W mode") == 0 && m.h.nlog == 0);

    /* nothing is left over: a later fault is classified as before, ordinary
       reads through the host still reach it */
    x = div_host_one(&m, host, 7);
    div_host_declined(&m, host, &x, 7);
    x = one(&m, ill, 2, 64);
    CHECK(x.reason == M68KENG_STOP_EXCEPTION && x.vector == 4 && strcmp(x.text, "ILLEGAL") == 0);
    x = div_host_one(&m, direct, 0);
    CHECK(x.reason == M68KENG_STOP_EXCEPTION && x.vector == 5 && strcmp(x.text, "divide by zero") == 0);
    put16(&m, DH_LO, 0x0123);
    set(m.c, R_A(0), DH_LO);
    set(m.c, R_D(1), 0x77777777u);
    x = one(&m, load, 1, 64);
    CHECK(x.reason == M68KENG_STOP_ALINE && m.h.nlog == 1 && logged(&m.h, 0, 0, DH_LO, 2) && reg(m.c, R_D(1)) == 0x77770123u);

    /* the probe is made at run time: the same translation, kept from the
       declined run (no invalidate), divides or declines by the address */
    x = div_host_one(&m, host, 7);
    div_host_declined(&m, host, &x, 7);
    m.h.nlog = 0;
    set(m.c, R_A(0), DH_LO + 0x100);
    put16(&m, DH_LO + 0x100, 7);
    set(m.c, R_D(0), 100);
    x = run_at(m.c, L_ENTRY);
    CHECK(x.reason == M68KENG_STOP_ALINE && x.pc == L_ENTRY + 4 && x.retired == 2 && m.h.nlog == 0 && reg(m.c, R_D(0)) == 0x0002000Eu);
    set(m.c, R_A(0), DH_LO);
    set(m.c, R_D(0), 100);
    x = run_at(m.c, L_ENTRY);
    CHECK(x.reason == M68KENG_STOP_UNSUPPORTED && x.pc == L_ENTRY + 2 && x.retired == 1 && m.h.nlog == 0 && reg(m.c, R_D(0)) == 100);

    /* after a decline the host can execute the division itself and go on */
    set(m.c, R_D(0), 0x0002000Eu);
    x = run_at(m.c, L_ENTRY + 4);
    CHECK(x.reason == M68KENG_STOP_ALINE && x.pc == L_ENTRY + 4 && x.retired == 0 && m.h.nlog == 0);

    /* another CPU of the domain: its own decline, no state from the first */
    CHECK(ops->cpu_create(m.d, NULL, &other) == M68KENG_OK);
    if (other)
    {
        m.h.nlog = 0;
        set(other, R_A(0), DH_LO);
        set(other, R_D(0), 100);
        set(other, R_A(7), L_STACK);
        set(other, M68KENG_REG_SR, 0x2700);
        x = run_at(other, L_ENTRY + 2);
        CHECK(x.reason == M68KENG_STOP_UNSUPPORTED && x.pc == L_ENTRY + 2 && m.h.nlog == 0 && reg(other, R_D(0)) == 100);
        set(m.c, R_A(0), DH_LO + 0x100);
        set(m.c, R_D(0), 100);
        x = run_at(m.c, L_ENTRY + 2);
        CHECK(x.reason == M68KENG_STOP_ALINE && reg(m.c, R_D(0)) == 0x0002000Eu);
        set(other, R_A(0), DH_LO + 0x100);
        x = run_at(other, L_ENTRY + 2);
        CHECK(x.reason == M68KENG_STOP_ALINE && m.h.nlog == 0 && reg(other, R_D(0)) == 0x0002000Eu);
        CHECK(ops->cpu_destroy(other) == M68KENG_OK);
    }

    /* a new map generation: without the range the division reads directly,
       with it again it is declined */
    m.h.map.num_ranges = 0;
    m.h.map.generation++;
    m.h.nlog = 0;
    put16(&m, DH_LO, 7);
    set(m.c, R_A(0), DH_LO);
    set(m.c, R_D(0), 100);
    x = run_at(m.c, L_ENTRY + 2);
    CHECK(x.reason == M68KENG_STOP_ALINE && m.h.nlog == 0 && reg(m.c, R_D(0)) == 0x0002000Eu);
    add_range(&m.h, DH_LO, DH_HI, M68KENG_RANGE_READ_HOST);
    m.h.map.generation++;
    set(m.c, R_A(0), DH_LO);
    set(m.c, R_D(0), 100);
    x = run_at(m.c, L_ENTRY + 2);
    CHECK(x.reason == M68KENG_STOP_UNSUPPORTED && m.h.nlog == 0 && reg(m.c, R_D(0)) == 100);
    m_close(&m);
}

#include "regressions/test_fpu_fmove.c"
#include "regressions/test_fpu_round.c"
#include "regressions/test_fpu_arith.c"
#include "regressions/test_fpu_cond.c"
#include "regressions/test_fpu_fmovem.c"
#include "regressions/test_fpu_exc.c"
#include "regressions/test_fpu_delivery.c"
#include "regressions/test_fpu_misc.c"
#include "regressions/test_fpu_trans.c"
#include "regressions/test_fpu_trig.c"

static void check_fmove(void)
{
    group("fpu-dispatch", t_fpu_dispatch);
    group("fpu-exact", t_fpu_exact);
    group("fpu-bus", t_fpu_bus);
    group("fpu-control", t_fpu_control);
}

int main(int argc, char **argv)
{
    ops = M68KJit_GetEngineTable(M68KENG_ABI_MAJOR);
    if (!ops)
    {
        printf("no engine for ABI 1\n");
        return 1;
    }
    if (!mj_tr_runs())
    {
        printf("SKIP: no code generator for this processor (%s): AArch64 Darwin or Linux, x86_64 or riscv64 Linux\n", mj_tr_exec_memory_kind());
        return 1;
    }
    if (argc == 2 && strcmp(argv[1], "--fpu-fmove") == 0)
    {
        check_fmove();
        return failures ? 1 : 0;
    }
    if (argc == 3 && strcmp(argv[1], "--fpu-round") == 0)
    {
        fpu_vectors_path = argv[2];
        group("fpu-round-vectors", t_fpu_round_vectors);
        group("fpu-round-boundaries", t_fpu_round_boundaries);
        printf("m68kjit FMOVE rounding: %u checks, %u failed\n", checks, failures);
        return failures ? 1 : 0;
    }
    if (argc == 3 && strcmp(argv[1], "--fpu-arith") == 0)
    {
        fpu_arith_vectors_path = argv[2];
        group("fpu-arith-vectors", t_fpu_arith_vectors);
        group("fpu-arith-ea", t_fpu_arith_ea);
        group("fpu-arith-boundaries", t_fpu_arith_boundaries);
        group("fpu-arith-decline", t_fpu_arith_decline);
        printf("m68kjit FPU arithmetic: %u checks, %u failed\n", checks, failures);
        return failures ? 1 : 0;
    }
    if (argc == 3 && strcmp(argv[1], "--fpu-muldiv") == 0)
    {
        fpu_arith_vectors_path = argv[2];
        group("fpu-muldiv-vectors", t_fpu_muldiv_vectors);
        group("fpu-muldiv-ea", t_fpu_muldiv_ea);
        group("fpu-muldiv-decline", t_fpu_muldiv_decline);
        printf("m68kjit FPU multiply/divide/square root: %u checks, %u failed\n", checks, failures);
        return failures ? 1 : 0;
    }
    if (argc == 3 && strcmp(argv[1], "--fpu-cond") == 0)
    {
        fpu_cond_vectors_path = argv[2];
        group("fpu-condition-vectors", t_fpu_cond_vectors);
        group("fpu-condition-flow", t_fpu_cond_flow);
        group("fpu-condition-ea", t_fpu_cond_ea);
        group("fpu-condition-decode", t_fpu_cond_decode);
        printf("m68kjit FPU conditions: %u checks, %u failed\n", checks, failures);
        return failures ? 1 : 0;
    }
    if (argc == 3 && strcmp(argv[1], "--fpu-fmovem") == 0)
    {
        fpu_fmovem_vectors_path = argv[2];
        group("fpu-fmovem-vectors", t_fpu_fmovem_vectors);
        group("fpu-fmovem-fault", t_fpu_fmovem_fault);
        group("fpu-fmovem-decode", t_fpu_fmovem_decode);
        group("fpu-null-frame", t_fpu_null_frame);
        printf("m68kjit FMOVEM and null frames: %u checks, %u failed\n", checks, failures);
        return failures ? 1 : 0;
    }
    if (argc == 3 && strcmp(argv[1], "--fpu-misc") == 0)
    {
        fpu_arith_vectors_path = argv[2];
        group("fpu-misc-vectors", t_fpu_misc_vectors);
        group("fpu-misc-ea", t_fpu_misc_ea);
        group("fpu-misc-exceptions", t_fpu_misc_exceptions);
        group("fpu-misc-fpsp", t_fpu_misc_fpsp);
        group("fpu-misc-exact", t_fpu_misc_exact);
        group("fpu-misc-delivery", t_fpu_misc_delivery);
        printf("m68kjit FPU miscellaneous operations: %u checks, %u failed\n", checks, failures);
        return failures ? 1 : 0;
    }
    if (argc == 3 && strcmp(argv[1], "--fpu-trans") == 0)
    {
        fpu_arith_vectors_path = argv[2];
        group("fpu-trans-vectors", t_fpu_trans_vectors);
        group("fpu-trans-special", t_fpu_trans_special);
        group("fpu-trans-rounding", t_fpu_trans_rounding);
        group("fpu-trans-edges", t_fpu_trans_edges);
        group("fpu-trans-ea", t_fpu_trans_ea);
        group("fpu-trans-denormal-ea", t_fpu_trans_denormal_ea);
        group("fpu-trans-decline", t_fpu_trans_decline);
        group("fpu-trans-access", t_fpu_trans_access);
        printf("m68kjit FPU exponentials and logarithms: %u checks, %u failed\n",
               checks, failures);
        return failures ? 1 : 0;
    }
    if (argc == 3 && strcmp(argv[1], "--fpu-trig") == 0)
    {
        fpu_arith_vectors_path = argv[2];
        group("fpu-trig-vectors", t_fpu_trig_vectors);
        group("fpu-trig-special", t_fpu_trig_special);
        group("fpu-trig-rounding", t_fpu_trig_rounding);
        group("fpu-trig-edges", t_fpu_trig_edges);
        group("fpu-trig-ea", t_fpu_trig_ea);
        group("fpu-trig-decline", t_fpu_trig_decline);
        group("fpu-trig-held", t_fpu_trig_held);
        group("fpu-trig-access", t_fpu_trig_access);
        printf("m68kjit FPU trigonometric, inverse and hyperbolic operations: "
               "%u checks, %u failed\n", checks, failures);
        return failures ? 1 : 0;
    }
    if (argc == 2 && strcmp(argv[1], "--fpu-exc") == 0)
    {
        group("fpu-enabled-exceptions", t_fpu_exceptions);
        group("fpu-exception-access", t_fpu_exception_access);
        group("fpu-profile-declines", t_fpu_profile_declines);
        group("fpu-delivery-caps", t_fpu_delivery_caps);
        group("fpu-delivery-move-out", t_fpu_delivery_out);
        group("fpu-delivery-old-exit", t_fpu_delivery_old_exit);
        group("fpu-delivery-no-cap", t_fpu_delivery_no_cap);
        group("fpu-delivery-short-exit", t_fpu_delivery_short_exit);
        group("fpu-delivery-step", t_fpu_delivery_step);
        group("fpu-delivery-held", t_fpu_delivery_held);
        group("fpu-delivery-held-step", t_fpu_delivery_held_step);
        group("fpu-delivery-held-owner", t_fpu_delivery_held_owner);
        group("fpu-delivery-held-unfetched", t_fpu_delivery_held_unfetched);
        group("fpu-delivery-held-short-exit", t_fpu_delivery_held_short_exit);
        group("fpu-delivery-rte-fsave", t_fpu_delivery_rte_fsave);
        printf("m68kjit FPU exceptions: %u checks, %u failed\n", checks, failures);
        return failures ? 1 : 0;
    }
    group("discovery", t_discovery);                 /* 1 */
    group("size-and-version", t_sizes);              /* 2 */
    group("fpu-profile", t_fpu_profile);
    group("fpu-profile-domain", t_fpu_profile_domain);
    group("fpu-state", t_fpu_state);
    check_fmove();
    group("allocation-failure", t_alloc_failure);    /* 3 */
    group("lifecycle-and-leaks", t_lifecycle);       /* 4 */
    group("registers", t_registers);                 /* 5 */
    group("a-line", t_aline);                        /* 6 */
    group("sentinels-and-fetch", t_fetch);           /* 7 */
    group("map-change-fetch", t_map_change);         /* 7, revision 2 */
    group("memory-routing", t_routing);              /* 8 */
    group("mmio-write-yield", t_mmio_write_yield);
    group("endian", t_endian);                       /* 8, legacy */
    group("custom-page", t_custom_page);             /* 8, legacy */
    group("budget", t_budget);                       /* 9 */
    group("block-limits", t_block_limits);           /* 9, legacy */
    group("output-buffers-and-counters", t_outputs); /* 10 */
    group("invalidation", t_invalidation);           /* 11 */
    group("code-changes", t_code_changes);           /* 11, legacy */
    group("immediate-patch", t_immediate_patch);
    group("patch-stores", t_patch_stores);
    group("patch-extension", t_patch_extension);
    group("patch-helpers", t_patch_helpers);
    group("patch-running", t_patch_running);
    group("patch-cpus", t_patch_cpus);
    group("patch-wrap", t_patch_wrap);
    group("shared-data", t_shared_data);
    group("code-reset", t_code_reset);               /* 11, legacy */
    group("growth", t_growth);                       /* 11 */
    group("exceptions-and-unsupported", t_exceptions);   /* 12 */
    group("zero-divisor-state", t_zero_divisor);     /* 12, revision 2 */
    group("faults", t_faults);                       /* 12, legacy */
    group("encoder", t_encoder);                     /* 13 */
    group("program", t_program);                     /* 13, legacy */
    group("dbcc-targets", t_dbcc_targets);           /* 13, legacy */
    group("word-division", t_word_division);         /* 13, legacy */
    group("long-division", t_long_division);         /* 13 */
    group("full-index", t_full_index);               /* 13, legacy */
    group("div-host-read", t_div_host_read);         /* 12, revision 3 */
    printf("m68kjit host checks (%s): %u checks, %u failed\n", mj_tr_exec_memory_kind(), checks, failures);
    return failures ? 1 : 0;
}
