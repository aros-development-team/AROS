/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    Check exponential and logarithm instructions through run and the prefetched step.
*/

enum
{
    TRANS_ETOX = 0x10, TRANS_ETOXM1 = 0x08, TRANS_TENTOX = 0x12,
    TRANS_LOGN = 0x14, TRANS_LOG10 = 0x15, TRANS_LOGNP1 = 0x06
};

static const UWORD trans_ops[] =
{
    TRANS_ETOX, TRANS_ETOXM1, TRANS_TENTOX, TRANS_LOGN, TRANS_LOG10, TRANS_LOGNP1
};

static void t_fpu_trans_vectors(void)
{
    check_fpu_arith_vectors(9396, 0);
}

struct FPUTransResult
{
    struct FPUExactBits bits;
    ULONG fpsr;
};

static void check_fpu_trans_case(struct M *m, UWORD op, UWORD fpcr,
                                 struct FPUExactBits src, struct FPUTransResult result)
{
    const struct FPUExactCase test =
    {
        op, fpcr, {0x4000, UINT64_C(0xC000000000000000)}, src, result.bits,
        result.fpsr | 0x00350010
    };

    check_fpu_exact_case(m, &test);
}

static void t_fpu_trans_special(void)
{
    enum
    {
        PZERO, NZERO, ONE, NONE, PINF, NINF, INVALID, TEN, E, EM1, LN2, EM2, EM2M1, TENM2
    };
    static const struct FPUTransResult results[] =
    {
        [PZERO]   = {{0x0000, 0}, 0x04000000},
        [NZERO]   = {{0x8000, 0}, 0x0C000000},
        [ONE]     = {{0x3FFF, UINT64_C(0x8000000000000000)}, 0},
        [NONE]    = {{0xBFFF, UINT64_C(0x8000000000000000)}, 0x08000000},
        [PINF]    = {{0x7FFF, 0}, 0x02000000},
        [NINF]    = {{0xFFFF, 0}, 0x0A000400}, /* DZ */
        [INVALID] = {{0x7FFF, UINT64_MAX}, 0x01002080},
        [TEN]     = {{0x4002, UINT64_C(0xA000000000000000)}, 0},
        [E]       = {{0x4000, UINT64_C(0xADF85458A2BB4A9B)}, 0x0208},
        [EM1]     = {{0x3FFF, UINT64_C(0xDBF0A8B145769535)}, 0x0208},
        [LN2]     = {{0x3FFE, UINT64_C(0xB17217F7D1CF79AC)}, 0x0208},
        /* Bound 1/e^2 and 1-1/e^2 using the rational enclosure for e
           below. The extended guard bits are one and zero, respectively.
           For 1/100, divide 2^70 by 100 for the significand and remainder. */
        [EM2]     = {{0x3FFC, UINT64_C(0x8A95551DFC0E5CFF)}, 0x0208},
        [EM2M1]   = {{0xBFFE, UINT64_C(0xDD5AAAB880FC68C0)}, 0x08000208},
        [TENM2]   = {{0x3FF8, UINT64_C(0xA3D70A3D70A3D70A)}, 0x0208}
    };
    static const struct
    {
        struct FPUExactBits src;
        unsigned char result[sizeof(trans_ops) / sizeof(*trans_ops)];
    } cases[] =
    {
        {{0x0000, 0}, {ONE, PZERO, ONE, NINF, NINF, PZERO}},
        {{0x8000, 0}, {ONE, NZERO, ONE, NINF, NINF, NZERO}},
        {{0x7FFF, 0}, {PINF, PINF, PINF, PINF, PINF, PINF}},
        {{0x7FFF, UINT64_C(0x8000000000000000)}, {PINF, PINF, PINF, PINF, PINF, PINF}},
        {{0xFFFF, 0}, {PZERO, NONE, PZERO, INVALID, INVALID, INVALID}},
        {{0xC000, UINT64_C(0x8000000000000000)}, {EM2, EM2M1, TENM2, INVALID, INVALID, INVALID}},
        {{0x3FFF, UINT64_C(0x8000000000000000)}, {E, EM1, TEN, PZERO, PZERO, LN2}}
    };
    struct M m;

    if (!m_open(&m, MIB, 0, 0))
    {
        CHECK(0);
        m_close(&m);
        return;
    }
    m68kjit_test_enable_fpu(m.d);
    set(m.c, M68KENG_REG_SR, 0x271F);
    for (unsigned o = 0; o < sizeof(trans_ops) / sizeof(*trans_ops); o++)
    {
        UWORD op = trans_ops[o];

        for (unsigned i = 0; i < sizeof(cases) / sizeof(*cases); i++)
            check_fpu_trans_case(&m, op, 0, cases[i].src, results[cases[i].result[o]]);
        check_fpu_trans_case(&m, op, 0, (struct FPUExactBits){0xFFFF, UINT64_C(0x4000000000001234)},
                             (struct FPUTransResult){{0xFFFF, UINT64_C(0x4000000000001234)},
                                                      0x09000000});
        check_fpu_trans_case(&m, op, 0, (struct FPUExactBits){0x7FFF, 0x1234},
                             (struct FPUTransResult){{0x7FFF, UINT64_C(0x4000000000001234)},
                                                      0x01004080});
    }
    check_fpu_trans_case(&m, TRANS_LOGNP1, 0, results[NONE].bits, results[NINF]);
    /* ln(1-1/2) is -ln(2). */
    check_fpu_trans_case(&m, TRANS_LOGNP1, 0,
                         (struct FPUExactBits){0xBFFE, UINT64_C(0x8000000000000000)},
                         (struct FPUTransResult){{0xBFFE, UINT64_C(0xB17217F7D1CF79AC)},
                                                  0x08000208});
    /* 5^27 has 63 bits. Its binary image and log10(10^27) are exact. */
    check_fpu_trans_case(&m, TRANS_TENTOX, 0,
                         (struct FPUExactBits){0x4003, UINT64_C(0xD800000000000000)},
                         (struct FPUTransResult){{0x4058, UINT64_C(0xCECB8F27F4200F3A)}, 0});
    check_fpu_trans_case(&m, TRANS_LOG10, 0x40,
                         (struct FPUExactBits){0x4058, UINT64_C(0xCECB8F27F4200F3A)},
                         (struct FPUTransResult){{0x4003, UINT64_C(0xD800000000000000)}, 0});
    /* 5^10 fits in 24 bits. 5^23 is a 54-bit odd integer, so 10^23
       is a double midpoint. Its lower double significand is even. */
    check_fpu_trans_case(&m, TRANS_TENTOX, 0x40,
                         (struct FPUExactBits){0x4002, UINT64_C(0xA000000000000000)},
                         (struct FPUTransResult){{0x4020, UINT64_C(0x9502F90000000000)}, 0});
    check_fpu_trans_case(&m, TRANS_TENTOX, 0x80,
                         (struct FPUExactBits){0x4003, UINT64_C(0xB800000000000000)},
                         (struct FPUTransResult){{0x404B, UINT64_C(0xA968163F0A57B000)}, 0x0208});
    m_close(&m);
}

