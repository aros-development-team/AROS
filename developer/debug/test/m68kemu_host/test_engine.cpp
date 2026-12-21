/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    Host-side test: the CPU driver with an engine under the interpreter
    (m68kemu_engine.h). Two small engines stand in for a real one. The
    first declines every instruction: each instruction goes through the
    hand-over of the registers and is then the interpreter's. The second
    executes MOVEQ itself and declines the rest: values and flags an
    engine writes come back to the interpreter. A program must end as it
    does without an engine. An opt-in FPU stub also records which path
    and CPU complete each selected instruction.

    The first instruction of a CPU is always the interpreter's: the core
    starts with a check pending, and the engine takes over only at a plain
    instruction boundary. The counts below have it.
*/
#include "m68kemu_intern.h"
#include "m68kemu_thunks.h"
#define M68KEMU_HOST_WITH_MOIRA
#include "m68kemu_host_stubs.inc"

/* Stub thunk tables */
const struct M68KThunkEntry m68kemu_thunks_exec[] = { { 0, nullptr } };
const ULONG m68kemu_thunks_exec_count = 0;
const struct M68KThunkEntry m68kemu_thunks_dos[] = { { 0, nullptr } };
const ULONG m68kemu_thunks_dos_count = 0;

extern "C" {
ULONG M68KEmu_OpenLibrary(struct M68KEmuContext *, const char *) { return 0; }
ULONG M68KEmu_LoadM68KLibrary(struct M68KEmuContext *, const char *, ULONG) { return 0; }
}

#include "../../rom/m68kemu/m68kemu_memory.c"
#include "../../rom/m68kemu/Moira/Moira/Moira.cpp"
#include "../../rom/m68kemu/Moira/Moira/MoiraDebugger.cpp"
#include "../../rom/m68kemu/m68kemu_moira.cpp"

#include <cstdio>
#include <cstring>
#include <hardware/cpu/cpu_m68k.h>

static int pass = 0, fail = 0;
#define TEST(n) printf("  %-58s ", n)
#define OK() do { printf("PASS\n"); pass++; } while(0)
#define NG(m) do { printf("FAIL: %s\n", m); fail++; return; } while(0)
#define CHK(c,m) do { if(!(c)) NG(m); } while(0)

/* ---- the two test engines ------------------------------------------------ */

struct FPUObservation
{
    ULONG cpu, pc, sr, sp, fpsr, fpcr;
    UQUAD fp0;
    bool from_run;
};

struct TestDomain
{
    struct M68KEmuContext *ctx;
    bool  moveq;            /* execute MOVEQ, decline the rest */
    bool  no_cpu;           /* cpu_create fails */
    bool  no_run;           /* run() fails */
    ULONG cpus, made, runs, retired, invalidations, destroyed;
    ULONG native_fpu_pc, fpu_count, fpu_attempts;
    FPUObservation fp[16];
    ULONG fp_exit_pc, fp_vector, fp_address, fp_exits;  /* an FPU exception exit */
    bool  zero_trap;        /* at that exit, ILLEGAL at address 0: a jump there shows */
    ULONG fp_format, fp_ea;                             /* its 1.2 members */
    ULONG fp_a2_add = 12;                               /* A2 the exit leaves done */
    /* an exception the stand-in step takes once at step_pc (interface 1.2) */
    ULONG step_pc, step_vector, step_format, step_exceptions;
};

struct TestCPU
{
    TestDomain *dom;
    ULONG reg[M68KENG_REG_COUNT];
    ULONG id;
    struct M68KEngFPUState fpu;
};

static LONG e_domain_create(const struct M68KEngHost *, APTR, struct M68KEngMap *, ULONG, struct M68KEngDomain **)
{
    return M68KENG_ERR_UNSUPPORTED;     /* the tests make their domain themselves */
}

static LONG e_domain_destroy(struct M68KEngDomain *domain)
{
    TestDomain *d = (TestDomain *)domain;

    if (d->cpus)
        return M68KENG_ERR_STATE;
    d->destroyed++;
    return M68KENG_OK;
}

static LONG e_invalidate(struct M68KEngDomain *domain, ULONG, ULONG)
{
    ((TestDomain *)domain)->invalidations++;
    return M68KENG_OK;
}

static LONG e_cpu_create(struct M68KEngDomain *domain, APTR, struct M68KEngCPU **cpu)
{
    TestDomain *d = (TestDomain *)domain;
    TestCPU *c;

    if (!d || !cpu)
        return M68KENG_ERR_ARG;
    *cpu = nullptr;
    if (d->no_cpu)
        return M68KENG_ERR_NOMEM;
    c = new TestCPU();
    c->dom = d;
    c->reg[M68KENG_REG_SR] = M68KENG_SR_AT_CREATE;
    d->cpus++;
    d->made++;
    c->id = d->made;
    c->fpu.size_of = sizeof(c->fpu);
    c->fpu.version = M68KENG_FPU_STATE_V1;
    c->fpu.internal_version = M68KENG_FPU_INTERNAL_V1;
    *cpu = (struct M68KEngCPU *)c;
    return M68KENG_OK;
}

static LONG e_cpu_destroy(struct M68KEngCPU *cpu)
{
    TestCPU *c = (TestCPU *)cpu;

    c->dom->cpus--;
    delete c;
    return M68KENG_OK;
}

static LONG e_get_reg(struct M68KEngCPU *cpu, ULONG reg, ULONG *value)
{
    if (!cpu || !value || reg >= M68KENG_REG_COUNT)
        return M68KENG_ERR_ARG;
    *value = ((TestCPU *)cpu)->reg[reg];
    return M68KENG_OK;
}

static LONG e_set_reg(struct M68KEngCPU *cpu, ULONG reg, ULONG value)
{
    if (!cpu || reg >= M68KENG_REG_COUNT)
        return M68KENG_ERR_ARG;
    if (reg == M68KENG_REG_SR)
    {
        /* only a status register inside the model, and only its defined bits */
        if ((value & M68KENG_SR_MODEL_MASK) != M68KENG_SR_MODEL_VALUE)
            return M68KENG_ERR_UNSUPPORTED;
        value &= M68KENG_SR_DEFINED;
    }
    ((TestCPU *)cpu)->reg[reg] = value;
    return M68KENG_OK;
}

static void e_fpu_complete(TestCPU *c, ULONG pc, ULONG sr, ULONG sp, bool from_run)
{
    TestDomain *d = c->dom;

    if (d->fpu_count < sizeof(d->fp) / sizeof(*d->fp))
        d->fp[d->fpu_count] = {c->id, pc, sr, sp, c->fpu.fpsr, c->fpu.fpcr,
                              c->fpu.fp_significand[0], from_run};
    d->fpu_count++;
    c->fpu.fpsr++;
    c->fpu.fpiar = pc;
}

static LONG e_fpu_step(struct M68KEngCPU *cpu, struct M68KEngFPUStep *step)
{
    auto *c = (TestCPU *)cpu;
    c->dom->fpu_attempts++;
    if (step->size_of < M68KENG_FPU_V1_SIZE_STEP)
        return M68KENG_ERR_SIZE;
    TestDomain *d = c->dom;
    if (d->step_vector && step->pc == d->step_pc && step->size_of >= M68KENG_FPU_V12_SIZE_STEP)
    {
        /* format 0: an exception held from an earlier instruction, taken
           before this one, which does nothing. Format 3 only after a move
           out, here FMOVE.S FP0,(A2)+: its store and A2 are done. */
        if (d->step_format == 3 && (step->opcode != 0xF21A || step->extension != 0x6400))
            return M68KENG_ERR_ARG;
        step->vector = d->step_vector;
        step->format = d->step_format;
        step->ea = 0;
        step->stacked_pc = step->pc;
        if (d->step_format == 3)
        {
            step->ea = step->a[2];
            m68k_write32(d->ctx, step->a[2], 0x3FC00000);     /* 1.5 */
            step->a[2] += 4;
            step->stacked_pc = step->next_pc = step->pc + 4;
        }
        d->step_vector = 0;
        d->step_exceptions++;
        return M68KENG_OK;
    }
    if (step->opcode == 0xF200 && step->extension == 2)
        return M68KENG_ERR_STATE;       /* a step that fails: the program stops */
    if (step->opcode != 0xF200 || step->extension != 0)
        return M68KENG_ERR_UNSUPPORTED;
    e_fpu_complete(c, step->pc, step->sr, step->a[7], false);
    step->d[3] = 0x89ABCDEF;
    step->a[2] += 12;
    step->next_pc = step->pc + 4;
    return M68KENG_OK;
}

static LONG e_fpu_get(struct M68KEngCPU *cpu, struct M68KEngFPUState *state)
{
    if (state->size_of < M68KENG_FPU_V1_SIZE_STATE)
        return M68KENG_ERR_SIZE;
    TestCPU *c = (TestCPU *)cpu;
    /* A synthetic pending frame belongs only to its current CPU. */
    ULONG size_of = state->size_of;
    *state = c->fpu;
    state->size_of = size_of;
    return M68KENG_OK;
}

static LONG e_fpu_set(struct M68KEngCPU *cpu, const struct M68KEngFPUState *state)
{
    if (state->size_of < M68KENG_FPU_V1_SIZE_STATE || state->internal_size ||
        state->internal_version != M68KENG_FPU_INTERNAL_V1)
        return M68KENG_ERR_SIZE;
    ((TestCPU *)cpu)->fpu = *state;
    return M68KENG_OK;
}

