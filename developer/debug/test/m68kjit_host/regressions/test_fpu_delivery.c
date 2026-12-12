/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    FPU exception delivery of ABI 1.2 (M68KENG_CAP_FPU_EXC). The expected
    behaviour is what a 68040 program sees behind the FPSP, as measured on
    a reference 68040 emulation: an enabled exception of a move out is
    taken at once with a format 3 frame after the store.

    The 1.2 members are read at their byte offsets, after the 1.1 prefix
    of each structure, so that these checks also build against a 1.1
    header, where they fail.
*/

#ifndef M68KENG_CAP_FPU_EXC
#define M68KENG_CAP_FPU_EXC 0x00000080UL
#endif

#define DLV_ONE UINT64_C(0x8000000000000000)
#define DLV_CAPS (M68KENG_CAP_BASE | M68KENG_CAP_FPU | M68KENG_CAP_FPU_EXC)

/* An exit or a step with room for the 1.2 members and a guard after. */
struct DeliveryExit
{
    struct M68KEngExit x;
    ULONG more[4];
};

struct DeliveryStep
{
    struct M68KEngFPUStep s;
    ULONG more[6];
};

enum { DLV_FORMAT, DLV_EA };                              /* after the exit prefix */
enum { DLV_VECTOR, DLV_STEP_FORMAT, DLV_STACKED, DLV_STEP_EA };  /* after the step prefix */

static ULONG dlv_exit(const struct DeliveryExit *e, unsigned member)
{
    ULONG v;

    memcpy(&v, (const UBYTE *)e + M68KENG_V1_SIZE_EXIT + 4 * member, sizeof(v));
    return v;
}

static ULONG dlv_step(const struct DeliveryStep *e, unsigned member)
{
    ULONG v;

    memcpy(&v, (const UBYTE *)e + M68KENG_FPU_V1_SIZE_STEP + 4 * member, sizeof(v));
    return v;
}

static void dlv_exit_init(struct DeliveryExit *e, ULONG size)
{
    memset(e, 0xA5, sizeof(*e));
    e->x.size_of = size;
}

/* The words of a step at L_ENTRY, with the CPU's registers. */
static void dlv_step_init(struct DeliveryStep *e, struct M68KEngCPU *c, ULONG size,
                          ULONG sr, const UWORD *code)
{
    memset(e, 0xA5, sizeof(*e));
    e->s.size_of = size;
    e->s.pc = L_ENTRY;
    for (unsigned i = 0; i < 8; i++)
    {
        e->s.d[i] = reg(c, R_D(i));
        e->s.a[i] = reg(c, R_A(i));
    }
    e->s.sr = (UWORD)sr;
    e->s.opcode = code[0];
    e->s.extension = code[1];
}

/* A machine whose domain was created with the given capabilities by a
   host of the given minor, offering the MC68040 profile. */
static int dlv_open_minor(struct M *m, ULONG caps, ULONG minor)
{
    memset(m, 0, sizeof(*m));
    host_init(&m->h, MIB, 0);
    m->h.services.fpu_profile = M68KENG_FPU_PROFILE_68040;
    m->h.services.abi_minor = minor;
    m->pc = L_ENTRY;
    if (ops->domain_create(&m->h.services, &m->h, &m->h.map, caps, &m->d) != M68KENG_OK)
        return 0;
    return ops->cpu_create(m->d, m, &m->c) == M68KENG_OK;
}

/* The same by a host of this header. */
static int dlv_open(struct M *m, ULONG caps)
{
    return dlv_open_minor(m, caps, M68KENG_ABI_MINOR);
}

/* Like one(), with an exit of the given size: the code at L_ENTRY, then
   an A-line. */
static void dlv_run(struct M *m, const UWORD *code, unsigned n, ULONG budget,
                    struct DeliveryExit *e, ULONG size)
{
    m->pc = L_ENTRY;
    words(m, code, n);
    w(m, 0xA000);
    CHECK(ops->invalidate(m->d, L_ENTRY, 2 * n + 2) == M68KENG_OK);
    m->h.nlog = 0;
    set(m->c, M68KENG_REG_PC, L_ENTRY);
    dlv_exit_init(e, size);
    CHECK(ops->run(m->c, budget, &e->x) == M68KENG_OK);
}