static void t_fpu_trans_rounding(void)
{
    /* The hex strings below give the first 64 bits of each normalized
       significand. The extra digit gives its next four bits, with a
       nonzero remainder thereafter. For e use sum(1/k!, k=0..60)
       and a tail < 2/61!. For ln(2) and ln(5/4), use 2*atanh(t) at
       t=1/3 and 1/9 through t^119/119, with tail at most
       2*t^121/(121*(1-t*t)). Then log10(2) = ln(2)/(3*ln(2)+ln(5/4)).
       The significand of 1/10 is the binary repetition of hex C. */
    static const struct
    {
        UWORD op, src_se, result_se;
        uint64_t sig;
        unsigned next;
    } cases[] =
    {
        {TRANS_ETOX,   0x3FFF, 0x4000, UINT64_C(0xADF85458A2BB4A9A), 0xA},
        {TRANS_ETOXM1, 0x3FFF, 0x3FFF, UINT64_C(0xDBF0A8B145769535), 0x5},
        {TRANS_TENTOX, 0xBFFF, 0x3FFB, UINT64_C(0xCCCCCCCCCCCCCCCC), 0xC},
        {TRANS_LOGN,   0x4000, 0x3FFE, UINT64_C(0xB17217F7D1CF79AB), 0xC},
        {TRANS_LOG10,  0x4000, 0x3FFD, UINT64_C(0x9A209A84FBCFF798), 0x8},
        {TRANS_LOGNP1, 0x3FFF, 0x3FFE, UINT64_C(0xB17217F7D1CF79AB), 0xC}
    };
    static const unsigned drop[] = {0, 40, 11};
    struct M m;

    if (!m_open(&m, MIB, 0, 0))
    {
        CHECK(0);
        m_close(&m);
        return;
    }
    m68kjit_test_enable_fpu(m.d);
    set(m.c, M68KENG_REG_SR, 0x271F);
    for (unsigned i = 0; i < sizeof(cases) / sizeof(*cases); i++)
        for (unsigned p = 0; p < sizeof(drop) / sizeof(*drop); p++)
        {
            uint64_t unit = UINT64_C(1) << drop[p];
            uint64_t sig = cases[i].sig & ~(unit - 1);
            int above_half = p ? (cases[i].sig & (unit / 2)) != 0 : cases[i].next >= 8;

            /* All results are positive and inexact. The residual after
               the four extra bits makes a set guard bit strictly above half. */
            for (unsigned r = 0; r < 4; r++)
            {
                uint64_t rounded = sig + ((r == 0 && above_half) || r == 3) * unit;

                check_fpu_trans_case(&m, cases[i].op, (UWORD)(p << 6 | r << 4),
                    (struct FPUExactBits){cases[i].src_se, UINT64_C(0x8000000000000000)},
                    (struct FPUTransResult){{cases[i].result_se, rounded}, 0x0208});
            }
        }
    m_close(&m);
}