static LONG e_run(struct M68KEngCPU *cpu, ULONG budget, struct M68KEngExit *x)
{
    TestCPU *c = (TestCPU *)cpu;
    TestDomain *d;
    ULONG n = 0, pc;

    if (!c || !x || !budget || budget > M68KENG_MAX_BUDGET)
        return M68KENG_ERR_ARG;
    if (x->size_of < M68KENG_V1_SIZE_EXIT)
        return M68KENG_ERR_SIZE;
    d = c->dom;
    if (d->no_run)
        return M68KENG_ERR_STATE;
    d->runs++;
    x->opcode = x->vector = x->address = 0;
    x->text[0] = 0;
    if (x->size_of >= M68KENG_V12_SIZE_EXIT)
        x->format = x->ea = 0;
    for (;;)
    {
        UWORD op;

        pc = c->reg[M68KENG_REG_PC];
        if (n >= budget)
        {
            x->reason = M68KENG_STOP_BUDGET;
            break;
        }
        if (pc & 1)
        {
            x->reason = M68KENG_STOP_EXCEPTION;     /* address error */
            x->vector = 3;
            break;
        }
        if (pc >= d->ctx->mem_size - 1)
        {
            x->reason = M68KENG_STOP_PC_OUTSIDE;
            x->address = pc;
            break;
        }
        op = m68k_read16(d->ctx, pc);
        if (pc == d->fp_exit_pc && d->fp_vector)
        {
            /* work the instruction committed before it raised: A2 as an
               (A2)+ operand leaves it; the host must not do it again */
            c->reg[M68KENG_REG_A0 + 2] += d->fp_a2_add;
            if (d->zero_trap)
            {
                d->ctx->mem[0] = 0x4A;
                d->ctx->mem[1] = 0xFC;
            }
            x->reason = M68KENG_STOP_EXCEPTION;
            x->vector = d->fp_vector;
            x->opcode = op;
            x->address = d->fp_address;
            if (x->size_of >= M68KENG_V12_SIZE_EXIT)
            {
                x->format = d->fp_format;
                x->ea = d->fp_ea;
                if (d->fp_format == 3)
                    m68k_write32(d->ctx, d->fp_ea, 0x3FC00000);   /* the move out's store: 1.5 */
            }
            d->fp_exits++;
            break;
        }
        if (pc == d->native_fpu_pc && op == 0xF200 && m68k_read16(d->ctx, pc + 2) == 0)
        {
            e_fpu_complete(c, pc, c->reg[M68KENG_REG_SR], c->reg[M68KENG_REG_A7], true);
            c->reg[M68KENG_REG_PC] = pc + 4;
            n++;
            continue;
        }
        if (!d->moveq || (op & 0xF100) != 0x7000)
        {
            x->reason = (op & 0xF000) == 0xA000 ? M68KENG_STOP_ALINE : M68KENG_STOP_UNSUPPORTED;
            x->opcode = op;
            if (x->reason == M68KENG_STOP_UNSUPPORTED)
                strcpy(x->text, "declined");
            break;
        }
        /* MOVEQ #imm,Dn: N and Z from the value, V and C clear, X as it was */
        LONG v = (BYTE)(op & 0xFF);
        ULONG sr = c->reg[M68KENG_REG_SR] & ~0x000FUL;

        c->reg[M68KENG_REG_D0 + ((op >> 9) & 7)] = (ULONG)v;
        c->reg[M68KENG_REG_SR] = sr | (v < 0 ? 8 : 0) | (v == 0 ? 4 : 0);
        c->reg[M68KENG_REG_PC] = pc + 2;
        n++;
    }
    d->retired += n;
    x->pc = pc;
    x->retired = n;
    return M68KENG_OK;
}

static LONG e_get_stats(struct M68KEngDomain *domain, struct M68KEngStats *stats)
{
    TestDomain *d = (TestDomain *)domain;

    if (!d || !stats)
        return M68KENG_ERR_ARG;
    if (stats->size_of < M68KENG_V1_SIZE_STATS)
        return M68KENG_ERR_SIZE;
    /* these engines translate nothing */
    stats->blocks_translated = stats->insns_translated = stats->code_resets = stats->code_bytes = 0;
    stats->cpus = d->cpus;
    stats->runs = d->runs;
    stats->invalidations = d->invalidations;
    stats->retired = d->retired;
    return M68KENG_OK;
}

static const struct M68KEngOps test_ops =
{
    M68KENG_V1_SIZE_OPS, M68KENG_ABI_MAJOR, M68KENG_ABI_MINOR_BASE, M68KENG_CAP_BASE, 16,
    "test engine",
    e_domain_create, e_domain_destroy, e_invalidate, e_cpu_create, e_cpu_destroy,
    e_get_reg, e_set_reg, e_run, e_get_stats, M68KENG_FPU_PROFILE_NONE,
    nullptr, nullptr, nullptr
};

/* a context whose program runs with the test engine, as M68KEMU_CPU would set it */
static struct M68KEmuContext *with_engine(struct M68KEmuLibBase *base, TestDomain *d, int mode)
{
    struct M68KEmuContext *ctx = M68KEmu_CreateContext(base);

    if (!ctx)
        return nullptr;
    d->ctx = ctx;
    ctx->eng_ops = &test_ops;
    ctx->eng_domain = (struct M68KEngDomain *)d;
    ctx->eng_mode = mode;
    ctx->eng_run = TRUE;
    ctx->m68k_argptr = ctx->m68k_argsize = ctx->m68k_sysbase = 0;
    return ctx;
}

static ULONG words(struct M68KEmuContext *ctx, const UWORD *w, unsigned n)
{
    ULONG a = M68KEmu_HeapAlloc(ctx, 2 * n, 0);

    for (unsigned i = 0; a && i < n; i++)
        m68k_write16(ctx, a + 2 * i, w[i]);
    return a;
}

static const UWORD prog_42[] = { 0x702A, 0x4E75 };                 /* MOVEQ #42,D0; RTS */
/* MOVEQ #0,D0; MOVEQ #10,D1; loop: ADD.W D1,D0; SUBQ.W #1,D1; BNE.S loop; RTS */
static const UWORD prog_sum[] = { 0x7000, 0x720A, 0xD041, 0x5341, 0x66FA, 0x4E75 };
/* NOP; MOVEQ #-1,D1; BPL.S bad; MOVEQ #0,D1; BNE.S bad; BMI.S bad; MOVEQ #7,D0; RTS; bad: MOVEQ #99,D0; RTS */
static const UWORD prog_flags[] = { 0x4E71, 0x72FF, 0x6A0A, 0x7200, 0x6606, 0x6B04, 0x7007, 0x4E75, 0x7063, 0x4E75 };

static const struct M68KEngOps fpu_ops =
{
    M68KENG_V11_SIZE_FPU_STEP_OPS, M68KENG_ABI_MAJOR, M68KENG_ABI_MINOR_FPU,
    M68KENG_CAP_BASE | M68KENG_CAP_FPU, 16, "test FPU engine",
    e_domain_create, e_domain_destroy, e_invalidate, e_cpu_create, e_cpu_destroy,
    e_get_reg, e_set_reg, e_run, e_get_stats, M68KENG_FPU_PROFILE_68040,
    e_fpu_get, e_fpu_set, e_fpu_step
};

static struct M68KEmuContext *with_fpu(struct M68KEmuLibBase *base, TestDomain *d)
{
    auto *ctx = with_engine(base, d, M68KCPU_ENGINE);
    if (ctx)
    {
        ctx->eng_host.fpu_profile = M68KENG_FPU_PROFILE_68040;
        ctx->eng_ops = &fpu_ops;
    }
    return ctx;
}

/* an engine of interface 1.2 that offers FPU exception delivery, and a
   domain made with it, as eng_open() makes one */
static const struct M68KEngOps fpu_exc_ops =
{
    M68KENG_V11_SIZE_FPU_STEP_OPS, M68KENG_ABI_MAJOR, M68KENG_ABI_MINOR_FPU_EXC,
    M68KENG_CAP_BASE | M68KENG_CAP_FPU | M68KENG_CAP_FPU_EXC, 16, "test FPU exception engine",
    e_domain_create, e_domain_destroy, e_invalidate, e_cpu_create, e_cpu_destroy,
    e_get_reg, e_set_reg, e_run, e_get_stats, M68KENG_FPU_PROFILE_68040,
    e_fpu_get, e_fpu_set, e_fpu_step
};

static struct M68KEmuContext *with_fpu_exc(struct M68KEmuLibBase *base, TestDomain *d)
{
    auto *ctx = with_fpu(base, d);
    if (ctx)
    {
        ctx->eng_ops = &fpu_exc_ops;
        ctx->eng_caps = M68KENG_CAP_BASE | M68KENG_CAP_FPU | M68KENG_CAP_FPU_EXC;
    }
    return ctx;
}

/* the exception the stand-in step takes once at pc */
static void step_exception(TestDomain &d, ULONG pc, ULONG vector, ULONG format)
{
    d.step_pc = pc;
    d.step_vector = vector;
    d.step_format = format;
}

static void t_attnflags(const char *label, UBYTE mode, bool no_cpu, UWORD expected)
{
    TEST(label);
    struct M68KEmuLibBase base = {};
    TestDomain d = {};
    d.no_cpu = no_cpu;
    auto *ctx = (mode == M68KCPU_INTERPRETER) ? M68KEmu_CreateContext(&base) : with_fpu(&base, &d);
    CHK(ctx, "ctx null");
    ctx->eng_mode = mode;
    ctx->m68k_sysbase = M68KEmu_SetupLibBase(ctx, 0, "exec.library", 0, nullptr, 0, nullptr, 0);
    const UWORD program[] = {
        0x2C78, 4,                       /* MOVEA.L 4.W,A6 */
        0x7000,                          /* MOVEQ #0,D0 */
        0x302E, M68K_EXECBASE_ATTNFLAGS, /* MOVE.W AttnFlags(A6),D0 */
        0x0800, AFB_68881,               /* BTST #4,D0 */
        0x6702,                          /* BEQ.S to RTS with the original word */
        0x7001,                          /* MOVEQ #1,D0 if the FPU is present */
        0x4E75                           /* RTS */
    };
    ctx->entry_point = words(ctx, program, sizeof(program) / sizeof(*program));
    CHK(ctx->m68k_sysbase && ctx->entry_point, "startup setup failed");
    const LONG result = M68KEmu_Execute(ctx);
    const UWORD flags = m68k_read16(ctx, ctx->m68k_sysbase + M68K_EXECBASE_ATTNFLAGS);
    M68KEmu_DestroyContext(ctx);
    const LONG startup = (expected & AFF_68881) ? 1 : expected;
    CHK(flags == expected && result == startup, "ExecBase AttnFlags or 68k test of AFF_68881");
    OK();
}

static void t_fpu_root()
{
    TEST("FPU root: fallback, engine run, fallback");
    struct M68KEmuLibBase base = {};
    TestDomain d = {};
    d.moveq = true;
    auto *ctx = with_fpu(&base, &d);
    CHK(ctx, "ctx null");
    const UWORD program[] = {0xF200, 0, 0xF200, 0, 0xF200, 0, 0x702A, 0x4E75};
    ctx->entry_point = words(ctx, program, sizeof(program) / sizeof(*program));
    CHK(ctx->entry_point, "alloc failed");
    d.native_fpu_pc = ctx->entry_point + 4;
    CHK(M68KEmu_Execute(ctx) == 42, "root did not reach RTS");
    CHK(d.fpu_count == 3 && d.fpu_attempts == 2 && d.made == 1 && d.retired == 2,
        "wrong execution counts");
    for (unsigned i = 0; i < 3; i++)
        CHK(d.fp[i].cpu == 1 && d.fp[i].pc == ctx->entry_point + i * 4 &&
            d.fp[i].fpsr == i && d.fp[i].from_run == (i == 1), "root FPU handoff");
    M68KEmu_DestroyContext(ctx);
    OK();
}

static IPTR nested_fpu_thunk(struct M68KEmuContext *ctx, void *cpu)
{
    ULONG regs[15] = {};
    return M68KEmu_Call68k(ctx, cpu, M68KEmu_GetD(cpu, 1), regs);
}

