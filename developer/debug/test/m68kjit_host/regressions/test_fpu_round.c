/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.
    Author: Michele Dipace (@kaffeine1)

    FMOVE conversion checks. The runner generates the finite expectations
    from exact rationals and records special-value and status expectations.
*/

#include <inttypes.h>

static const char *fpu_vectors_path;

static void t_fpu_round_vectors(void)
{
    FILE *input = fopen(fpu_vectors_path, "r");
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
    CHECK(ops->caps == M68KENG_CAP_BASE && ops->fpu_profile == M68KENG_FPU_PROFILE_NONE);
    m68kjit_test_enable_fpu(m.d);
    set(m.c, M68KENG_REG_SR, 0x271F);
    for (;;)
    {
        char label[64];
        unsigned fpcr, opcode, extension, size, se, result_se, fpsr;
        uint64_t sig, ea, result_sig, result_ea;
        struct M68KEngFPUState want = fpu_reset;
        struct M68KEngExit x;
        UWORD program[2];
        uint32_t expected_d0;
        unsigned before = failures;
        int store;

        fields = fscanf(input, "%63s %x %x %x %x %x %" SCNx64 " %" SCNx64
                        " %x %" SCNx64 " %" SCNx64 " %x",
                        label, &fpcr, &opcode, &extension, &size, &se, &sig, &ea,
                        &result_se, &result_sig, &result_ea, &fpsr);
        if (fields != 12)
            break;
        rows++;
        program[0] = (UWORD)opcode;
        program[1] = (UWORD)extension;
        store = (extension >> 13) == 3;
        want.fpcr = fpcr;
        want.fpsr = 0x0A35BC10;
        want.fpiar = 0x12345678;
        want.fp_sign_exp[0] = (UWORD)se;
        want.fp_significand[0] = sig;
        CHECK(ops->fpu_set_state(m.c, &want) == M68KENG_OK);
        set(m.c, R_A(0), L_DATA + 2);
        set(m.c, R_D(0), (ULONG)ea);
        put32(&m, L_DATA + 2, (ULONG)(ea >> 32));
        put32(&m, L_DATA + 6, (ULONG)ea);
        x = one(&m, program, 2, 1);
        CHECK(x.reason == M68KENG_STOP_BUDGET && x.retired == 1 && x.pc == L_ENTRY + 4);
        CHECK(reg(m.c, R_A(0)) == L_DATA + 2 + (size == 8 ? 8 : 0));
        CHECK(reg(m.c, M68KENG_REG_SR) == 0x271F && m.h.nlog == 0);
        expected_d0 = (uint32_t)ea;
        if (store && size <= 4)
        {
            uint32_t mask = UINT32_MAX >> (32 - 8 * size);

            expected_d0 = (expected_d0 & ~mask) | (uint32_t)result_ea;
        }
        CHECK(reg(m.c, R_D(0)) == expected_d0);
        if (size == 8)
            CHECK(((uint64_t)get32(&m, L_DATA + 2) << 32 | get32(&m, L_DATA + 6)) == result_ea);
        want.fp_sign_exp[1] = (UWORD)result_se;
        want.fp_significand[1] = result_sig;
        want.fpsr = fpsr;
        want.fpiar = L_ENTRY;
        expect_fpu(m.c, &want);
        if (failures != before)
            printf("  vector: %s\n", label);
    }
    CHECK(fields == EOF && !ferror(input) && rows == 1214);
    printf("  %u reference vectors\n", rows);
    fclose(input);
    m_close(&m);
}

