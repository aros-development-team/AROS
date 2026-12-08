/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.
    Author: Michele Dipace (@kaffeine1)

    FMOVE qualification cases for m68kjit_host_tests.c. The decimal
    powers and IEEE encodings below give the expected guest bits.
*/

static void t_fpu_exact(void)
{
    static const struct
    {
        UWORD load, store;
        ULONG input, initial, output;
        UWORD se;
        UQUAD sig;
    } cases[] =
    {
        /* -2^7, -2^15, -2^31 and -1.5. Byte and word stores keep upper bits. */
        {0x5880, 0x7880, 0x12345680, 0xDEADBEEF, 0xDEADBE80, 0xC006, UINT64_C(0x8000000000000000)},
        {0x5080, 0x7080, 0xABCD8000, 0xDEADBEEF, 0xDEAD8000, 0xC00E, UINT64_C(0x8000000000000000)},
        {0x4080, 0x6080, 0x80000000, 0xDEADBEEF, 0x80000000, 0xC01E, UINT64_C(0x8000000000000000)},
        {0x4480, 0x6480, 0xBFC00000, 0xDEADBEEF, 0xBFC00000, 0xBFFF, UINT64_C(0xC000000000000000)},
        /* The normal extended value of the least positive binary32. */
        {0x4480, 0x6480, 0x00000001, 0xDEADBEEF, 0x00000001, 0x3F6A, UINT64_C(0x8000000000000000)},
        {0x4480, 0x6480, 0x80000000, 0xDEADBEEF, 0x80000000, 0x8000, 0},
        {0x4480, 0x6480, 0x7F800000, 0xDEADBEEF, 0x7F800000, 0x7FFF, 0}
    };
    struct M68KEngFPUState want = fpu_fresh;  /* A new CPU's registers. */
    struct M68KEngStats stats = { .size_of = sizeof(stats) };
    struct M68KEngExit x;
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
        const UWORD program[] = {0xF200, cases[i].load, 0xF202, cases[i].store};

        set(m.c, R_D(0), cases[i].input);
        set(m.c, R_D(2), cases[i].initial);
        x = one(&m, program, 4, 2);
        CHECK(x.reason == M68KENG_STOP_BUDGET && x.retired == 2 && x.pc == L_ENTRY + 8);
        CHECK(reg(m.c, R_D(2)) == cases[i].output);
        CHECK(reg(m.c, M68KENG_REG_SR) == 0x271F && m.h.nlog == 0);
        want.fp_sign_exp[1] = cases[i].se;
        want.fp_significand[1] = cases[i].sig;
        /* An exact subnormal store sets current UNFL alone. */
        want.fpsr = i < 4 ? 0x08000000 : i == 4 ? 0x00000800 : i == 5 ? 0x0C000000 : 0x02000000;
        want.fpiar = L_ENTRY + 4;
        expect_fpu(m.c, &want);
    }
    CHECK(ops->get_stats(m.d, &stats) == M68KENG_OK);
    CHECK(stats.retired == 14 && stats.insns_translated == 0);

    /* MOVEQ, FMOVE.D #1+2^-52,FP3, FMOVE.D FP3,(A0). */
    {
        const UWORD program[] = {0x7E21, 0xF23C, 0x5580, 0x3FF0, 0, 0, 1, 0xF210, 0x7580};

        set(m.c, R_A(0), L_DATA + 2);
        x = one(&m, program, 9, 1);
        CHECK(x.reason == M68KENG_STOP_BUDGET && x.retired == 1 && x.pc == L_ENTRY + 2);
        expect_fpu(m.c, &want);
        x.size_of = sizeof(x);
        CHECK(ops->run(m.c, 2, &x) == M68KENG_OK);
        CHECK(x.reason == M68KENG_STOP_BUDGET && x.retired == 2 && x.pc == L_ENTRY + 18);
        CHECK(get32(&m, L_DATA + 2) == 0x3FF00000 && get32(&m, L_DATA + 6) == 1);
        want.fp_sign_exp[3] = 0x3FFF;
        want.fp_significand[3] = UINT64_C(0x8000000000000800);
        want.fpsr = 0;
        want.fpiar = L_ENTRY + 14;
        expect_fpu(m.c, &want);
        CHECK(ops->get_stats(m.d, &stats) == M68KENG_OK);
        CHECK(stats.retired == 17 && stats.insns_translated == 1);
    }

    /* A raw extended immediate keeps the low significand bits. */
    {
        const UWORD program[] = {0xF23C, 0x4900, 0x3FFF, 0xBEEF, 0x8000, 0, 0, 8, 0xF200, 0x0980};

        x = one(&m, program, 10, 4);
        CHECK(ended(&x) && x.retired == 2 && x.pc == L_ENTRY + 20);
        want.fp_sign_exp[2] = 0x3FFF;
        want.fp_significand[2] = UINT64_C(0x8000000000000008);
        want.fp_significand[3] = want.fp_significand[2];
        want.fpiar = L_ENTRY + 16;
        expect_fpu(m.c, &want);
    }
    m_close(&m);
}