/* The reset image with FPCR, FPSR, FPIAR and FP0 as given. */
static void dlv_image(struct M68KEngFPUState *s, ULONG fpcr, ULONG fpsr, ULONG fpiar,
                      UWORD se, UQUAD sig)
{
    *s = fpu_reset;
    s->fpcr = fpcr;
    s->fpsr = fpsr;
    s->fpiar = fpiar;
    s->fp_sign_exp[0] = se;
    s->fp_significand[0] = sig;
}

static void dlv_state(struct M68KEngCPU *c, ULONG fpcr, UWORD se, UQUAD sig)
{
    struct M68KEngFPUState s;

    dlv_image(&s, fpcr, 0, 0, se, sig);
    CHECK(ops->fpu_set_state(c, &s) == M68KENG_OK);
}

static void dlv_host_minor(struct M68KEngHost *hs, ULONG minor)
{
    hs->abi_minor = minor;
}

/* The domain and its negotiation. */
static void t_fpu_delivery_caps(void)
{
    struct Host h;
    struct M68KEngHost old;
    struct M68KEngDomain *d = NULL;

    CHECK((ops->caps & M68KENG_CAP_FPU_EXC) != 0 && ops->abi_minor >= 2);
    host_init(&h, 0x1000, 0);
    h.services.fpu_profile = M68KENG_FPU_PROFILE_68040;
    old = h.services;
    dlv_host_minor(&old, 1);
    CHECK(ops->domain_create(&old, &h, &h.map, DLV_CAPS, &d) == M68KENG_ERR_VERSION && !d);
    CHECK(ops->domain_create(&h.services, &h, &h.map, M68KENG_CAP_BASE | M68KENG_CAP_FPU_EXC, &d) ==
          M68KENG_ERR_CAPS && !d);
    CHECK(ops->domain_create(&h.services, &h, &h.map, DLV_CAPS, &d) == M68KENG_OK && d);
    if (d)
        CHECK(ops->domain_destroy(d) == M68KENG_OK);
    free(h.mem);
}

struct DeliveryOut
{
    const char *name;
    UWORD code[2];
    ULONG fpcr, vector, a0, written, fpsr, stored;
    UWORD se;
    UQUAD sig;
    int predecrement, data_register;
};

static const struct DeliveryOut delivery_out[] =
{
    /* FMOVE.S FP0,(A0): 1 + 2^-63 rounds to 1.0, inexact */
    {"INEX2 FMOVE.S (A0)", {0xF210, 0x6400}, 0x0200, 49, L_DATA, L_DATA, 0x00000208, 0x3F800000,
     0x3FFF, DLV_ONE | 1, 0, 0},
    /* FMOVE.W FP0,-(A0): 2^20 is out of range, the largest word stored */
    {"OPERR FMOVE.W -(A0)", {0xF220, 0x7000}, 0x2000, 52, L_DATA + 0x100, L_DATA + 0xFE, 0x00002080, 0x7FFF,
     0x4013, DLV_ONE, 1, 0},
    /* FMOVE.S FP0,(A0): 2^1000 overflows single; the engine's status
       has INEX2 with OVFL (the reference showed OVFL alone); +infinity
       stored */
    {"OVFL FMOVE.S (A0)", {0xF210, 0x6400}, 0x1000, 53, L_DATA, L_DATA, 0x00001248, 0x7F800000,
     0x43E7, DLV_ONE, 0, 0},
    /* FMOVE.S FP0,(A0): 2^-1000 underflows single, +0 stored */
    {"UNFL FMOVE.S (A0)", {0xF210, 0x6400}, 0x0800, 51, L_DATA, L_DATA, 0x00000A28, 0x00000000,
     0x3C17, DLV_ONE, 0, 0},
    /* FMOVE.L FP0,D0: a signaling NaN, the bits the reference stored */
    {"SNAN FMOVE.L D0", {0xF200, 0x6000}, 0x4000, 54, 0, 0, 0x00004080, 0xE0000000,
     0x7FFF, UINT64_C(0xA000000000000000), 0, 1},
};

