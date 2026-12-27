/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    Check trigonometric, inverse and hyperbolic instructions through both FPU entries.
*/

enum
{
    TRIG_SINH = 0x02, TRIG_TANH = 0x09, TRIG_ATAN = 0x0A, TRIG_ASIN = 0x0C,
    TRIG_ATANH = 0x0D, TRIG_SIN = 0x0E, TRIG_TAN = 0x0F, TRIG_COSH = 0x19,
    TRIG_ACOS = 0x1C, TRIG_COS = 0x1D, TRIG_SINCOS = 0x30
};

static const UWORD trig_ops[] =
{
    TRIG_SIN, TRIG_COS, TRIG_TAN, TRIG_ATAN, TRIG_ASIN,
    TRIG_ACOS, TRIG_ATANH, TRIG_SINH, TRIG_COSH, TRIG_TANH
};

static void t_fpu_trig_vectors(void)
{
    check_fpu_arith_vectors(14462, 0);
}

static void check_fpu_sincos(struct M *m, unsigned fpn, unsigned fpc, UWORD fpcr,
                             struct FPUExactBits src, struct FPUExactBits sine,
                             struct FPUExactBits cosine, ULONG fpsr)
{
    const UWORD ext = (UWORD)(fpn << 7 | TRIG_SINCOS | fpc);
    const UWORD code[] = {0xF200, ext};
    struct M68KEngFPUStep step =
    {
        .size_of = sizeof(step), .pc = L_ENTRY, .opcode = code[0], .extension = ext,
        .a = {[0] = L_DATA}, .sr = 0x271F
    };
    struct M68KEngFPUState initial = fpu_reset, want;
    struct M68KEngExit x;

    initial.fpcr = fpcr;
    initial.fpsr = 0x0F35FF10;
    initial.fpiar = 0x12345678;
    initial.fp_sign_exp[fpn] = initial.fp_sign_exp[fpc] = 0x4001;
    initial.fp_significand[fpn] = initial.fp_significand[fpc] = UINT64_C(0xB000000000000800);
    initial.fp_sign_exp[0] = src.se;
    initial.fp_significand[0] = src.sig;
    want = initial;
    want.fp_sign_exp[fpc] = cosine.se;
    want.fp_significand[fpc] = cosine.sig;
    want.fp_sign_exp[fpn] = sine.se;
    want.fp_significand[fpn] = sine.sig;
    want.fpsr = 0x00350010 | fpsr;
    want.fpiar = L_ENTRY;

    CHECK(ops->fpu_set_state(m->c, &initial) == M68KENG_OK);
    x = one(m, code, 2, 1);
    CHECK(x.reason == M68KENG_STOP_BUDGET && x.retired == 1 && x.pc == L_ENTRY + 4);
    CHECK(reg(m->c, M68KENG_REG_SR) == 0x271F && !m->h.nlog);
    expect_fpu(m->c, &want);

    CHECK(ops->fpu_set_state(m->c, &initial) == M68KENG_OK);
    CHECK(ops->fpu_step(m->c, &step) == M68KENG_OK);
    CHECK(step.next_pc == L_ENTRY + 4 && step.sr == 0x271F && step.a[0] == L_DATA);
    CHECK(!m->h.nlog);
    expect_fpu(m->c, &want);
}