static void t_fpu_bus(void)
{
    const ULONG src = L_DATA - 3, dst = L_DATA + 0x100;
    const UWORD program[] = {0xF218, 0x4A00, 0xF221, 0x6A00}; /* .X (A0)+,FP4; FP4,-(A1) */
    const UWORD move_index[] = {0xF230, 0x4480, 0x1B22, 0xFFFC, 0x0006};
    const UWORD packed[] = {0xF230, 0x6C00, 0x1B22, 0xFFFC, 0x0006};
    struct M68KEngFPUState want = fpu_fresh;  /* A new CPU's registers. */
    struct M68KEngExit x;
    struct M m;

    if (!m_open(&m, MIB, 0, 0))
    {
        CHECK(0);
        m_close(&m);
        return;
    }
    m68kjit_test_enable_fpu(m.d);
    add_range(&m.h, src + 2, src + 5, M68KENG_RANGE_READ_HOST);
    add_range(&m.h, dst, dst + 12, RW);
    m.h.map.generation++;
    put32(&m, src, 0xBFFFCAFE);
    put32(&m, src + 4, 0x80000000);
    put32(&m, src + 8, 8);
    set(m.c, R_A(0), src);
    set(m.c, R_A(1), dst + 12);
    x = one(&m, program, 4, 3);
    CHECK(ended(&x) && x.retired == 2);
    CHECK(reg(m.c, R_A(0)) == src + 12 && reg(m.c, R_A(1)) == dst);
    CHECK(get32(&m, dst) == 0xBFFF0000 && get32(&m, dst + 4) == 0x80000000 &&
          get32(&m, dst + 8) == 8);
    CHECK(m.h.nlog == 8);
    CHECK(logged(&m.h, 0, 0, src + 2, 2) && logged(&m.h, 1, 0, src + 4, 2));
    for (unsigned i = 0; i < 6; i++)
        CHECK(logged(&m.h, 2 + i, 1, dst + 2 * i, 2) && m.h.log[2 + i].pc == L_ENTRY + 4);
    want.fp_sign_exp[4] = 0xBFFF;
    want.fp_significand[4] = UINT64_C(0x8000000000000008);
    want.fpsr = 0x08000000;
    want.fpiar = L_ENTRY + 4;
    expect_fpu(m.c, &want);

    /* Pointer read from (A0 - 4 + D1.L*2), then add the outer +6. */
    set(m.c, R_A(0), dst - 4);
    set(m.c, R_D(1), 4);
    put32(&m, dst, dst - 2);
    put32(&m, dst + 4, 0x3FC00000);
    x = one(&m, move_index, 5, 1);
    CHECK(x.reason == M68KENG_STOP_BUDGET && x.retired == 1 && x.pc == L_ENTRY + 10);
    CHECK(m.h.nlog == 4);
    for (unsigned i = 0; i < 4; i++)
        CHECK(logged(&m.h, i, 0, dst + 2 * i, 2));
    want.fp_sign_exp[1] = 0x3FFF;
    want.fp_significand[1] = UINT64_C(0xC000000000000000);
    want.fpsr = 0;
    want.fpiar = L_ENTRY;
    expect_fpu(m.c, &want);
    want.fp_sign_exp[0] = 0xBFFF;
    want.fp_significand[0] = UINT64_C(0x8000000000000008);
    CHECK(ops->fpu_set_state(m.c, &want) == M68KENG_OK);
    x = one(&m, packed, 5, 1);   /* Packed conversion still follows Line-F. */
    CHECK(x.reason == M68KENG_STOP_EXCEPTION && x.vector == 11 && x.retired == 0 && m.h.nlog == 0);
    expect_fpu(m.c, &want);

    /* A bus abort stops halfway through a raw extended store. */
    m.h.stop_addr = dst + 2;
    m.h.stop_armed = 1;
    set(m.c, R_A(1), dst + 12);
    x = one(&m, program + 2, 2, 1);
    CHECK(x.reason == M68KENG_STOP_HOST && x.pc == L_ENTRY && x.retired == 0 && m.h.nlog == 2);
    CHECK(logged(&m.h, 0, 1, dst, 2) && logged(&m.h, 1, 1, dst + 2, 2));
    CHECK(get32(&m, dst) == 0xBFFF00FE && reg(m.c, R_A(1)) == dst + 12);
    expect_fpu(m.c, &want);
    m_close(&m);
}

