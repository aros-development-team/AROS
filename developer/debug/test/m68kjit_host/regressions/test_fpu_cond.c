/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.
    Author: Michele Dipace (@kaffeine1)

    FP predicates and control flow, through the engine run and step APIs.
*/

static const char *fpu_cond_vectors_path;

struct FPUCondVector
{
    unsigned predicate, fpsr, fpcr, take, result, decline;
};

enum
{
    COND_FB_W, COND_FB_L, COND_FS_DN, COND_FS_POST, COND_FDB_LOOP,
    COND_FDB_EXPIRE, COND_FTRAP_NONE, COND_FTRAP_W, COND_FTRAP_L
};

static void check_fpu_cond(struct M *m, const struct FPUCondVector *v)
{
    static const struct
    {
        UWORD code[4];
        unsigned n;
    } forms[] =
    {
        {{0xF280, 0xFFE0}, 2},                 /* FBcc.W, negative displacement */
        {{0xF2C0, 0x0001, 0x0020}, 3},         /* FBcc.L, outside word range */
        {{0xF243}, 2},                         /* FScc D3 */
        {{0xF25F}, 2},                         /* FScc (A7)+ */
        {{0xF24B, 0, 0xFFDA}, 3},              /* FDBcc D3, negative displacement */
        {{0xF24B, 0, 0xFFDA}, 3},              /* FDBcc D3, counter expires */
        {{0xF27C}, 2},                         /* FTRAPcc */
        {{0xF27A, 0, 0x4AFC}, 3},              /* FTRAPcc.W #$4AFC */
        {{0xF27B, 0, 0xA000, 0x4AFC}, 4}       /* FTRAPcc.L #$A0004AFC */
    };
    const ULONG data = L_DATA + 1, bytes = 0xA15CB36E;
    const unsigned byte = v->take ? 0xFF : 0;
    struct M68KEngFPUState initial = fpu_reset;
    struct M68KEngFPUState want;

    initial.fpcr = v->fpcr;
    initial.fpsr = v->fpsr;
    initial.fpiar = 0x87654320;
    initial.fp_sign_exp[0] = 0xBFFF;
    initial.fp_significand[0] = UINT64_C(0x8000000000000042);
    want = initial;
    want.fpsr = v->result;

    for (unsigned i = 0; i < sizeof(forms) / sizeof(*forms); i++)
    {
        const unsigned n = forms[i].n;
        struct M68KEngFPUStep step =
        {
            .size_of = sizeof(step), .pc = L_ENTRY, .sr = 0x271B, .next_pc = 0xBADC0FFE,
            .d = {[3] = i == COND_FDB_EXPIRE ? 0xCAFE0000 : 0xCAFE0001}, .a = {[7] = data}
        };
        struct M68KEngFPUStep expected;
        struct M68KEngExit x;
        UWORD code[4];
        ULONG next = L_ENTRY + 2 * n, d3 = step.d[3], a7 = data, memory = bytes;
        int trap = i >= COND_FTRAP_NONE && v->take && !v->decline;
        LONG result = (v->decline || trap) ? M68KENG_ERR_UNSUPPORTED : M68KENG_OK;
        unsigned before = failures;

        memcpy(code, forms[i].code, sizeof(code));
        if (i <= COND_FB_L)
            code[0] |= v->predicate;
        else
            code[1] = v->predicate;
        step.opcode = code[0];
        step.extension = code[1];
        if (!v->decline)
        {
            switch (i)
            {
            case COND_FB_W: if (v->take) next = L_ENTRY + 2 - 0x20; break;
            case COND_FB_L: if (v->take) next = L_ENTRY + 2 + 0x10020; break;
            case COND_FS_DN: d3 = 0xCAFE0000 | byte; break;
            case COND_FS_POST: a7 += 2; memory = (bytes & 0xFF00FFFFu) | (byte << 16); break;
            case COND_FDB_LOOP:
                if (!v->take)
                {
                    d3 = 0xCAFE0000;
                    next = L_ENTRY + 4 - 0x26;
                }
                break;
            case COND_FDB_EXPIRE: if (!v->take) d3 = 0xCAFEFFFF; break;
            default: break;
            }
        }
        memcpy(&expected, &step, sizeof(step));
        if (result == M68KENG_OK)
        {
            expected.next_pc = next;
            expected.d[3] = d3;
            expected.a[7] = a7;
        }
        /* The supplied opcode and first extension take precedence over RAM. */
        put32(m, L_ENTRY, 0xA000A000);
        for (unsigned j = 2; j < n; j++)
            put16(m, L_ENTRY + 2 * j, code[j]);
        put32(m, L_DATA, bytes);
        m->h.nlog = 0;
        CHECK(ops->fpu_set_state(m->c, &initial) == M68KENG_OK);
        CHECK(ops->fpu_step(m->c, &step) == result);
        CHECK(memcmp(&step, &expected, sizeof(step)) == 0);
        CHECK(get32(m, L_DATA) == memory && m->h.nlog == 0);
        expect_fpu(m->c, result == M68KENG_OK ? &want : &initial);

        CHECK(ops->fpu_set_state(m->c, &initial) == M68KENG_OK);
        put32(m, L_DATA, bytes);
        set(m->c, R_D(3), i == COND_FDB_EXPIRE ? 0xCAFE0000 : 0xCAFE0001);
        set(m->c, R_A(7), data);
        x = one(m, code, n, 1);
        if (v->decline || trap)
        {
            CHECK(x.reason == M68KENG_STOP_EXCEPTION && x.vector == (trap ? 7u : 48u));
            CHECK(x.pc == L_ENTRY && x.opcode == code[0] && x.retired == 0);
            CHECK(x.address == (trap ? next : L_ENTRY));
            if (v->decline)
            {
                want.fpsr |= 0x8080u;
                want.fpiar = L_ENTRY;
            }
        }
        else
            CHECK(x.reason == M68KENG_STOP_BUDGET && x.pc == next && x.retired == 1);
        CHECK(reg(m->c, M68KENG_REG_PC) == (trap || v->decline ? L_ENTRY : next));
        CHECK(reg(m->c, R_D(3)) == d3 && reg(m->c, R_A(7)) == a7);
        CHECK(reg(m->c, M68KENG_REG_SR) == 0x271B);
        CHECK(get32(m, L_DATA) == memory && m->h.nlog == 0);
        expect_fpu(m->c, &want);
        if (failures != before)
            printf("  predicate %02x, fpsr %08x, fpcr %04x, opcode %04x, form %u\n",
                   v->predicate, v->fpsr, v->fpcr, (unsigned)code[0], i);
    }
}