static void t_fpu_round_boundaries(void)
{
    /* Raw 1 + 2^-60 into FP0, then FP0 to FP1 across a budget exit. */
    const UWORD program[] = {0xF23C, 0x4800, 0x3FFF, 0xFFFF, 0x8000, 0, 0, 8,
                             0xF200, 0x0080};
    const UWORD x_store[] = {0xF210, 0x6900};  /* FMOVE.X FP2,(A0). */
    struct M68KEngFPUState want = fpu_fresh;  /* A new CPU's registers. */
    struct M68KEngFPUStep step =
    {
        .size_of = sizeof(step), .pc = L_ENTRY + 0x20, .opcode = 0xF218, .extension = 0x6400,
        .a = {[0] = L_DATA}, .sr = 0x271F, .next_pc = 0x11223344
    };
    struct M68KEngExit x;
    struct M m;

    if (!m_open(&m, MIB, 0, 0))
    {
        CHECK(0);
        m_close(&m);
        return;
    }
    m68kjit_test_enable_fpu(m.d);
    x = one(&m, program, sizeof(program) / sizeof(*program), 1);
    CHECK(x.reason == M68KENG_STOP_BUDGET && x.retired == 1 && x.pc == L_ENTRY + 16);
    want.fp_sign_exp[0] = 0x3FFF;
    want.fp_significand[0] = UINT64_C(0x8000000000000008);
    want.fpiar = L_ENTRY;
    expect_fpu(m.c, &want);
    x.size_of = sizeof(x);
    CHECK(ops->run(m.c, 1, &x) == M68KENG_OK);
    CHECK(x.reason == M68KENG_STOP_BUDGET && x.retired == 1 && x.pc == L_ENTRY + 20);
    want.fp_sign_exp[1] = want.fp_sign_exp[0];
    want.fp_significand[1] = want.fp_significand[0];
    want.fpiar = L_ENTRY + 16;
    expect_fpu(m.c, &want);

    add_range(&m.h, L_DATA, L_DATA + 4, M68KENG_RANGE_WRITE_HOST);
    m.h.map.generation++;
    put32(&m, L_DATA, 0xAABBCCDD);
    want.fpcr = 0x0200;  /* Enabled INEX2 has no delivery in the private seam. */
    CHECK(ops->fpu_set_state(m.c, &want) == M68KENG_OK);
    CHECK(ops->fpu_step(m.c, &step) == M68KENG_ERR_UNSUPPORTED);
    CHECK(step.a[0] == L_DATA && step.next_pc == 0x11223344 && m.h.nlog == 0);
    CHECK(get32(&m, L_DATA) == 0xAABBCCDD);
    expect_fpu(m.c, &want);

    want.fpcr = 0x30;  /* Round toward +infinity. */
    CHECK(ops->fpu_set_state(m.c, &want) == M68KENG_OK);
    CHECK(ops->fpu_step(m.c, &step) == M68KENG_OK);
    CHECK(step.a[0] == L_DATA + 4 && step.next_pc == step.pc + 4 && step.sr == 0x271F);
    CHECK(get32(&m, L_DATA) == 0x3F800001);
    CHECK(m.h.nlog == 2 && logged(&m.h, 0, 1, L_DATA, 2) && logged(&m.h, 1, 1, L_DATA + 2, 2));
    want.fpsr = 0x0208;
    want.fpiar = step.pc;
    expect_fpu(m.c, &want);

    /* A following exact store clears current INEX2 and keeps accrued INEX. */
    step.a[0] = L_DATA;
    step.pc += 4;
    want.fp_significand[0] = UINT64_C(0x8000000000000000);
    CHECK(ops->fpu_set_state(m.c, &want) == M68KENG_OK);
    CHECK(ops->fpu_step(m.c, &step) == M68KENG_OK);
    CHECK(get32(&m, L_DATA) == 0x3F800000);
    want.fpsr = 0x08;
    want.fpiar = step.pc;
    expect_fpu(m.c, &want);

    /* A direct RAM source can be checked before its postincrement commits. */
    want.fpcr = 0x0240;
    CHECK(ops->fpu_set_state(m.c, &want) == M68KENG_OK);
    step.extension = 0x5580;  /* FMOVE.D (A0)+,FP3 at FPCR single precision. */
    step.pc += 4;
    step.a[0] = L_DATA + 8;
    step.next_pc = 0x11223344;
    put32(&m, L_DATA + 8, 0x3FF00000);
    put32(&m, L_DATA + 12, 1);
    m.h.nlog = 0;
    CHECK(ops->fpu_step(m.c, &step) == M68KENG_ERR_UNSUPPORTED);
    CHECK(step.a[0] == L_DATA + 8 && step.next_pc == 0x11223344 && m.h.nlog == 0);
    expect_fpu(m.c, &want);
    put32(&m, L_DATA + 12, 0);
    CHECK(ops->fpu_step(m.c, &step) == M68KENG_OK);
    CHECK(step.a[0] == L_DATA + 16 && step.next_pc == step.pc + 4 && m.h.nlog == 0);
    want.fp_sign_exp[3] = 0x3FFF;
    want.fp_significand[3] = UINT64_C(0x8000000000000000);
    want.fpiar = step.pc;
    expect_fpu(m.c, &want);

    add_range(&m.h, L_DATA + 8, L_DATA + 16, M68KENG_RANGE_READ_HOST);
    m.h.map.generation++;
    step.a[0] = L_DATA + 8;
    step.next_pc = 0x11223344;
    CHECK(ops->fpu_step(m.c, &step) == M68KENG_ERR_UNSUPPORTED);
    CHECK(step.a[0] == L_DATA + 8 && step.next_pc == 0x11223344 && m.h.nlog == 0);
    expect_fpu(m.c, &want);

    /* A masked extended sNaN store quiets the written value only. */
    want.fpcr = 0x40;
    want.fp_sign_exp[2] = 0xFFFF;
    want.fp_significand[2] = UINT64_C(0x8000000000000008);
    CHECK(ops->fpu_set_state(m.c, &want) == M68KENG_OK);
    set(m.c, R_A(0), L_DATA + 24);
    x = one(&m, x_store, 2, 1);
    CHECK(x.reason == M68KENG_STOP_BUDGET && x.retired == 1 && x.pc == L_ENTRY + 4);
    CHECK(get32(&m, L_DATA + 24) == 0xFFFF0000 &&
          get32(&m, L_DATA + 28) == 0xC0000000 && get32(&m, L_DATA + 32) == 8);
    want.fpsr = 0x4088;
    want.fpiar = L_ENTRY;
    expect_fpu(m.c, &want);
    m_close(&m);
}
