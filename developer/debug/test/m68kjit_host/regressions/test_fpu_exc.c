/*
    Copyright (C) 2026 Michele Dipace
    Author: Michele Dipace (@kaffeine1)

    Experimental MC68040 enabled exception checks. Register and frame
    expectations are derived from arithmetic and Motorola FPSP field
    descriptions. They are not hardware captures.
*/

#define EXC_ONE UINT64_C(0x8000000000000000)

struct FPUExceptionCase
{
    const char *name;
    UWORD code[2];
    unsigned enables, vector, completed, frame_size;
    UWORD src_se, dst_se, masked_se;
    UQUAD src_sig, dst_sig, masked_sig;
    ULONG initial_fpsr, masked_fpsr, trapped_fpsr;
};

static const struct FPUExceptionCase fpu_exception_cases[] =
{
    {"BSUN", {0xF258, 0x001F}, 0x8000, 48, 0, 52, /* FST.B (A0)+ */
     0, 0, 0, 0, 0, 0, 0x01352010, 0x0135A090, 0x0135A090},
    {"SNAN", {0xF200, 0x0080}, 0x4000, 54, 0, 52, /* FMOVE FP0,FP1 */
     0x7FFF, 0x3FFF, 0x7FFF, EXC_ONE | 1, EXC_ONE, UINT64_C(0xC000000000000001),
     0x0835FC10, 0x01354090, 0x08354090},
    {"OPERR", {0xF200, 0x00A2}, 0x2000, 52, 0, 52, /* FADD -infinity,+infinity */
     0xFFFF, 0x7FFF, 0x7FFF, 0, 0, UINT64_MAX, 0x0835FC10, 0x01352090, 0x08352090},
    {"DZ", {0xF200, 0x00A0}, 0x0400, 50, 0, 52, /* FDIV 1 / -0 */
     0x8000, 0x3FFF, 0xFFFF, 0, EXC_ONE, 0, 0x0835FC10, 0x0A350410, 0x08350410},
    {"OVFL before INEX2", {0xF200, 0x00E3}, 0x1200, 53, 0, 100, /* FSMUL 2^128 * 1 */
     0x407F, 0x3FFF, 0x7FFF, EXC_ONE, EXC_ONE, 0,
     0x0835FC10, 0x02351258, 0x08351258},
    {"UNFL before INEX2", {0xF200, 0x00E3}, 0x0A00, 51, 0, 100, /* FSMUL 2^-126 * 2^-24 */
     0x3F81, 0x3FE7, 0, EXC_ONE, EXC_ONE, 0, 0x0835FC10, 0x04350A38, 0x08350A38},
    {"INEX2", {0xF200, 0x00E2}, 0x0200, 49, 1, 100, /* FSADD 1 + 3 * 2^-24 */
     0x3FE8, 0x3FFF, 0x3FFF, UINT64_C(0xC000000000000000), EXC_ONE, UINT64_C(0x8000020000000000),
     0x0835FC10, 0x00350218, 0x00350218},
    {"FLOG2 OPERR", {0xF200, 0x0096}, 0x2000, 52, 0, 52,
     0xBFFF, 0x3FFF, 0x7FFF, EXC_ONE, EXC_ONE, UINT64_MAX,
     0x0835FC10, 0x01352090, 0x08352090},
    {"FLOG2 DZ", {0xF200, 0x0096}, 0x0400, 50, 0, 52,
     0x8000, 0x3FFF, 0xFFFF, 0, EXC_ONE, 0,
     0x0835FC10, 0x0A350410, 0x08350410},
    {"FTWOTOX OVFL", {0xF200, 0x0091}, 0x1200, 53, 0, 100,
     0x400D, 0x3FFF, 0x7FFF, EXC_ONE, EXC_ONE, 0,          /* 2^16384 */
     0x0835FC10, 0x02351258, 0x08351258},
    {"FTWOTOX UNFL", {0xF200, 0x0091}, 0x0A00, 51, 0, 100,
     0xC00D, 0x3FFF, 0, UINT64_C(0x807E000000000000), EXC_ONE, 0, /* 2^-16447 */
     0x0835FC10, 0x04350A38, 0x08350A38},
    {"FMOVECR INEX2", {0xF200, 0x5C80}, 0x0200, 49, 1, 100,
     0x3FFF, 0x3FFF, 0x4000, EXC_ONE, EXC_ONE, UINT64_C(0xC90FDAA22168C235),
     0x0835FC10, 0x00350218, 0x00350218}
};