static void t_fpu_cond_vectors(void)
{
    FILE *stream = fopen(fpu_cond_vectors_path, "r");
    unsigned count = 0;
    struct FPUCondVector v;
    struct M m;

    CHECK(stream != NULL);
    if (!stream)
        return;
    if (!m_open(&m, MIB, 0, 0))
    {
        CHECK(0);
        m_close(&m);
        fclose(stream);
        return;
    }
    m68kjit_test_enable_fpu(m.d);
    set(m.c, M68KENG_REG_SR, 0x271B);
    while (fscanf(stream, "%x %x %x %u %x %u", &v.predicate, &v.fpsr, &v.fpcr,
                  &v.take, &v.result, &v.decline) == 6)
    {
        check_fpu_cond(&m, &v);
        count++;
    }
    CHECK(feof(stream) && !ferror(stream) && count == 32 * 16 * 2);
    fclose(stream);
    m_close(&m);
}

static void t_fpu_cond_flow(void)
{
    const UWORD program[] = {0x7401, 0xF281, 0x0006, 0x7602, 0xA001, 0x7603};
    const UWORD fnop[] = {0xF280, 0, 0x7404};
    const UWORD fb_loop[] = {0xF2CF, 0xFFFF, 0xFFFE};
    const UWORD fdb[] = {0xF24B, 0, 0x0004};
    const UWORD odd[] = {0xF24B, 0x0000, 0x0021};
    struct M68KEngFPUStep step =
    {
        .size_of = sizeof(step), .pc = L_ENTRY, .opcode = odd[0], .extension = odd[1],
        .next_pc = 0xBADC0FFE, .d = {[3] = 0x12340001}
    };
    struct M68KEngFPUState state = fpu_reset;
    struct M68KEngStats stats = { .size_of = sizeof(stats) };
    struct M68KEngExit x;
    struct M m;

    if (!m_open(&m, MIB, 0, 0))
    {
        CHECK(0);
        m_close(&m);
        return;
    }
    CHECK(ops->caps == M68KENG_CAP_BASE && ops->fpu_profile == M68KENG_FPU_PROFILE_NONE);
    x = one(&m, program, 6, 4);
    CHECK(x.reason == M68KENG_STOP_EXCEPTION && x.vector == 11 && x.pc == L_ENTRY + 2 && x.retired == 1);
    m68kjit_test_enable_fpu(m.d);
    for (unsigned equal = 0; equal <= 1; equal++)
    {
        state.fpsr = equal ? 0x04000000 : 0x01000000;
        CHECK(ops->fpu_set_state(m.c, &state) == M68KENG_OK);
        x = one(&m, program, 6, 1);
        CHECK(x.reason == M68KENG_STOP_BUDGET && x.pc == L_ENTRY + 2 && x.retired == 1);
        CHECK(ops->run(m.c, 1, &x) == M68KENG_OK);
        CHECK(x.reason == M68KENG_STOP_BUDGET && x.pc == L_ENTRY + (equal ? 10u : 6u) && x.retired == 1);
        CHECK(ops->run(m.c, 2, &x) == M68KENG_OK);
        CHECK(ended(&x) && x.retired == 1 && reg(m.c, R_D(3)) == equal + 2);
    }
    state.fpcr = 0x8000;
    state.fpsr = 0x01428028;
    state.fpiar = 0x87654320;
    CHECK(ops->fpu_set_state(m.c, &state) == M68KENG_OK);
    x = one(&m, fnop, 3, 1);
    CHECK(x.reason == M68KENG_STOP_BUDGET && x.pc == L_ENTRY + 4 && x.retired == 1);
    CHECK(ops->run(m.c, 2, &x) == M68KENG_OK);
    CHECK(ended(&x) && x.retired == 1 && reg(m.c, R_D(2)) == 4);
    expect_fpu(m.c, &state);

    set(m.c, R_D(3), 0xABCDFFFF);
    x = one(&m, fdb, 3, 1);
    CHECK(x.reason == M68KENG_STOP_BUDGET && x.pc == L_ENTRY + 8 && x.retired == 1);
    CHECK(reg(m.c, R_D(3)) == 0xABCDFFFE);
    x = one(&m, fb_loop, 3, 1);
    CHECK(x.reason == M68KENG_STOP_BUDGET && x.pc == L_ENTRY && x.retired == 1);
    CHECK(ops->get_stats(m.d, &stats) == M68KENG_OK);
    CHECK(stats.retired == 11);

    put16(&m, L_ENTRY + 4, odd[2]);
    CHECK(ops->fpu_step(m.c, &step) == M68KENG_ERR_UNSUPPORTED);
    CHECK(step.next_pc == 0xBADC0FFE && step.d[3] == 0x12340001);
    expect_fpu(m.c, &state);
    set(m.c, R_D(3), step.d[3]);
    x = one(&m, odd, 3, 2);
    CHECK(x.reason == M68KENG_STOP_EXCEPTION && x.vector == 3 && x.pc == L_ENTRY + 0x25);
    CHECK(x.retired == 1 && reg(m.c, R_D(3)) == 0x12340000);
    m_close(&m);
}

