/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    Raw FMOVEM image, terminal host access, null and idle frame checks.
*/

#define FMOVEM_IMAGE_SIZE (8 * 12)
#define FMOVEM_DATA 0x1801u

static const char *fpu_fmovem_vectors_path;

static int fmovem_read_image(const char *hex, UBYTE *bytes)
{
    if (strnlen(hex, 2 * FMOVEM_IMAGE_SIZE + 1) != 2 * FMOVEM_IMAGE_SIZE)
        return 0;
    for (unsigned i = 0; i < FMOVEM_IMAGE_SIZE; i++)
    {
        unsigned byte;

        if (sscanf(hex + 2 * i, "%2x", &byte) != 1)
            return 0;
        bytes[i] = (UBYTE)byte;
    }
    return 1;
}

static void fmovem_set_bank(struct M68KEngFPUState *state, const UBYTE *image)
{
    for (unsigned i = 0; i < 8; i++, image += 12)
    {
        UQUAD sig = 0;

        for (unsigned j = 4; j < 12; j++)
            sig = sig << 8 | image[j];
        state->fp_sign_exp[i] = (UWORD)(image[0] << 8 | image[1]);
        state->fp_significand[i] = sig;
    }
}

static void t_fpu_fmovem_vectors(void)
{
    struct M68KEngFPUState initial = fpu_reset, want;
    char images[3][2 * FMOVEM_IMAGE_SIZE + 1];
    UBYTE old_ram[FMOVEM_IMAGE_SIZE], new_ram[FMOVEM_IMAGE_SIZE], new_fp[FMOVEM_IMAGE_SIZE];
    unsigned op, ext, count, ea_word, dn, dv, old_a, new_a, cases = 0;
    FILE *file = fopen(fpu_fmovem_vectors_path, "r");
    struct M m;
    int fields;

    if (!file)
    {
        CHECK(0);
        return;
    }
    if (fscanf(file, "%192s", images[0]) != 1 || !fmovem_read_image(images[0], new_fp))
    {
        CHECK(0);
        fclose(file);
        return;
    }
    if (!m_open(&m, MIB, 0, 0))
    {
        CHECK(0);
        m_close(&m);
        fclose(file);
        return;
    }
    m68kjit_test_enable_fpu(m.d);
    fmovem_set_bank(&initial, new_fp);
    initial.fpcr = 0x0000FFF0u;
    initial.fpsr = 0x095D23A8u;
    initial.fpiar = 0x12345678u;
    set(m.c, M68KENG_REG_SR, 0x271Fu);
    m.h.mem[FMOVEM_DATA - 1] = 0xE1;
    m.h.mem[FMOVEM_DATA + FMOVEM_IMAGE_SIZE] = 0xE2;
    while ((fields = fscanf(file, "%x %x %u %x %u %x %x %x %192s %192s %192s",
                            &op, &ext, &count, &ea_word, &dn, &dv, &old_a, &new_a,
                            images[0], images[1], images[2])) == 11)
    {
        const UWORD program[] = {(UWORD)op, (UWORD)ext, (UWORD)ea_word};
        struct M68KEngFPUStep step =
        {
            .size_of = sizeof(step), .pc = L_ENTRY, .opcode = (UWORD)op,
            .extension = (UWORD)ext, .sr = 0x001F, .next_pc = 0xC0FFEEu
        };
        struct M68KEngExit x;

        if ((count != 2 && count != 3) || dn >= 8 ||
            !fmovem_read_image(images[0], old_ram) || !fmovem_read_image(images[1], new_ram) ||
            !fmovem_read_image(images[2], new_fp))
        {
            CHECK(0);
            break;
        }
        cases++;
        want = initial;
        fmovem_set_bank(&want, new_fp);
        set(m.c, R_A(2), old_a);
        for (unsigned i = 0; i < 8; i++)
        {
            step.d[i] = i == dn ? dv : 0x76543200u | (0xFFu ^ (dv & 0xFFu));
            set(m.c, R_D(i), step.d[i]);
        }
        CHECK(ops->fpu_set_state(m.c, &initial) == M68KENG_OK);
        memcpy(m.h.mem + FMOVEM_DATA, old_ram, sizeof(old_ram));
        x = one(&m, program, count, 1);
        CHECK(x.reason == M68KENG_STOP_BUDGET && x.retired == 1 && x.pc == L_ENTRY + 2 * count);
        CHECK(reg(m.c, R_A(2)) == new_a && reg(m.c, M68KENG_REG_SR) == 0x271F);
        for (unsigned i = 0; i < 8; i++)
            CHECK(reg(m.c, R_D(i)) == step.d[i]);
        CHECK(m.h.nlog == 0 && memcmp(m.h.mem + FMOVEM_DATA, new_ram, sizeof(new_ram)) == 0);
        expect_fpu(m.c, &want);

        step.a[2] = old_a;
        CHECK(ops->fpu_set_state(m.c, &initial) == M68KENG_OK);
        memcpy(m.h.mem + FMOVEM_DATA, old_ram, sizeof(old_ram));
        CHECK(ops->fpu_step(m.c, &step) == M68KENG_OK);
        CHECK(step.next_pc == L_ENTRY + 2 * count && step.a[2] == new_a && step.sr == 0x001F);
        CHECK(step.d[dn] == dv && reg(m.c, R_A(2)) == new_a);
        CHECK(m.h.nlog == 0 && memcmp(m.h.mem + FMOVEM_DATA, new_ram, sizeof(new_ram)) == 0);
        CHECK(m.h.mem[FMOVEM_DATA - 1] == 0xE1 && m.h.mem[FMOVEM_DATA + FMOVEM_IMAGE_SIZE] == 0xE2);
        expect_fpu(m.c, &want);
    }
    CHECK(fields == EOF && !ferror(file) && cases == 3072);
    m_close(&m);
    fclose(file);
}