static void check_exception_frame(struct M *m, unsigned size, UWORD command, int e3,
                                  const struct M68KEngFPUState *want)
{
    const UWORD save[] = {0xF327}, restore[] = {0xF35F};
    const ULONG address = L_DATA + 0x100, copy = L_DATA + 0x200;
    struct M68KEngExit x;

    memset(m->h.mem + address - 1, 0xA5, size + 2);
    set(m->c, R_A(7), address + size);
    x = one(m, save, 1, 1);
    CHECK(x.reason == M68KENG_STOP_BUDGET && x.retired == 1 && x.pc == L_ENTRY + 2);
    CHECK(reg(m->c, R_A(7)) == address);
    CHECK(m->h.mem[address - 1] == 0xA5 && m->h.mem[address + size] == 0xA5);
    CHECK(get16(m, address) == (e3 ? 0x4160u : 0x4130u));
    CHECK(get16(m, address + size - 36) == command);
    CHECK(m->h.mem[address + size - 28] == (e3 ? 2 : 4));
    if (e3)
    {
        CHECK(get32(m, address + size - 64) == want->fpsr);
        CHECK(get32(m, address + size - 60) == L_ENTRY);
        CHECK(get16(m, address + size - 48) == 0x0080);
        if (command == 0x00E3)
        {
            /* The exact FSMUL intermediates are normalized 2^128 and
               2^-150 before conversion to the single exponent range. */
            CHECK(get16(m, address + size - 76) == (want->fpsr & 0x1000u ? 0x407Fu : 0x3F69u));
            CHECK(get32(m, address + size - 72) == 0x80000000u);
            CHECK(get32(m, address + size - 68) == 0);
        }
    }
    expect_fpu(m->c, want);

    /* Reset the internal state and change FPSR/FPIAR before restoring.
       FSAVE/FRESTORE transfers the internal image independently. */
    {
        struct M68KEngFPUState handler = *want;

        handler.fpsr = 0;
        handler.fpiar = 0x4321;
        CHECK(ops->fpu_set_state(m->c, &handler) == M68KENG_OK);
        set(m->c, R_A(7), address);
        x = one(m, restore, 1, 1);
        CHECK(x.reason == M68KENG_STOP_BUDGET && x.retired == 1 && x.pc == L_ENTRY + 2);
        CHECK(reg(m->c, R_A(7)) == address + size);
        expect_fpu(m->c, &handler);

        set(m->c, R_A(7), copy + size);
        x = one(m, save, 1, 1);
        CHECK(x.reason == M68KENG_STOP_BUDGET && x.retired == 1);
        CHECK(reg(m->c, R_A(7)) == copy);
        CHECK(!memcmp(m->h.mem + address, m->h.mem + copy, size));
        expect_fpu(m->c, &handler);
    }
}

static void check_exception_case(struct M *m, const struct FPUExceptionCase *test)
{
    struct M68KEngFPUState initial = fpu_reset, want;
    const int bsun = test->vector == 48;
    struct M68KEngExit x;
    unsigned before = failures;

    initial.fpsr = test->initial_fpsr;
    initial.fpiar = 0x12345678;
    initial.fp_sign_exp[0] = test->src_se;
    initial.fp_significand[0] = test->src_sig;
    initial.fp_sign_exp[1] = test->dst_se;
    initial.fp_significand[1] = test->dst_sig;
    CHECK(ops->fpu_set_state(m->c, &initial) == M68KENG_OK);
    put32(m, L_DATA, 0x12345678);
    set(m->c, R_A(0), L_DATA);
    x = one(m, test->code, 2, 1);
    CHECK(x.reason == M68KENG_STOP_BUDGET && x.retired == 1 && x.pc == L_ENTRY + 4);
    want = initial;
    want.fpsr = test->masked_fpsr;
    want.fpiar = bsun ? initial.fpiar : L_ENTRY;
    want.fp_sign_exp[1] = test->masked_se;
    want.fp_significand[1] = test->masked_sig;
    expect_fpu(m->c, &want);
    CHECK(reg(m->c, R_A(0)) == L_DATA + bsun);
    CHECK(get32(m, L_DATA) == (bsun ? 0xFF345678u : 0x12345678u));

    initial.fpcr = test->enables;
    CHECK(ops->fpu_set_state(m->c, &initial) == M68KENG_OK);
    put32(m, L_DATA, 0x12345678);
    set(m->c, R_A(0), L_DATA);
    x = one(m, test->code, 2, 1);
    CHECK(x.reason == M68KENG_STOP_EXCEPTION && x.vector == test->vector);
    CHECK(x.pc == L_ENTRY && x.opcode == test->code[0] && x.retired == test->completed);
    CHECK(reg(m->c, M68KENG_REG_PC) == L_ENTRY);
    CHECK(x.address == (bsun ? L_ENTRY : L_ENTRY + 4));
    CHECK(reg(m->c, R_A(0)) == L_DATA && get32(m, L_DATA) == 0x12345678u);
    want = initial;
    want.fpsr = test->trapped_fpsr;
    want.fpiar = L_ENTRY;
    if (test->completed)
    {
        want.fp_sign_exp[1] = test->masked_se;
        want.fp_significand[1] = test->masked_sig;
    }
    expect_fpu(m->c, &want);
    check_exception_frame(m, test->frame_size, bsun ? 0 : test->code[1],
                          test->frame_size == 100, &want);
    if (before != failures)
        printf("  exception class %s\n", test->name);
}