static void t_fpu_cond_ea(void)
{
    const ULONG pointer = L_DATA + 0x100, data = L_DATA + 0x201;
    const UWORD indexed[] = {0xF270, 0x001E, 0x1B22, 0xFFFC, 0x0006};
    const UWORD predec[] = {0xF267, 0x000F};
    struct M68KEngFPUState initial = fpu_reset;
    struct M68KEngFPUState want;
    struct M68KEngExit x;
    struct M m;

    if (!m_open(&m, MIB, 0, 0))
    {
        CHECK(0);
        m_close(&m);
        return;
    }
    m68kjit_test_enable_fpu(m.d);
    add_range(&m.h, pointer, pointer + 4, M68KENG_RANGE_READ_HOST);
    add_range(&m.h, data, data + 1, M68KENG_RANGE_WRITE_HOST);
    m.h.map.generation++;
    set(m.c, M68KENG_REG_SR, 0x271F);
    set(m.c, R_A(0), pointer - 4);
    set(m.c, R_D(1), 4);
    put32(&m, pointer, data - 6);
    put32(&m, data - 1, 0xA1234567);
    initial.fpsr = 0x015D4628;
    initial.fpiar = 0xDEADBEEE;
    want = initial;
    want.fpsr |= 0x8080;
    CHECK(ops->fpu_set_state(m.c, &initial) == M68KENG_OK);
    x = one(&m, indexed, 5, 1);
    CHECK(x.reason == M68KENG_STOP_BUDGET && x.pc == L_ENTRY + 10 && x.retired == 1);
    CHECK(m.h.nlog == 3 && logged(&m.h, 0, 0, pointer, 2) &&
          logged(&m.h, 1, 0, pointer + 2, 2) && logged(&m.h, 2, 1, data, 1));
    CHECK(m.h.log[2].pc == L_ENTRY && m.h.log[2].value == 0xFF);
    CHECK(get32(&m, data - 1) == 0xA1FF4567 && reg(m.c, R_A(0)) == pointer - 4);
    expect_fpu(m.c, &want);

    initial.fpcr = 0x8000;
    CHECK(ops->fpu_set_state(m.c, &initial) == M68KENG_OK);
    x = one(&m, indexed, 5, 1);
    CHECK(x.reason == M68KENG_STOP_EXCEPTION && x.vector == 48 && x.pc == L_ENTRY && !x.retired);
    CHECK(x.address == L_ENTRY && x.opcode == indexed[0]);
    CHECK(m.h.nlog == 0 && get32(&m, data - 1) == 0xA1FF4567);
    CHECK(reg(m.c, R_A(0)) == pointer - 4);
    want = initial;
    want.fpsr |= 0x8080u;
    want.fpiar = L_ENTRY;
    expect_fpu(m.c, &want);

    /* Exercise the quiet FScc write-abort case from its original state. */
    CHECK(ops->fpu_set_state(m.c, &initial) == M68KENG_OK);
    set(m.c, R_A(7), data + 2);
    m.h.stop_addr = data;
    m.h.stop_armed = 1;
    x = one(&m, predec, 2, 1);
    CHECK(x.reason == M68KENG_STOP_HOST && x.pc == L_ENTRY && !x.retired);
    CHECK(m.h.nlog == 1 && logged(&m.h, 0, 1, data, 1));
    CHECK(reg(m.c, R_A(7)) == data + 2 && reg(m.c, M68KENG_REG_SR) == 0x271F);
    expect_fpu(m.c, &initial);
    m.h.stop_armed = 0;
    x = one(&m, predec, 2, 1);
    CHECK(x.reason == M68KENG_STOP_BUDGET && x.pc == L_ENTRY + 4 && x.retired == 1);
    CHECK(m.h.nlog == 1 && logged(&m.h, 0, 1, data, 1) && reg(m.c, R_A(7)) == data);
    expect_fpu(m.c, &initial);
    m_close(&m);
}

