/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.
    Author: Michele Dipace (@kaffeine1)

    Exercise SetFunction and condition codes through the real A-line dispatcher.
    The engine records invalidation calls.
*/
#include <array>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <math.h>

#include "m68kemu_intern.h"
#include "m68kemu_thunks.h"
#define M68KEMU_HOST_WITH_MOIRA
#define m68k_log fixture_unused_log
#include "m68kemu_host_stubs.inc"
#undef m68k_log

#include "m68kemu_memory.c"
#include "m68kemu_moira.cpp"
#include "library_fields.inc"

static unsigned checks, unsupported, refusals, forbid_depth, forbids, permits;

#define CHECK(condition, label) do { ++checks; if (!(condition)) { \
    std::fprintf(stderr, "FAIL line %d: %s\n", __LINE__, label); std::exit(1); } } while (0)

extern "C" {
ULONG M68KEmu_OpenLibrary(struct M68KEmuContext *, const char *) { return 0; }
ULONG M68KEmu_LoadM68KLibrary(struct M68KEmuContext *, const char *, ULONG) { return 0; }

void m68k_log(struct M68KEmuContext *, const char *format, ...)
{
    char line[256];
    va_list args;
    va_start(args, format);
    std::vsnprintf(line, sizeof(line), format, args);
    va_end(args);
    if (std::strstr(line, "exec.library function -420 is not supported yet"))
    {
        ++unsupported;
        std::puts(line);
    }
    if (std::strstr(line, "SetFunction:"))
        ++refusals;
}
}

static void Forbid() { ++forbid_depth; ++forbids; }
static void Permit()
{
    CHECK(forbid_depth == 1, "Permit balances the patch's Forbid");
    --forbid_depth;
    ++permits;
}

#include "functions.inc"

/* Keep the real math tables separate from the empty tables in the host stubs. */
#undef D
namespace math_fixture {
#include "math-under-test.inc"
}
#undef D
#undef A
#undef N

const struct M68KThunkEntry m68kemu_thunks_exec[] = {
#include "exec_vector.inc"
    {0, nullptr}
};
const ULONG m68kemu_thunks_exec_count =
    sizeof(m68kemu_thunks_exec) / sizeof(m68kemu_thunks_exec[0]) - 1;
const struct M68KThunkEntry m68kemu_thunks_dos[] = { {0, nullptr} };
const ULONG m68kemu_thunks_dos_count = 0;

static IPTR native_original(struct M68KEmuContext *, void *) { return 17; }
static IPTR native_second(struct M68KEmuContext *, void *) { return 23; }
static IPTR return_a0(M68KEmuContext *, void *cpu) { return M68KEmu_GetA(cpu, 0); }
static const M68KThunkEntry native_thunks[] = { {6, native_original}, {12, return_a0} };
static const struct M68KThunkEntry generated_thunks[] = { {18, native_second} };

struct M68KEngDomain
{
    unsigned calls;
    std::array<ULONG, 2> addresses, sizes;
};

static LONG record_invalidation(M68KEngDomain *domain, ULONG address, ULONG size)
{
    CHECK(forbid_depth == 1, "guest code is invalidated before Permit");
    CHECK(domain->calls < domain->addresses.size(), "invalidation has a bounded range");
    domain->addresses[domain->calls] = address;
    domain->sizes[domain->calls++] = size;
    return M68KENG_OK;
}

static ULONG run_guest(M68KEmuContext *ctx, ULONG code, ULONG base,
                       ULONG a0 = 0, ULONG a1 = 0, ULONG d0 = 0)
{
    ULONG regs[15] = {};
    regs[0] = d0;
    regs[8] = a0;
    regs[9] = a1;
    regs[14] = base;
    ULONG result = M68KEmu_Call68k(ctx, nullptr, code, regs);
    CHECK(!ctx->faulted && ctx->running, "guest call ran without a fault");
    return result;
}

static ULONG patch(M68KEmuContext *ctx, ULONG code, ULONG base, LONG offset, ULONG target)
{
    return run_guest(ctx, code, ctx->m68k_sysbase, (ULONG)offset, base, target);
}

static void emit_call(M68KEmuContext *ctx, ULONG code, LONG displacement)
{
    m68k_write16(ctx, code, 0x4EAE); /* JSR d16(A6) */
    m68k_write16(ctx, code + 2, (UWORD)displacement);
    m68k_write16(ctx, code + 4, 0x4E75); /* RTS */
}

static bool returns_with(M68KEmuContext *ctx, ULONG code, ULONG base, LONG offset,
                         ULONG a0, UWORD before, ULONG expected, UWORD after)
{
    ULONG regs[15] = {};
    regs[0] = 0x80000042; /* FFP 2 for SPDiv, distinct from every expected result */
    regs[8] = a0;
    regs[14] = base;
    m68k_write16(ctx, code, 0x44FC); /* MOVE #before,CCR */
    m68k_write16(ctx, code + 2, before);
    emit_call(ctx, code + 4, offset);
    m68k_write16(ctx, code + 8, 0x2040); /* MOVEA.L D0,A0 */
    m68k_write16(ctx, code + 10, 0x4E75); /* RTS */
    UWORD sr = 0;
    ULONG result = call68k(ctx, nullptr, code, regs, 0, &sr);
    return result == expected && sr == (0x2000 | after) && !ctx->orphan.ccr_valid;
}