static void t_fpu_fmovem_fault(void)
{
    static const UBYTE operands[36] =
    {
        0x3F, 0xFF, 0, 0, 0x80, 1, 2, 3, 4, 5, 6, 7,
        0xC0, 0x02, 0, 0, 0x90, 9, 8, 7, 6, 5, 4, 3,
        0x7F, 0xFF, 0, 0, 0xC0, 1, 2, 3, 8, 5, 6, 7
    };
    const ULONG data = FMOVEM_DATA;
    const unsigned fp[] = {0, 3, 7};
    struct M68KEngFPUState initial = fpu_reset, stored = fpu_reset, want;
    UBYTE full_image[FMOVEM_IMAGE_SIZE] = {0};
    struct M68KEngExit x;
    struct M m;

    if (!m_open(&m, MIB, 0, 0))
    {
        CHECK(0);
        m_close(&m);
        return;
    }
    m68kjit_test_enable_fpu(m.d);
    add_range(&m.h, data, data + sizeof(operands), RW);
    m.h.map.generation++;
    initial.fpsr = stored.fpsr = 0x01001280u;
    initial.fpiar = stored.fpiar = 0x12345678u;
    for (unsigned i = 0; i < 3; i++)
        memcpy(full_image + 12 * fp[i], operands + 12 * i, 12);
    fmovem_set_bank(&stored, full_image);

    /* A predecrement store visits FP7, FP3, FP0. The host stops on
       the third word of FP3, before the value reaches guest memory. */
    {
        const UWORD code[] = {0xF222, 0xE089};
        UBYTE partial[sizeof(operands)];

        memset(m.h.mem + data, 0xA5, sizeof(operands));
        memset(partial, 0xA5, sizeof(partial));
        memcpy(partial + 24, operands + 24, 12);
        memcpy(partial + 12, operands + 12, 4);
        CHECK(ops->fpu_set_state(m.c, &stored) == M68KENG_OK);
        set(m.c, R_A(2), data + sizeof(operands));
        m.h.stop_armed = 1;
        m.h.stop_addr = data + 16;
        x = one(&m, code, 2, 1);
        CHECK(x.reason == M68KENG_STOP_HOST && x.pc == L_ENTRY && x.retired == 0);
        CHECK(reg(m.c, R_A(2)) == data + sizeof(operands) && m.h.nlog == 9);
        for (unsigned i = 0; i < 9; i++)
        {
            unsigned off = i < 6 ? 24 + 2 * i : 12 + 2 * (i - 6);

            CHECK(logged(&m.h, i, 1, data + off, 2) && m.h.log[i].pc == L_ENTRY &&
                  m.h.log[i].value == ((ULONG)operands[off] << 8 | operands[off + 1]));
        }
        CHECK(memcmp(m.h.mem + data, partial, sizeof(partial)) == 0);
        expect_fpu(m.c, &stored);
    }

    /* A postincrement load commits FP0. Neither the incomplete FP3
       nor the unvisited FP7 changes, and A2 writeback is still pending. */
    {
        const UWORD code[] = {0xF21A, 0xD091};
        struct M68KEngFPUStep step =
        {
            .size_of = sizeof(step), .pc = L_ENTRY, .opcode = code[0],
            .extension = code[1], .a = {[2] = data}, .next_pc = 0xC0FFEEu
        };

        want = initial;
        want.fp_sign_exp[0] = stored.fp_sign_exp[0];
        want.fp_significand[0] = stored.fp_significand[0];
        memcpy(m.h.mem + data, operands, sizeof(operands));
        CHECK(ops->fpu_set_state(m.c, &initial) == M68KENG_OK);
        set(m.c, R_A(2), data);
        x = one(&m, code, 2, 1);
        CHECK(x.reason == M68KENG_STOP_HOST && x.pc == L_ENTRY && x.retired == 0);
        CHECK(reg(m.c, R_A(2)) == data && m.h.nlog == 9);
        for (unsigned i = 0; i < 9; i++)
            CHECK(logged(&m.h, i, 0, data + 2 * i, 2) && m.h.log[i].pc == L_ENTRY);
        CHECK(memcmp(m.h.mem + data, operands, sizeof(operands)) == 0);
        expect_fpu(m.c, &want);

        m.h.nlog = 0;
        CHECK(ops->fpu_set_state(m.c, &initial) == M68KENG_OK);
        CHECK(ops->fpu_step(m.c, &step) == M68KENG_ERR_STATE);
        CHECK(step.a[2] == data && step.next_pc == 0xC0FFEEu && m.h.nlog == 9);
        expect_fpu(m.c, &want);
    }
    m_close(&m);
}