static void t_fpu_child_and_callbacks()
{
    TEST("FPU child, two nested levels and callback slot reuse");
    struct M68KEmuLibBase base = {};
    TestDomain d = {};
    auto *ctx = with_fpu(&base, &d);
    CHK(ctx, "ctx null");
    const UWORD leaf[] = {0xF200, 0, 0x7029, 0x4E75};
    const UWORD callback[] = {0xF200, 0, 0x4E90, 0x4E75};
    const UWORD thunk_code[] = {0xA000, 0, 0, 0};
    const UWORD skip_fp[] = {0x586F, 2, 0x4E73, 0x4E71};  // ADDQ.L #4,2(A7); RTE
    const M68KThunkEntry thunks[] = {{6, nested_fpu_thunk}};
    ULONG entry = words(ctx, leaf, 4), nested = words(ctx, callback, 4);
    ULONG thunk = words(ctx, thunk_code, 4), handler = words(ctx, skip_fp, 4);
    CHK(entry && nested && thunk && handler, "alloc failed");
    ctx->num_libs = 1;
    ctx->libs[0].jt_start = thunk;
    ctx->libs[0].m68k_addr = thunk + 6;
    ctx->libs[0].thunks = thunks;
    ctx->libs[0].num_thunks = 1;
    m68k_write16(ctx, M68KEMU_RTE_ADDR, 0x4E73);
    m68k_write32(ctx, 11 * 4, handler);
    m68k_gil_obtain(ctx);
    ctx->running = TRUE;
    ULONG regs[15] = {};
    CHK(M68KEmu_RunTask(ctx, entry, ctx->stack_top, regs) == 41, "child did not finish");
    CHK(d.cpus == 0 && d.fpu_count == 1 && d.fp[0].fpsr == 0, "child FPU was not fresh");
    {
        AROSMoira outer(ctx);
        outer.setSR(0x2000);
        outer.setA(7, ctx->stack_top);
        CHK(outer.engAttach(), "outer attach failed");
        auto *cpu = reinterpret_cast<TestCPU *>(outer.eng_cpu->cpu);
        cpu->fpu.internal_size = 8; // This belongs to the suspended CPU.
        regs[1] = entry;
        regs[8] = thunk;
        for (ULONG i = 0; i < 2; i++)
        {
            cpu->fpu.fpsr = 30 + i;
            cpu->fpu.fpcr = 0x20 + i;
            cpu->fpu.fp_significand[0] = 0x8000000000000008ULL + i;
            CHK(M68KEmu_Call68k(ctx, &outer, nested, regs) == 41, "nested callback failed");
            const auto &first = d.fp[1 + 2 * i];
            const auto &second = d.fp[2 + 2 * i];
            CHK(first.cpu == 3 && second.cpu == 4 && first.fpsr == 30 + i &&
                second.fpsr == 31 + i, "nested FPU inheritance or slot reuse");
            CHK(first.fpcr == cpu->fpu.fpcr && second.fpcr == cpu->fpu.fpcr &&
                first.fp0 == cpu->fpu.fp_significand[0] &&
                second.fp0 == cpu->fpu.fp_significand[0], "FPCR or raw register bits lost");
            CHK(cpu->fpu.fpsr == 30 + i && cpu->fpu.internal_size == 8,
                "callback changed suspended FPU");
        }
        CHK(M68KEmu_Call68k(ctx, nullptr, entry, regs) == 41, "orphan callback failed");
        CHK(d.fpu_count == 6 && d.fp[5].cpu == 3 && !d.fp[5].fp0 &&
            !d.fp[5].fpsr && !d.fp[5].fpcr, "orphan rebootstrapped with stale FPU");
    }
    M68KEmu_DestroyContext(ctx);
    CHK(!d.cpus && d.destroyed == 1, "callback CPUs outlived their domain");
    OK();
}

class FPUCheckCPU : public AROSMoira
{
public:
    using AROSMoira::AROSMoira;
    unsigned vector_jumps = 0, breaks = 0, watches = 0;
    mutable u32 watch_read_addr = 0;
    mutable unsigned watch_reads = 0;
    u16 read16(u32 addr) const override
    {
        if (watch_read_addr && addr == watch_read_addr)
            watch_reads++;
        return AROSMoira::read16(addr);
    }
    /* The host's own Line-F entry for a completed step goes to RTE_ADDR
       and is undone by engFallback(): it is no guest vector call. */
    void didJumpToVector(int, u32 addr) override { if (addr != M68KEMU_RTE_ADDR) vector_jumps++; }
    void didReachBreakpoint(u32) override { breaks++; }
    void didReachWatchpoint(u32) override { watches++; }
    void sampleIPL(u8 level)
    {
        setIPL(level);
        reg.ipl = level;
    }
};

static void fpu_fallback(AROSMoira &cpu)
{
#ifdef M68KEMU_J5_BASELINE
    cpu.execute();  // Explicit red control uses the previous driver entry.
#else
    cpu.engFallback();
#endif
}

static void t_fpu_arbitration()
{
    TEST("FPU fallback: ordering, prefetch and declined Line-F");
    struct M68KEmuLibBase base = {};
    TestDomain d = {};
    auto *ctx = with_fpu(&base, &d);
    CHK(ctx, "ctx null");
    const UWORD program[] = {0xF200, 0, 0xF200, 0, 0xF200, 0, 0xF200, 1, 0xF000, 0};
    const UWORD rte[] = {0x4E73, 0x4E71};
    ULONG entry = words(ctx, program, sizeof(program) / sizeof(*program));
    ULONG handler = words(ctx, rte, 2);
    ULONG vbr = M68KEmu_HeapAlloc(ctx, 256, 0);
    CHK(entry && handler && vbr, "alloc failed");
    m68k_write32(ctx, vbr + 11 * 4, handler);
    m68k_write32(ctx, vbr + 9 * 4, handler);
    m68k_write32(ctx, vbr + 14 * 4, handler);
    m68k_write32(ctx, vbr + 27 * 4, handler);
    m68k_gil_obtain(ctx);
    {
        FPUCheckCPU cpu(ctx);
        cpu.setModel(Model::M68LC040);
        cpu.reset();
        cpu.setVBR(vbr);
        cpu.setSR(0xA000);
        cpu.setA(7, ctx->stack_top);
        cpu.setA(2, 0x1234);
        cpu.engSetPC(entry);
        // Change both words after prefetch. The selected instruction uses IRD/IRC.
        m68k_write16(ctx, entry, 0x4E71);
        m68k_write16(ctx, entry + 2, 1);
        m68k_write32(ctx, ctx->stack_top - 8, 0x11223344);
        m68k_write32(ctx, ctx->stack_top - 4, 0x55667788);
        cpu.debugger.breakpoints.setAt(entry + 4);
        cpu.debugger.watchpoints.setAt(entry + 6);
        fpu_fallback(cpu);
        CHK(d.fpu_attempts == 1 && d.fpu_count == 1 && cpu.getPC0() == entry + 4 &&
            d.fp[0].sr == 0xA000, "traced instruction did not complete once");
        CHK(cpu.getD(3) == 0x89ABCDEF && cpu.getA(2) == 0x1240, "committed FPU D/A updates");
        CHK(cpu.getPC() == entry + 4 && cpu.getIRD() == 0xF200 && cpu.getIRC() == 0 &&
            cpu.watches == 1 && cpu.breaks == 0, "prefetch or traced breakpoint");
        CHK(!cpu.vector_jumps && !ctx->last_exc && cpu.getA(7) == ctx->stack_top &&
            m68k_read32(ctx, vbr + 11 * 4) == handler &&
            m68k_read32(ctx, ctx->stack_top - 8) == 0x11223344 &&
            m68k_read32(ctx, ctx->stack_top - 4) == 0x55667788, "handled FPU made a frame or vector call");
        cpu.sampleIPL(3);
        fpu_fallback(cpu);
        CHK(ctx->last_exc == 9 && cpu.getPC0() == handler && d.fpu_attempts == 1 &&
            m68k_read32(ctx, cpu.getA(7) + 2) == entry + 4, "pending trace must win");
        cpu.sampleIPL(0);
        cpu.execute();  // RTE through the relocated trace vector.
        CHK(cpu.getPC0() == entry + 4 && cpu.getSR() == 0xA000, "trace RTE");
        cpu.setSR(0x2000);
        cpu.sampleIPL(3);
        fpu_fallback(cpu);
        CHK(cpu.getPC0() == handler && d.fpu_attempts == 1 && ctx->last_exc == 27 &&
            m68k_read32(ctx, cpu.getA(7) + 2) == entry + 4, "eligible IRQ must win");
        cpu.sampleIPL(0);
        cpu.execute();  // RTE through the relocated IRQ vector.
        CHK(cpu.getPC0() == entry + 4 && cpu.getSR() == 0x2000, "IRQ RTE");
        cpu.setSR(0x2300);
        cpu.sampleIPL(3);
        cpu.debugger.breakpoints.setAt(entry + 8);
        unsigned breaks = cpu.breaks;
        fpu_fallback(cpu);
        CHK(d.fpu_attempts == 2 && d.fpu_count == 2 && cpu.getPC0() == entry + 8 &&
            cpu.breaks == breaks + 1, "masked IRQ or post-FPU breakpoint");
        cpu.sampleIPL(0);
        cpu.setUSP(ctx->stack_top - 256);
        cpu.setSR(0x0000);
        cpu.setIPL(3);  // New pin value has yet to be polled by a bus cycle.
        fpu_fallback(cpu);
        CHK(d.fpu_attempts == 3 && d.fpu_count == 3 && d.fp[2].sr == 0 &&
            d.fp[2].sp == ctx->stack_top - 256, "user-mode integer boundary");
        ctx->last_exc = 0;
        fpu_fallback(cpu);
        CHK(cpu.getPC0() == handler && d.fpu_attempts == 3 && ctx->last_exc == 27 &&
            m68k_read32(ctx, cpu.getA(7) + 2) == entry + 12, "FPU prefetch did not latch IRQ");
        cpu.sampleIPL(0);
        cpu.execute();
        CHK(cpu.getPC0() == entry + 12 && cpu.getSR() == 0, "user IRQ RTE");
        fpu_fallback(cpu);
        CHK(ctx->last_exc == 11 && d.fpu_attempts == 4 && d.fpu_count == 3 &&
            cpu.getPC0() == handler && m68k_read16(ctx, cpu.getA(7) + 6) == 11 * 4 &&
            m68k_read32(ctx, cpu.getA(7) + 2) == entry + 12, "declined FPU Line-F frame");
        m68k_write32(ctx, cpu.getA(7) + 2, entry + 16);
        cpu.execute();
        fpu_fallback(cpu);
        CHK(ctx->last_exc == 11 && d.fpu_attempts == 4 && cpu.getPC0() == handler &&
            m68k_read32(ctx, cpu.getA(7) + 2) == entry + 16, "other coprocessor reached FPU");

        ULONG frame = ctx->stack_top - 12;
        cpu.setA(7, frame);
        m68k_write16(ctx, frame, 0x2004);
        m68k_write32(ctx, frame + 2, entry + 8);  // Guest-edited return PC.
        m68k_write16(ctx, frame + 6, 0x202C);
        m68k_write32(ctx, frame + 8, entry + 12);
        cpu.execute();
        CHK(cpu.getPC0() == entry + 8 && cpu.getSR() == 0x2004 &&
            cpu.getA(7) == ctx->stack_top, "RTE must consume a format-2 frame");

        cpu.setA(7, frame);
        cpu.engSetPC(handler);
        m68k_write16(ctx, frame + 6, 0x30DC);
        cpu.execute();
        CHK(ctx->last_exc == 14 && cpu.getPC0() == handler &&
            cpu.getA(7) == frame - 8 && m68k_read16(ctx, frame + 6) == 0x30DC,
            "pinned core reports format error for format 3");
    }
    M68KEmu_DestroyContext(ctx);
    OK();
}