static void t_fpu_exceptions(void)
{
    struct M m;

    if (!m_open(&m, MIB, 0, 0))
    {
        CHECK(0);
        m_close(&m);
        return;
    }
    m68kjit_test_enable_fpu(m.d);
    for (unsigned i = 0; i < sizeof(fpu_exception_cases) / sizeof(*fpu_exception_cases); i++)
        check_exception_case(&m, &fpu_exception_cases[i]);
    {
        /* Masked OVFL leaves the overflow result when INEX2 is enabled. */
        struct FPUExceptionCase inexact = fpu_exception_cases[4];

        inexact.name = "masked OVFL with INEX2 enabled";
        inexact.enables = 0x0200;
        inexact.vector = 49;
        inexact.completed = 1;
        inexact.trapped_fpsr = inexact.masked_fpsr;
        check_exception_case(&m, &inexact);
    }
    m_close(&m);
}

static void t_fpu_exception_access(void)
{
    const UWORD load[] = {0xF218, 0x48A0};  /* FDIV.X (A0)+,FP1 */
    const UWORD store[] = {0xF218, 0x6400}; /* FMOVE.S FP0,(A0)+ */
    const UWORD save[] = {0xF327}, restore[] = {0xF35F};
    const ULONG frame = L_DATA + 0x100;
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
    want.fpcr = 0x0400;
    want.fp_sign_exp[1] = 0x3FFF;
    want.fp_significand[1] = EXC_ONE;
    CHECK(ops->fpu_set_state(m.c, &want) == M68KENG_OK);
    add_range(&m.h, L_DATA, L_DATA + 12, M68KENG_RANGE_READ_HOST);
    add_range(&m.h, frame + 4, frame + 6, RW);
    m.h.map.generation++;
    set(m.c, R_A(0), L_DATA);
    x = one(&m, load, 2, 1);
    CHECK(x.reason == M68KENG_STOP_EXCEPTION && x.vector == 50 && !x.retired);
    CHECK(x.pc == L_ENTRY && x.address == L_ENTRY + 4);
    CHECK(m.h.nlog == 6 && reg(m.c, R_A(0)) == L_DATA + 12);
    for (unsigned i = 0; i < 6; i++)
        CHECK(logged(&m.h, i, 0, L_DATA + 2 * i, 2));
    want.fpsr = 0x0410;
    want.fpiar = L_ENTRY;
    expect_fpu(m.c, &want);

    /* A failed frame store keeps the internal state for a later save. */
    set(m.c, R_A(7), frame + 52);
    m.h.stop_armed = 1;
    m.h.stop_addr = frame + 4;
    x = one(&m, save, 1, 1);
    CHECK(x.reason == M68KENG_STOP_HOST && !x.retired);
    CHECK(reg(m.c, R_A(7)) == frame + 52);
    m.h.stop_armed = 0;
    x = one(&m, save, 1, 1);
    CHECK(x.reason == M68KENG_STOP_BUDGET && x.retired == 1);
    CHECK(reg(m.c, R_A(7)) == frame && get16(&m, frame) == 0x4130);

    m.h.stop_armed = 1;
    x = one(&m, restore, 1, 1);
    CHECK(x.reason == M68KENG_STOP_HOST && !x.retired);
    CHECK(reg(m.c, R_A(7)) == frame);
    expect_fpu(m.c, &want);

    /* Conversion to a memory destination completes the store. */
    m.h.stop_armed = 0;
    want.fpcr = 0x0200;
    want.fp_sign_exp[0] = 0x3FFF;
    want.fp_significand[0] = EXC_ONE | 1;
    CHECK(ops->fpu_set_state(m.c, &want) == M68KENG_OK);
    set(m.c, R_A(0), L_DATA);
    x = one(&m, store, 2, 1);
    CHECK(x.reason == M68KENG_STOP_EXCEPTION && x.vector == 49 && x.retired == 1);
    CHECK(x.address == L_ENTRY + 4 && reg(m.c, R_A(0)) == L_DATA + 4);
    CHECK(get32(&m, L_DATA) == 0x3F800000);
    want.fpsr = 0x0218;
    expect_fpu(m.c, &want);

    /* Binary rounding produces INEX2. An old current INEX1 bit cannot
       trigger a new trap, even when the INEX1 enable is set. */
    want.fpcr = 0x0100;
    want.fpsr = 0x0100;
    CHECK(ops->fpu_set_state(m.c, &want) == M68KENG_OK);
    set(m.c, R_A(0), L_DATA);
    x = one(&m, store, 2, 1);
    CHECK(x.reason == M68KENG_STOP_BUDGET && x.retired == 1);
    want.fpsr = 0x0208;
    expect_fpu(m.c, &want);
    m_close(&m);
}