static void t_fpu_fmovem_decode(void)
{
    static const UWORD invalid[][3] =
    {
        {0xF222, 0xD080}, /* Load from predecrement. */
        {0xF212, 0xC080}, /* Predecrement command for a load. */
        {0xF222, 0xF080}, /* Control command for a predecrement store. */
        {0xF212, 0xE080}, /* Predecrement command for a control store. */
        {0xF21A, 0xF080}, /* Store to postincrement. */
        {0xF23A, 0xF080}, /* Store to PC-relative memory. */
        {0xF23A, 0xD080}, /* Load requires a control alterable EA or postincrement. */
        {0xF202, 0xD080}, /* Dn as a memory operand. */
        {0xF23C, 0xD080}, /* Immediate as a memory operand. */
        {0xF212, 0xD180}, /* Reserved bit in a static list. */
        {0xF212, 0xD881}, /* Reserved bits in a dynamic list. */
        {0xF22A, 0xF080}  /* Blocked EA word. */
    };
    const ULONG data = FMOVEM_DATA;
    const UWORD empty[] = {0xF232, 0xD000, 0x0151};
    const UWORD indirect[] = {0xF232, 0xD080, 0x0151};
    struct M68KEngExit x;
    struct M m;

    if (!m_open(&m, MIB, 0, 0))
    {
        CHECK(0);
        m_close(&m);
        return;
    }
    m68kjit_test_enable_fpu(m.d);
    set(m.c, R_A(2), data);
    memset(m.h.mem + data - 12, 0xA5, 24);
    for (unsigned i = 0; i < sizeof(invalid) / sizeof(*invalid); i++)
    {
        if (i == sizeof(invalid) / sizeof(*invalid) - 1)
        {
            add_range(&m.h, L_ENTRY + 4, L_ENTRY + 6, M68KENG_RANGE_READ_HOST);
            m.h.map.generation++;
        }
        x = one(&m, invalid[i], 3, 1);
        CHECK((x.reason == M68KENG_STOP_UNSUPPORTED ||
               (x.reason == M68KENG_STOP_EXCEPTION && x.vector == 11)) &&
              x.pc == L_ENTRY && x.retired == 0 && x.opcode == invalid[i][0]);
        CHECK(reg(m.c, R_A(2)) == data && m.h.nlog == 0);
        for (unsigned j = 0; j < 24; j++)
            CHECK(m.h.mem[data - 12 + j] == 0xA5);
        expect_fpu(m.c, &fpu_fresh);
    }

    /* Replace the old code range. An empty list skips the indirect
       pointer entirely. With FP0 selected the same pointer is needed. */
    m.h.map.num_ranges = 0;
    add_range(&m.h, data, data + 4, M68KENG_RANGE_READ_HOST);
    m.h.map.generation++;
    put32(&m, data, data + 16);
    put32(&m, data + 16, 0x3FFFABCDu);
    put32(&m, data + 20, 0x80000000u);
    put32(&m, data + 24, 0x42u);
    x = one(&m, empty, 3, 1);
    CHECK(x.reason == M68KENG_STOP_BUDGET && x.retired == 1 && x.pc == L_ENTRY + 6);
    CHECK(m.h.nlog == 0 && reg(m.c, R_A(2)) == data);
    expect_fpu(m.c, &fpu_fresh);
    x = one(&m, indirect, 3, 1);
    CHECK(x.reason == M68KENG_STOP_BUDGET && x.retired == 1 && x.pc == L_ENTRY + 6);
    CHECK(m.h.nlog == 2 && logged(&m.h, 0, 0, data, 2) && logged(&m.h, 1, 0, data + 2, 2));
    {
        struct M68KEngFPUState want = fpu_fresh;

        want.fp_sign_exp[0] = 0x3FFFu;
        want.fp_significand[0] = UINT64_C(0x8000000000000042);
        expect_fpu(m.c, &want);
    }
    m_close(&m);
}