/* An FPU exception exit is delivered by the host once, with the 68040
   frame, and the instruction is not given to the interpreter again. */
static ULONG fpu_steps_until(AROSMoira &cpu, ULONG pc)
{
    ULONG n = 0;
    while (n < 8 && cpu.getPC0() != pc && cpu.ctx->running)
    {
        cpu.runGuestInstructions(false);
        n++;
    }
    return cpu.getPC0();
}

/* the exit the stand-in engine reports for the next FPU instruction */
static void fp_exit(TestDomain &d, ULONG pc, ULONG vector, ULONG address)
{
    d.fp_exit_pc = pc;
    d.fp_vector = vector;
    d.fp_address = address;
}

static void t_fpu_exception_exits()
{
    TEST("FPU exits: FTRAPcc and BSUN frames, no replay");
    struct M68KEmuLibBase base = {};
    TestDomain d = {};
    auto *ctx = with_fpu(&base, &d);
    CHK(ctx, "ctx null");
    /* NOP; FTRAPT.W #$1234; NOP; FBGT.W *+4; NOP; FDIV.X FP0,FP0 */
    const UWORD program[] = {0x4E71, 0xF27A, 0x000F, 0x1234, 0x4E71, 0xF292, 0x0002, 0x4E71,
                             0xF200, 0x0020};
    const UWORD rte[] = {0x4E73, 0x4E71};
    ULONG entry = words(ctx, program, sizeof(program) / sizeof(*program));
    ULONG handler = words(ctx, rte, 2);
    ULONG vbr = M68KEmu_HeapAlloc(ctx, 256, 0);
    CHK(entry && handler && vbr, "alloc failed");
    for (unsigned v : {7u, 11u, 48u, 50u})
        m68k_write32(ctx, vbr + v * 4, handler);
    m68k_gil_obtain(ctx);
    ctx->running = TRUE;
    {
        AROSMoira cpu(ctx);
        cpu.setModel(Model::M68LC040);
        cpu.reset();
        cpu.setVBR(vbr);
        cpu.setSR(0x2000);
        cpu.setA(7, ctx->stack_top);
        cpu.setA(2, 0x2000);
        cpu.engSetPC(entry);

        fp_exit(d, entry + 2, 7, entry + 8);
        ULONG sp = ctx->stack_top - 12;
        CHK(fpu_steps_until(cpu, handler) == handler, "FTRAPcc did not reach its handler");
        CHK(ctx->last_exc == 7 && d.fp_exits == 1 && d.fpu_attempts == 0 && cpu.getA(2) == 0x200C,
            "FTRAPcc went through Line-F or ran twice");
        CHK(cpu.getA(7) == sp && m68k_read16(ctx, sp) == 0x2000 && m68k_read32(ctx, sp + 2) == entry + 8 &&
            m68k_read16(ctx, sp + 6) == 0x201C && m68k_read32(ctx, sp + 8) == entry + 2,
            "FTRAPcc format 2 frame");
        CHK(fpu_steps_until(cpu, entry + 8) == entry + 8 && cpu.getA(7) == ctx->stack_top,
            "RTE from the FTRAPcc frame");

        fp_exit(d, entry + 10, 48, entry + 10);
        sp = ctx->stack_top - 8;
        CHK(fpu_steps_until(cpu, handler) == handler, "BSUN did not reach its handler");
        CHK(ctx->last_exc == 48 && d.fp_exits == 2 && d.fpu_attempts == 0 && cpu.getA(2) == 0x2018,
            "BSUN went through Line-F or ran twice");
        CHK(cpu.getA(7) == sp && m68k_read16(ctx, sp) == 0x2000 && m68k_read32(ctx, sp + 2) == entry + 10 &&
            m68k_read16(ctx, sp + 6) == 0x00C0, "BSUN format 0 frame");
        CHK(fpu_steps_until(cpu, entry + 10) == entry + 10 && cpu.getA(7) == ctx->stack_top,
            "RTE from the BSUN frame retries the instruction");

        /* no frame for the arithmetic exceptions: the program stops */
        fp_exit(d, entry + 16, 50, entry + 20);
        cpu.engSetPC(entry + 14);
        fpu_steps_until(cpu, handler);
        CHK(ctx->eng_fault && ctx->faulted && d.fp_exits == 3 && d.fpu_attempts == 0 &&
            cpu.getPC0() != handler, "an undelivered FPU exception must stop the program");
    }
    M68KEmu_DestroyContext(ctx);
    OK();
}

/* A Line-F FPU step leaves no trace of the Line-F exception it replaces:
   SR, the three stack pointers, the guest's vector 11 and the vector
   table, the stack below the supervisor stack pointer, and the PC after
   the instruction. A failed step stops the program at the instruction
   without an exception. */
static void t_fpu_step_undo()
{
    TEST("FPU Line-F step: no exception left behind");
    struct M68KEmuLibBase base = {};
    TestDomain d = {};
    auto *ctx = with_fpu(&base, &d);
    CHK(ctx, "ctx null");
    /* FMOVE FP0,FP0 (completed by the stub); RTE; the stub's failing step */
    const UWORD program[] = {0xF200, 0, 0x4E71, 0x4E71, 0xF200, 2, 0x4E71};
    const UWORD rte[] = {0x4E73, 0x4E71};
    ULONG entry = words(ctx, program, sizeof(program) / sizeof(*program));
    ULONG rte_at = words(ctx, rte, 2);
    ULONG vbr = M68KEmu_HeapAlloc(ctx, 256, 0);
    CHK(entry && rte_at && vbr, "alloc failed");
    UBYTE table[256], below[16];
    ULONG ssp = ctx->stack_top, usp = ctx->stack_top - 512;
    m68k_gil_obtain(ctx);
    ctx->running = TRUE;
    {
        FPUCheckCPU cpu(ctx);
        cpu.setModel(Model::M68LC040);
        cpu.reset();
        cpu.setVBR(vbr);
        cpu.setSR(0x2000);
        cpu.setA(7, ssp);
        cpu.setUSP(usp);
        cpu.setA(2, 0x3000);
        for (unsigned i = 0; i < 256; i += 4)
            m68k_write32(ctx, vbr + i, 0x00F00000 + i);
        memcpy(below, ctx->mem + ssp - 16, 16);

        const ULONG vectors[] = {rte_at, 0x00012345, 0};      /* a handler, odd, zero */
        for (unsigned v = 0; v < 3; v++)
        {
            /* user mode */
            m68k_write32(ctx, vbr + 11 * 4, vectors[v]);
            memcpy(table, ctx->mem + vbr, 256);
            ULONG attempts = d.fpu_attempts;
            cpu.setSR(0x0000);
            cpu.engSetPC(entry);
            fpu_fallback(cpu);
            CHK(d.fpu_attempts == attempts + 1 && d.fpu_count == attempts + 1, "user step did not complete");
            CHK(cpu.getPC0() == entry + 4 && cpu.getPC() == entry + 4 && cpu.getIRD() == 0x4E71,
                "user step PC or prefetch");
            CHK(cpu.getSR() == 0x0000 && cpu.getA(7) == usp && cpu.getUSP() == usp && cpu.getISP() == ssp,
                "user step changed SR or a stack pointer");
            CHK(!memcmp(table, ctx->mem + vbr, 256) && !memcmp(below, ctx->mem + ssp - 16, 16),
                "user step changed the vector table or the supervisor stack");
            CHK(!ctx->last_exc && !cpu.vector_jumps, "user step took an exception");

            /* supervisor, the first instruction after an RTE */
            cpu.setSR(0x2000);
            cpu.setA(7, ssp - 8);
            m68k_write16(ctx, ssp - 8, 0x2000);
            m68k_write32(ctx, ssp - 6, entry);
            m68k_write16(ctx, ssp - 2, 0x0000);
            memcpy(below, ctx->mem + ssp - 16, 16);
            cpu.engSetPC(rte_at);
            fpu_fallback(cpu);
            CHK(cpu.getPC0() == entry && cpu.getA(7) == ssp, "RTE");
            fpu_fallback(cpu);
            CHK(d.fpu_attempts == attempts + 2 && cpu.getPC0() == entry + 4 && cpu.getIRD() == 0x4E71,
                "step after RTE did not complete");
            CHK(cpu.getSR() == 0x2000 && cpu.getA(7) == ssp && cpu.getUSP() == usp,
                "step after RTE changed SR or a stack pointer");
            CHK(!memcmp(table, ctx->mem + vbr, 256) && !memcmp(below, ctx->mem + ssp - 16, 16),
                "step after RTE changed the vector table or the stack");
            CHK(!ctx->last_exc && !cpu.vector_jumps, "step after RTE took an exception");
        }

        /* a failed step: the program stops at the instruction, nothing taken */
        m68k_write32(ctx, vbr + 11 * 4, rte_at);
        memcpy(table, ctx->mem + vbr, 256);
        cpu.setSR(0x2000);
        cpu.setA(7, ssp);
        cpu.engSetPC(entry + 8);
        fpu_fallback(cpu);
        CHK(ctx->eng_fault && ctx->faulted && cpu.getPC0() == entry + 8 && cpu.getPC() == entry + 8,
            "failed step must stop at the instruction");
        CHK(cpu.getSR() == 0x2000 && cpu.getA(7) == ssp && !ctx->last_exc && !cpu.vector_jumps &&
            !memcmp(table, ctx->mem + vbr, 256), "failed step took an exception");
    }
    M68KEmu_DestroyContext(ctx);
    OK();
}

/* the frame of a 68040 FPU exception at sp: SR, PC, format and vector
   offset, and for format 3 the effective address */
static void fp_frame(struct M68KEmuContext *ctx, ULONG sp, UWORD sr, ULONG pc, UWORD format_vector, ULONG ea)
{
    m68k_write16(ctx, sp, sr);
    m68k_write32(ctx, sp + 2, pc);
    m68k_write16(ctx, sp + 6, format_vector);
    if ((format_vector >> 12) == 3)
        m68k_write32(ctx, sp + 8, ea);
}

/* An RTE of the format 3 frame that the host delivers for a move out
   returns as on a 68040: 12 bytes, SR and PC from the frame, nothing of
   the core's format error left behind. */