static void t_fpu_cond_decode(void)
{
    static const UWORD invalid[][4] =
    {
        {0xF2A0, 0},                /* Reserved FBcc predicate. */
        {0xF240, 0x002F},           /* Reserved FScc predicate. */
        {0xF240, 0x800F},           /* Reserved extension bits. */
        {0xF27D, 0x000F},           /* Reserved EA. */
        {0xF0C0, 0},                /* Wrong coprocessor. */
        {0xF38F, 0}                 /* Reserved coprocessor 1 type. */
    };
    static const UWORD missing[][4] =
    {
        {0xF2CF, 0, 0x0020},        /* Taken FBcc.L, blocked low displacement. */
        {0xF24B, 0, 0xFFF0},        /* FDBcc, blocked displacement. */
        {0xF269, 0x000F, 0x0010},   /* FScc, blocked EA displacement. */
        {0xF27A, 0x000F, 0x4AFC},   /* Taken FTRAPcc.W, blocked operand. */
        {0xF27B, 0, 0, 0x4AFC}     /* Untaken FTRAPcc.L, blocked operand. */
    };
    const UWORD trap[] = {0x7401, 0xF27B, 0x000F, 0, 0x4AFC};
    struct M68KEngFPUState initial = fpu_reset;
    struct M68KEngExit x;
    struct M m;

    if (!m_open(&m, MIB, 0, 0))
    {
        CHECK(0);
        m_close(&m);
        return;
    }
    m68kjit_test_enable_fpu(m.d);
    initial.fpsr = 0x015D4628;
    CHECK(ops->fpu_set_state(m.c, &initial) == M68KENG_OK);
    x = one(&m, trap, 5, 4);
    CHECK(x.reason == M68KENG_STOP_EXCEPTION && x.vector == 7 && x.retired == 1);
    CHECK(x.pc == L_ENTRY + 2 && x.address == L_ENTRY + 10 && x.opcode == 0xF27B);
    CHECK(reg(m.c, M68KENG_REG_PC) == x.pc && reg(m.c, R_D(2)) == 1);
    expect_fpu(m.c, &initial);

    for (unsigned i = 0; i < sizeof(invalid) / sizeof(*invalid); i++)
    {
        x = one(&m, invalid[i], 4, 1);
        CHECK(x.reason == M68KENG_STOP_EXCEPTION && x.vector == 11 && x.pc == L_ENTRY && !x.retired);
        CHECK(m.h.nlog == 0);
        expect_fpu(m.c, &initial);
    }
    add_range(&m.h, L_ENTRY + 4, L_ENTRY + 6, M68KENG_RANGE_READ_HOST);
    m.h.map.generation++;
    set(m.c, R_D(3), 0x12340001);
    set(m.c, R_A(1), L_DATA);
    put32(&m, L_DATA + 0x10, 0xAABBCCDD);
    for (unsigned i = 0; i < sizeof(missing) / sizeof(*missing); i++)
    {
        x = one(&m, missing[i], 4, 1);
        CHECK(x.reason == M68KENG_STOP_EXCEPTION && x.vector == 11 && x.pc == L_ENTRY && !x.retired);
        CHECK(m.h.nlog == 0 && reg(m.c, R_D(3)) == 0x12340001);
        CHECK(get32(&m, L_DATA + 0x10) == 0xAABBCCDD);
        expect_fpu(m.c, &initial);
    }
    m_close(&m);
}
