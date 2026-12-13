/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    Check FP arithmetic through the real run and instruction-step entries.
*/

#include <inttypes.h>

static const char *fpu_arith_vectors_path;

static void check_fpu_arith_vectors(unsigned count, ULONG accrued)
{
    FILE *input = fopen(fpu_arith_vectors_path, "r");
    struct M m;
    unsigned rows = 0;
    int fields;

    CHECK(input != NULL);
    if (!input)
        return;
    if (!m_open(&m, MIB, 0, 0))
    {
        CHECK(0);
        m_close(&m);
        fclose(input);
        return;
    }
    CHECK((ops->caps & M68KENG_CAP_BASE) != 0);
    m68kjit_test_enable_fpu(m.d);
    set(m.c, M68KENG_REG_SR, 0x271F);
    for (;;)
    {
        char name[64];
        unsigned fpcr, ext, dst_se, src_se, result_se, fpsr, cos_se = 0;
        uint64_t dst, src, result, cos_sig = 0;
        struct M68KEngFPUState want = fpu_reset;
        struct M68KEngExit x;
        unsigned before = failures;

        fields = fscanf(input, "%63s %x %x %x %" SCNx64 " %x %" SCNx64
                        " %x %" SCNx64 " %x", name, &fpcr, &ext, &dst_se, &dst,
                        &src_se, &src, &result_se, &result, &fpsr);
        if (fields != 10)
            break;
        if ((ext & 0x78) == 0x30)
        {
            char tail[64];

            if (!fgets(tail, sizeof(tail), input) ||
                sscanf(tail, "%x %" SCNx64, &cos_se, &cos_sig) != 2)
                break;
        }
        rows++;
        want.fpcr = fpcr;
        want.fpsr = 0x0F35FF00 | accrued;
        want.fpiar = 0x12345678;
        want.fp_sign_exp[0] = (UWORD)src_se;
        want.fp_significand[0] = src;
        want.fp_sign_exp[1] = (UWORD)dst_se;
        want.fp_significand[1] = dst;
        want.fp_sign_exp[7] = 0xC002;
        want.fp_significand[7] = UINT64_C(0xB000000000000800);
        CHECK(ops->fpu_set_state(m.c, &want) == M68KENG_OK);
        x = one(&m, (const UWORD[]){0xF200, (UWORD)ext}, 2, 1);
        CHECK(x.reason == M68KENG_STOP_BUDGET && x.retired == 1 && x.pc == L_ENTRY + 4);
        CHECK(reg(m.c, M68KENG_REG_SR) == 0x271F && m.h.nlog == 0);
        if ((ext & 0x78) == 0x30)
        {
            want.fp_sign_exp[ext & 7] = (UWORD)cos_se;
            want.fp_significand[ext & 7] = cos_sig;
        }
        want.fp_sign_exp[1] = (UWORD)result_se;
        want.fp_significand[1] = result;
        want.fpsr = fpsr;
        want.fpiar = L_ENTRY;
        expect_fpu(m.c, &want);
        if (before != failures)
            printf("  vector: %s\n", name);
    }
    CHECK(fields == EOF && !ferror(input) && rows == count);
    printf("  %u reference vectors\n", rows);
    fclose(input);
    m_close(&m);
}

static void t_fpu_arith_vectors(void)
{
    check_fpu_arith_vectors(5360, 0x10);
}

static void t_fpu_muldiv_vectors(void)
{
    check_fpu_arith_vectors(4063, 0);
}

struct FPUArithEA
{
    UWORD code, result_exp;
    UQUAD result_sig;
    ULONG fpsr;
};