static void t_fpu_rte_format3()
{
    TEST("FPU format 3 frame: RTE returns, no format error");
    struct M68KEmuLibBase base = {};
    TestDomain d = {};
    auto *ctx = with_fpu_exc(&base, &d);
    CHK(ctx, "ctx null");
    const UWORD rte[] = {0x4E73, 0x4E71, 0x4E71, 0x4E71};
    ULONG rte_at = words(ctx, rte, 4);
    ULONG vbr = M68KEmu_HeapAlloc(ctx, 256, 0);
    CHK(rte_at && vbr, "alloc failed");
    UBYTE table[256], below[16];
    ULONG ssp = ctx->stack_top, usp = ctx->stack_top - 512, frame = ssp - 12;
    m68k_gil_obtain(ctx);
    ctx->running = TRUE;
    {
        FPUCheckCPU cpu(ctx);
        cpu.setModel(Model::M68LC040);
        cpu.reset();
        cpu.setVBR(vbr);
        cpu.setUSP(usp);
        for (unsigned i = 0; i < 256; i += 4)
            m68k_write32(ctx, vbr + i, rte_at + 4);
        memcpy(table, ctx->mem + vbr, 256);

        /* back to supervisor code */
        cpu.setSR(0x2000);
        cpu.setA(7, frame);
        fp_frame(ctx, frame, 0x2004, rte_at + 6, 0x30D4, 0x12345678);
        memcpy(below, ctx->mem + frame - 16, 16);
        cpu.engSetPC(rte_at);
        fpu_fallback(cpu);
        CHK(cpu.getPC0() == rte_at + 6 && cpu.getSR() == 0x2004 && cpu.getA(7) == ssp,
            "supervisor RTE of a format 3 frame");
        CHK(!ctx->last_exc && !cpu.vector_jumps && !ctx->eng_fault, "the RTE took an exception");
        CHK(!memcmp(table, ctx->mem + vbr, 256) && !memcmp(below, ctx->mem + frame - 16, 16),
            "the RTE changed the vector table or the stack below the frame");

        /* back to user code */
        cpu.setSR(0x2000);
        cpu.setA(7, frame);
        fp_frame(ctx, frame, 0x0000, rte_at + 4, 0x30C4, 0);
        cpu.engSetPC(rte_at);
        fpu_fallback(cpu);
        CHK(cpu.getPC0() == rte_at + 4 && cpu.getSR() == 0x0000 && cpu.getA(7) == usp &&
            cpu.getISP() == ssp, "user RTE of a format 3 frame");
        CHK(!ctx->last_exc && !cpu.vector_jumps, "the user RTE took an exception");

        /* a frame with an odd PC stops the program at the RTE */
        cpu.setSR(0x2000);
        cpu.setA(7, frame);
        fp_frame(ctx, frame, 0x2000, rte_at + 5, 0x30D4, 0);
        cpu.engSetPC(rte_at);
        fpu_fallback(cpu);
        CHK(ctx->eng_fault && ctx->faulted && cpu.getPC0() == rte_at && cpu.getA(7) == frame &&
            !cpu.vector_jumps && !memcmp(table, ctx->mem + vbr, 256), "odd PC in a format 3 frame");
    }
    M68KEmu_DestroyContext(ctx);

    /* As in production: VBR at 0 and the low-memory guard on, which
       refuses the host's m68k_write32() into vector 14. The return must
       not go near the program's vector 14, here the program's exit
       sentinel, which ends the program when it is fetched from. */
    TestDomain d2 = {};
    ctx = with_fpu_exc(&base, &d2);
    CHK(ctx, "ctx null");
    rte_at = words(ctx, rte, 4);
    CHK(rte_at, "alloc failed");
    ssp = ctx->stack_top;
    frame = ssp - 12;
    m68k_gil_obtain(ctx);
    ctx->running = TRUE;
    {
        FPUCheckCPU cpu(ctx);
        cpu.setModel(Model::M68LC040);
        cpu.reset();
        cpu.setVBR(0);
        for (unsigned i = 0; i < 4; i++)
            ctx->mem[14 * 4 + i] = static_cast<UBYTE>(SENTINEL_ADDR >> (24 - 8 * i));
        ctx->low_guard = TRUE;
        cpu.setSR(0x2000);
        cpu.setA(7, frame);
        fp_frame(ctx, frame, 0x2004, rte_at + 6, 0x30D4, 0);
        cpu.engSetPC(rte_at);
        fpu_fallback(cpu);
        CHK(ctx->running && !ctx->faulted && cpu.getPC0() == rte_at + 6 && cpu.getA(7) == ssp,
            "with VBR 0 and the guard on, the return went through vector 14");
        CHK(m68k_read32(ctx, 14 * 4) == SENTINEL_ADDR, "vector 14 was not put back");
        ctx->low_guard = FALSE;

        /* Odd VBR at mem_size - 59: Moira masks bit 0, so vector 14 sits
           at the last 4 bytes of RAM (mem_size - 4). The host must mask
           VBR too, or the write is past RAM and Moira fetches the
           program's vector 14 (here SENTINEL_ADDR). */
        ULONG odd_ssp = ctx->stack_top - 64;
        ULONG odd_frame = odd_ssp - 12;
        ULONG slot14 = ctx->mem_size - 4;
        cpu.setVBR(ctx->mem_size - 59);
        m68k_write32(ctx, slot14, SENTINEL_ADDR);
        cpu.setSR(0x2000);
        cpu.setA(7, odd_frame);
        fp_frame(ctx, odd_frame, 0x2004, rte_at + 6, 0x30D4, 0);
        cpu.engSetPC(rte_at);
        fpu_fallback(cpu);
        CHK(ctx->running && !ctx->faulted && !cpu.vector_jumps && cpu.getPC0() == rte_at + 6 &&
            cpu.getA(7) == odd_ssp, "odd VBR at mem_size - 59 went through the program's vector 14");
        CHK(m68k_read32(ctx, slot14) == SENTINEL_ADDR, "vector 14 at mem_size - 4 was not put back");

        /* Wrapped VBR at 0xFFFFFFC8: slot 14 lands at address 0. The
           shared writer protects that cell, so the real format error
           stays and the host must leave its frame intact. */
        ULONG wrap_ssp = ctx->stack_top - 96;
        ULONG wrap_frame = wrap_ssp - 12;
        cpu.setVBR(0xFFFFFFC8u);
        m68k_write32_raw(ctx, 0, rte_at + 4);
        ctx->low_guard = TRUE;
        ULONG traps = ctx->low_trap_count;
        cpu.setSR(0x2000);
        cpu.setA(7, wrap_frame);
        fp_frame(ctx, wrap_frame, 0x2004, rte_at + 6, 0x30D4, 0);
        cpu.engSetPC(rte_at);
        fpu_fallback(cpu);
        CHK(ctx->running && !ctx->faulted && cpu.vector_jumps == 1 && ctx->last_exc == 14 &&
            cpu.getPC0() == rte_at + 4 && cpu.getA(7) == wrap_frame - 8,
            "wrapped VBR must leave the format error in place");
        CHK(m68k_read32(ctx, 0) == rte_at + 4 && ctx->low_trap_count == traps + 1,
            "the shared writer must refuse to overwrite vector 14 at address 0");
        ctx->low_guard = FALSE;
    }
    M68KEmu_DestroyContext(ctx);

    /* A host that did not ask for the delivery keeps the format error */
    TestDomain d3 = {};
    ctx = with_fpu_exc(&base, &d3);
    CHK(ctx, "ctx null");
    ctx->eng_caps = M68KENG_CAP_BASE | M68KENG_CAP_FPU;
    rte_at = words(ctx, rte, 4);
    vbr = M68KEmu_HeapAlloc(ctx, 256, 0);
    CHK(rte_at && vbr, "alloc failed");
    ssp = ctx->stack_top;
    frame = ssp - 12;
    m68k_gil_obtain(ctx);
    ctx->running = TRUE;
    {
        FPUCheckCPU cpu(ctx);
        cpu.setModel(Model::M68LC040);
        cpu.reset();
        cpu.setVBR(vbr);
        m68k_write32(ctx, vbr + 14 * 4, rte_at + 4);
        cpu.setSR(0x2000);
        cpu.setA(7, frame);
        fp_frame(ctx, frame, 0x2004, rte_at + 6, 0x30D4, 0);
        cpu.engSetPC(rte_at);
        fpu_fallback(cpu);
        CHK(ctx->last_exc == 14 && cpu.getPC0() == rte_at + 4 && cpu.getA(7) == frame - 8,
            "without the capability, a format 3 RTE must stay a format error");
    }
    M68KEmu_DestroyContext(ctx);
    OK();
}

/* As in production: VBR at 0, the table filled by the start for vectors
   2 to 47 only, and the low-memory guard on, so the host cannot write
   the fault stub into vector 48. A BSUN the host enters with that vector
   unset reaches the fault stub, which names vector 48 and the
   instruction; an odd handler address stops the program before any
   fetch from it. */
static void t_fpu_unset_vector()
{
    TEST("FPU exits: an unset or odd vector at VBR 0, guard on");
    for (int odd = 0; odd < 2; odd++)
    {
        struct M68KEmuLibBase base = {};
        TestDomain d = {};
        auto *ctx = with_fpu(&base, &d);
        CHK(ctx, "ctx null");
        /* NOP; FBGT.W *+4; NOP; MOVEQ #42,D0; RTS */
        const UWORD program[] = {0x4E71, 0xF292, 0x0002, 0x4E71, 0x702A, 0x4E75};
        const UWORD odd_code[] = {0x7063, 0x4E75, 0x4E71};  /* MOVEQ #99,D0; RTS */
        ctx->entry_point = words(ctx, program, sizeof(program) / sizeof(*program));
        ULONG code = words(ctx, odd_code, 3);
        CHK(ctx->entry_point && code, "alloc failed");
        /* a vector the program itself set to an odd address */
        if (odd)
            for (unsigned i = 0; i < 4; i++)
                ctx->mem[48 * 4 + i] = (UBYTE)((code + 1) >> (24 - 8 * i));
        fp_exit(d, ctx->entry_point + 2, 48, ctx->entry_point + 2);
        d.zero_trap = true;
        LONG result = M68KEmu_Execute(ctx);
        CHK(d.fp_exits == 1 && ctx->faulted, "the program must stop as a fault");
        if (odd)
            CHK(ctx->eng_fault && result == 20, "an odd handler must stop the program before it runs");
        else
            CHK(!ctx->eng_fault && ctx->last_exc == 48 && ctx->last_exc_pc == ctx->entry_point + 2,
                "an unset vector must reach the fault stub for vector 48 at the instruction");
        M68KEmu_DestroyContext(ctx);
    }
    OK();
}

/* Odd VBR: engKeepLineF() and engEnterHandler() must address the same
   masked vector slot (VBR & ~1) + vector * 4 that Moira uses. */
