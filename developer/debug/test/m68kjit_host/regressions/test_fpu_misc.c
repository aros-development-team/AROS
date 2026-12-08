/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.
    Author: Michele Dipace (@kaffeine1)

    Check integer rounding, single-significand arithmetic and FPSP declines.
*/

static void t_fpu_misc_vectors(void)
{
    check_fpu_arith_vectors(3708, 0);
}

static void t_fpu_misc_ea(void)
{
    static const struct FPUArithEA cases[] =
    {
        {0x01, 0xC000, UINT64_C(0x8000000000000000), 0x08000000}, /* FINT(-2) */
        {0x03, 0xC000, UINT64_C(0x8000000000000000), 0x08000000}, /* FINTRZ(-2) */
        {0x24, 0xBFFF, UINT64_C(0xC000000000000000), 0x08000000}, /* 3 / -2 = -1.5 */
        {0x27, 0xC001, UINT64_C(0xC000000000000000), 0x08000000}, /* 3 * -2 = -6 */
        {0x11, 0x3FFD, UINT64_C(0x8000000000000000), 0},          /* 2^-2 = 0.25 */
        {0x16, 0x7FFF, UINT64_MAX, 0x01002080}                  /* log2(-2) */
    };

    check_fpu_arith_ea(cases, sizeof(cases) / sizeof(*cases));
}

static void t_fpu_misc_exceptions(void)
{
    static const struct FPUArithDecline cases[] =
    {
        {0x0200, 0x81, 0x3FFF, 0, UINT64_C(0xC000000000000000), 0}, /* FINT inexact */
        {0x4000, 0x83, 0xFFFF, 0, 0x42, 0},                       /* FINTRZ sNaN */
        {0x0400, 0xA4, 0x8000, 0x3FFF, 0, UINT64_C(1) << 63},    /* FSGLDIV by -0 */
        {0x2000, 0xA7, 0x7FFF, 0, 0, 0},                         /* FSGLMUL inf * 0 */
        {0x1000, 0xA7, 0x4000, 0x7FFE, UINT64_C(1) << 63, UINT64_C(1) << 63},
        {0x0800, 0xA4, 0x4000, 0, UINT64_C(1) << 63, UINT64_C(1) << 63}
    };
    const UWORD program[] = {0xF218, 0x4883}; /* FINTRZ.X (A0)+,FP1 */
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
    add_range(&m.h, L_DATA, L_DATA + 12, M68KENG_RANGE_READ_HOST);
    m.h.map.generation++;

    /* Overflow is irrelevant to FINTRZ. It may read this routed operand
       and complete with masked inexact. The next opcode is one()'s A-line. */
    want.fpcr = 0x10A0; /* OVFL enabled, double precision, round down. */
    want.fpsr = 0x0635FF10;
    CHECK(ops->fpu_set_state(m.c, &want) == M68KENG_OK);
    put32(&m, L_DATA, 0xBFFFABCD);
    put32(&m, L_DATA + 4, 0xE0000000);
    put32(&m, L_DATA + 8, 0);
    set(m.c, R_A(0), L_DATA);
    x = one(&m, program, 2, 2);
    CHECK(x.reason == M68KENG_STOP_ALINE && x.retired == 1 && x.pc == L_ENTRY + 4);
    CHECK(reg(m.c, R_A(0)) == L_DATA + 12 && m.h.nlog == 6);
    for (unsigned i = 0; i < 6; i++)
        CHECK(logged(&m.h, i, 0, L_DATA + 2 * i, 2));
    want.fp_sign_exp[1] = 0xBFFF;
    want.fp_significand[1] = UINT64_C(1) << 63;
    want.fpsr = 0x08350218;
    want.fpiar = L_ENTRY;
    expect_fpu(m.c, &want);

    want.fpcr |= 0x0200;
    CHECK(ops->fpu_set_state(m.c, &want) == M68KENG_OK);
    set(m.c, R_A(0), L_DATA);
    x = one(&m, program, 2, 2);
    CHECK(x.reason == M68KENG_STOP_EXCEPTION && x.vector == 49 && x.retired == 1 && x.pc == L_ENTRY);
    CHECK(x.address == L_ENTRY + 4);
    CHECK(reg(m.c, R_A(0)) == L_DATA + 12 && m.h.nlog == 6);
    for (unsigned i = 0; i < 6; i++)
        CHECK(logged(&m.h, i, 0, L_DATA + 2 * i, 2));
    expect_fpu(m.c, &want);
    m_close(&m);
}

static void check_fpu_fpsp_decline(struct M *m, const UWORD *code, unsigned n,
                                  const struct M68KEngFPUState *want)
{
    struct M68KEngFPUStep step =
    {
        .size_of = sizeof(step), .pc = L_ENTRY, .opcode = code[0], .extension = code[1],
        .next_pc = 0xBADC0FFE, .d = {0xFEDCBA98}, .a = {[0] = L_DATA}, .sr = 0x271F
    };
    struct M68KEngFPUStep before;
    struct M68KEngExit x = one(m, code, n, 2);

    CHECK(x.reason == M68KENG_STOP_UNSUPPORTED && !x.vector && !x.retired);
    CHECK(x.pc == L_ENTRY && x.opcode == code[0] && strstr(x.text, "requires FPSP"));
    CHECK(reg(m->c, M68KENG_REG_PC) == L_ENTRY && reg(m->c, M68KENG_REG_SR) == 0x271F);
    CHECK(reg(m->c, R_D(0)) == 0xFEDCBA98 && reg(m->c, R_A(0)) == L_DATA && !m->h.nlog);
    expect_fpu(m->c, want);

    memcpy(&before, &step, sizeof(step));
    CHECK(ops->fpu_step(m->c, &step) == M68KENG_ERR_UNSUPPORTED);
    CHECK(!memcmp(&step, &before, sizeof(step)) && !m->h.nlog);
    expect_fpu(m->c, want);
}