/* A domain of the FPU profile, without the test seam's arithmetic traps:
   run() declines an instruction that raises an enabled arithmetic
   exception before any effect, as the prefetched step does, and still
   reports BSUN and a taken FTRAPcc. */
static void t_fpu_profile_declines(void)
{
    const UWORD load[] = {0xF218, 0x48A0};  /* FDIV.X (A0)+,FP1 */
    const UWORD store[] = {0xF218, 0x6400}; /* FMOVE.S FP0,(A0)+ */
    const UWORD ftrap[] = {0xF27A, 0x000F, 0x1234}; /* FTRAPT.W #$1234 */
    struct M68KEngFPUState want = fpu_reset;
    struct M68KEngExit x;
    struct M m;

    if (!m_open(&m, MIB, 0, 0))
    {
        CHECK(0);
        m_close(&m);
        return;
    }
    m.d->fpu_enabled = 1;
    for (unsigned i = 0; i < sizeof(fpu_exception_cases) / sizeof(*fpu_exception_cases); i++)
    {
        const struct FPUExceptionCase *test = &fpu_exception_cases[i];
        struct M68KEngFPUState initial = fpu_reset;
        const int bsun = test->vector == 48;
        unsigned before = failures;

        initial.fpcr = test->enables;
        initial.fpsr = test->initial_fpsr;
        initial.fpiar = 0x12345678;
        initial.fp_sign_exp[0] = test->src_se;
        initial.fp_significand[0] = test->src_sig;
        initial.fp_sign_exp[1] = test->dst_se;
        initial.fp_significand[1] = test->dst_sig;
        CHECK(ops->fpu_set_state(m.c, &initial) == M68KENG_OK);
        put32(&m, L_DATA, 0x12345678);
        set(m.c, R_A(0), L_DATA);
        x = one(&m, test->code, 2, 1);
        CHECK(x.reason == M68KENG_STOP_EXCEPTION && x.pc == L_ENTRY && !x.retired);
        CHECK(x.vector == (bsun ? 48u : 11u) && reg(m.c, M68KENG_REG_PC) == L_ENTRY);
        CHECK(reg(m.c, R_A(0)) == L_DATA && get32(&m, L_DATA) == 0x12345678u);
        if (!bsun)
            expect_fpu(m.c, &initial);
        if (before != failures)
            printf("  profile decline %s\n", test->name);
    }

    /* No host read for an operand that could raise. */
    want.fpcr = 0x0400;
    want.fp_sign_exp[1] = 0x3FFF;
    want.fp_significand[1] = EXC_ONE;
    CHECK(ops->fpu_set_state(m.c, &want) == M68KENG_OK);
    add_range(&m.h, L_DATA, L_DATA + 12, M68KENG_RANGE_READ_HOST);
    m.h.map.generation++;
    set(m.c, R_A(0), L_DATA);
    x = one(&m, load, 2, 1);
    CHECK(x.reason == M68KENG_STOP_EXCEPTION && x.vector == 11 && !x.retired);
    CHECK(m.h.nlog == 0 && reg(m.c, R_A(0)) == L_DATA);
    expect_fpu(m.c, &want);

    /* An inexact store is not written. */
    want.fpcr = 0x0200;
    want.fp_sign_exp[0] = 0x3FFF;
    want.fp_significand[0] = EXC_ONE | 1;
    CHECK(ops->fpu_set_state(m.c, &want) == M68KENG_OK);
    set(m.c, R_A(0), L_DATA + 0x100);
    put32(&m, L_DATA + 0x100, 0x12345678);
    x = one(&m, store, 2, 1);
    CHECK(x.reason == M68KENG_STOP_EXCEPTION && x.vector == 11 && !x.retired);
    CHECK(reg(m.c, R_A(0)) == L_DATA + 0x100 && get32(&m, L_DATA + 0x100) == 0x12345678u);
    expect_fpu(m.c, &want);

    /* A taken FTRAPcc is still reported. */
    x = one(&m, ftrap, 3, 1);
    CHECK(x.reason == M68KENG_STOP_EXCEPTION && x.vector == 7 && !x.retired);
    CHECK(x.pc == L_ENTRY && x.address == L_ENTRY + 6);
    m_close(&m);
}

#undef EXC_ONE