static void t_fpu_trans_edges(void)
{
    static const struct
    {
        UWORD op, fpcr;
        struct FPUExactBits src;
        struct FPUTransResult result;
    } cases[] =
    {
        /* x=2^-70. The correction to x has magnitude < x*x and
           lies above x for expm1, below x for log1p. */
        {TRANS_ETOXM1, 0x30, {0x3FB9, UINT64_C(0x8000000000000000)},
                            {{0x3FB9, UINT64_C(0x8000000000000001)}, 0x0208}},
        {TRANS_LOGNP1, 0x20, {0x3FB9, UINT64_C(0x8000000000000000)},
                            {{0x3FB8, UINT64_MAX}, 0x0208}},
        /* Same directional bounds at the least extended denormal. */
        {TRANS_ETOXM1, 0x30, {0x0000, 1}, {{0x0000, 2}, 0x0A28}},
        {TRANS_ETOXM1, 0x10, {0x8000, 1}, {{0x8000, 0}, 0x0C000A28}},
        {TRANS_LOGNP1, 0x20, {0x0000, 1}, {{0x0000, 0}, 0x04000A28}},
        {TRANS_LOGNP1, 0x20, {0x8000, 1}, {{0x8000, 2}, 0x08000A28}},
        /* 2^-149 is the single precision quantum. */
        {TRANS_ETOXM1, 0x70, {0x3F6A, UINT64_C(0x8000000000000000)},
                            {{0x3F81, UINT64_C(0x0000020000000000)}, 0x0A28}},
        {TRANS_LOGNP1, 0x60, {0x3F6A, UINT64_C(0x8000000000000000)}, {{0, 0}, 0x04000A28}},
        /* For x = -2^-1074, ln(1+x) rounds down to -2^-1073 in double. */
        {TRANS_LOGNP1, 0xA0, {0xBBCD, UINT64_C(0x8000000000000000)},
                            {{0xBC01, UINT64_C(0x0000000000001000)}, 0x08000A28}},
        /* For a=2^-63, a-a^2/2 < ln(1+a) < a-a^2/2+a^3/3.
           Its lower bound is the predecessor of a. */
        {TRANS_LOGN, 0, {0x3FFF, UINT64_C(0x8000000000000001)}, {{0x3FBF, UINT64_MAX}, 0x0208}},
        /* For a=2^-64, bound -ln(1-a) between a+a^2/2 and
           a+a^2/2+a^3/(3*(1-a)), then divide by the bounds on ln(10). */
        {TRANS_LOG10, 0, {0x3FFE, UINT64_MAX},
                         {{0xBFBD, UINT64_C(0xDE5BD8A937287196)}, 0x08000208}},
        /* e^-90 and 10^-40 are between 584743.5 and 584744.5, and
           71361.5 and 71362.5 single quanta respectively (use the
           reciprocal bounds on e^90 and 10^40). */
        {TRANS_ETOX, 0x40, {0xC005, UINT64_C(0xB400000000000000)},
                           {{0x3F81, UINT64_C(0x08EC280000000000)}, 0x0A28}},
        {TRANS_TENTOX, 0x40, {0xC004, UINT64_C(0xA000000000000000)},
                             {{0x3F81, UINT64_C(0x0116C20000000000)}, 0x0A28}},
        /* e^16384 > 2^16384, and 16384/ln(2) > 16448. */
        {TRANS_ETOX, 0, {0x400D, UINT64_C(0x8000000000000000)}, {{0x7FFF, 0}, 0x02001248}},
        {TRANS_ETOX, 0x30, {0xC00D, UINT64_C(0x8000000000000000)}, {{0, 1}, 0x0A28}},
        {TRANS_ETOXM1, 0x50, {0x400D, UINT64_C(0x8000000000000000)},
                             {{0x407E, UINT64_C(0xFFFFFF0000000000)}, 0x1248}},
        {TRANS_ETOXM1, 0x10, {0xC00D, UINT64_C(0x8000000000000000)},
                             {{0xBFFE, UINT64_MAX}, 0x08000208}},
        {TRANS_TENTOX, 0x80, {0x400D, UINT64_C(0x8000000000000000)}, {{0x7FFF, 0}, 0x02001248}},
        {TRANS_TENTOX, 0x80, {0xC00D, UINT64_C(0x8000000000000000)}, {{0, 0}, 0x04000A28}}
    };
    struct M m;

    if (!m_open(&m, MIB, 0, 0))
    {
        CHECK(0);
        m_close(&m);
        return;
    }
    m68kjit_test_enable_fpu(m.d);
    set(m.c, M68KENG_REG_SR, 0x271F);
    for (unsigned i = 0; i < sizeof(cases) / sizeof(*cases); i++)
        check_fpu_trans_case(&m, cases[i].op, cases[i].fpcr, cases[i].src, cases[i].result);
    m_close(&m);
}