static void t_fpu_odd_vbr()
{
    TEST("FPU odd VBR: Line-F step undo and host-entered handler");
    struct M68KEmuLibBase base = {};
    TestDomain d = {};
    auto *ctx = with_fpu(&base, &d);
    CHK(ctx, "ctx null");
    const UWORD program[] = {0xF200, 0, 0x4E71, 0x4E71};
    const UWORD rte[] = {0x4E73, 0x4E71};
    ULONG entry = words(ctx, program, 4);
    ULONG rte_at = words(ctx, rte, 2);
    ULONG vbr = M68KEmu_HeapAlloc(ctx, 256, 0);
    CHK(entry && rte_at && vbr, "alloc failed");
    UBYTE table[256] = {};
    ULONG ssp = ctx->stack_top, usp = ctx->stack_top - 512;
    m68k_gil_obtain(ctx);
    ctx->running = TRUE;
    {
        FPUCheckCPU cpu(ctx);
        cpu.setModel(Model::M68LC040);
        cpu.reset();
        cpu.setVBR(vbr | 1U);
        cpu.setSR(0x0000);
        cpu.setA(7, usp);
        cpu.setISP(ssp);
        cpu.setA(2, 0x3000);
        for (unsigned i = 0; i < 256; i += 4)
            m68k_write32(ctx, vbr + i, 0x00F00000 + i);
        m68k_write32(ctx, vbr + 11 * 4, 0x00012345);
        m68k_write32(ctx, vbr + 48 * 4, rte_at);
        m68k_write32(ctx, vbr + 49 * 4, 0xAABBCCDDu);
        memcpy(table, ctx->mem + vbr, 256);

        /* 1. engKeepLineF(): must temporarily redirect masked slot 11 (not slot 11 + 1)
              and restore the whole vector table intact afterwards. */
        ULONG attempts = d.fpu_attempts;
        cpu.engSetPC(entry);
        fpu_fallback(cpu);
        CHK(d.fpu_attempts == attempts + 1 && d.fpu_count == attempts + 1,
            "odd VBR Line-F step did not complete");
        CHK(cpu.getPC0() == entry + 4 && !ctx->last_exc && !cpu.vector_jumps,
            "odd VBR Line-F step took an exception or wrong PC");
        CHK(!memcmp(table, ctx->mem + vbr, 256),
            "odd VBR Line-F step corrupted vector table");

        /* 2. engEnterHandler(): must read masked slot 48 (rte_at), not shifted
              bytes ending in 0xAA from slot 49. */
        cpu.engEnterHandler(48, entry, 0xF292);
        CHK(!ctx->eng_fault && !ctx->faulted && cpu.getPC() == rte_at,
            "odd VBR engEnterHandler read wrong vector slot");
    }
    M68KEmu_DestroyContext(ctx);
    OK();
}

/* An exception the Line-F step takes reaches the program's vector with the
   68040 frame, from user mode too: S set and T clear in SR, the frame on
   the supervisor stack, byte for byte, and the stack pointers back after
   RTE. Format 3 (after a move out) keeps the instruction's registers and
   store, format 0 runs nothing and the instruction runs after RTE; a
   format 0 delivery counts no executed instruction. */
static void t_fpu_step_exception()
{
    TEST("FPU Line-F step: exception frames, user mode included");
    struct M68KEmuLibBase base = {};
    TestDomain d = {};
    auto *ctx = with_fpu_exc(&base, &d);
    CHK(ctx, "ctx null");
    /* FMOVE.S FP0,(A2)+; NOP; NOP; FMOVE.X FP0,FP0; NOP; NOP */
    const UWORD program[] = {0xF21A, 0x6400, 0x4E71, 0x4E71, 0xF200, 0x0000, 0x4E71, 0x4E71};
    const UWORD rte[] = {0x4E73, 0x4E71};
    ULONG entry = words(ctx, program, 8);
    ULONG handler = words(ctx, rte, 2);
    ULONG vbr = M68KEmu_HeapAlloc(ctx, 256, 0);
    ULONG buf = M68KEmu_HeapAlloc(ctx, 16, 0);
    CHK(entry && handler && vbr && buf, "alloc failed");
    UBYTE table[256];
    ULONG ssp = ctx->stack_top, usp = ctx->stack_top - 512;
    ULONG fp2 = entry + 8;
    m68k_gil_obtain(ctx);
    ctx->running = TRUE;
    {
        FPUCheckCPU cpu(ctx);
        cpu.setModel(Model::M68LC040);
        cpu.reset();
        cpu.setVBR(vbr);
        for (unsigned i = 0; i < 256; i += 4)
            m68k_write32(ctx, vbr + i, 0x00F00000 + i);
        m68k_write32(ctx, vbr + 50 * 4, handler);
        m68k_write32(ctx, vbr + 53 * 4, handler);
        memcpy(table, ctx->mem + vbr, 256);
        cpu.setSR(0x2000);
        cpu.setA(7, ssp);
        cpu.setUSP(usp);
        cpu.setA(2, buf);
        cpu.setD(3, 0);

        /* user mode, a move out: format 3 */
        cpu.setSR(0x0000);
        cpu.engSetPC(entry);
        step_exception(d, entry, 53, 3);
        fpu_fallback(cpu);
        CHK(d.step_exceptions == 1 && cpu.getPC0() == handler && ctx->last_exc == 53,
            "format 3 did not reach vector 53");
        CHK(cpu.getSR() == 0x2000 && cpu.getA(7) == ssp - 12 && cpu.getUSP() == usp,
            "format 3: SR or stack pointers in the handler");
        CHK(m68k_read16(ctx, ssp - 12) == 0x0000 && m68k_read32(ctx, ssp - 10) == entry + 4 &&
            m68k_read16(ctx, ssp - 6) == 0x30D4 && m68k_read32(ctx, ssp - 4) == buf,
            "format 3 frame bytes");
        CHK(cpu.getA(2) == buf + 4 && m68k_read32(ctx, buf) == 0x3FC00000 && cpu.getD(3) == 0,
            "format 3 lost the instruction's store or A2");
        CHK(!memcmp(table, ctx->mem + vbr, 256) && !cpu.vector_jumps, "format 3 changed the vector table");
        fpu_fallback(cpu);
        CHK(cpu.getPC0() == entry + 4 && cpu.getSR() == 0x0000 && cpu.getA(7) == usp &&
            cpu.getISP() == ssp, "RTE from the format 3 frame");

        /* user mode, an exception held from an earlier instruction:
           format 0, through the main loop's entry, which counts nothing */
        cpu.engSetPC(fp2);
        step_exception(d, fp2, 50, 0);
        ULONG interp = ctx->eng_interp;
        ULONG ran = cpu.runGuestInstructions(false);
        CHK(d.step_exceptions == 2 && cpu.getPC0() == handler && ctx->last_exc == 50,
            "format 0 did not reach vector 50");
        CHK(ran == 0 && ctx->eng_interp == interp, "a format 0 delivery counted an executed instruction");
        CHK(cpu.getSR() == 0x2000 && cpu.getA(7) == ssp - 8 && cpu.getUSP() == usp,
            "format 0: SR or stack pointers in the handler");
        CHK(m68k_read16(ctx, ssp - 8) == 0x0000 && m68k_read32(ctx, ssp - 6) == fp2 &&
            m68k_read16(ctx, ssp - 2) == 0x00C8, "format 0 frame bytes");
        CHK(cpu.getD(3) == 0 && cpu.getA(2) == buf + 4, "format 0 changed registers");
        fpu_fallback(cpu);
        CHK(cpu.getPC0() == fp2 && cpu.getSR() == 0x0000 && cpu.getA(7) == usp &&
            cpu.getISP() == ssp, "RTE from the format 0 frame");
        ULONG count = d.fpu_count;
        fpu_fallback(cpu);
        CHK(d.fpu_count == count + 1 && cpu.getPC0() == fp2 + 4 && cpu.getD(3) == 0x89ABCDEF,
            "the instruction after RTE did not run");

        /* traced supervisor code: T clear in the handler, kept in the frame */
        cpu.setSR(0xA000);
        cpu.setA(7, ssp);
        cpu.engSetPC(fp2);
        step_exception(d, fp2, 50, 0);
        fpu_fallback(cpu);
        CHK(cpu.getPC0() == handler && cpu.getSR() == 0x2000 && cpu.getA(7) == ssp - 8 &&
            m68k_read16(ctx, ssp - 8) == 0xA000 && m68k_read32(ctx, ssp - 6) == fp2,
            "traced format 0 frame");
        CHK(ctx->last_exc == 50, "a trace was taken before the FPU exception");
        cpu.setSR(0x2000);

        /* odd VBR: Moira masks bit 0, so the host must read and write
           (vbr & ~1) + vector * 4 as well */
        cpu.setVBR(vbr | 1);
        m68k_write32(ctx, vbr + 50 * 4, handler);
        m68k_write32(ctx, vbr + 51 * 4, 0);
        cpu.setSR(0x2000);
        cpu.setA(7, ssp);
        cpu.engSetPC(fp2);
        step_exception(d, fp2, 50, 0);
        fpu_fallback(cpu);
        CHK(!ctx->eng_fault && !ctx->faulted && cpu.getPC0() == handler &&
            m68k_read32(ctx, vbr + 50 * 4) == handler && m68k_read32(ctx, vbr + 51 * 4) == 0,
            "odd VBR did not enter vector 50 from masked slot");
        fpu_fallback(cpu);
        CHK(cpu.getPC0() == fp2 && cpu.getA(7) == ssp, "RTE after odd VBR vector 50");

        /* odd VBR with an unset vector 50 and non-zero bytes in slot 51:
           an unmasked read sees byte 0 of slot 51 instead of 0 and misses
           prepareException()'s fault-stub fill */
        m68k_write32(ctx, vbr + 50 * 4, 0);
        m68k_write32(ctx, vbr + 51 * 4, 0x11223344);
        cpu.setSR(0x2000);
        cpu.setA(7, ssp);
        cpu.engSetPC(fp2);
        step_exception(d, fp2, 50, 0);
        fpu_fallback(cpu);
        CHK(!ctx->eng_fault && ctx->faulted && ctx->last_exc == 50 && ctx->last_exc_pc == fp2 &&
            cpu.getPC0() == M68KEMU_FAULT_STUB &&
            m68k_read32(ctx, vbr + 50 * 4) == M68KEMU_FAULT_STUB &&
            m68k_read32(ctx, vbr + 51 * 4) == 0x11223344,
            "odd VBR unset vector 50 did not use masked slot");
        cpu.setVBR(vbr);
        m68k_write32(ctx, vbr + 50 * 4, handler);
        m68k_write32(ctx, vbr + 51 * 4, 0x00F00000 + 51 * 4);

        /* Restart the fixture for vector 48, which the interface does not deliver from a step. */
        ctx->faulted = FALSE;
        ctx->running = TRUE;
        cpu.setA(7, ssp);
        cpu.engSetPC(fp2);
        step_exception(d, fp2, 48, 0);
        fpu_fallback(cpu);
        CHK(ctx->eng_fault && ctx->faulted && cpu.getPC0() == fp2 && cpu.getA(7) == ssp,
            "an undelivered step exception must stop the program at the instruction");
    }
    M68KEmu_DestroyContext(ctx);
    OK();
}

/* The step route as in production: VBR at 0 and the low-memory guard on.
   The program sets vector 14 to the exit sentinel and vector 49 itself,
   a move out takes INEX2 through the step, the handler's RTE returns
   from the format 3 frame without any access through vector 14, and the
   program ends normally. With vector 49 left zero the fault stub names
   vector 49 and the instruction; an odd handler stops the program before
   any fetch from it. */