static void t_fpu_control(void)
{
    const UWORD program[] = {0xF218, 0x9C00, 0xF221, 0xBC00, 0xF20A, 0xA400, 0xF204, 0xA800};
    const UWORD pc_rel[] = {0xF23A, 0x4480, 0x0040};
    const UWORD integer_fline[] = {0xF4F8};
    struct M68KEngFPUStep step =
    {
        .size_of = sizeof(step), .pc = L_ENTRY, .opcode = 0xF21F, .extension = 0x5900,
        .a = {[7] = L_DATA + 24}, .sr = 0x801F, .next_pc = 0xABCDEF00
    };
    struct M68KEngFPUState want = fpu_fresh;  /* A new CPU's registers. */
    struct M68KEngExit x;
    struct M m;

    if (!m_open(&m, MIB, 0, 0))
    {
        CHECK(0);
        m_close(&m);
        return;
    }
    m68kjit_test_enable_fpu(m.d);
    put32(&m, L_DATA, 0xCAFE002F);
    put32(&m, L_DATA + 4, 0xFA7C123F);
    put32(&m, L_DATA + 8, 0x13572468);
    add_range(&m.h, L_DATA + 12, L_DATA + 24, M68KENG_RANGE_WRITE_HOST);
    m.h.map.generation++;
    set(m.c, R_A(0), L_DATA);
    set(m.c, R_A(1), L_DATA + 24);
    x = one(&m, program, 8, 4);
    CHECK(x.reason == M68KENG_STOP_BUDGET && x.retired == 4 && x.pc == L_ENTRY + 16);
    CHECK(reg(m.c, R_A(0)) == L_DATA + 12 && reg(m.c, R_A(1)) == L_DATA + 12);
    CHECK(reg(m.c, R_A(2)) == 0x13572468 && reg(m.c, R_D(4)) == 0x0A7C1238);
    CHECK(get32(&m, L_DATA + 12) == 0x20 && get32(&m, L_DATA + 16) == 0x0A7C1238 &&
          get32(&m, L_DATA + 20) == 0x13572468);
    CHECK(m.h.nlog == 6);
    for (unsigned i = 0; i < 3; i++)
    {
        unsigned at = L_DATA + 20 - 4 * i;

        CHECK(logged(&m.h, i * 2, 1, at, 2) && logged(&m.h, i * 2 + 1, 1, at + 2, 2));
    }
    want.fpcr = 0x20;
    want.fpsr = 0x0A7C1238;
    want.fpiar = 0x13572468;
    expect_fpu(m.c, &want);

    /* PC-relative displacement is based on the EA extension, not IRC. */
    put32(&m, L_ENTRY + 0x44, 0x40000000);
    x = one(&m, pc_rel, 3, 1);
    CHECK(x.reason == M68KENG_STOP_BUDGET && x.retired == 1 && x.pc == L_ENTRY + 6);
    want.fp_sign_exp[1] = 0x4000;
    want.fp_significand[1] = UINT64_C(0x8000000000000000);
    want.fpsr = 0x007C0038;
    want.fpiar = L_ENTRY;
    expect_fpu(m.c, &want);

    /* The step owns the prefetched instruction, even when RAM differs.
       A7 advances two for a byte. A run's integer state is independent. */
    m.h.mem[L_DATA + 24] = 5;
    set(m.c, R_A(7), 0x3456);
    CHECK(ops->fpu_step(m.c, &step) == M68KENG_OK);
    CHECK(step.a[7] == L_DATA + 26 && step.next_pc == L_ENTRY + 4 && step.sr == 0x801F);
    CHECK(reg(m.c, R_A(7)) == 0x3456);
    want.fp_sign_exp[2] = 0x4001;
    want.fp_significand[2] = UINT64_C(0xA000000000000000);
    expect_fpu(m.c, &want);

    step.opcode = 0xF230;
    step.extension = 0x4900;
    step.next_pc = 0xABCDEF00;
    add_range(&m.h, L_DATA + 30, L_DATA + 32, M68KENG_RANGE_READ_HOST);
    /* A refused EA fetch must make no callback or register change. */
    step.pc = L_DATA + 26;
    m.h.map.generation++;
    CHECK(ops->fpu_step(m.c, &step) == M68KENG_ERR_UNSUPPORTED);
    CHECK(step.next_pc == 0xABCDEF00 && step.a[7] == L_DATA + 26 && m.h.nlog == 0);
    expect_fpu(m.c, &want);

    x = one(&m, integer_fline, 1, 1);
    CHECK(x.reason == M68KENG_STOP_UNSUPPORTED && x.opcode == 0xF4F8 && x.retired == 0);
    expect_fpu(m.c, &want);
    m_close(&m);
}