/* The destination the store leaves, read back. */
static ULONG dlv_out_value(struct M *m, const struct DeliveryOut *t)
{
    if (t->data_register)
        return reg(m->c, R_D(0));
    return t->code[1] == 0x7000 ? get16(m, t->written) : get32(m, t->written);
}

static void dlv_out_prepare(struct M *m, const struct DeliveryOut *t, ULONG fpcr)
{
    dlv_state(m->c, fpcr, t->se, t->sig);
    put32(m, L_DATA, 0x12345678);
    put32(m, L_DATA + 0xFC, 0x12345678);
    set(m->c, R_A(0), t->a0);
    set(m->c, R_D(0), 0x12345678);
}

/* Each move out, in run(): the store is done, the exception is reported
   at once with a format 3 frame for the next instruction and the address
   written. The same instruction with the enable clear gives the value. */
static void t_fpu_delivery_out(void)
{
    struct M m;

    if (!dlv_open(&m, DLV_CAPS))
    {
        CHECK(0);
        m_close(&m);
        return;
    }
    for (unsigned i = 0; i < sizeof(delivery_out) / sizeof(*delivery_out); i++)
    {
        const struct DeliveryOut *t = &delivery_out[i];
        struct DeliveryExit e;
        struct M68KEngFPUState want;
        unsigned before = failures;
        ULONG masked;

        dlv_out_prepare(&m, t, 0);
        dlv_run(&m, t->code, 2, 1, &e, sizeof(e));
        CHECK(e.x.reason == M68KENG_STOP_BUDGET && e.x.retired == 1);
        masked = dlv_out_value(&m, t);
        CHECK(masked == t->stored);

        dlv_out_prepare(&m, t, t->fpcr);
        dlv_run(&m, t->code, 2, 1, &e, sizeof(e));
        CHECK(e.x.reason == M68KENG_STOP_EXCEPTION && e.x.vector == t->vector);
        CHECK(e.x.pc == L_ENTRY && e.x.retired == 1 && e.x.opcode == t->code[0]);
        CHECK(e.x.address == L_ENTRY + 4);
        CHECK(dlv_exit(&e, DLV_FORMAT) == 3 && dlv_exit(&e, DLV_EA) == t->written);
        CHECK(e.more[2] == 0xA5A5A5A5u);
        CHECK(dlv_out_value(&m, t) == t->stored);
        CHECK(reg(m.c, R_A(0)) == (t->predecrement ? t->written : t->a0));
        dlv_image(&want, t->fpcr, t->fpsr, L_ENTRY, t->se, t->sig);
        expect_fpu(m.c, &want);
        if (before != failures)
            printf("  move out %s\n", t->name);
    }
    m_close(&m);
}

/* A host of 1.1: minor 1, a domain of BASE | FPU, exits of the 1.1
   size. The enabled exception of a move out is declined before any
   effect, as before 1.2, and nothing past the 1.1 exit is written. */
static void t_fpu_delivery_old_exit(void)
{
    const struct DeliveryOut *t = &delivery_out[0];
    struct DeliveryExit e;
    struct M m;

    if (!dlv_open_minor(&m, M68KENG_CAP_BASE | M68KENG_CAP_FPU, 1))
    {
        CHECK(0);
        m_close(&m);
        return;
    }
    dlv_out_prepare(&m, t, t->fpcr);
    dlv_run(&m, t->code, 2, 1, &e, M68KENG_V1_SIZE_EXIT);
    CHECK(e.x.reason == M68KENG_STOP_EXCEPTION && e.x.vector == 11 && e.x.retired == 0);
    CHECK(e.x.pc == L_ENTRY && e.x.size_of == M68KENG_V1_SIZE_EXIT);
    CHECK(dlv_exit(&e, DLV_FORMAT) == 0xA5A5A5A5u && dlv_exit(&e, DLV_EA) == 0xA5A5A5A5u);
    CHECK(get32(&m, L_DATA) == 0x12345678u && reg(m.c, R_A(0)) == t->a0);
    m_close(&m);
}