static void t_fpu_null_frame(void)
{
    static const UWORD program[] = {0x7401, 0xF327, 0xF35F, 0x7402};
    static const ULONG unsupported[] = {0x40600000u, 0x41010000u, 0x42000000u, 0xFFFFFFFFu};
    static const ULONG idle[] = {0x41000000u, 0x40000000u, 0x41005A5Au};
    const ULONG data = FMOVEM_DATA;
    const UWORD restore[] = {0xF35F};
    const UWORD save[] = {0xF327};
    struct M68KEngFPUState initial = fpu_reset;
    const struct M68KEngFPUState *null_frame = &fpu_fresh;
    struct M68KEngFPUStep step =
    {
        .size_of = sizeof(step), .pc = L_ENTRY, .opcode = 0xF35Fu,
        .sr = 0x271Fu, .extension = 0xFFFFu, .next_pc = 0xC0FFEEu
    };
    struct M68KEngExit x;
    struct M m;

    if (!m_open(&m, MIB, 0, 0))
    {
        CHECK(0);
        m_close(&m);
        return;
    }
    /* A production BASE domain still goes through Line-F. */
    x = one(&m, program + 1, 1, 1);
    CHECK(x.reason == M68KENG_STOP_EXCEPTION && x.vector == 11 && x.opcode == program[1]);
    m68kjit_test_enable_fpu(m.d);

    /* A new CPU is in the reset state: FSAVE writes the null frame and
       leaves the reset image alone. */
    put32(&m, data, 0xFFFFFFFFu);
    set(m.c, R_A(7), data + 4);
    x = one(&m, save, 1, 1);
    CHECK(x.reason == M68KENG_STOP_BUDGET && x.retired == 1 && x.pc == L_ENTRY + 2);
    CHECK(reg(m.c, R_A(7)) == data && get32(&m, data) == 0);
    expect_fpu(m.c, &fpu_fresh);

    for (unsigned i = 0; i < 8; i++)
    {
        initial.fp_sign_exp[i] = 0x3FFFu + i;
        initial.fp_significand[i] = UINT64_C(0x8000000000000000) | i;
    }
    initial.fpcr = 0x0000FFF0u;
    initial.fpsr = 0x095D23A8u;
    initial.fpiar = 0x12345678u;
    CHECK(ops->fpu_set_state(m.c, &initial) == M68KENG_OK);
    put32(&m, data, 0xABCDEF01u);
    m.h.mem[data - 1] = 0xE1;
    m.h.mem[data + 4] = 0xE2;
    set(m.c, R_A(7), data + 4);

    /* Live FP state: FSAVE writes the idle frame and FRESTORE of it keeps
       every register, so the usual save and restore pair loses nothing. */
    x = one(&m, program, 4, 2);
    CHECK(x.reason == M68KENG_STOP_BUDGET && x.retired == 2 && x.pc == L_ENTRY + 4);
    CHECK(reg(m.c, R_A(7)) == data && reg(m.c, R_D(2)) == 1);
    CHECK(get32(&m, data) == 0x41000000u && m.h.mem[data - 1] == 0xE1 && m.h.mem[data + 4] == 0xE2);
    expect_fpu(m.c, &initial);
    x.size_of = sizeof(x);
    CHECK(ops->run(m.c, 2, &x) == M68KENG_OK);
    /* The final MOVEQ's block reaches the A-line appended by one(). */
    CHECK(ended(&x) && x.opcode == 0xA000 && x.retired == 2 && x.pc == L_ENTRY + 8);
    CHECK(reg(m.c, R_A(7)) == data + 4 && reg(m.c, R_D(2)) == 2 && m.h.nlog == 0);
    expect_fpu(m.c, &initial);

    /* A version-zero header is the null frame even with nonzero
       reserved bytes. The prefetched step uses its own active A7. */
    CHECK(ops->fpu_set_state(m.c, &initial) == M68KENG_OK);
    put32(&m, data, 0x00A51234u);
    step.a[7] = data;
    set(m.c, R_A(7), data + 16);
    CHECK(ops->fpu_step(m.c, &step) == M68KENG_OK);
    CHECK(step.a[7] == data + 4 && step.next_pc == L_ENTRY + 2 && step.sr == 0x271F);
    CHECK(reg(m.c, R_A(7)) == data + 16 && get32(&m, data) == 0x00A51234u);
    expect_fpu(m.c, null_frame);

    /* The null FRESTORE put the FPU back in its reset state: FSAVE writes
       the null frame again. */
    put32(&m, data, 0xFFFFFFFFu);
    set(m.c, R_A(7), data + 4);
    x = one(&m, save, 1, 1);
    CHECK(x.reason == M68KENG_STOP_BUDGET && x.retired == 1 && x.pc == L_ENTRY + 2);
    CHECK(reg(m.c, R_A(7)) == data && get32(&m, data) == 0);
    expect_fpu(m.c, null_frame);

    /* An idle frame written by hand, format $41 or $40 with a zero size
       byte and any reserved word, keeps the registers and takes the FPU
       out of its reset state, from live state and from the reset image. */
    for (unsigned i = 0; i < sizeof(idle) / sizeof(*idle); i++)
    {
        CHECK(ops->fpu_set_state(m.c, &initial) == M68KENG_OK);
        put32(&m, data, idle[i]);
        set(m.c, R_A(7), data);
        x = one(&m, restore, 1, 1);
        CHECK(x.reason == M68KENG_STOP_BUDGET && x.retired == 1 && x.pc == L_ENTRY + 2);
        CHECK(reg(m.c, R_A(7)) == data + 4 && get32(&m, data) == idle[i] && m.h.nlog == 0);
        expect_fpu(m.c, &initial);

        put32(&m, data, 0);
        set(m.c, R_A(7), data);
        x = one(&m, restore, 1, 1);
        CHECK(x.reason == M68KENG_STOP_BUDGET && x.retired == 1);
        expect_fpu(m.c, null_frame);
        put32(&m, data, idle[i]);
        set(m.c, R_A(7), data);
        x = one(&m, restore, 1, 1);
        CHECK(x.reason == M68KENG_STOP_BUDGET && x.retired == 1 && reg(m.c, R_A(7)) == data + 4);
        expect_fpu(m.c, null_frame);
        put32(&m, data, 0xFFFFFFFFu);
        x = one(&m, save, 1, 1);
        CHECK(x.reason == M68KENG_STOP_BUDGET && x.retired == 1 && reg(m.c, R_A(7)) == data);
        CHECK(get32(&m, data) == 0x41000000u);
        expect_fpu(m.c, null_frame);
    }

    /* Non-null rejects before the second word could reach a callback. */
    add_range(&m.h, data + 2, data + 4, RW);
    m.h.map.generation++;
    CHECK(ops->fpu_set_state(m.c, &initial) == M68KENG_OK);
    set(m.c, R_A(7), data);
    step.a[7] = data;
    step.next_pc = 0xC0FFEEu;
    for (unsigned i = 0; i < sizeof(unsupported) / sizeof(*unsupported); i++)
    {
        put32(&m, data, unsupported[i]);
        x = one(&m, restore, 1, 1);
        CHECK(x.reason == M68KENG_STOP_UNSUPPORTED && x.pc == L_ENTRY &&
              x.opcode == restore[0] && x.retired == 0);
        CHECK(reg(m.c, R_A(7)) == data && m.h.nlog == 0 && get32(&m, data) == unsupported[i]);
        CHECK(ops->fpu_step(m.c, &step) == M68KENG_ERR_UNSUPPORTED);
        CHECK(step.a[7] == data && step.next_pc == 0xC0FFEEu && m.h.nlog == 0);
        expect_fpu(m.c, &initial);
    }

    put32(&m, data, 0x00001234u);
    m.h.stop_armed = 1;
    m.h.stop_addr = data + 2;
    x = one(&m, restore, 1, 1);
    CHECK(x.reason == M68KENG_STOP_HOST && x.pc == L_ENTRY && x.retired == 0);
    CHECK(reg(m.c, R_A(7)) == data && m.h.nlog == 1 && logged(&m.h, 0, 0, data + 2, 2));
    expect_fpu(m.c, &initial);

    {
        put32(&m, data, 0x44331234u);
        set(m.c, R_A(7), data + 4);
        x = one(&m, save, 1, 1);
        CHECK(x.reason == M68KENG_STOP_HOST && x.pc == L_ENTRY && x.retired == 0);
        CHECK(reg(m.c, R_A(7)) == data + 4 && m.h.nlog == 1 && logged(&m.h, 0, 1, data + 2, 2));
        /* The idle header's high word reached RAM before the host stop. */
        CHECK(get32(&m, data) == 0x41001234u);
        expect_fpu(m.c, &initial);
    }
    m.h.stop_armed = 0;

    /* With no stable version from RAM, decline before the first read.
       A user-mode prefetched step declines even on an ordinary EA. */
    m.h.map.ranges[0].lo = data;
    m.h.map.generation++;
    set(m.c, R_A(7), data);
    x = one(&m, restore, 1, 1);
    CHECK(x.reason == M68KENG_STOP_UNSUPPORTED && x.retired == 0 && m.h.nlog == 0);
    CHECK(reg(m.c, R_A(7)) == data);
    {
        const UWORD indexed_restore[] = {0xF372, 0x0151};

        put32(&m, data, data + 8);
        put32(&m, data + 8, 0);
        set(m.c, R_A(2), data);
        x = one(&m, indexed_restore, 2, 1);
        CHECK(x.reason == M68KENG_STOP_UNSUPPORTED && x.retired == 0 && m.h.nlog == 0);
        CHECK(reg(m.c, R_A(2)) == data);
        expect_fpu(m.c, &initial);
        m.h.map.num_ranges = 0;
        m.h.map.generation++;
        x = one(&m, indexed_restore, 2, 1);
        CHECK(x.reason == M68KENG_STOP_BUDGET && x.retired == 1 && x.pc == L_ENTRY + 4);
        CHECK(reg(m.c, R_A(2)) == data && m.h.nlog == 0);
        expect_fpu(m.c, null_frame);
        CHECK(ops->fpu_set_state(m.c, &initial) == M68KENG_OK);
    }
    step.sr = 0x001Fu;
    put32(&m, data, 0);
    CHECK(ops->fpu_step(m.c, &step) == M68KENG_ERR_UNSUPPORTED);
    CHECK(step.a[7] == data && step.next_pc == 0xC0FFEEu && m.h.nlog == 0);
    step.opcode = 0xF327u;
    step.a[7] = data + 4;
    put32(&m, data, 0x12345678u);
    CHECK(ops->fpu_step(m.c, &step) == M68KENG_ERR_UNSUPPORTED);
    CHECK(step.a[7] == data + 4 && step.next_pc == 0xC0FFEEu && m.h.nlog == 0);
    CHECK(get32(&m, data) == 0x12345678u);
    expect_fpu(m.c, &initial);

    /* One-word FSAVE at the end of RAM never fetches a command word.
       An absolute-long EA consumes its high word from prefetch. */
    put16(&m, MIB - 2, 0xF317);
    CHECK(ops->invalidate(m.d, MIB - 2, 2) == M68KENG_OK);
    x = run_at(m.c, MIB - 2);
    CHECK(x.reason == M68KENG_STOP_PC_OUTSIDE && x.pc == MIB && x.retired == 1);
    CHECK(get32(&m, data) == 0x41000000u && reg(m.c, R_A(7)) == data);
    step.opcode = 0xF339;
    step.sr = 0x271Fu;
    step.extension = 0;
    put16(&m, L_ENTRY + 2, 0xFFFF);
    put16(&m, L_ENTRY + 4, data);
    put32(&m, data, 0xABCDEF01u);
    CHECK(ops->fpu_step(m.c, &step) == M68KENG_OK);
    CHECK(step.next_pc == L_ENTRY + 6 && get32(&m, data) == 0x41000000u);
    expect_fpu(m.c, &initial);

    /* A frame step with EA extension words must not use step->extension when
       those words fall past the end of memory, while a 2-byte frame step at the
       end of RAM still succeeds. */
    {
        const struct { UWORD op; UWORD ext; ULONG pc; ULONG a7; } too_tight[] =
        {
            {0xF32Fu, 0x0000u, MIB - 2, data},              /* FSAVE (0,A7) */
            {0xF337u, 0x0000u, MIB - 2, data},              /* FSAVE (0,A7,D0.W) */
            {0xF338u, (UWORD)data, MIB - 2, data},          /* FSAVE (data).W */
            {0xF339u, 0x0000u, MIB - 2, data},              /* FSAVE (data).L */
            {0xF339u, 0x0000u, MIB - 4, data},              /* FSAVE (data).L */
            {0xF36Fu, 0x0000u, MIB - 2, MIB - 16},          /* FRESTORE (0,A7) */
            {0xF377u, 0x0000u, MIB - 2, MIB - 16},          /* FRESTORE (0,A7,D0.W) */
            {0xF378u, (UWORD)(data + 8), MIB - 2, data},    /* FRESTORE (data+8).W */
            {0xF379u, 0x0000u, MIB - 2, data},              /* FRESTORE (data+8).L */
            {0xF379u, 0x0000u, MIB - 4, data},              /* FRESTORE (data+8).L */
            {0xF37Au, (UWORD)-16, MIB - 2, data},           /* FRESTORE (-16,PC) */
            {0xF37Bu, 0x00F0u, MIB - 2, data},              /* FRESTORE (-16,PC,D0.W) */
        };

        put32(&m, data, 0xABCDEF01u);
        put32(&m, data + 8, 0);
        put32(&m, MIB - 16, 0);
        for (unsigned i = 0; i < sizeof(too_tight) / sizeof(too_tight[0]); i++)
        {
            struct M68KEngFPUStep s =
            {
                .size_of = sizeof(s), .pc = too_tight[i].pc,
                .opcode = too_tight[i].op, .extension = too_tight[i].ext,
                .sr = 0x271Fu, .next_pc = 0xC0FFEEu
            };

            s.a[7] = too_tight[i].a7;
            CHECK(ops->fpu_step(m.c, &s) == M68KENG_ERR_UNSUPPORTED);
            CHECK(s.next_pc == 0xC0FFEEu && get32(&m, data) == 0xABCDEF01u);
            expect_fpu(m.c, &initial);
        }

        /* Exact-fit boundaries: 2-byte FSAVE at MIB-2, 4-byte at MIB-4,
           6-byte abs.l at MIB-6, and 2-byte FRESTORE at MIB-2 all succeed. */
        {
            struct M68KEngFPUStep s =
            {
                .size_of = sizeof(s), .pc = MIB - 2, .opcode = 0xF317u,
                .sr = 0x271Fu, .next_pc = 0xC0FFEEu
            };

            s.a[7] = data;
            CHECK(ops->fpu_step(m.c, &s) == M68KENG_OK);
            CHECK(s.next_pc == MIB && get32(&m, data) == 0x41000000u);

            put32(&m, data, 0xABCDEF01u);
            s.pc = MIB - 4;
            s.opcode = 0xF32Fu;
            s.extension = 0;
            s.next_pc = 0xC0FFEEu;
            CHECK(ops->fpu_step(m.c, &s) == M68KENG_OK);
            CHECK(s.next_pc == MIB && get32(&m, data) == 0x41000000u);

            put32(&m, data, 0xABCDEF01u);
            put16(&m, MIB - 2, (UWORD)data);
            s.pc = MIB - 6;
            s.opcode = 0xF339u;
            s.extension = 0;
            s.next_pc = 0xC0FFEEu;
            CHECK(ops->fpu_step(m.c, &s) == M68KENG_OK);
            CHECK(s.next_pc == MIB && get32(&m, data) == 0x41000000u);

            s.pc = MIB - 2;
            s.opcode = 0xF35Fu;
            s.a[7] = MIB - 16;
            s.next_pc = 0xC0FFEEu;
            CHECK(ops->fpu_step(m.c, &s) == M68KENG_OK);
            CHECK(s.next_pc == MIB && s.a[7] == MIB - 12);
            expect_fpu(m.c, null_frame);
            CHECK(ops->fpu_set_state(m.c, &initial) == M68KENG_OK);
        }
    }

    /* PC-relative frame restore uses the address of the EA word. */
    {
        const UWORD pc_relative[] = {0xF37A, data - (L_ENTRY + 2)};

        put32(&m, data, 0);
        x = one(&m, pc_relative, 2, 1);
        CHECK(x.reason == M68KENG_STOP_BUDGET && x.pc == L_ENTRY + 4 && x.retired == 1);
        expect_fpu(m.c, null_frame);
    }
    m_close(&m);
}