static void t_fpu_misc_fpsp(void)
{
    const UWORD movecr[] = {0xF200, 0x5C81}; /* Reserved FMOVECR selector. */
    static const UWORD operations[] = {0x1E, 0x1F, 0x21, 0x25, 0x26};
    static const struct
    {
        UWORD opcode, extension, extras[3];
        unsigned count;
    } forms[] =
    {
        {0xF200, 0x0080, {0}, 2},           /* FP0,FP1 */
        {0xF218, 0x4880, {0}, 2},           /* .X (A0)+,FP1 */
        {0xF230, 0x4880, {0x1922, 0, 0}, 5} /* .X ([0,A0,D1.L],0),FP1 */
    };
    struct M68KEngFPUState want = fpu_reset;
    struct M68KEngExit x;
    struct M m;

    if (!m_open(&m, MIB, 0, 0))
    {
        CHECK(0);
        m_close(&m);
        return;
    }
    add_range(&m.h, L_DATA, L_DATA + 12, M68KENG_RANGE_READ_HOST | M68KENG_RANGE_WRITE_HOST);
    m.h.map.generation++;
    x = one(&m, movecr, 2, 1);
    CHECK(x.reason == M68KENG_STOP_EXCEPTION && x.vector == 11 && !x.retired && x.pc == L_ENTRY);
    m68kjit_test_enable_fpu(m.d);
    want.fpcr = 0x2070;
    want.fpsr = 0x0A35BC10;
    want.fpiar = 0x12345678;
    want.fp_sign_exp[1] = 0x4002;
    want.fp_significand[1] = UINT64_C(0xBBAA554433221100);
    CHECK(ops->fpu_set_state(m.c, &want) == M68KENG_OK);
    memset(m.h.mem + L_DATA, 0xA5, 12);
    set(m.c, R_A(0), L_DATA);
    set(m.c, R_D(0), 0xFEDCBA98);
    set(m.c, R_D(1), 0);
    set(m.c, M68KENG_REG_SR, 0x271F);

    check_fpu_fpsp_decline(&m, movecr, 2, &want);
    for (unsigned i = 0; i < sizeof(operations) / sizeof(*operations); i++)
    {
        for (unsigned f = 0; f < sizeof(forms) / sizeof(*forms); f++)
        {
            UWORD code[5] = {forms[f].opcode, forms[f].extension | operations[i]};

            memcpy(code + 2, forms[f].extras, sizeof(forms[f].extras));
            check_fpu_fpsp_decline(&m, code, forms[f].count, &want);
        }
    }
    for (unsigned i = 0; i < 12; i++)
        CHECK(m.h.mem[L_DATA + i] == 0xA5);

    x = one(&m, (const UWORD[]){0xF200, 0x489F}, 2, 1); /* .X from D0 is reserved. */
    CHECK(x.reason == M68KENG_STOP_EXCEPTION && x.vector == 11 && !x.retired);
    CHECK(x.pc == L_ENTRY && !strstr(x.text, "requires FPSP") && !m.h.nlog);

    /* A prefetched FMOVECR has no EA and observes enabled INEX2. */
    {
        struct M68KEngFPUStep step =
        {
            .size_of = sizeof(step), .pc = L_ENTRY, .opcode = 0xF200, .extension = 0x5C80,
            .next_pc = 0xBADC0FFE, .d = {0xFEDCBA98}, .a = {[0] = L_DATA}, .sr = 0x271F
        };
        struct M68KEngFPUStep before;

        memcpy(&before, &step, sizeof(step));
        want.fpcr = 0x0270; /* Single, round up, INEX2 enabled. */
        CHECK(ops->fpu_set_state(m.c, &want) == M68KENG_OK);
        CHECK(ops->fpu_step(m.c, &step) == M68KENG_ERR_UNSUPPORTED);
        CHECK(!memcmp(&step, &before, sizeof(step)) && !m.h.nlog);
        expect_fpu(m.c, &want);

        want.fpcr &= ~0x0200u;
        CHECK(ops->fpu_set_state(m.c, &want) == M68KENG_OK);
        CHECK(ops->fpu_step(m.c, &step) == M68KENG_OK);
        before.next_pc = L_ENTRY + 4;
        CHECK(!memcmp(&step, &before, sizeof(step)) && !m.h.nlog);
        want.fp_sign_exp[1] = 0x4000;
        want.fp_significand[1] = UINT64_C(0xC90FDB0000000000);
        want.fpsr = 0x00350218;
        want.fpiar = L_ENTRY;
        expect_fpu(m.c, &want);
    }
    m_close(&m);
}