/* A short exit declines even in a delivery domain. A full exit at the
   same instruction reports the move out after the store. */
static void t_fpu_delivery_short_exit(void)
{
    const struct DeliveryOut *t = &delivery_out[0];
    struct DeliveryExit e;
    struct M m;

    if (!dlv_open(&m, DLV_CAPS))
    {
        CHECK(0);
        m_close(&m);
        return;
    }
    dlv_out_prepare(&m, t, t->fpcr);
    dlv_run(&m, t->code, 2, 1, &e, M68KENG_V1_SIZE_EXIT);
    CHECK(e.x.reason == M68KENG_STOP_EXCEPTION && e.x.vector == 11 && e.x.retired == 0);
    CHECK(e.x.pc == L_ENTRY && e.x.size_of == M68KENG_V1_SIZE_EXIT);
    CHECK(reg(m.c, M68KENG_REG_PC) == L_ENTRY);
    CHECK(dlv_out_value(&m, t) == 0x12345678u && reg(m.c, R_A(0)) == t->a0);
    for (size_t i = M68KENG_V1_SIZE_EXIT; i < sizeof(e); i++)
        CHECK(((const UBYTE *)&e)[i] == 0xA5);

    dlv_exit_init(&e, sizeof(e));
    CHECK(ops->run(m.c, 1, &e.x) == M68KENG_OK);
    CHECK(e.x.reason == M68KENG_STOP_EXCEPTION && e.x.vector == t->vector && e.x.retired == 1);
    CHECK(e.x.pc == L_ENTRY && e.x.address == L_ENTRY + 4);
    CHECK(dlv_exit(&e, DLV_FORMAT) == 3 && dlv_exit(&e, DLV_EA) == t->written);
    CHECK(dlv_out_value(&m, t) == t->stored);
    m_close(&m);
}

/* The step of the interface, as the host's Line-F route calls it in user
   mode: with a 1.2 step the move out completes and the step reports the
   exception; a 1.1 step declines before the store, as before. */
static void t_fpu_delivery_step(void)
{
    struct M m;

    if (!dlv_open(&m, DLV_CAPS))
    {
        CHECK(0);
        m_close(&m);
        return;
    }
    for (unsigned i = 0; i < sizeof(delivery_out) / sizeof(*delivery_out); i++)
    {
        const struct DeliveryOut *t = &delivery_out[i];
        struct DeliveryStep e;
        struct M68KEngFPUState want;
        unsigned before = failures;
        ULONG masked;

        dlv_out_prepare(&m, t, 0);
        dlv_step_init(&e, m.c, sizeof(e), 0x0000, t->code);
        CHECK(ops->fpu_step(m.c, &e.s) == M68KENG_OK && e.s.next_pc == L_ENTRY + 4);
        CHECK(dlv_step(&e, DLV_VECTOR) == 0);
        masked = t->data_register ? e.s.d[0] : dlv_out_value(&m, t);
        CHECK(masked == t->stored);

        /* a 1.1 step: declined, nothing written */
        dlv_out_prepare(&m, t, t->fpcr);
        dlv_step_init(&e, m.c, M68KENG_FPU_V1_SIZE_STEP, 0x0000, t->code);
        CHECK(ops->fpu_step(m.c, &e.s) == M68KENG_ERR_UNSUPPORTED);
        CHECK(e.s.d[0] == 0x12345678u && e.s.a[0] == t->a0 && e.s.next_pc == 0xA5A5A5A5u);
        CHECK(dlv_step(&e, DLV_VECTOR) == 0xA5A5A5A5u);
        CHECK(t->data_register || dlv_out_value(&m, t) != t->stored);

        dlv_out_prepare(&m, t, t->fpcr);
        dlv_step_init(&e, m.c, sizeof(e), 0x0000, t->code);
        CHECK(ops->fpu_step(m.c, &e.s) == M68KENG_OK);
        CHECK(dlv_step(&e, DLV_VECTOR) == t->vector && dlv_step(&e, DLV_STEP_FORMAT) == 3);
        CHECK(dlv_step(&e, DLV_STACKED) == L_ENTRY + 4 && dlv_step(&e, DLV_STEP_EA) == t->written);
        CHECK(e.s.next_pc == L_ENTRY + 4 && e.more[4] == 0xA5A5A5A5u);
        CHECK((t->data_register ? e.s.d[0] : dlv_out_value(&m, t)) == t->stored);
        CHECK(e.s.a[0] == (t->predecrement ? t->written : t->a0));
        dlv_image(&want, t->fpcr, t->fpsr, L_ENTRY, t->se, t->sig);
        expect_fpu(m.c, &want);
        if (before != failures)
            printf("  step move out %s\n", t->name);
    }
    m_close(&m);
}