static void t_fpu_trig_special(void)
{
    enum
    {
        NUMBER, PZERO, NZERO, ONE, NONE, PINF, NINF, PINF_DZ, NINF_DZ,
        INVALID, PI_HALF, NPI_HALF, PI, QNAN, SNAN
    };
    static const struct FPUTransResult results[] =
    {
        [PZERO]   = {{0x0000, 0}, 0x04000000},
        [NZERO]   = {{0x8000, 0}, 0x0C000000},
        [ONE]     = {{0x3FFF, UINT64_C(0x8000000000000000)}, 0},
        [NONE]    = {{0xBFFF, UINT64_C(0x8000000000000000)}, 0x08000000},
        [PINF]    = {{0x7FFF, 0}, 0x02000000},
        [NINF]    = {{0xFFFF, 0}, 0x0A000000},
        [PINF_DZ] = {{0x7FFF, 0}, 0x02000410},
        [NINF_DZ] = {{0xFFFF, 0}, 0x0A000410},
        [INVALID] = {{0x7FFF, UINT64_MAX}, 0x01002080},
        /* The next nibble of pi's significand is C, by the alternating
           Machin sums through degree 119, so nearest rounds upward. */
        [PI_HALF] = {{0x3FFF, UINT64_C(0xC90FDAA22168C235)}, 0x0208},
        [NPI_HALF] = {{0xBFFF, UINT64_C(0xC90FDAA22168C235)}, 0x08000208},
        [PI]      = {{0x4000, UINT64_C(0xC90FDAA22168C235)}, 0x0208},
        [QNAN]    = {{0xFFFF, UINT64_C(0x4000000000001234)}, 0x09000000},
        [SNAN]    = {{0x7FFF, UINT64_C(0x4000000000002468)}, 0x01004080}
    };
    static const struct
    {
        struct FPUExactBits src;
        unsigned char result[sizeof(trig_ops) / sizeof(*trig_ops)];
    } cases[] =
    {
        {{0, 0}, {PZERO, ONE, PZERO, PZERO, PZERO, PI_HALF, PZERO, PZERO, ONE, PZERO}},
        {{0x8000, 0}, {NZERO, ONE, NZERO, NZERO, NZERO, PI_HALF, NZERO, NZERO, ONE, NZERO}},
        {{0x7FFF, 0}, {INVALID, INVALID, INVALID, PI_HALF, INVALID, INVALID, INVALID, PINF, PINF,
                       ONE}},
        {{0xFFFF, UINT64_C(0x8000000000000000)},
                     {INVALID, INVALID, INVALID, NPI_HALF, INVALID, INVALID, INVALID, NINF, PINF,
                      NONE}},
        {{0x3FFF, UINT64_C(0x8000000000000000)},
                     {NUMBER, NUMBER, NUMBER, NUMBER, PI_HALF, PZERO, PINF_DZ, NUMBER, NUMBER,
                      NUMBER}},
        {{0xBFFF, UINT64_C(0x8000000000000000)},
                     {NUMBER, NUMBER, NUMBER, NUMBER, NPI_HALF, PI, NINF_DZ, NUMBER, NUMBER,
                      NUMBER}},
        {{0x4000, UINT64_C(0x8000000000000000)},
                     {NUMBER, NUMBER, NUMBER, NUMBER, INVALID, INVALID, INVALID, NUMBER, NUMBER,
                      NUMBER}}
    };
    const struct FPUExactBits nan = {0x7FFF, 0x2468};
    struct M m;

    if (!m_open(&m, MIB, 0, 0))
    {
        CHECK(0);
        m_close(&m);
        return;
    }
    m68kjit_test_enable_fpu(m.d);
    set(m.c, M68KENG_REG_SR, 0x271F);
    for (unsigned o = 0; o < sizeof(trig_ops) / sizeof(*trig_ops); o++)
    {
        for (unsigned i = 0; i < sizeof(cases) / sizeof(*cases); i++)
        {
            unsigned k = cases[i].result[o];

            if (k != NUMBER)
                check_fpu_trans_case(&m, trig_ops[o], 0, cases[i].src, results[k]);
        }
        check_fpu_trans_case(&m, trig_ops[o], 0, results[QNAN].bits, results[QNAN]);
        check_fpu_trans_case(&m, trig_ops[o], 0, nan, results[SNAN]);
    }

    /* Distinct destinations, coincident destinations, and cosine or both
       destinations aliasing the source. Sine supplies N and Z. */
    check_fpu_sincos(&m, 5, 3, 0, results[NZERO].bits, results[NZERO].bits, results[ONE].bits,
                      results[NZERO].fpsr);
    check_fpu_sincos(&m, 1, 1, 0, results[NZERO].bits, results[NZERO].bits, results[ONE].bits,
                      results[NZERO].fpsr);
    check_fpu_sincos(&m, 0, 0, 0, results[PZERO].bits, results[PZERO].bits, results[ONE].bits,
                      results[PZERO].fpsr);
    check_fpu_sincos(&m, 1, 0, 0, results[PINF].bits, results[INVALID].bits, results[INVALID].bits,
                      results[INVALID].fpsr);
    check_fpu_sincos(&m, 1, 7, 0, nan, results[SNAN].bits, results[SNAN].bits, results[SNAN].fpsr);
    m_close(&m);
}