static void t_fpu_trans_ea(void)
{
    /* The shared EA fixture encodes -2 in each scalar format. */
    static const struct FPUArithEA cases[] =
    {
        {TRANS_ETOX,   0x3FFC, UINT64_C(0x8A95551DFC0E5CFF), 0x00350208},
        {TRANS_ETOXM1, 0xBFFE, UINT64_C(0xDD5AAAB880FC68C0), 0x08350208},
        {TRANS_TENTOX, 0x3FF8, UINT64_C(0xA3D70A3D70A3D70A), 0x00350208},
        {TRANS_LOGN,   0x7FFF, UINT64_MAX, 0x01352080},
        {TRANS_LOG10,  0x7FFF, UINT64_MAX, 0x01352080},
        {TRANS_LOGNP1, 0x7FFF, UINT64_MAX, 0x01352080}
    };

    check_fpu_arith_ea(cases, sizeof(cases) / sizeof(*cases));
}

static void t_fpu_trans_denormal_ea(void)
{
    /* The smallest positive value of each binary source format
       widens exactly. expm1(x) rounds back to x with INEX2. Only
       the extended source is also tiny at extended precision. */
    static const struct
    {
        UWORD extension, result_se;
        ULONG size, data[3], fpsr;
        uint64_t sig;
    } cases[] =
    {
        {0x4488, 0x3F6A, 4, {1}, 0x00350218, UINT64_C(0x8000000000000000)},
        {0x5488, 0x3BCD, 8, {0, 1}, 0x00350218, UINT64_C(0x8000000000000000)},
        {0x4888, 0x0000, 12, {0, 0, 1}, 0x00350A38, 1}
    };
    struct M m;

    if (!m_open(&m, MIB, 0, 0))
    {
        CHECK(0);
        m_close(&m);
        return;
    }
    m68kjit_test_enable_fpu(m.d);
    set(m.c, M68KENG_REG_SR, 0x271F);
    for (unsigned i = 0; i < sizeof(cases) / sizeof(*cases); i++)
    {
        const UWORD code[] = {0xF218, cases[i].extension};
        struct M68KEngFPUStep step =
        {
            .size_of = sizeof(step), .pc = L_ENTRY, .opcode = code[0], .extension = code[1],
            .a = {[0] = L_DATA}, .sr = 0x271F
        };
        struct M68KEngFPUState initial = fpu_reset, want;
        struct M68KEngExit x;

        initial.fpsr = 0x0F35FF10;
        want = initial;
        want.fp_sign_exp[1] = cases[i].result_se;
        want.fp_significand[1] = cases[i].sig;
        want.fpsr = cases[i].fpsr;
        want.fpiar = L_ENTRY;
        for (unsigned word = 0; word < cases[i].size / 4; word++)
            put32(&m, L_DATA + 4 * word, cases[i].data[word]);
        CHECK(ops->fpu_set_state(m.c, &initial) == M68KENG_OK);
        set(m.c, R_A(0), L_DATA);
        x = one(&m, code, 2, 1);
        CHECK(x.reason == M68KENG_STOP_BUDGET && x.retired == 1 && x.pc == L_ENTRY + 4);
        CHECK(reg(m.c, R_A(0)) == L_DATA + cases[i].size && !m.h.nlog);
        expect_fpu(m.c, &want);

        CHECK(ops->fpu_set_state(m.c, &initial) == M68KENG_OK);
        CHECK(ops->fpu_step(m.c, &step) == M68KENG_OK);
        CHECK(step.next_pc == L_ENTRY + 4 && step.a[0] == L_DATA + cases[i].size);
        CHECK(!m.h.nlog);
        expect_fpu(m.c, &want);
    }
    m_close(&m);
}