static void t_fpu_step_exception_vbr0()
{
    TEST("FPU Line-F step: exception at VBR 0, guard on");
    for (int variant = 0; variant < 3; variant++)
    {
        struct M68KEmuLibBase base = {};
        TestDomain d = {};
        d.moveq = true;
        auto *ctx = with_fpu_exc(&base, &d);
        CHK(ctx, "ctx null");
        ULONG buf = M68KEmu_HeapAlloc(ctx, 16, 0);
        CHK(buf, "alloc failed");
        m68k_write16(ctx, buf + 8, 0);
        /* ADDQ.W #1,buf+8; RTE: the handler leaves a mark */
        const UWORD rte[] = {0x5279, static_cast<UWORD>((buf + 8) >> 16), static_cast<UWORD>(buf + 8), 0x4E73};
        ULONG handler = words(ctx, rte, 4);
        CHK(handler, "alloc failed");
        ULONG h = variant == 0 ? handler : variant == 1 ? 0 : handler + 1;
        /* MOVE.L #SENTINEL,$38.W; MOVE.L #h,$C4.W; MOVEA.L #buf,A2;
           FMOVE.S FP0,(A2)+; MOVEQ #42,D0; RTS */
        const UWORD program[] = {
            0x21FC, static_cast<UWORD>(SENTINEL_ADDR >> 16), static_cast<UWORD>(SENTINEL_ADDR), 0x0038,
            0x21FC, static_cast<UWORD>(h >> 16), static_cast<UWORD>(h), 0x00C4,
            0x247C, static_cast<UWORD>(buf >> 16), static_cast<UWORD>(buf),
            0xF21A, 0x6400, 0x702A, 0x4E75};
        ctx->entry_point = words(ctx, program, sizeof(program) / sizeof(*program));
        CHK(ctx->entry_point, "alloc failed");
        ULONG fmove = ctx->entry_point + 22;
        step_exception(d, fmove, 49, 3);
        LONG result = M68KEmu_Execute(ctx);
        CHK(d.step_exceptions == 1 && m68k_read32(ctx, buf) == 0x3FC00000, "the step did not take INEX2");
        if (variant == 0)
        {
            CHK(result == 42 && !ctx->faulted && !ctx->eng_fault && m68k_read16(ctx, buf + 8) == 1,
                "the program did not finish after the handler");
            CHK(m68k_read32(ctx, 14 * 4) == SENTINEL_ADDR, "vector 14 was not put back");
        }
        else if (variant == 1)
            CHK(ctx->faulted && !ctx->eng_fault && ctx->last_exc == 49 && ctx->last_exc_pc == fmove,
                "an unset vector must reach the fault stub for vector 49 at the instruction");
        else
            CHK(ctx->faulted && ctx->eng_fault && result == 20, "an odd handler must stop the program before it runs");
        M68KEmu_DestroyContext(ctx);
    }
    OK();
}

/* the 1.2 members of the exit fp_exit() makes */
static void fp_exit_frame(TestDomain &d, ULONG format, ULONG ea)
{
    d.fp_format = format;
    d.fp_ea = ea;
}

/* An arithmetic exception the engine reports from run() reaches the
   program's vector once, with its frame, and RTE returns from it. */
static void t_fpu_run_exception()
{
    TEST("FPU exits: arithmetic exceptions, formats 3 and 0");
    struct M68KEmuLibBase base = {};
    TestDomain d = {};
    auto *ctx = with_fpu_exc(&base, &d);
    CHK(ctx, "ctx null");
    /* NOP; FMOVE.S FP0,(A2)+ and FNOP as the stand-in reports them; NOP */
    const UWORD program[] = {0x4E71, 0xF21A, 0x6400, 0x4E71, 0xF280, 0x0000, 0x4E71};
    const UWORD rte[] = {0x4E73, 0x4E71};
    ULONG entry = words(ctx, program, 7);
    ULONG handler = words(ctx, rte, 2);
    ULONG vbr = M68KEmu_HeapAlloc(ctx, 256, 0);
    ULONG buf = M68KEmu_HeapAlloc(ctx, 16, 0);
    CHK(entry && handler && vbr && buf, "alloc failed");
    for (unsigned v : {50u, 52u})
        m68k_write32(ctx, vbr + v * 4, handler);
    m68k_gil_obtain(ctx);
    ctx->running = TRUE;
    {
        FPUCheckCPU cpu(ctx);
        cpu.setModel(Model::M68LC040);
        cpu.reset();
        cpu.setVBR(vbr);
        cpu.setSR(0x2000);
        cpu.setA(7, ctx->stack_top);
        cpu.setA(2, buf);
        cpu.engSetPC(entry);

        /* a move out: format 3, the PC after it, the address written */
        fp_exit(d, entry + 2, 52, entry + 6);
        fp_exit_frame(d, 3, buf);
        d.fp_a2_add = 4;                    /* (A2)+ of a single */
        ULONG sp = ctx->stack_top - 12;
        CHK(fpu_steps_until(cpu, handler) == handler, "format 3 did not reach its handler");
        CHK(ctx->last_exc == 52 && d.fp_exits == 1 && d.fpu_attempts == 0 && cpu.getA(2) == buf + 4 &&
            m68k_read32(ctx, buf) == 0x3FC00000,
            "format 3 went through Line-F or ran twice");
        CHK(cpu.getA(7) == sp && m68k_read16(ctx, sp) == 0x2000 && m68k_read32(ctx, sp + 2) == entry + 6 &&
            m68k_read16(ctx, sp + 6) == 0x30D0 && m68k_read32(ctx, sp + 8) == buf, "format 3 frame");
        CHK(fpu_steps_until(cpu, entry + 6) == entry + 6 && cpu.getA(7) == ctx->stack_top &&
            cpu.getSR() == 0x2000, "RTE from the format 3 frame");

        /* held from an earlier instruction: format 0 at this instruction
           (the engine takes over after one instruction of the interpreter) */
        fp_exit(d, entry + 8, 50, entry + 8);
        fp_exit_frame(d, 0, 0);
        d.fp_a2_add = 0;                    /* the FNOP does nothing */
        cpu.engSetPC(entry + 6);
        sp = ctx->stack_top - 8;
        CHK(fpu_steps_until(cpu, handler) == handler, "format 0 did not reach its handler");
        CHK(ctx->last_exc == 50 && d.fp_exits == 2 && d.fpu_attempts == 0 && cpu.getA(2) == buf + 4,
            "format 0 went through Line-F or changed A2");
        CHK(cpu.getA(7) == sp && m68k_read16(ctx, sp) == 0x2000 && m68k_read32(ctx, sp + 2) == entry + 8 &&
            m68k_read16(ctx, sp + 6) == 0x00C8, "format 0 frame");
        fp_exit(d, 0, 0, 0);
        CHK(fpu_steps_until(cpu, entry + 8) == entry + 8 && cpu.getA(7) == ctx->stack_top,
            "RTE from the format 0 frame returns to the instruction");
        CHK(!ctx->eng_fault && !ctx->faulted, "a delivered exception stopped the program");

        /* Held exception at $DFEFFE (right before custom register $DFF000):
           engSlice() must deliver the FPU exception without prefetching
           pc + 2 ($DFF000, BLTDDAT). */
        const ULONG edge_nop = M68KEMU_CUSTOM_BASE - 6;      /* $DFEFFA */
        const ULONG edge_moveq = M68KEMU_CUSTOM_BASE - 4;    /* $DFEFFC */
        const ULONG edge_fp = M68KEMU_CUSTOM_BASE - 2;       /* $DFEFFE */
        m68k_write16(ctx, edge_nop, 0x4E71);                 /* NOP */
        m68k_write16(ctx, edge_moveq, 0x7001);               /* MOVEQ #1,D0 */
        m68k_write16(ctx, edge_fp, 0xF280);                  /* FNOP opcode only */
        d.moveq = true;
        fp_exit(d, edge_fp, 50, edge_fp);
        fp_exit_frame(d, 0, 0);
        d.fp_a2_add = 0;
        cpu.watch_read_addr = M68KEMU_CUSTOM_BASE;
        cpu.watch_reads = 0;
        cpu.engSetPC(edge_nop);
        sp = ctx->stack_top - 8;
        CHK(fpu_steps_until(cpu, handler) == handler,
            "held exception at $DFEFFE did not reach its handler");
        CHK(cpu.watch_reads == 0 && !ctx->eng_fault && !ctx->faulted &&
            cpu.getA(7) == sp && m68k_read32(ctx, sp + 2) == edge_fp &&
            m68k_read16(ctx, sp + 6) == 0x00C8,
            "engSlice() prefetched $DFF000 before delivering held FPU exception");
        cpu.watch_read_addr = 0;
        d.moveq = false;
        cpu.setA(7, ctx->stack_top);

        /* a format the interface does not give these vectors stops it */
        fp_exit(d, entry + 8, 50, entry + 8);
        fp_exit_frame(d, 2, 0);
        cpu.engSetPC(entry + 6);
        fpu_steps_until(cpu, handler);
        CHK(ctx->eng_fault && ctx->faulted && cpu.getPC0() != handler, "format 2 for vector 50 must stop");
    }
    M68KEmu_DestroyContext(ctx);
    OK();
}

/* The run route as in production: VBR at 0 and the low-memory guard on.
   The program sets vector 14 to the exit sentinel and vector 52 itself;
   the engine's run reports OPERR after a move out, the host delivers it
   with the format 3 frame, the handler's RTE returns without any access
   through vector 14, and the program ends normally. With vector 52 left
   zero the fault stub names vector 52 and the instruction; an odd
   handler stops the program before any fetch from it. */
static void t_fpu_run_exception_vbr0()
{
    TEST("FPU exits: arithmetic exception at VBR 0, guard on");
    for (int variant = 0; variant < 3; variant++)
    {
        struct M68KEmuLibBase base = {};
        TestDomain d = {};
        d.moveq = true;
        auto *ctx = with_fpu_exc(&base, &d);
        CHK(ctx, "ctx null");
        ULONG buf = M68KEmu_HeapAlloc(ctx, 16, 0);
        CHK(buf, "alloc failed");
        m68k_write16(ctx, buf + 8, 0);
        /* ADDQ.W #1,buf+8; RTE: the handler leaves a mark */
        const UWORD rte[] = {0x5279, static_cast<UWORD>((buf + 8) >> 16), static_cast<UWORD>(buf + 8), 0x4E73};
        ULONG handler = words(ctx, rte, 4);
        CHK(handler, "alloc failed");
        ULONG h = variant == 0 ? handler : variant == 1 ? 0 : handler + 1;
        /* MOVE.L #SENTINEL,$38.W; MOVE.L #h,$D0.W; MOVEA.L #buf,A2;
           FMOVE.S FP0,(A2)+; MOVEQ #42,D0; RTS */
        const UWORD program[] = {
            0x21FC, static_cast<UWORD>(SENTINEL_ADDR >> 16), static_cast<UWORD>(SENTINEL_ADDR), 0x0038,
            0x21FC, static_cast<UWORD>(h >> 16), static_cast<UWORD>(h), 0x00D0,
            0x247C, static_cast<UWORD>(buf >> 16), static_cast<UWORD>(buf),
            0xF21A, 0x6400, 0x702A, 0x4E75};
        ctx->entry_point = words(ctx, program, sizeof(program) / sizeof(*program));
        CHK(ctx->entry_point, "alloc failed");
        ULONG fmove = ctx->entry_point + 22;
        fp_exit(d, fmove, 52, fmove + 4);
        fp_exit_frame(d, 3, buf);
        d.fp_a2_add = 4;
        LONG result = M68KEmu_Execute(ctx);
        CHK(d.fp_exits == 1 && d.fpu_attempts == 0 && m68k_read32(ctx, buf) == 0x3FC00000,
            "the run did not report OPERR once");
        if (variant == 0)
        {
            CHK(result == 42 && !ctx->faulted && !ctx->eng_fault && m68k_read16(ctx, buf + 8) == 1,
                "the program did not finish after the handler");
            CHK(m68k_read32(ctx, 14 * 4) == SENTINEL_ADDR, "vector 14 was not put back");
        }
        else if (variant == 1)
            CHK(ctx->faulted && !ctx->eng_fault && ctx->last_exc == 52 && ctx->last_exc_pc == fmove,
                "an unset vector must reach the fault stub for vector 52 at the instruction");
        else
            CHK(ctx->faulted && ctx->eng_fault && result == 20, "an odd handler must stop the program before it runs");
        M68KEmu_DestroyContext(ctx);
    }
    OK();
}