struct FPUTrigDigits
{
    UWORD se;
    uint64_t sig;
    unsigned next;
};

static const struct FPUTrigDigits trig_sin_one = {0x3FFE, UINT64_C(0xD76AA47848677020), 0xC};
static const struct FPUTrigDigits trig_cos_one = {0x3FFE, UINT64_C(0x8A51407DA8345C91), 0xC};

static struct FPUExactBits fpu_trig_expected(struct FPUTrigDigits digits, unsigned p, unsigned mode)
{
    static const unsigned drop[] = {0, 40, 11};
    uint64_t unit = UINT64_C(1) << drop[p];
    uint64_t sig = digits.sig & ~(unit - 1);
    int above_half = p ? (digits.sig & (unit / 2)) != 0 : digits.next >= 8;
    unsigned away = (digits.se & 0x8000) ? 2 : 3;

    /* After the next digit the remainder is nonzero. A set guard bit
       therefore puts the exact value strictly above half in magnitude. */
    if ((!mode && above_half) || mode == away)
        sig += unit;
    return (struct FPUExactBits){digits.se, sig};
}

static void t_fpu_trig_rounding(void)
{
    /* Sum through term k=29 of sin, cos, sinh and cosh at x=1, with
       remaining magnitude < 2/(60!). Divide these rational bounds
       for tan and tanh. atan(1)=pi/4, asin(1/2)=pi/6, acos(1/2)=pi/3.
       Obtain pi from 16*atan(1/5)-4*atan(1/239), through degree 119.
       For atanh(1/2) sum the positive odd powers divided by their
       degrees through 119, with tail < 2^-121/(121*(1-1/4)).
       The floors of the resulting normalized bounds at 68 bits
       coincide for each row. */
    static const struct
    {
        UWORD op, source;
        struct FPUTrigDigits result;
    } cases[] =
    {
        {TRIG_TAN,   0x3FFF, {0x3FFF, UINT64_C(0xC75922E5F71D2DC5), 6}},
        {TRIG_SINH,  0x3FFF, {0x3FFF, UINT64_C(0x966CFE2275CC12D4), 0}},
        {TRIG_COSH,  0x3FFF, {0x3FFF, UINT64_C(0xC583AA8ECFAA8261), 5}},
        {TRIG_TANH,  0x3FFF, {0x3FFE, UINT64_C(0xC2F7D5A8A79CA2AC), 3}},
        {TRIG_ATAN,  0x3FFF, {0x3FFE, UINT64_C(0xC90FDAA22168C234), 0xC}},
        {TRIG_ASIN,  0x3FFE, {0x3FFE, UINT64_C(0x860A91C16B9B2C23), 2}},
        {TRIG_ACOS,  0x3FFE, {0x3FFF, UINT64_C(0x860A91C16B9B2C23), 2}},
        {TRIG_ATANH, 0x3FFE, {0x3FFE, UINT64_C(0x8C9F53D5681854BB), 5}}
    };
    const struct FPUExactBits one = {0x3FFF, UINT64_C(0x8000000000000000)};
    const struct FPUExactBits minus_one = {0xBFFF, UINT64_C(0x8000000000000000)};
    struct M m;

    if (!m_open(&m, MIB, 0, 0))
    {
        CHECK(0);
        m_close(&m);
        return;
    }
    m68kjit_test_enable_fpu(m.d);
    set(m.c, M68KENG_REG_SR, 0x271F);
    for (unsigned p = 0; p < 3; p++)
        for (unsigned r = 0; r < 4; r++)
        {
            UWORD fpcr = (UWORD)(p << 6 | r << 4);
            struct FPUExactBits sine = fpu_trig_expected(trig_sin_one, p, r);
            struct FPUExactBits cosine = fpu_trig_expected(trig_cos_one, p, r);

            check_fpu_trans_case(&m, TRIG_SIN, fpcr, one, (struct FPUTransResult){sine, 0x0208});
            check_fpu_trans_case(&m, TRIG_COS, fpcr, one, (struct FPUTransResult){cosine, 0x0208});
            check_fpu_sincos(&m, 1, 0, fpcr, one, sine, cosine, 0x0208);
            for (unsigned i = 0; i < sizeof(cases) / sizeof(*cases); i++)
            {
                struct FPUExactBits source = {cases[i].source, one.sig};
                struct FPUExactBits rounded = fpu_trig_expected(cases[i].result, p, r);

                check_fpu_trans_case(&m, cases[i].op, fpcr, source,
                                     (struct FPUTransResult){rounded, 0x0208});
            }
        }

    /* Odd functions negate their result at -1. Cos and cosh are even. */
    for (unsigned i = 0; i < sizeof(cases) / sizeof(*cases); i++)
        if (cases[i].source == one.se)
        {
            struct FPUExactBits rounded = fpu_trig_expected(cases[i].result, 0, 0);
            ULONG flags = 0x0208;

            if (cases[i].op != TRIG_COSH)
            {
                rounded.se |= 0x8000;
                flags |= 0x08000000;
            }
            check_fpu_trans_case(&m, cases[i].op, 0, minus_one,
                                 (struct FPUTransResult){rounded, flags});
        }
    check_fpu_trans_case(&m, TRIG_SIN, 0, minus_one,
                         (struct FPUTransResult){{0xBFFE, UINT64_C(0xD76AA47848677021)},
                                                  0x08000208});
    check_fpu_trans_case(&m, TRIG_COS, 0, minus_one,
                         (struct FPUTransResult){{0x3FFE, UINT64_C(0x8A51407DA8345C92)}, 0x0208});
    m_close(&m);
}