static void check_fpu_trans_decode(struct M *m, UWORD opcode, UWORD extension, UWORD fpcr)
{
    const UWORD code[] = {opcode, extension};
    struct M68KEngFPUState initial = fpu_reset;
    const struct M68KEngFPUStep prefetched =
    {
        .size_of = sizeof(prefetched), .pc = L_ENTRY, .opcode = opcode, .extension = extension,
        .a = {[0] = L_DATA}, .sr = 0x271F, .next_pc = 0xBADC0FFE
    };
    struct M68KEngFPUStep step;
    struct M68KEngExit x;

    initial.fpcr = fpcr;
    initial.fpsr = 0x0F35FF10;
    initial.fpiar = 0x12345678;
    CHECK(ops->fpu_set_state(m->c, &initial) == M68KENG_OK);
    set(m->c, R_A(0), L_DATA);
    x = one(m, code, 2, 1);
    CHECK(x.reason == M68KENG_STOP_EXCEPTION && x.vector == 11 && !x.retired);
    CHECK(reg(m->c, R_A(0)) == L_DATA && !m->h.nlog);
    expect_fpu(m->c, &initial);

    memcpy(&step, &prefetched, sizeof(step));
    CHECK(ops->fpu_step(m->c, &step) == M68KENG_ERR_UNSUPPORTED);
    CHECK(!memcmp(&step, &prefetched, sizeof(step)) && !m->h.nlog);
    expect_fpu(m->c, &initial);
}