/* ---- the tests ------------------------------------------------------------ */

void t_decline_42()
{
    TEST("Declining engine: MOVEQ #42,D0; RTS");
    struct M68KEmuLibBase base = {};
    TestDomain d = {};
    auto *ctx = with_engine(&base, &d, M68KCPU_ENGINE);
    CHK(ctx, "ctx null");
    ctx->entry_point = words(ctx, prog_42, 2);
    CHK(ctx->entry_point, "alloc failed");

    m68kemu_host_engine_say_calls = m68kemu_host_engine_note_calls = 0;
    LONG result = M68KEmu_Execute(ctx);
    CHK(result == 42, "expected 42");
    CHK(m68kemu_host_engine_note_calls == 1 && m68kemu_host_engine_say_calls == 0,
        "the engine start gives one note and no error");
    CHK(d.made == 1 && d.runs == 1 && d.retired == 0, "one engine CPU, one declined run for the RTS, nothing retired");
    CHK(ctx->eng_interp == 2 && !ctx->eng_fault && !ctx->eng_refused, "both instructions were the interpreter's");

    M68KEmu_DestroyContext(ctx);
    CHK(d.cpus == 0 && d.destroyed == 1, "the engine CPU went before the domain");
    OK();
}

void t_decline_loop()
{
    TEST("Declining engine: loop, sum 1..10 = 55");
    struct M68KEmuLibBase base = {};
    TestDomain d = {};
    auto *ctx = with_engine(&base, &d, M68KCPU_ENGINE);
    CHK(ctx, "ctx null");
    ctx->entry_point = words(ctx, prog_sum, 6);

    LONG result = M68KEmu_Execute(ctx);
    CHK(result == 55, "expected 55");
    /* two instructions, ten turns of three, the RTS: 33, the first without a run */
    CHK(d.runs == 32 && d.retired == 0 && ctx->eng_interp == 33, "a declined run for each instruction after the first");

    M68KEmu_DestroyContext(ctx);
    CHK(d.cpus == 0 && d.destroyed == 1, "teardown");
    OK();
}

static void t_decline_pflusha()
{
    TEST("Engine declines PFLUSHA and resumes after fallback");
    M68KEmuLibBase base = {};
    TestDomain d = {};
    d.moveq = true;
    auto *ctx = with_engine(&base, &d, M68KCPU_ENGINE);
    CHK(ctx, "ctx null");
    /* NOP; MOVEQ #7,D1; PFLUSHA; MOVEQ #42,D0; RTS */
    const UWORD prog[] = { 0x4E71, 0x7207, 0xF518, 0x702A, 0x4E75 };
    ctx->entry_point = words(ctx, prog, sizeof(prog) / sizeof(prog[0]));
    CHK(ctx->entry_point, "alloc failed");

    LONG result = M68KEmu_Execute(ctx);
    CHK(result == 42 && !ctx->eng_fault && !ctx->eng_refused, "run did not resume");
    CHK(d.runs == 2 && d.retired == 2 && ctx->eng_interp == 3, "PFLUSHA fallback missing");

    M68KEmu_DestroyContext(ctx);
    OK();
}

static void t_decline_mmu_movec()
{
    TEST("Engine declines MMU MOVEC write and read, then resumes");
    M68KEmuLibBase base = {};
    TestDomain d = {};
    d.moveq = true;
    auto *ctx = with_engine(&base, &d, M68KCPU_ENGINE);
    CHK(ctx, "ctx null");
    /* NOP; MOVEQ #43,D1; MOVEC D1,MMUSR; MOVEC MMUSR,D2;
       MOVEQ #1,D0; ADD.L D2,D0; RTS */
    const UWORD prog[] = {0x4E71, 0x722B, 0x4E7B, 0x1805, 0x4E7A, 0x2805, 0x7001, 0xD082, 0x4E75};
    ctx->entry_point = words(ctx, prog, sizeof(prog) / sizeof(prog[0]));
    CHK(ctx->entry_point, "alloc failed");

    LONG result = M68KEmu_Execute(ctx);
    CHK(result == 36 && !ctx->faulted && !ctx->eng_fault && !ctx->eng_refused,
        "MOVEC readback did not cross the fallback boundary");
    CHK(d.runs == 4 && d.retired == 2 && ctx->eng_interp == 5 && ctx->last_exc == 0,
        "MOVEC did not complete as one interpreter step per decline");
    M68KEmu_DestroyContext(ctx);
    OK();
}

void t_moveq_values()
{
    TEST("MOVEQ engine: its values come back");
    struct M68KEmuLibBase base = {};
    TestDomain d = {};
    d.moveq = true;
    auto *ctx = with_engine(&base, &d, M68KCPU_ENGINE);
    CHK(ctx, "ctx null");
    ctx->entry_point = words(ctx, prog_sum, 6);

    LONG result = M68KEmu_Execute(ctx);
    CHK(result == 55, "expected 55");
    CHK(d.retired == 1, "the engine executed the second MOVEQ");
    /* one run for that MOVEQ up to the ADD, then one for each of the 30 instructions after the ADD */
    CHK(d.runs == 31 && ctx->eng_interp == 32, "31 runs, 32 instructions of the interpreter");

    M68KEmu_DestroyContext(ctx);
    OK();
}

void t_moveq_flags()
{
    TEST("MOVEQ engine: its flags come back");
    struct M68KEmuLibBase base = {};
    TestDomain d = {};
    d.moveq = true;
    auto *ctx = with_engine(&base, &d, M68KCPU_ENGINE);
    CHK(ctx, "ctx null");
    ctx->entry_point = words(ctx, prog_flags, 10);

    /* N set by the first MOVEQ, then Z set and N clear by the second */
    LONG result = M68KEmu_Execute(ctx);
    CHK(result == 7, "a branch on a flag of the engine went the wrong way");
    /* a run for each MOVEQ and its branch, and one that declines the BMI */
    CHK(d.retired == 3 && d.runs == 4, "the three MOVEQ on the way were the engine's");

    M68KEmu_DestroyContext(ctx);
    OK();
}

void t_no_cpu_auto()
{
    TEST("No engine CPU, auto: the interpreter runs the program");
    struct M68KEmuLibBase base = {};
    TestDomain d = {};
    d.no_cpu = true;
    auto *ctx = with_engine(&base, &d, M68KCPU_AUTO);
    CHK(ctx, "ctx null");
    ctx->entry_point = words(ctx, prog_42, 2);

    m68kemu_host_engine_say_calls = m68kemu_host_engine_note_calls = 0;
    LONG result = M68KEmu_Execute(ctx);
    CHK(result == 42, "expected 42");
    CHK(m68kemu_host_engine_note_calls == 1 && m68kemu_host_engine_say_calls == 0,
        "the interpreter fallback gives one note and no error");
    CHK(d.runs == 0 && !ctx->eng_run && !ctx->eng_refused && ctx->eng_why, "no engine run, and a reason");

    M68KEmu_DestroyContext(ctx);
    OK();
}

void t_no_cpu_jit()
{
    TEST("No engine CPU, jit: the program is not run");
    struct M68KEmuLibBase base = {};
    TestDomain d = {};
    d.no_cpu = true;
    auto *ctx = with_engine(&base, &d, M68KCPU_ENGINE);
    CHK(ctx, "ctx null");
    ctx->entry_point = words(ctx, prog_42, 2);

    m68kemu_host_engine_say_calls = m68kemu_host_engine_note_calls = 0;
    LONG result = M68KEmu_Execute(ctx);
    CHK(ctx->eng_refused && d.runs == 0, "refused before an instruction");
    CHK(result == -1, "a refused run gives -1");
    CHK(m68kemu_host_engine_note_calls == 0 && m68kemu_host_engine_say_calls > 0,
        "a refused run gives an error and no note");

    M68KEmu_DestroyContext(ctx);
    OK();
}

void t_run_fails()
{
    TEST("run() fails: the program stops as a fault");
    struct M68KEmuLibBase base = {};
    TestDomain d = {};
    d.no_run = true;
    auto *ctx = with_engine(&base, &d, M68KCPU_ENGINE);
    CHK(ctx, "ctx null");
    ctx->entry_point = words(ctx, prog_42, 2);

    m68kemu_host_engine_say_calls = m68kemu_host_engine_note_calls = 0;
    LONG result = M68KEmu_Execute(ctx);
    CHK(ctx->eng_fault, "no fault recorded");
    CHK(result == 20, "a fault of the engine gives 20");
    CHK(m68kemu_host_engine_say_calls > 0, "a fault of the engine gives an error");

    M68KEmu_DestroyContext(ctx);
    CHK(d.cpus == 0 && d.destroyed == 1, "teardown after a fault");
    OK();
}

int main()
{
    printf("m68kemu engine tests\n");
    t_decline_42();
    t_decline_loop();
    t_decline_pflusha();
    t_decline_mmu_movec();
    t_moveq_values();
    t_moveq_flags();
    t_no_cpu_auto();
    t_no_cpu_jit();
    t_run_fails();
    constexpr UWORD lc040 = AFF_68010 | AFF_68020 | AFF_68030 | AFF_68040;
    constexpr UWORD fpu040 = lc040 | AFF_68881 | AFF_68882 | AFF_FPU40;
    t_attnflags("AttnFlags: FPU profile", M68KCPU_ENGINE, false, fpu040);
    t_attnflags("AttnFlags: auto with FPU", M68KCPU_AUTO, false, fpu040);
    t_attnflags("AttnFlags: auto failed to attach", M68KCPU_AUTO, true, lc040);
    t_attnflags("AttnFlags: interpreter", M68KCPU_INTERPRETER, false, lc040);
    t_fpu_root();
    t_fpu_child_and_callbacks();
    t_fpu_arbitration();
    t_fpu_exception_exits();
    t_fpu_step_undo();
    t_fpu_unset_vector();
    t_fpu_odd_vbr();
    t_fpu_rte_format3();
    t_fpu_step_exception();
    t_fpu_step_exception_vbr0();
    t_fpu_run_exception();
    t_fpu_run_exception_vbr0();
    printf("%d passed, %d failed\n", pass, fail);
    return fail ? 1 : 0;
}