static void check_thunk_flags(M68KEmuContext *ctx, ULONG code, ULONG base)
{
    const auto &ffp = math_fixture::m68kemu_math_libs[0];
    ULONG math = M68KEmu_SetupLibBase(ctx, 2, ffp.name, M68KEMU_MAX_LVO,
                                      ffp.thunks, ffp.count, nullptr, 0);
    CHECK(math && returns_with(ctx, code, math, -84, 0, 0x19, 0, 0x12),
          "SPDiv 2/0 returns zero with V instead of Z and preserves X");
    CHECK(returns_with(ctx, code, base, -12, 0, 0x1B, 0, 0x14),
          "zero sets Z, clears NVC and preserves X after math");
    CHECK(returns_with(ctx, code, base, -12, 0x80000000, 0x07, 0x80000000, 0x08),
          "bit 31 sets N and clears ZVC with X clear");
    CHECK(returns_with(ctx, code, base, -18, 0, 0x1F, 23, 0x10),
          "positive generated result clears NZVC and preserves X");
}

static ULONG table_sum(M68KEmuContext *ctx, ULONG lib)
{
    ULONG size = m68k_read16(ctx, lib + M68K_LIB_NEGSIZE), sum = 0;
    for (ULONG i = 0; i < size; ++i)
        sum += (ULONG)ctx->mem[lib - size + i] << (24 - 8 * (i % 4));
    return sum;
}