static void t_fpu_trig_edges(void)
{
    const struct FPUExactBits almost_one = {0x3FFE, UINT64_MAX};
    const struct FPUExactBits almost_pi_half = {0x3FFF, UINT64_C(0xC90FDAA22168C235)};
    struct M m;

    if (!m_open(&m, MIB, 0, 0))
    {
        CHECK(0);
        m_close(&m);
        return;
    }
    m68kjit_test_enable_fpu(m.d);
    set(m.c, M68KENG_REG_SR, 0x271F);

    /* At the least single quantum, sin(x)<x<tan(x) and both
       corrections are below half a quantum. At the single minimum
       normal, nearest rounds sin(x) back to x but UNFL still applies. */
    check_fpu_trans_case(&m, TRIG_SIN, 0x60,
                         (struct FPUExactBits){0x3F6A, UINT64_C(0x8000000000000000)},
                         (struct FPUTransResult){{0, 0}, 0x04000A28});
    check_fpu_trans_case(&m, TRIG_TAN, 0x70,
                         (struct FPUExactBits){0x3F6A, UINT64_C(0x8000000000000000)},
                         (struct FPUTransResult){{0x3F81, UINT64_C(0x0000020000000000)}, 0x0A28});
    check_fpu_sincos(&m, 1, 2, 0x40, (struct FPUExactBits){0x3F81, UINT64_C(0x8000000000000000)},
                      (struct FPUExactBits){0x3F81, UINT64_C(0x8000000000000000)},
                      (struct FPUExactBits){0x3FFF, UINT64_C(0x8000000000000000)}, 0x0A28);

    /* For x=1-2^-64, write acos(x) = 2*asin(sqrt((1-x)/2)).
       It is within 2^-94 of sqrt(2)*2^-32. Subtract this bound
       from the pi/2 interval for asin(x). For atanh(x), use
       (65*ln(2)+ln(1-2^-65))/2, bounding the small log between
       -2^-65/(1-2^-65) and -2^-65. The odd series at 1/3 bounds ln(2). */
    check_fpu_trans_case(&m, TRIG_ACOS, 0x40, almost_one,
                         (struct FPUTransResult){{0x3FDF, UINT64_C(0xB504F30000000000)}, 0x0208});
    check_fpu_trans_case(&m, TRIG_ASIN, 0x40, almost_one,
                         (struct FPUTransResult){{0x3FFF, UINT64_C(0xC90FDB0000000000)}, 0x0208});
    check_fpu_trans_case(&m, TRIG_ATANH, 0x40, almost_one,
                         (struct FPUTransResult){{0x4003, UINT64_C(0xB437E00000000000)}, 0x0208});

    /* For r=x-pi/2, Machin's bounds give r>0 and the normalized
       prefix ECE675D1FC8F8CBB5. The r^3/6 correction to -sin(r)
       preserves this prefix. cos(r) rounds to 1. Only cosine is negative. */
    check_fpu_sincos(&m, 1, 7, 0, almost_pi_half,
                      (struct FPUExactBits){0x3FFF, UINT64_C(0x8000000000000000)},
                      (struct FPUExactBits){0xBFBD, UINT64_C(0xECE675D1FC8F8CBB)}, 0x0208);

    /* 1-tanh(32) < 2^-90. Toward zero gives the extended predecessor
       while nearest returns 1, in both cases inexact. */
    check_fpu_trans_case(&m, TRIG_TANH, 0x10,
                         (struct FPUExactBits){0x4004, UINT64_C(0x8000000000000000)},
                         (struct FPUTransResult){{0x3FFE, UINT64_MAX}, 0x0208});
    check_fpu_trans_case(&m, TRIG_TANH, 0,
                         (struct FPUExactBits){0x4004, UINT64_C(0x8000000000000000)},
                         (struct FPUTransResult){{0x3FFF, UINT64_C(0x8000000000000000)}, 0x0208});

    /* At 16384, both hyperbolic magnitudes exceed the extended range.
       A negative overflow rounds to the most negative single in +inf mode. */
    check_fpu_trans_case(&m, TRIG_COSH, 0,
                         (struct FPUExactBits){0x400D, UINT64_C(0x8000000000000000)},
                         (struct FPUTransResult){{0x7FFF, 0}, 0x02001248});
    check_fpu_trans_case(&m, TRIG_SINH, 0x70,
                         (struct FPUExactBits){0xC00D, UINT64_C(0x8000000000000000)},
                         (struct FPUTransResult){{0xC07E, UINT64_C(0xFFFFFF0000000000)},
                                                  0x08001248});
    m_close(&m);
}