static void check_fpu_arith_ea(const struct FPUArithEA *ops_ea, unsigned count)
{
    enum { SOURCE = L_ENTRY + 0x181, POINTER = L_ENTRY + 0x1C0, PC_BASE = L_ENTRY + 4 };
    /* Each legal numeric source format encodes -2. */
    static const struct
    {
        unsigned format, size;
        ULONG dn;
        UWORD data[6];
    } formats[] =
    {
        {0, 4, 0xFFFFFFFE, {0xFFFF, 0xFFFE}},
        {1, 4, 0xC0000000, {0xC000, 0}},
        {2, 12, 0, {0xC000, 0xBEEF, 0x8000, 0, 0, 0}},
        {4, 2, 0xBEEFFFFE, {0xFFFE}},
        {5, 8, 0, {0xC000, 0, 0, 0}},
        {6, 1, 0xCAFE00FE, {0xBEFE}}
    };
    static const struct
    {
        UWORD opcode, ext[3];
        unsigned n;
        ULONG a0, d1, pointer_value;
    } ea[] =
    {
        {0xF200, {0}, 0, SOURCE, 0, 0},                            /* D0 */
        {0xF210, {0}, 0, SOURCE, 0, 0},                            /* (A0) */
        {0xF218, {0}, 0, SOURCE, 0, 0},                            /* (A0)+ */
        {0xF220, {0}, 0, SOURCE, 0, 0},                            /* -(A0) */
        {0xF228, {0xFFFE}, 1, SOURCE + 2, 0, 0},                    /* (-2,A0) */
        {0xF230, {0x1AFE}, 1, SOURCE - 4, 3, 0},                   /* (-2,A0,D1.L*2) */
        {0xF230, {0x1920, 4}, 2, SOURCE - 7, 3, 0},                /* full index */
        {0xF230, {0x1B22, 4, 6}, 3, POINTER - 10, 3, SOURCE - 6}, /* preindexed */
        {0xF230, {0x1B26, 4, 6}, 3, POINTER - 4, 3, SOURCE - 12}, /* postindexed */
        {0xF238, {SOURCE}, 1, 0, 0, 0},                            /* absolute word */
        {0xF239, {0, SOURCE}, 2, 0, 0, 0},                         /* absolute long */
        {0xF23A, {SOURCE - PC_BASE}, 1, 0, 0, 0},                  /* d16(PC) */
        {0xF23B, {0x1AFF}, 1, 0, (SOURCE - PC_BASE + 1) / 2, 0},   /* brief PC index */
        {0xF23B, {0x1920, SOURCE - PC_BASE - 3}, 2, 0, 3, 0},      /* full PC index */
        {0xF23B, {0x1922, POINTER - PC_BASE - 3, 6}, 3, 0, 3, SOURCE - 6},
        {0xF23C, {0}, 0, 0, 0, 0},                                /* immediate */
        {0xF21F, {0}, 0, 0, 0, 0},                                /* (A7)+ */
        {0xF227, {0}, 0, 0, 0, 0}                                 /* -(A7) */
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
    for (unsigned f = 0; f < sizeof(formats) / sizeof(*formats); f++)
    {
        unsigned size = formats[f].size;
        unsigned ndata = (size + 1) / 2;

        for (unsigned i = 0; i < ndata; i++)
            put16(&m, SOURCE + 2 * i, formats[f].data[i]);
        if (size == 1)
            m.h.mem[SOURCE] = (UBYTE)formats[f].data[0];
        for (unsigned a = 0; a < sizeof(ea) / sizeof(*ea); a++)
        {
            unsigned mode = (ea[a].opcode >> 3) & 7, r = ea[a].opcode & 7;
            unsigned stride = r == 7 && size == 1 ? 2 : size;
            ULONG ar = r == 7 ? SOURCE : ea[a].a0;
            ULONG want_ar = ar;
            unsigned n = 2 + ea[a].n;
            UWORD program[8] = {ea[a].opcode, 0};

            if (!mode && size > 4)
                continue;  /* Dn cannot encode .D or .X. */
            if (mode == 3)
                want_ar += stride;
            if (mode == 4)
                ar += stride;
            if (ea[a].pointer_value)
                put32(&m, POINTER, ea[a].pointer_value);
            memcpy(program + 2, ea[a].ext, ea[a].n * sizeof(UWORD));
            if ((ea[a].opcode & 0x3F) == 0x3C)
            {
                memcpy(program + 2, formats[f].data, ndata * sizeof(UWORD));
                n += ndata;
            }
            for (unsigned o = 0; o < count; o++)
            {
                struct M68KEngFPUState want = fpu_reset;
                struct M68KEngFPUState initial;
                struct M68KEngFPUStep step =
                {
                    .size_of = sizeof(step), .pc = L_ENTRY, .opcode = program[0],
                    .next_pc = 0xDEADBEEF, .sr = 0x271F
                };
                struct M68KEngExit x;
                unsigned before = failures;

                program[1] = 0x4000 | formats[f].format << 10 | ops_ea[o].code;
                if (ops_ea[o].code != 0x3A)
                    program[1] |= 0x80;
                want.fp_sign_exp[1] = 0x4000;
                want.fp_significand[1] = UINT64_C(0xC000000000000000);
                want.fpsr = 0x0F35FF10;
                initial = want;
                CHECK(ops->fpu_set_state(m.c, &initial) == M68KENG_OK);
                set(m.c, R_A(r), ar);
                set(m.c, R_D(0), formats[f].dn);
                set(m.c, R_D(1), ea[a].d1);
                x = one(&m, program, n, 1);
                CHECK(x.reason == M68KENG_STOP_BUDGET && x.retired == 1 && x.pc == L_ENTRY + 2 * n);
                CHECK(reg(m.c, R_A(r)) == want_ar && reg(m.c, R_D(0)) == formats[f].dn);
                CHECK(reg(m.c, M68KENG_REG_SR) == 0x271F && m.h.nlog == 0);
                want.fpsr = 0x10 | ops_ea[o].fpsr;
                want.fpiar = L_ENTRY;
                want.fp_sign_exp[1] = ops_ea[o].result_exp;
                want.fp_significand[1] = ops_ea[o].result_sig;
                expect_fpu(m.c, &want);

                CHECK(ops->fpu_set_state(m.c, &initial) == M68KENG_OK);
                step.extension = program[1];
                step.a[r] = ar;
                step.d[0] = formats[f].dn;
                step.d[1] = ea[a].d1;
                CHECK(ops->fpu_step(m.c, &step) == M68KENG_OK);
                CHECK(step.next_pc == L_ENTRY + 2 * n && step.a[r] == want_ar);
                CHECK(step.d[0] == formats[f].dn && step.d[1] == ea[a].d1 && step.sr == 0x271F);
                CHECK(m.h.nlog == 0 && reg(m.c, M68KENG_REG_PC) == L_ENTRY + 2 * n);
                expect_fpu(m.c, &want);
                if (before != failures)
                    printf("  format %u, EA %u, operation $%02x\n", formats[f].format, a,
                           (unsigned)ops_ea[o].code);
            }
        }
    }
    m_close(&m);
}

static void t_fpu_arith_ea(void)
{
    static const struct FPUArithEA cases[] =
    {
        {0x22, 0x3FFF, UINT64_C(0x8000000000000000), 0x00350000}, /* 3 + -2 = 1 */
        {0x6C, 0x4001, UINT64_C(0xA000000000000000), 0x00350000}, /* 3 - -2 = 5 */
        {0x5C, 0x4000, UINT64_C(0x8000000000000000), 0x00350000}, /* abs(-2) = 2 */
        {0x5A, 0x4000, UINT64_C(0x8000000000000000), 0x00350000}, /* -(-2) = 2 */
        {0x38, 0x4000, UINT64_C(0xC000000000000000), 0x00350000}, /* 3 > -2 */
        {0x3A, 0x4000, UINT64_C(0xC000000000000000), 0x08350000}
    };

    check_fpu_arith_ea(cases, sizeof(cases) / sizeof(*cases));
}

static void t_fpu_muldiv_ea(void)
{
    static const struct FPUArithEA cases[] =
    {
        {0x23, 0xC001, UINT64_C(0xC000000000000000), 0x08350000}, /* 3 * -2 = -6 */
        {0x64, 0xBFFF, UINT64_C(0xC000000000000000), 0x08350000}, /* 3 / -2 = -1.5 */
        {0x41, 0x7FFF, UINT64_MAX, 0x01352080}                  /* sqrt(-2) */
    };

    check_fpu_arith_ea(cases, sizeof(cases) / sizeof(*cases));
}

static void t_fpu_arith_boundaries(void)
{
    const ULONG host_pc = L_PROBE - 36;
    const UWORD program[] =
    {
        0xF200, 0x00A2,                                      /* FADD.X FP0,FP1 */
        0x4EB9, (UWORD)(host_pc >> 16), (UWORD)host_pc,        /* JSR host callback */
        0xF210, 0x6880                                       /* FMOVE.X FP1,(A0) */
    };
    const UWORD host_load[] = {0xF218, 0x48A2};                /* FADD.X (A0)+,FP1 */
    struct M68KEngFPUState want = fpu_reset;
    struct M68KEngExit x;
    struct M m;
    unsigned calls = snap_calls;
    ULONG source = L_DATA - 3;

    if (!m_open(&m, MIB, 0, 0))
    {
        CHECK(0);
        m_close(&m);
        return;
    }
    m68kjit_test_enable_fpu(m.d);
    set(m.c, R_A(0), L_DATA + 0x100);
    set(m.c, R_A(7), L_STACK);
    want.fp_sign_exp[0] = 0x3FC3; /* 2^-60 */
    want.fp_sign_exp[1] = 0x3FFF; /* 1 */
    want.fp_significand[0] = want.fp_significand[1] = UINT64_C(0x8000000000000000);
    CHECK(ops->fpu_set_state(m.c, &want) == M68KENG_OK);
    x = one(&m, program, sizeof(program) / sizeof(*program), 1);
    CHECK(x.reason == M68KENG_STOP_BUDGET && x.retired == 1 && x.pc == L_ENTRY + 4);
    want.fp_significand[1] = UINT64_C(0x8000000000000008);
    want.fpiar = L_ENTRY;
    expect_fpu(m.c, &want);
    x = run_to(&m, m.c, 2);
    CHECK(snap_calls == calls + 1 && ended(&x) && x.pc == L_ENTRY + sizeof(program));
    CHECK(get32(&m, L_DATA + 0x100) == 0x3FFF0000 && get32(&m, L_DATA + 0x104) == 0x80000000 &&
          get32(&m, L_DATA + 0x108) == 8);
    want.fpiar = L_ENTRY + 10;
    expect_fpu(m.c, &want);

    /* An odd extended operand spans both sides of a page and a host range. */
    add_range(&m.h, source + 2, source + 5, M68KENG_RANGE_READ_HOST);
    m.h.map.generation++;
    put32(&m, source, 0x3FC3BEEF);
    put32(&m, source + 4, 0x80000000);
    put32(&m, source + 8, 0);
    set(m.c, R_A(0), source);
    x = one(&m, host_load, 2, 1);
    CHECK(x.reason == M68KENG_STOP_BUDGET && x.retired == 1 && x.pc == L_ENTRY + 4);
    CHECK(m.h.nlog == 2 && logged(&m.h, 0, 0, source + 2, 2) &&
          logged(&m.h, 1, 0, source + 4, 2) && reg(m.c, R_A(0)) == source + 12);
    want.fp_significand[1] += 8;
    want.fpiar = L_ENTRY;
    expect_fpu(m.c, &want);

    m.h.stop_addr = source + 4;
    m.h.stop_armed = 1;
    set(m.c, R_A(0), source);
    x = one(&m, host_load, 2, 1);
    CHECK(x.reason == M68KENG_STOP_HOST && !x.retired && x.pc == L_ENTRY);
    CHECK(m.h.nlog == 2 && reg(m.c, R_A(0)) == source);
    expect_fpu(m.c, &want);
    m_close(&m);
}

struct FPUArithDecline
{
    unsigned fpcr, op, src_exp, dst_exp;
    UQUAD src_sig, dst_sig;
};

static void check_fpu_arith_decline(struct M *m, const struct FPUArithDecline *cases, unsigned count)
{
    for (unsigned i = 0; i < count; i++)
    {
        const UWORD code[] = {0xF218, (UWORD)(0x4800 | cases[i].op)};
        struct M68KEngFPUStep step =
        {
            .size_of = sizeof(step), .pc = L_ENTRY, .opcode = code[0], .extension = code[1],
            .next_pc = 0xBADC0FFE, .a = {[0] = L_DATA}, .sr = 0x271F
        };
        struct M68KEngFPUStep before;
        struct M68KEngFPUState want = fpu_reset;

        want.fpcr = cases[i].fpcr;
        want.fpsr = 0x0A35BC10;
        want.fpiar = 0x12345678;
        want.fp_sign_exp[1] = cases[i].dst_exp;
        want.fp_significand[1] = cases[i].dst_sig;
        put32(m, L_DATA, cases[i].src_exp << 16 | 0xABCD);
        put32(m, L_DATA + 4, (ULONG)(cases[i].src_sig >> 32));
        put32(m, L_DATA + 8, (ULONG)cases[i].src_sig);
        CHECK(ops->fpu_set_state(m->c, &want) == M68KENG_OK);
        memcpy(&before, &step, sizeof(step));
        CHECK(ops->fpu_step(m->c, &step) == M68KENG_ERR_UNSUPPORTED);
        CHECK(!memcmp(&step, &before, sizeof(step)) && m->h.nlog == 0);
        expect_fpu(m->c, &want);
    }
}

static void t_fpu_arith_decline(void)
{
    static const struct FPUArithDecline cases[] =
    {
        {0x2000, 0xA2, 0xFFFF, 0x7FFF, 0, 0},                     /* inf + -inf */
        {0x2000, 0xA8, 0x7FFF, 0x7FFF, 0, 0},                     /* inf - inf */
        {0x4000, 0xB8, 0xFFFF, 0x3FFF, 1, UINT64_C(1) << 63},     /* FCMP sNaN */
        {0x4000, 0x3A, 0x7FFF, 0x3FFF, 1, UINT64_C(1) << 63},     /* FTST sNaN */
        {0x0200, 0xE2, 0x3FE7, 0x3FFF, UINT64_C(1) << 63, UINT64_C(1) << 63},
        {0x1000, 0xA2, 0x7FFE, 0x7FFE, UINT64_C(1) << 63, UINT64_C(1) << 63},
        {0x0800, 0xE2, 0x3F6A, 0, UINT64_C(1) << 63, 0}            /* exact subnormal */
    };
    static const UWORD invalid[][2] =
    {
        {0xF210, 0x4CA2}, /* Packed input. */
        {0xF208, 0x40A2}, /* An direct. */
        {0xF200, 0x48A2}, /* .X from Dn. */
        {0xF200, 0x00BA}, /* FTST with nonzero reserved destination field. */
        {0xF200, 0x00C2}  /* Reserved operation. */
    };
    struct M m;

    if (!m_open(&m, MIB, 0, 0))
    {
        CHECK(0);
        m_close(&m);
        return;
    }
    m68kjit_test_enable_fpu(m.d);
    check_fpu_arith_decline(&m, cases, sizeof(cases) / sizeof(*cases));
    {
        struct M68KEngFPUState want = fpu_reset;
        const UWORD code[] = {0xF218, 0x48A2};
        struct M68KEngExit x;

        for (unsigned i = 0; i < sizeof(invalid) / sizeof(*invalid); i++)
        {
            CHECK(ops->fpu_set_state(m.c, &want) == M68KENG_OK);
            x = one(&m, invalid[i], 2, 1);
            CHECK(x.reason == M68KENG_STOP_EXCEPTION && x.vector == 11 && !x.retired);
            CHECK(m.h.nlog == 0);
            expect_fpu(m.c, &want);
        }
        want.fpcr = 0x2000;
        CHECK(ops->fpu_set_state(m.c, &want) == M68KENG_OK);
        put32(&m, L_DATA, 0x3FFF0000);
        put32(&m, L_DATA + 4, 0x80000000);
        put32(&m, L_DATA + 8, 0);
        add_range(&m.h, L_DATA + 4, L_DATA + 6, M68KENG_RANGE_READ_HOST);
        m.h.map.generation++;
        set(m.c, R_A(0), L_DATA);
        x = one(&m, code, 2, 1);
        CHECK(x.reason == M68KENG_STOP_BUDGET && x.retired == 1);
        CHECK(m.h.nlog == 1 && logged(&m.h, 0, 0, L_DATA + 4, 2));
        CHECK(reg(m.c, R_A(0)) == L_DATA + 12);
        want.fp_sign_exp[1] = 0x3FFF;
        want.fp_significand[1] = UINT64_C(1) << 63;
        want.fpiar = L_ENTRY;
        expect_fpu(m.c, &want);
    }
    {
        const UWORD immediate[] = {0xF23C, 0x48A2, 0x3FFF, 0, 0x8000, 0, 0, 0};
        struct M68KEngExit x;

        /* Replace the data range so this case has its own fetch map. */
        m.h.map.num_ranges = 0;
        add_range(&m.h, L_ENTRY + 14, L_ENTRY + 16, M68KENG_RANGE_READ_HOST);
        m.h.map.generation++;
        CHECK(ops->fpu_set_state(m.c, &fpu_reset) == M68KENG_OK);
        x = one(&m, immediate, sizeof(immediate) / sizeof(*immediate), 1);
        CHECK(x.reason == M68KENG_STOP_EXCEPTION && x.vector == 11 && !x.retired && x.pc == L_ENTRY);
        CHECK(m.h.nlog == 0);
        expect_fpu(m.c, &fpu_reset);
    }
    m_close(&m);
}

static void t_fpu_muldiv_decline(void)
{
    static const struct FPUArithDecline cases[] =
    {
        {0x0400, 0xA0, 0x8000, 0x3FFF, 0, UINT64_C(1) << 63},    /* 1 / -0 */
        {0x2000, 0xE4, 0, 0, 0, 0},                             /* 0 / 0 */
        {0x2000, 0xA0, 0x7FFF, 0x7FFF, 0, 0},                    /* inf / inf */
        {0x2000, 0xE3, 0x7FFF, 0, 0, 0},                         /* 0 * inf */
        {0x2000, 0xC5, 0xBFFF, 0, UINT64_C(1) << 63, 0},         /* sqrt(-1) */
        {0x4000, 0xA3, 0x7FFF, 0x3FFF, 1, UINT64_C(1) << 63},    /* 1 * sNaN */
        {0x0200, 0x84, 0x4000, 0, UINT64_C(1) << 63, 0},         /* sqrt(2) */
        {0x1000, 0xE7, 0x4400, 0x3FFF, UINT64_C(1) << 63, UINT64_C(1) << 63},
        {0x0800, 0xE3, 0x3FFE, 0x3F6B, UINT64_C(1) << 63, UINT64_C(1) << 63} /* Exact subnormal */
    };
    const UWORD code[] = {0xF218, 0x48A3};
    struct M68KEngFPUState want = fpu_reset;
    struct M68KEngExit x;
    struct M m;

    if (!m_open(&m, MIB, 0, 0))
    {
        CHECK(0);
        m_close(&m);
        return;
    }
    m68kjit_test_enable_fpu(m.d);
    check_fpu_arith_decline(&m, cases, sizeof(cases) / sizeof(*cases));
    add_range(&m.h, L_DATA + 4, L_DATA + 6, M68KENG_RANGE_READ_HOST);
    m.h.map.generation++;
    check_fpu_arith_decline(&m, cases, sizeof(cases) / sizeof(*cases));

    /* A routed operand still executes when the only enabled exception
       is divide by zero and the operation is multiply. */
    want.fpcr = 0x0400;
    want.fpsr = 0x0F35FF10;
    want.fp_sign_exp[1] = 0x4000;
    want.fp_significand[1] = UINT64_C(1) << 63;
    CHECK(ops->fpu_set_state(m.c, &want) == M68KENG_OK);
    put32(&m, L_DATA, 0xC001ABCD);
    put32(&m, L_DATA + 4, 0x80000000);
    put32(&m, L_DATA + 8, 0);
    set(m.c, R_A(0), L_DATA);
    x = one(&m, code, 2, 1);
    CHECK(x.reason == M68KENG_STOP_BUDGET && x.retired == 1 && x.pc == L_ENTRY + 4);
    CHECK(m.h.nlog == 1 && logged(&m.h, 0, 0, L_DATA + 4, 2));
    CHECK(reg(m.c, R_A(0)) == L_DATA + 12);
    want.fp_sign_exp[1] = 0xC002;
    want.fpsr = 0x08350010;
    want.fpiar = L_ENTRY;
    expect_fpu(m.c, &want);
    m_close(&m);
}
