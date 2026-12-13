/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    Check the FPU software service through run and the prefetched step.
*/

static void t_fpu_misc_vectors(void)
{
    check_fpu_arith_vectors(9874, 0);
}

static void t_fpu_misc_ea(void)
{
    static const struct FPUArithEA cases[] =
    {
        {0x01, 0xC000, UINT64_C(0x8000000000000000), 0x08350000}, /* FINT(-2) */
        {0x03, 0xC000, UINT64_C(0x8000000000000000), 0x08350000}, /* FINTRZ(-2) */
        {0x24, 0xBFFF, UINT64_C(0xC000000000000000), 0x08350000}, /* 3 / -2 = -1.5 */
        {0x27, 0xC001, UINT64_C(0xC000000000000000), 0x08350000}, /* 3 * -2 = -6 */
        {0x11, 0x3FFD, UINT64_C(0x8000000000000000), 0x00350000},          /* 2^-2 = 0.25 */
        {0x16, 0x7FFF, UINT64_MAX, 0x01352080},                  /* log2(-2) */
        {0x1E, 0x3FFF, UINT64_C(0x8000000000000000), 0x00350000}, /* exponent of -2 */
        {0x1F, 0xBFFF, UINT64_C(0x8000000000000000), 0x08350000}, /* mantissa of -2 */
        {0x21, 0x3FFF, UINT64_C(0x8000000000000000), 0x00810000}, /* 3 - (-2)*(-1) */
        {0x25, 0xBFFF, UINT64_C(0x8000000000000000), 0x08820000}, /* 3 - (-2)*(-2) */
        {0x26, 0x3FFE, UINT64_C(0xC000000000000000), 0x00350000}  /* 3 * 2^-2 */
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
        {0x0800, 0xA4, 0x4000, 0, UINT64_C(1) << 63, UINT64_C(1) << 63},
        {0x2000, 0x9E, 0x7FFF, 0x3FFF, 0, UINT64_C(1) << 63},    /* FGETEXP infinity */
        {0x2000, 0xA1, 0x8000, 0x3FFF, 0, UINT64_C(1) << 63},    /* FMOD by -0 */
        {0x4000, 0xA5, 0xFFFF, 0x3FFF, 0x42, UINT64_C(1) << 63}, /* FREM sNaN */
        {0x1000, 0xA6, 0x400D, 0x0000, UINT64_C(1) << 63, UINT64_C(1) << 63}
    };
    static const struct
    {
        UWORD extension, result_exp;
        ULONG data[3], fpsr;
        UQUAD result_sig;
    } extracts[] =
    {
        {0x489E, 0xC000, {0x3FFDABCD, 0xA0000000, 0}, 0x08350010, UINT64_C(0x8000000000000000)},
        {0x489F, 0x3FFF, {0x3FFFABCD, 0x80000080, 0}, 0x00350010, UINT64_C(0x8000008000000000)}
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

    m.h.nlog = 0;
    check_fpu_arith_decline(&m, cases, sizeof(cases) / sizeof(*cases));

    /* Both extracts are exact in single precision. INEX2 is enabled
       and the postincrement operands must still be read through the host. */
    for (unsigned i = 0; i < sizeof(extracts) / sizeof(*extracts); i++)
    {
        const UWORD code[] = {0xF218, extracts[i].extension};
        struct M68KEngFPUStep step =
        {
            .size_of = sizeof(step), .pc = L_ENTRY, .opcode = code[0], .extension = code[1],
            .a = {[0] = L_DATA}, .sr = 0x271F
        };
        struct M68KEngFPUState initial = fpu_reset;

        initial.fpcr = 0x0240;
        initial.fpsr = 0x0635FF10;
        m.h.nlog = 0;
        CHECK(ops->fpu_set_state(m.c, &initial) == M68KENG_OK);
        for (unsigned word = 0; word < 3; word++)
            put32(&m, L_DATA + 4 * word, extracts[i].data[word]);
        set(m.c, R_A(0), L_DATA);
        x = one(&m, code, 2, 1);
        CHECK(x.reason == M68KENG_STOP_BUDGET && x.retired == 1 && x.pc == L_ENTRY + 4);
        CHECK(reg(m.c, R_A(0)) == L_DATA + 12 && m.h.nlog == 6);
        for (unsigned word = 0; word < 6; word++)
            CHECK(logged(&m.h, word, 0, L_DATA + 2 * word, 2));
        want = initial;
        want.fp_sign_exp[1] = extracts[i].result_exp;
        want.fp_significand[1] = extracts[i].result_sig;
        want.fpsr = extracts[i].fpsr;
        want.fpiar = L_ENTRY;
        expect_fpu(m.c, &want);

        m.h.nlog = 0;
        CHECK(ops->fpu_set_state(m.c, &initial) == M68KENG_OK);
        CHECK(ops->fpu_step(m.c, &step) == M68KENG_OK);
        CHECK(step.next_pc == L_ENTRY + 4 && step.a[0] == L_DATA + 12 && m.h.nlog == 6);
        for (unsigned word = 0; word < 6; word++)
            CHECK(logged(&m.h, word, 0, L_DATA + 2 * word, 2));
        expect_fpu(m.c, &want);
    }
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
    static const UWORD invalid[][2] =
    {
        {0xF200, 0x489F}, /* FGETMAN.X from D0 */
        {0xF218, 0x4CA6}  /* FSCALE.P (A0)+ */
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
    for (unsigned i = 0; i < 12; i++)
        CHECK(m.h.mem[L_DATA + i] == 0xA5);

    for (unsigned i = 0; i < sizeof(invalid) / sizeof(*invalid); i++)
    {
        struct M68KEngFPUStep step =
        {
            .size_of = sizeof(step), .pc = L_ENTRY, .opcode = invalid[i][0], .extension = invalid[i][1],
            .next_pc = 0xBADC0FFE, .a = {[0] = L_DATA}, .sr = 0x271F
        };
        struct M68KEngFPUStep before;

        x = one(&m, invalid[i], 2, 1);
        CHECK(x.reason == M68KENG_STOP_EXCEPTION && x.vector == 11 && !x.retired);
        CHECK(x.pc == L_ENTRY && !strstr(x.text, "requires FPSP") && !m.h.nlog);
        memcpy(&before, &step, sizeof(step));
        CHECK(ops->fpu_step(m.c, &step) == M68KENG_ERR_UNSUPPORTED);
        CHECK(!memcmp(&step, &before, sizeof(step)) && !m.h.nlog);
        expect_fpu(m.c, &want);
    }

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

struct FPUExactBits
{
    UWORD se;
    UQUAD sig;
};

struct FPUExactCase
{
    UWORD op, fpcr;
    struct FPUExactBits dst, src, result;
    ULONG fpsr;
};

static struct M68KEngFPUState fpu_exact_initial(const struct FPUExactCase *t)
{
    struct M68KEngFPUState initial = fpu_reset;

    initial.fpcr = t->fpcr;
    initial.fpsr = 0x0F35FF10;
    initial.fpiar = 0x12345678;
    initial.fp_sign_exp[0] = t->src.se;
    initial.fp_significand[0] = t->src.sig;
    initial.fp_sign_exp[1] = t->dst.se;
    initial.fp_significand[1] = t->dst.sig;
    initial.fp_sign_exp[7] = 0xC002;
    initial.fp_significand[7] = UINT64_C(0xB000000000000800);
    return initial;
}

static void check_fpu_exact_case(struct M *m, const struct FPUExactCase *t)
{
    const UWORD code[] = {0xF200, (UWORD)(0x0080 | t->op)};
    struct M68KEngFPUStep step =
    {
        .size_of = sizeof(step), .pc = L_ENTRY, .opcode = code[0], .extension = code[1],
        .next_pc = 0xBADC0FFE, .d = {0xFEDCBA98}, .a = {[0] = L_DATA}, .sr = 0x271F
    };
    struct M68KEngFPUState initial = fpu_exact_initial(t);
    struct M68KEngFPUState want = initial;
    struct M68KEngExit x;
    unsigned before = failures;

    want.fp_sign_exp[1] = t->result.se;
    want.fp_significand[1] = t->result.sig;
    want.fpsr = t->fpsr;
    want.fpiar = L_ENTRY;
    CHECK(ops->fpu_set_state(m->c, &initial) == M68KENG_OK);
    x = one(m, code, 2, 1);
    CHECK(x.reason == M68KENG_STOP_BUDGET && x.retired == 1 && x.pc == L_ENTRY + 4);
    CHECK(reg(m->c, M68KENG_REG_SR) == 0x271F && !m->h.nlog);
    expect_fpu(m->c, &want);

    CHECK(ops->fpu_set_state(m->c, &initial) == M68KENG_OK);
    CHECK(ops->fpu_step(m->c, &step) == M68KENG_OK);
    CHECK(step.next_pc == L_ENTRY + 4 && step.sr == 0x271F && !m->h.nlog);
    CHECK(step.d[0] == 0xFEDCBA98 && step.a[0] == L_DATA);
    expect_fpu(m->c, &want);
    if (before != failures)
        printf("  exact operation $%02x FPCR $%04x, source %04x:%016" PRIx64 "\n",
               (unsigned)t->op, (unsigned)t->fpcr, (unsigned)t->src.se, (uint64_t)t->src.sig);
}

static void t_fpu_misc_exact(void)
{
    static const struct FPUExactCase cases[] =
    {
        /* FTWOTOX and FLOG2 clear the integer bit of positive infinity. */
        {0x11, 0, {0}, {0x7FFF, 0x8000000000000000ULL}, {0x7FFF, 0}, 0x02350010},
        {0x16, 0, {0}, {0x7FFF, 0x8000000000000000ULL}, {0x7FFF, 0}, 0x02350010},

        /* Extract the normalized exponent or signed mantissa. */
        {0x1E, 0, {0}, {0xBFFD, 0xA000000000000000ULL}, {0xC000, 0x8000000000000000ULL}, 0x08350010},
        {0x1E, 0, {0}, {0x4002, 0xA000000000000000ULL}, {0x4000, 0xC000000000000000ULL}, 0x00350010},
        {0x1E, 0, {0}, {0}, {0}, 0x04350010},
        {0x1E, 0, {0}, {0x8000, 0}, {0x8000, 0}, 0x0C350010},
        {0x1E, 0, {0}, {0x0000, 1}, {0xC00D, 0x807C000000000000ULL}, 0x08350010},
        {0x1E, 0, {0}, {0xFFFF, 0x8000000000000000ULL}, {0x7FFF, UINT64_MAX}, 0x01352090},
        {0x1E, 0, {0}, {0xFFFF, 0x4000000000000042ULL}, {0xFFFF, 0x4000000000000042ULL}, 0x09350010},
        {0x1E, 0, {0}, {0x7FFF, 0x42}, {0x7FFF, 0x4000000000000042ULL}, 0x01354090},
        {0x1F, 0, {0}, {0xC002, 0xA000000000000000ULL}, {0xBFFF, 0xA000000000000000ULL}, 0x08350010},
        {0x1F, 0, {0}, {0}, {0}, 0x04350010},
        {0x1F, 0, {0}, {0x8000, 0}, {0x8000, 0}, 0x0C350010},
        {0x1F, 0, {0}, {0x8000, 3}, {0xBFFF, 0xC000000000000000ULL}, 0x08350010},
        {0x1F, 0, {0}, {0x7FFF, 0}, {0x7FFF, UINT64_MAX}, 0x01352090},
        {0x1F, 0, {0}, {0x7FFF, 0x42}, {0x7FFF, 0x4000000000000042ULL}, 0x01354090},
        {0x1F, 0x40, {0}, {0x3FFF, 0xFFFFFF8000000000ULL}, {0x3FFF, 0xFFFFFF8000000000ULL}, 0x00350010},

        /* Scaling chops the source, then rounds the adjusted destination. */
        {0x26, 0x70, {0x4000, 0xC000000000000000ULL}, {0xBFFF, 0xE000000000000000ULL},
         {0x3FFF, 0xC000000000000000ULL}, 0x00350010},
        {0x26, 0, {0x0000, 1}, {0x4004, 0xFC00000000000000ULL}, {0x0000, 0x8000000000000000ULL}, 0x00350010},
        {0x26, 0, {0x3FFF, 0x8000000000000000ULL}, {0x8000, 1}, {0x3FFF, 0x8000000000000000ULL}, 0x00350010},
        {0x26, 0, {0x8000, 0}, {0x400D, 0x8000000000000000ULL}, {0x8000, 0}, 0x0C350010},
        {0x26, 0, {0xFFFF, 0}, {0xC00D, 0x8000000000000000ULL}, {0xFFFF, 0}, 0x0A350010},
        {0x26, 0xB0, {0xFFFF, 0x8000000000000000ULL}, {0x3FFF, 0x8000000000000000ULL},
         {0xFFFF, 0}, 0x0A350010},
        {0x26, 0, {0x8000, 0}, {0xFFFF, 0}, {0x7FFF, UINT64_MAX}, 0x01352090},
        {0x26, 0, {0x7FFF, 0xC000000000000111ULL}, {0xFFFF, 0x222},
         {0x7FFF, 0xC000000000000111ULL}, 0x01354090},
        {0x26, 0, {0x0000, 0x8000000000000000ULL}, {0x400C, 0xFFFC000000000000ULL},
         {0x3FFF, 0x8000000000000000ULL}, 0x00350010},
        {0x26, 0, {0x0000, 0x8000000000000000ULL}, {0x400D, 0x8000000000000000ULL}, {0x7FFF, 0}, 0x02351258},
        {0x26, 0, {0x7FFE, 0x8000000000000000ULL}, {0xC00D, 0x8000000000000000ULL}, {0}, 0x04350A38},
        {0x26, 0x20, {0xBFFF, 0x8000000000000000ULL}, {0xFFFE, UINT64_MAX}, {0x8000, 1}, 0x08350A38},
        {0x26, 0, {0x8000, 0x8000000000000000ULL}, {0xBFFF, 0x8000000000000000ULL},
         {0x8000, 0x4000000000000000ULL}, 0x08350810},
        {0x26, 0x50, {0x407E, 0x8000000000000000ULL}, {0x3FFF, 0x8000000000000000ULL},
         {0x407E, 0xFFFFFF0000000000ULL}, 0x00351258},

        /* Single and double denormal results stay normalized in FP registers. */
        {0x26, 0x40, {0x3F81, 0x8000000000000000ULL}, {0xC003, 0xB800000000000000ULL},
         {0x3F6A, 0x8000000000000000ULL}, 0x00350810},
        {0x26, 0x80, {0x3C01, 0x8000000000000000ULL}, {0xC004, 0xD000000000000000ULL},
         {0x3BCD, 0x8000000000000000ULL}, 0x00350810},
        {0x21, 0x50, {0x3F81, 0x8000010000000000ULL}, {0xBF81, 0x8000000000000000ULL},
         {0x3F6A, 0x8000000000000000ULL}, 0x00810810},
        {0x21, 0xB0, {0x3C01, 0x8000000000000400ULL}, {0x3C01, 0x8000000000000000ULL},
         {0x3BCD, 0x8000000000000000ULL}, 0x00010A38},
        {0x25, 0x40, {0xBF81, 0x8000010000000000ULL}, {0x3F81, 0x8000000000000000ULL},
         {0xBF6A, 0x8000000000000000ULL}, 0x08810810},
        {0x25, 0xA0, {0x0000, 3}, {0x0000, 2},
         {0xBBCD, 0x8000000000000000ULL}, 0x08020A38},

        /* The quotient sign is independent of the remainder sign. */
        {0x21, 0, {0x4006, 0xFF00000000000000ULL}, {0x4000, 0x8000000000000000ULL},
         {0x3FFF, 0x8000000000000000ULL}, 0x007F0010},
        {0x25, 0, {0x4006, 0xFF00000000000000ULL}, {0x4000, 0x8000000000000000ULL},
         {0xBFFF, 0x8000000000000000ULL}, 0x08000010},
        {0x25, 0x30, {0x4001, 0xA000000000000000ULL}, {0x4000, 0x8000000000000000ULL},
         {0x3FFF, 0x8000000000000000ULL}, 0x00020010},
        {0x25, 0x10, {0xC001, 0xE000000000000000ULL}, {0x4000, 0x8000000000000000ULL},
         {0x3FFF, 0x8000000000000000ULL}, 0x00840010},
        {0x25, 0, {0x3FFF, 0x8000000000000000ULL}, {0xC000, 0x8000000000000000ULL},
         {0x3FFF, 0x8000000000000000ULL}, 0x00800010},
        {0x25, 0, {0x3FFF, 0xC000000000000000ULL}, {0x4000, 0x8000000000000000ULL},
         {0xBFFE, 0x8000000000000000ULL}, 0x08010010},
        {0x21, 0, {0xC007, 0x8000000000000000ULL}, {0x4000, 0x8000000000000000ULL},
         {0x8000, 0}, 0x0C800010},
        {0x21, 0, {0x7FFE, 0x8000000000000000ULL}, {0x4000, 0xC000000000000000ULL},
         {0x4000, 0x8000000000000000ULL}, 0x002A0010},
        {0x25, 0, {0x7FFE, 0x8000000000000000ULL}, {0x4000, 0xC000000000000000ULL},
         {0xBFFF, 0x8000000000000000ULL}, 0x082B0010},
        {0x21, 0, {0x0000, 3}, {0x0000, 2}, {0x0000, 1}, 0x00010810},
        {0x25, 0, {0x0000, 3}, {0x0000, 2}, {0x8000, 1}, 0x08020810},
        {0x21, 0, {0x8000, 0}, {0xFFFF, 0}, {0x8000, 0}, 0x0C000010},
        {0x25, 0, {0x4000, 0xC000000000000000ULL}, {0xFFFF, 0},
         {0x4000, 0xC000000000000000ULL}, 0x00800010},
        {0x25, 0x40, {0x40C7, 0x8000000000000000ULL}, {0x40C9, 0x8000000000000000ULL},
         {0x7FFF, 0}, 0x02001258},
        {0x21, 0, {0x3FFF, 0x8000000000000000ULL}, {0x8000, 0}, {0x7FFF, UINT64_MAX}, 0x01002090},
        {0x25, 0, {0x7FFF, 0}, {0x7FFF, 0}, {0x7FFF, UINT64_MAX}, 0x01002090},
        {0x21, 0, {0x7FFF, 0}, {0x3FFF, 0x8000000000000000ULL}, {0x7FFF, UINT64_MAX}, 0x01002090},
        {0x21, 0, {0xFFFF, 0x4000000000000042ULL}, {0xFFFF, 0},
         {0xFFFF, 0x4000000000000042ULL}, 0x09000010},
        {0x25, 0, {0x3FFF, 0x8000000000000000ULL}, {0xFFFF, 0x4000000000000042ULL},
         {0xFFFF, 0x4000000000000042ULL}, 0x09000010},
        {0x21, 0x6000, {0x3FFF, 0x8000000000000000ULL}, {0xFFFF, 0x4000000000000042ULL},
         {0xFFFF, 0x4000000000000042ULL}, 0x09000010},
        {0x25, 0x6000, {0x3FFF, 0x8000000000000000ULL}, {0xFFFF, 0x4000000000000042ULL},
         {0xFFFF, 0x4000000000000042ULL}, 0x09000010},
        {0x21, 0, {0x3FFF, 0x8000000000000000ULL}, {0xFFFF, 0x42},
         {0xFFFF, 0x4000000000000042ULL}, 0x09004090},
        {0x25, 0, {0x3FFF, 0x8000000000000000ULL}, {0xFFFF, 0x42},
         {0xFFFF, 0x4000000000000042ULL}, 0x09004090}
    };
    static const struct
    {
        UQUAD input, result[4];
        ULONG status;
    } rounds[] =
    {
        /* -(1 + 2^-63), exact in extended precision. */
        {0x8000000000000001ULL,
         {0x8000000000000001ULL, 0x8000000000000001ULL, 0x8000000000000001ULL, 0x8000000000000001ULL}, 0},
        /* -(1 + 2^-24) and -(1 + 2^-53), halfway to the next magnitude. */
        {0x8000008000000000ULL,
         {0x8000000000000000ULL, 0x8000000000000000ULL, 0x8000010000000000ULL, 0x8000000000000000ULL}, 0x0208},
        {0x8000000000000400ULL,
         {0x8000000000000000ULL, 0x8000000000000000ULL, 0x8000000000000800ULL, 0x8000000000000000ULL}, 0x0208}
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
        check_fpu_exact_case(&m, &cases[i]);

    for (unsigned precision = 0; precision < sizeof(rounds) / sizeof(*rounds); precision++)
        for (unsigned mode = 0; mode < 4; mode++)
        {
            UWORD fpcr = (UWORD)(precision << 6 | mode << 4);
            struct FPUExactBits input = {0xBFFF, rounds[precision].input};
            struct FPUExactBits output = {0xBFFF, rounds[precision].result[mode]};
            ULONG status = rounds[precision].status;
            const struct FPUExactCase rounding[] =
            {
                {0x1E, fpcr, {0}, {0x3FFE, 0xC000000000000000ULL}, {0xBFFF, 0x8000000000000000ULL}, 0x08350010},
                {0x1F, fpcr, {0}, input, input, 0x08350010},
                {0x21, fpcr, input, {0x4001, 0x8000000000000000ULL}, output, 0x08800010 | status},
                {0x25, fpcr, input, {0x4001, 0x8000000000000000ULL}, output, 0x08800010 | status},
                {0x26, fpcr, input, {0x8000, 0}, output, 0x08350010 | status}
            };

            for (unsigned i = 0; i < sizeof(rounding) / sizeof(*rounding); i++)
                check_fpu_exact_case(&m, &rounding[i]);
        }
    m_close(&m);
}

static void t_fpu_misc_delivery(void)
{
    static const struct
    {
        struct FPUExactCase held;
        ULONG vector, stopped_fpsr;
        int retired;
    } cases[] =
    {
        {{0x1E, 0x2000, {0x3FFF, 0x8000000000000000ULL}, {0x7FFF, 0},
          {0x3FFF, 0x8000000000000000ULL}, 0x01352090}, 52, 0x0F352090, 0},
        {{0x1F, 0x4000, {0x3FFF, 0x8000000000000000ULL}, {0xFFFF, 0x42},
          {0x3FFF, 0x8000000000000000ULL}, 0x09354090}, 54, 0x0F354090, 0},
        {{0x21, 0x2000, {0x3FFF, 0x8000000000000000ULL}, {0x8000, 0},
          {0x3FFF, 0x8000000000000000ULL}, 0x01002090}, 52, 0x0F002090, 0},
        {{0x25, 0x2000, {0x3FFF, 0x8000000000000000ULL}, {0x8000, 0},
          {0x3FFF, 0x8000000000000000ULL}, 0x01002090}, 52, 0x0F002090, 0},
        {{0x21, 0x4000, {0x3FFF, 0x8000000000000000ULL}, {0xFFFF, 0x42},
          {0x3FFF, 0x8000000000000000ULL}, 0x09004090}, 54, 0x0F004090, 0},
        {{0x25, 0x4000, {0x3FFF, 0x8000000000000000ULL}, {0xFFFF, 0x42},
          {0x3FFF, 0x8000000000000000ULL}, 0x09004090}, 54, 0x0F004090, 0},
        {{0x21, 0x0240, {0xBFFF, 0x8000008000000000ULL}, {0x4001, 0x8000000000000000ULL},
          {0xBFFF, 0x8000000000000000ULL}, 0x08800218}, 49, 0x08800218, 1},
        {{0x25, 0x0800, {0x0000, 3}, {0x0000, 2}, {0x8000, 1}, 0x08020810}, 51, 0x0F020810, 0},
        {{0x26, 0x1000, {0x0000, 0x8000000000000000ULL}, {0x400D, 0x8000000000000000ULL},
          {0x7FFF, 0}, 0x02351258}, 53, 0x0F351258, 0},
        {{0x26, 0x0800, {0x8000, 0x8000000000000000ULL}, {0xBFFF, 0x8000000000000000ULL},
          {0x8000, 0x4000000000000000ULL}, 0x08350810}, 51, 0x0F350810, 0}
    };
    struct M seam, delivery;

    if (!m_open(&seam, MIB, 0, 0))
    {
        CHECK(0);
        m_close(&seam);
        return;
    }
    if (!dlv_open(&delivery, M68KENG_CAP_BASE | M68KENG_CAP_FPU | M68KENG_CAP_FPU_EXC))
    {
        CHECK(0);
        m_close(&delivery);
        m_close(&seam);
        return;
    }
    m68kjit_test_enable_fpu(seam.d);
    set(seam.c, M68KENG_REG_SR, 0x271F);
    set(delivery.c, M68KENG_REG_SR, 0x271F);
    for (unsigned i = 0; i < sizeof(cases) / sizeof(*cases); i++)
    {
        const struct FPUExactCase *t = &cases[i].held;
        const UWORD program[] = {0xF200, (UWORD)(0x0080 | t->op), 0xF280, 0x0000};
        struct M68KEngFPUState initial = fpu_exact_initial(t);
        struct M68KEngFPUState held = initial, stopped;
        struct M68KEngExit x;
        struct M68KEngFPUStep step =
        {
            .size_of = M68KENG_FPU_V1_SIZE_STEP, .pc = L_ENTRY, .opcode = program[0],
            .extension = program[1], .sr = 0x271F, .next_pc = 0xBADC0FFE
        };
        struct M68KEngFPUStep before;

        held.fp_sign_exp[1] = t->result.se;
        held.fp_significand[1] = t->result.sig;
        held.fpsr = t->fpsr;
        held.fpiar = L_ENTRY;
        stopped = cases[i].retired ? held : initial;
        stopped.fpsr = cases[i].stopped_fpsr;
        stopped.fpiar = L_ENTRY;

        CHECK(ops->fpu_set_state(seam.c, &initial) == M68KENG_OK);
        x = one(&seam, program, 4, 3);
        CHECK(x.reason == M68KENG_STOP_EXCEPTION && x.vector == cases[i].vector);
        CHECK(x.pc == L_ENTRY && x.address == L_ENTRY + 4 && x.retired == (ULONG)cases[i].retired);
        expect_fpu(seam.c, &stopped);

        CHECK(ops->fpu_set_state(delivery.c, &initial) == M68KENG_OK);
        x = one(&delivery, program, 4, 3);
        CHECK(x.reason == M68KENG_STOP_EXCEPTION && x.vector == cases[i].vector);
        CHECK(x.format == 0 && x.ea == 0 && x.pc == L_ENTRY + 4 && x.address == L_ENTRY + 4 && x.retired == 1);
        CHECK(reg(delivery.c, M68KENG_REG_PC) == L_ENTRY + 4);
        expect_fpu(delivery.c, &held);

        CHECK(ops->fpu_set_state(delivery.c, &initial) == M68KENG_OK);
        memcpy(&before, &step, sizeof(step));
        CHECK(ops->fpu_step(delivery.c, &step) == M68KENG_ERR_UNSUPPORTED);
        CHECK(!memcmp(&step, &before, sizeof(step)));
        expect_fpu(delivery.c, &initial);

        step.size_of = sizeof(step);
        CHECK(ops->fpu_step(delivery.c, &step) == M68KENG_OK);
        CHECK(step.next_pc == L_ENTRY + 4 && !step.vector);
        expect_fpu(delivery.c, &held);

        step.pc = L_ENTRY + 4;
        step.opcode = program[2];
        step.extension = program[3];
        step.next_pc = 0xBADC0FFE;
        CHECK(ops->fpu_step(delivery.c, &step) == M68KENG_OK);
        CHECK(step.vector == cases[i].vector && step.format == 0 && step.ea == 0);
        CHECK(step.stacked_pc == L_ENTRY + 4 && step.next_pc == 0xBADC0FFE);
        expect_fpu(delivery.c, &held);
    }
    m_close(&delivery);
    m_close(&seam);
}