static void t_fpu_trig_ea(void)
{
    /* The shared fixture uses -2. Sum the same series as at 1
       through term 29, now with tail < 2*2^60/60! for the even
       series and < 2*2^61/61! for the odd series. Use the quadrant
       signs of sin(2) and cos(2) for tan(-2). For atan(2) subtract
       the degree-119 sum for atan(1/2) from the bounds on pi/2. */
    static const struct FPUArithEA cases[] =
    {
        {TRIG_SIN,   0xBFFE, UINT64_C(0xE8C7B7568DA22EFD), 0x08350208},
        {TRIG_COS,   0xBFFD, UINT64_C(0xD51132BA9B902522), 0x08350208},
        {TRIG_TAN,   0x4000, UINT64_C(0x8BD7B1704A87C1DB), 0x00350208},
        {TRIG_ATAN,  0xBFFF, UINT64_C(0x8DB70C975DF22363), 0x08350208},
        {TRIG_ASIN,  0x7FFF, UINT64_MAX, 0x01352080},
        {TRIG_ACOS,  0x7FFF, UINT64_MAX, 0x01352080},
        {TRIG_ATANH, 0x7FFF, UINT64_MAX, 0x01352080},
        {TRIG_SINH,  0xC000, UINT64_C(0xE81E7B1DB70CFB7A), 0x08350208},
        {TRIG_COSH,  0x4000, UINT64_C(0xF0C7D06F96CDE14A), 0x00350208},
        {TRIG_TANH,  0xBFFE, UINT64_C(0xF6CA82F0DE1E9E9A), 0x08350208}
    };

    check_fpu_arith_ea(cases, sizeof(cases) / sizeof(*cases));
}