static void t_fpu_trans_decline(void)
{
    static const struct FPUArithDecline traps[] =
    {
        {0x0200, 0x80 | TRANS_ETOX,   0x3FFF, 0, UINT64_C(0x8000000000000000), 0},
        {0x1000, 0x80 | TRANS_ETOX,   0x400D, 0, UINT64_C(0x8000000000000000), 0},
        {0x0800, 0x80 | TRANS_ETOXM1, 0x0000, 0, 1, 0},
        {0x1000, 0x80 | TRANS_TENTOX, 0x400D, 0, UINT64_C(0x8000000000000000), 0},
        {0x0400, 0x80 | TRANS_LOGN,   0x8000, 0, 0, 0},
        {0x2000, 0x80 | TRANS_LOG10,  0xBFFF, 0, UINT64_C(0x8000000000000000), 0},
        {0x0800, 0x80 | TRANS_LOGNP1, 0x0000, 0, 1, 0},
        {0x4000, 0x80 | TRANS_LOGNP1, 0x7FFF, 0, 1, 0}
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
    for (unsigned i = 0; i < sizeof(trans_ops) / sizeof(*trans_ops); i++)
    {
        UWORD op = trans_ops[i];

        check_fpu_trans_decode(&m, 0xF200, 0x0080 | op, 0x00C0); /* Reserved FPCR. */
        check_fpu_trans_decode(&m, 0xF218, 0x4C80 | op, 0);      /* Packed decimal. */
        check_fpu_trans_decode(&m, 0xF200, 0x4880 | op, 0);      /* .X from Dn. */
    }
    check_fpu_trans_decode(&m, 0xF200, 0x008E, 0);               /* FSIN. */
    m_close(&m);
}

static void t_fpu_trans_access(void)
{
    /* Use exact inputs so only the possible-exception mask controls
       access to a routed EA in the prefetched path. */
    static const struct
    {
        UWORD op, possible;
        ULONG source;
        struct FPUTransResult result;
    } cases[] =
    {
        {TRANS_ETOX,   0x5A00, 0, {{0x3FFF, UINT64_C(0x8000000000000000)}, 0}},
        {TRANS_ETOXM1, 0x5A00, 0, {{0, 0}, 0x04000000}},
        {TRANS_TENTOX, 0x5A00, 0, {{0x3FFF, UINT64_C(0x8000000000000000)}, 0}},
        {TRANS_LOGN,   0x6600, 1, {{0, 0}, 0x04000000}},
        {TRANS_LOG10,  0x6600, 1, {{0, 0}, 0x04000000}},
        {TRANS_LOGNP1, 0x6E00, 0, {{0, 0}, 0x04000000}}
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
        put32(&m, L_DATA, cases[i].source);
        for (unsigned enable = 0x0200; enable <= 0x4000; enable <<= 1)
        {
            const struct M68KEngFPUStep prefetched =
            {
                .size_of = sizeof(prefetched), .pc = L_ENTRY, .opcode = 0xF218,
                .extension = 0x4080 | cases[i].op, .a = {[0] = L_DATA},
                .sr = 0x271F, .next_pc = 0xBADC0FFE
            };
            struct M68KEngFPUStep step;
            struct M68KEngFPUState want = fpu_reset;

            want.fpcr = enable;
            want.fpsr = 0x0F35FF10;
            want.fpiar = 0x12345678;
            CHECK(ops->fpu_set_state(m.c, &want) == M68KENG_OK);
            memcpy(&step, &prefetched, sizeof(step));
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
                want.fp_sign_exp[1] = cases[i].result.bits.se;
                want.fp_significand[1] = cases[i].result.bits.sig;
                want.fpsr = 0x00350010 | cases[i].result.fpsr;
                want.fpiar = L_ENTRY;
            }
            expect_fpu(m.c, &want);
        }
    }
    m_close(&m);
}