int main()
{
    struct M68KEmuLibBase emu_base = {};
    auto *ctx = M68KEmu_CreateContext(&emu_base);
    CHECK(ctx, "emulation context created");
    ctx->running = TRUE;
    ctx->orphan.running = TRUE; /* The host task-state stub returns the orphan. */
    m68k_write16(ctx, M68KEMU_RTE_ADDR, M68K_OP_RTE);
    ctx->low_guard = TRUE;
    ctx->m68k_sysbase = M68KEmu_SetupLibBase(ctx, 0, "exec.library", 70,
        m68kemu_thunks_exec, m68kemu_thunks_exec_count, nullptr, 0);
    ULONG projected = M68KEmu_SetupLibBase(ctx, 1, "fixture.library", 3,
        native_thunks, 2, generated_thunks, 1);
    CHECK(ctx->m68k_sysbase && projected, "Exec and the projected library have guest bases");

    ULONG code = M68KEmu_HeapAlloc(ctx, 64, 0);
    CHECK(code, "68k code fits");
    ULONG set = code, call_first = code + 8, call_last = code + 16;
    ULONG replacement = code + 24, chain = code + 32, guest_original = code + 44;
    ULONG probe = code + 48;
    check_thunk_flags(ctx, probe, projected);
    emit_call(ctx, set, -420);
    emit_call(ctx, call_first, -6);
    emit_call(ctx, call_last, -18);
    m68k_write16(ctx, replacement, 0x702A); /* MOVEQ #42,D0 */
    m68k_write16(ctx, replacement + 2, 0x4E75);
    m68k_write16(ctx, guest_original, 0x700B); /* MOVEQ #11,D0 */
    m68k_write16(ctx, guest_original + 2, 0x4E75);
    CHECK(run_guest(ctx, call_first, projected) == 17, "projected vector starts at its native thunk");
    CHECK(run_guest(ctx, call_last, projected) == 23, "generated thunk resolves at the last vector");

    struct M68KEngOps engine = {};
    M68KEngDomain domain = {};
    engine.invalidate = record_invalidation;
    ctx->eng_ops = &engine;
    ctx->eng_domain = &domain;
    ctx->mem[projected + M68K_LIB_FLAGS] = LIBF_SUMUSED | LIBF_DELEXP;
    ULONG old = patch(ctx, set, projected, -6, replacement);
    CHECK(old && !unsupported, "SetFunction returns a callable original projected entry");
    CHECK(domain.calls == 2 && domain.addresses[0] == old && domain.sizes[0] == 6 &&
          domain.addresses[1] == projected - 6 && domain.sizes[1] == 6,
          "invalidate the new thunk entries and exact modified vector");
    CHECK(forbids == 1 && permits == 1 && !forbid_depth, "Forbid and Permit balance before return");
    CHECK(m68k_read16(ctx, projected - 6) == M68K_OP_JMP_ABS_L &&
          m68k_read32(ctx, projected - 4) == replacement, "projected slot is JMP abs.l");
    CHECK(ctx->mem[projected + M68K_LIB_FLAGS] == (LIBF_SUMUSED | LIBF_DELEXP) &&
          m68k_read32(ctx, projected + M68K_LIB_SUM) == table_sum(ctx, projected),
          "projected checksum includes the partial longword and clears CHANGED");
    CHECK(run_guest(ctx, call_first, projected) == 42, "guest base runs the replacement");

    m68k_write16(ctx, chain, 0x4E90); /* JSR (A0) to the displaced native entry */
    m68k_write16(ctx, chain + 2, 0x6704); /* BEQ.S to RTS if the old entry left Z set */
    m68k_write16(ctx, chain + 4, 0x5280); /* ADDQ.L #1,D0 */
    m68k_write16(ctx, chain + 6, 0x7200); /* MOVEQ #0,D1 sets Z despite positive D0 */
    m68k_write16(ctx, chain + 8, 0x4E75);
    domain.calls = 0;
    CHECK(patch(ctx, set, projected, -6, chain) == replacement, "another patch returns the previous replacement");
    CHECK(returns_with(ctx, probe, projected, -6, old, 0x04, 18, 0x04),
          "replacement sees the original thunk clear Z and returns its own Z");
    CHECK(domain.calls == 1 && domain.addresses[0] == projected - 6 && domain.sizes[0] == 6,
          "repatch invalidates only the vector");
    domain.calls = 0;
    ULONG old_last = patch(ctx, set, projected, -18, replacement);
    CHECK(old_last && old_last != old && run_guest(ctx, old_last, projected) == 23,
          "the last projected vector retains its generated thunk");
    CHECK(domain.calls == 1, "projected vectors share the original thunk table");
    domain.calls = 0;
    CHECK(patch(ctx, set, projected, -6, old) == chain &&
          run_guest(ctx, call_first, projected) == 17, "reinstalling the saved entry restores the dispatch");

    ctx->eng_domain = nullptr;
    ULONG guest_mem = M68KEmu_HeapAlloc(ctx, 18 + M68K_SIZEOF_LIBRARY, 0);
    ULONG array = M68KEmu_HeapAlloc(ctx, 16, 0);
    CHECK(guest_mem && array, "loaded 68k library layout fits in the guest heap");
    ULONG guest = guest_mem + 18;
    m68k_write32(ctx, array, guest_original);
    m68k_write32(ctx, array + 4, guest_original);
    m68k_write32(ctx, array + 8, guest_original);
    m68k_write32(ctx, array + 12, 0xFFFFFFFFu);
    CHECK(M68KEmu_MakeFunctions(ctx, guest, array, 0) == 24,
          "production MakeFunctions builds the loader's 68k jump table format");
    m68k_write16(ctx, guest + M68K_LIB_NEGSIZE, 18);
    ctx->mem[guest + M68K_LIB_FLAGS] = LIBF_SUMUSED | LIBF_CHANGED;
    CHECK(run_guest(ctx, call_last, guest) == 11, "68k library vector starts at its guest code");
    domain.calls = 0;
    ctx->eng_domain = &domain;
    CHECK(patch(ctx, set, guest, -18, replacement) == guest_original,
          "patch of a 68k library returns its previous JMP target");
    CHECK(domain.calls == 1 && domain.addresses[0] == guest_mem && domain.sizes[0] == 6,
          "exact 68k library vector is invalidated");
    CHECK(run_guest(ctx, call_last, guest) == 42 && run_guest(ctx, guest_original, guest) == 11,
          "68k caller can enter either the patched slot or the old target");
    CHECK(ctx->mem[guest + M68K_LIB_FLAGS] == LIBF_SUMUSED &&
          m68k_read32(ctx, guest + M68K_LIB_SUM) == table_sum(ctx, guest),
          "68k library checksum is updated and CHANGED is cleared");

    const ULONG checksum = m68k_read32(ctx, guest + M68K_LIB_SUM);
    for (UBYTE flags : { (UBYTE)LIBF_DELEXP, (UBYTE)(LIBF_SUMUSED | LIBF_SUMMING) })
    {
        ctx->mem[guest + M68K_LIB_FLAGS] = flags;
        domain.calls = 0;
        CHECK(patch(ctx, set, guest, -18, replacement) == replacement,
              "patch works with an unused or in-progress checksum");
        CHECK(ctx->mem[guest + M68K_LIB_FLAGS] == (flags | LIBF_CHANGED) &&
              m68k_read32(ctx, guest + M68K_LIB_SUM) == checksum,
              "unused or in-progress checksum is preserved and CHANGED stays set");
    }

    domain.calls = 0;
    const unsigned patch_count = forbids;
    m68k_write16(ctx, projected + M68K_LIB_NEGSIZE, 0xFFFF);
    CHECK(patch(ctx, set, projected, -24, chain) == 0, "projected vector bounds use the real table");
    for (LONG offset : { 0, 6, -7, -24, INT32_MIN })
        CHECK(patch(ctx, set, guest, offset, chain) == 0, "invalid LVO returns zero");
    CHECK(patch(ctx, set, ctx->mem_size - 2, -6, chain) == 0, "truncated library header returns zero");
    CHECK(domain.calls == 0 && forbids == patch_count && refusals == 1,
          "invalid offsets log once and do not enter the patch or invalidate");
    CHECK(run_guest(ctx, call_last, guest) == 42, "invalid offsets leave the 68k table intact");
    ctx->eng_domain = nullptr;
    M68KEmu_DestroyContext(ctx);
    std::printf("SetFunction: %u checks passed\n", checks);
}