static void t_fpu_trig_decline(void)
{
    static const struct FPUArithDecline traps[] =
    {
        /* Enable, operation, source and destination exponents, then
           source and destination significands. */
        {0x4000, 0x80 | TRIG_SIN,    0x7FFF, 0x3FFF, 1, UINT64_C(1) << 63},
        {0x2000, 0x80 | TRIG_SINCOS, 0x7FFF, 0x3FFF, 0, UINT64_C(1) << 63},
        {0x0400, 0x80 | TRIG_ATANH,  0x3FFF, 0x4000, UINT64_C(1) << 63, UINT64_C(1) << 63},
        {0x0800, 0x80 | TRIG_TAN,    0,      0x3FFF, 1, UINT64_C(1) << 63},
        {0x1000, 0x80 | TRIG_COSH,   0x400D, 0x3FFF, UINT64_C(1) << 63, UINT64_C(1) << 63},
        {0x0200, 0x80 | TRIG_ACOS,   0,      0x3FFF, 0, UINT64_C(1) << 63}
    };
    struct M m;

    if (!m_open(&m, MIB, 0, 0))
    {
        CHECK(0);
        m_close(&m);
        return;
    }
    m68kjit_test_enable_fpu(m.d);
    check_fpu_arith_decline(&m, traps, sizeof(traps) / sizeof(*traps));
    for (unsigned i = 0; i <= sizeof(trig_ops) / sizeof(*trig_ops); i++)
    {
        unsigned op = (i == sizeof(trig_ops) / sizeof(*trig_ops)) ? TRIG_SINCOS : trig_ops[i];

        check_fpu_trans_decode(&m, 0xF200, 0x0080 | op, 0x00C0);
        check_fpu_trans_decode(&m, 0xF218, 0x4C80 | op, 0);
        check_fpu_trans_decode(&m, 0xF200, 0x4880 | op, 0);
    }
    m_close(&m);
}

static void t_fpu_trig_held(void)
{
    static const struct
    {
        UWORD enable, vector;
        uint64_t sig;
        ULONG fpsr;
    } cases[] =
    {
        {0x4000, 54, 0x2468, 0x01354090},
        {0x2000, 52, 0,      0x01352090}
    };
    const UWORD code[] = {0xF200, 0x80 | TRIG_SINCOS | 2};
    struct M m;

    if (!dlv_open(&m, M68KENG_CAP_BASE | M68KENG_CAP_FPU | M68KENG_CAP_FPU_EXC))
    {
        CHECK(0);
        m_close(&m);
        return;
    }
    for (unsigned i = 0; i < sizeof(cases) / sizeof(*cases); i++)
    {
        struct M68KEngFPUState initial = fpu_reset, want;
        struct DeliveryStep step;
        struct DeliveryExit exit;

        initial.fpcr = cases[i].enable;
        initial.fpsr = 0x0F35FF10;
        initial.fpiar = 0x12345678;
        initial.fp_sign_exp[0] = 0x7FFF;
        initial.fp_significand[0] = cases[i].sig;
        initial.fp_sign_exp[1] = 0x4000;
        initial.fp_significand[1] = UINT64_C(0x8000000000000000);
        initial.fp_sign_exp[2] = 0xC000;
        initial.fp_significand[2] = UINT64_C(0xC000000000000000);
        want = initial;
        want.fpsr = cases[i].fpsr;
        want.fpiar = L_ENTRY;

        CHECK(ops->fpu_set_state(m.c, &initial) == M68KENG_OK);
        dlv_run(&m, code, 2, 1, &exit, sizeof(exit));
        CHECK(exit.x.reason == M68KENG_STOP_BUDGET && exit.x.retired == 1 &&
              exit.x.pc == L_ENTRY + 4);
        expect_fpu(m.c, &want);

        CHECK(ops->fpu_set_state(m.c, &initial) == M68KENG_OK);
        dlv_step_init(&step, m.c, sizeof(step), 0, code);
        CHECK(ops->fpu_step(m.c, &step.s) == M68KENG_OK && step.s.next_pc == L_ENTRY + 4);
        CHECK(dlv_step(&step, DLV_VECTOR) == 0);
        expect_fpu(m.c, &want);

        dlv_step_at(&step, m.c, sizeof(step), L_ENTRY + 4, dlv_fnop);
        CHECK(ops->fpu_step(m.c, &step.s) == M68KENG_OK);
        CHECK(dlv_step(&step, DLV_VECTOR) == cases[i].vector);
        expect_fpu(m.c, &want);
    }
    m_close(&m);
}