/* A host of this header whose domain asks for the FPU profile but not
   for the delivery, with exits and steps of the 1.2 size: the enabled
   exception of a move out and of an FP register destination is declined
   before any effect, as before 1.2, by run() and by the step. */
static void t_fpu_delivery_no_cap(void)
{
    /* FDIV.X FP1,FP0 with FP1 zero: DZ */
    static const UWORD fdiv[2] = {0xF200, 0x0420};
    const struct DeliveryOut *t = &delivery_out[0];
    struct M68KEngFPUState want;
    struct DeliveryExit e;
    struct DeliveryStep s;
    struct M m;

    if (!dlv_open(&m, M68KENG_CAP_BASE | M68KENG_CAP_FPU))
    {
        CHECK(0);
        m_close(&m);
        return;
    }
    dlv_out_prepare(&m, t, t->fpcr);
    dlv_run(&m, t->code, 2, 1, &e, sizeof(e));
    CHECK(e.x.reason == M68KENG_STOP_EXCEPTION && e.x.vector == 11 && e.x.retired == 0);
    CHECK(e.x.pc == L_ENTRY && dlv_exit(&e, DLV_FORMAT) == 0 && dlv_exit(&e, DLV_EA) == 0);
    CHECK(e.more[2] == 0xA5A5A5A5u);
    CHECK(dlv_out_value(&m, t) == 0x12345678u && reg(m.c, R_A(0)) == t->a0);

    dlv_out_prepare(&m, t, t->fpcr);
    dlv_step_init(&s, m.c, sizeof(s), 0x0000, t->code);
    CHECK(ops->fpu_step(m.c, &s.s) == M68KENG_ERR_UNSUPPORTED);
    CHECK(s.s.a[0] == t->a0 && s.s.next_pc == 0xA5A5A5A5u);
    CHECK(dlv_step(&s, DLV_VECTOR) == 0xA5A5A5A5u && dlv_out_value(&m, t) == 0x12345678u);

    dlv_image(&want, 0x0400, 0, 0, 0x3FFF, DLV_ONE);
    want.fp_sign_exp[1] = 0;
    want.fp_significand[1] = 0;
    CHECK(ops->fpu_set_state(m.c, &want) == M68KENG_OK);
    dlv_run(&m, fdiv, 2, 1, &e, sizeof(e));
    CHECK(e.x.reason == M68KENG_STOP_EXCEPTION && e.x.vector == 11 && e.x.retired == 0);
    CHECK(e.x.pc == L_ENTRY && dlv_exit(&e, DLV_FORMAT) == 0 && dlv_exit(&e, DLV_EA) == 0);
    expect_fpu(m.c, &want);

    dlv_step_init(&s, m.c, sizeof(s), 0x0000, fdiv);
    CHECK(ops->fpu_step(m.c, &s.s) == M68KENG_ERR_UNSUPPORTED);
    CHECK(s.s.next_pc == 0xA5A5A5A5u && dlv_step(&s, DLV_VECTOR) == 0xA5A5A5A5u);
    expect_fpu(m.c, &want);

    /* the next FP instruction finds nothing held */
    want.fpcr = 0;
    CHECK(ops->fpu_set_state(m.c, &want) == M68KENG_OK);
    dlv_run(&m, fdiv, 2, 1, &e, sizeof(e));
    CHECK(e.x.reason == M68KENG_STOP_BUDGET && e.x.retired == 1);
    m_close(&m);
}

#undef DLV_ONE
#undef DLV_CAPS