static void t_fpu_trig_access(void)
{
    /* Exact results isolate the pre-access mask from the exception of
       the actual operand. Use 1 for acos and 0 for the other operations. */
    static const struct
    {
        UWORD op, possible;
    } cases[] =
    {
        {TRIG_SIN,        0x6A00}, {TRIG_COS, 0x6200}, {TRIG_TAN,  0x6A00},
        {TRIG_SINCOS | 2, 0x6A00}, {TRIG_ATAN, 0x4A00}, {TRIG_ASIN, 0x6A00},
        {TRIG_ACOS,       0x6200}, {TRIG_ATANH, 0x6E00}, {TRIG_SINH, 0x5A00},
        {TRIG_COSH,       0x5200}, {TRIG_TANH, 0x4A00}
    };
    struct M m;

    if (!m_open(&m, MIB, 0, 0))
    {
        CHECK(0);
        m_close(&m);
        return;
    }
    m68kjit_test_enable_fpu(m.d);
    add_range(&m.h, L_DATA, L_DATA + 4, M68KENG_RANGE_READ_HOST);
    m.h.map.generation++;
    for (unsigned i = 0; i < sizeof(cases) / sizeof(*cases); i++)
    {
        unsigned op = cases[i].op;
        int one_result = op == TRIG_COS || op == TRIG_COSH;

        put32(&m, L_DATA, op == TRIG_ACOS);
        for (unsigned enable = 0x0100; enable <= 0x8000; enable <<= 1)
        {
            const struct M68KEngFPUStep prefetched =
            {
                .size_of = sizeof(prefetched), .pc = L_ENTRY, .opcode = 0xF218,
                .extension = 0x4080 | op, .a = {[0] = L_DATA}, .sr = 0x271F, .next_pc = 0xBADC0FFE
            };
            struct M68KEngFPUStep step;
            struct M68KEngFPUState want = fpu_reset;

            memcpy(&step, &prefetched, sizeof(step));
            want.fpcr = enable;
            want.fpsr = 0x0F35FF10;
            want.fpiar = 0x12345678;
            CHECK(ops->fpu_set_state(m.c, &want) == M68KENG_OK);
            m.h.nlog = 0;
            if (enable & cases[i].possible)
            {
                CHECK(ops->fpu_step(m.c, &step) == M68KENG_ERR_UNSUPPORTED);
                CHECK(!memcmp(&step, &prefetched, sizeof(step)) && !m.h.nlog);
            }
            else
            {
                CHECK(ops->fpu_step(m.c, &step) == M68KENG_OK);
                CHECK(step.next_pc == L_ENTRY + 4 && step.a[0] == L_DATA + 4);
                CHECK(m.h.nlog == 2 && logged(&m.h, 0, 0, L_DATA, 2) &&
                      logged(&m.h, 1, 0, L_DATA + 2, 2));
                want.fp_sign_exp[1] = one_result ? 0x3FFF : 0;
                want.fp_significand[1] = one_result ? UINT64_C(0x8000000000000000) : 0;
                if (op == (TRIG_SINCOS | 2))
                {
                    want.fp_sign_exp[2] = 0x3FFF;
                    want.fp_significand[2] = UINT64_C(0x8000000000000000);
                }
                want.fpsr = 0x00350010 | (one_result ? 0 : 0x04000000);
                want.fpiar = L_ENTRY;
            }
            expect_fpu(m.c, &want);
        }
    }
    m_close(&m);
}
