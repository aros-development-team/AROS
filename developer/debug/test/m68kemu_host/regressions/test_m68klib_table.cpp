/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.
    Author: Michele Dipace (@kaffeine1)
*/
#include <utility>
#include "library_slots_fixture.h"

using IPTR = uintptr_t;
struct OpenCpu { const char *name; ULONG version, sysbase; };
#define THUNK_PTR(n) (static_cast<OpenCpu *>(cpu)->name)
#define THUNK_D(n) (static_cast<OpenCpu *>(cpu)->version)
#define THUNK_A(n) (static_cast<OpenCpu *>(cpu)->sysbase)

static ULONG M68KEmu_OpenLibrary(M68KEmuContext *, const char *) { return 0; }
static ULONG m68k_open_class_library(M68KEmuContext *, const char *, UWORD) { return 0; }
static BOOL m68k_socket_task_open(M68KEmuContext *) { return FALSE; }

#include "library_lookup.inc"
#include "library_cleanup.inc"

static ULONG open_library_name(M68KEmuContext &ctx, const char *name, ULONG version = 2,
                               bool old_open = false)
{
    OpenCpu cpu{name, version, ctx.m68k_sysbase};
    ctx.task.tail_pc = 0;
    return old_open ? thunk_exec_OldOpenLibrary(&ctx, &cpu) : thunk_exec_OpenLibrary(&ctx, &cpu);
}

static ULONG load_auto(M68KEmuContext &ctx, const char *name)
{
    ctx.pending_images.push_back(write_autoinit_resident);
    return open_library_name(ctx, name);
}

static void check_reopen(M68KEmuContext &ctx, unsigned slot, ULONG base, ULONG reopen)
{
    CHECK(ctx.m68klibs[slot].base == base && ctx.m68klibs[slot].reopen == reopen,
          "record retained its guest base and reopen stub");
    /* the base is the operand of the stub's movea.l #base,a6, after its movem.l */
    CHECK(ctx.task.tail_pc == reopen && m68k_read32(&ctx, reopen + 6) == base,
          "the queued stub still targets the library's Open vector");
    CHECK(ctx.task.tail_a6 == ctx.m68k_sysbase && ctx.task.tail_a0 == 0,
          "reopen keeps the caller's SysBase and clears A0");
}

static void open_many()
{
    M68KEmuContext ctx;
    fresh(ctx);
    constexpr unsigned libraries = 36;
    ULONG bases[libraries], reopens[libraries];
    char name[64];

    CHECK(live_library_tables == 0, "an empty context allocates no library table");
    for (unsigned i = 0; i < libraries; ++i)
    {
        std::snprintf(name, sizeof(name), "PROGDIR:Libs/test%02u.library", i);
        bases[i] = load_auto(ctx, name);
        CHECK(bases[i] && ctx.num_m68klibs == i + 1,
              "distinct disk libraries can open beyond the original 16 records");
        reopens[i] = ctx.task.tail_pc;
        CHECK(reopens[i] && ctx.task.tail_d0 == 2, "initial Open was queued with version");
        check_reopen(ctx, i, bases[i], reopens[i]);
    }

    const unsigned blocks = ctx.live.size();
    for (unsigned i = 0; i < libraries; ++i)
    {
        std::snprintf(name, sizeof(name), "LIBS68K:TEST%02u.LIBRARY", i);
        CHECK(open_library_name(ctx, name, 3) == bases[i], "cached lookup is case insensitive");
        check_reopen(ctx, i, bases[i], reopens[i]);
        CHECK(ctx.task.tail_d0 == 3, "cached Open keeps the request version");
    }
    CHECK(open_library_name(ctx, name, 4) == 0 && !ctx.task.tail_pc,
          "cached lookup rejects an unavailable version");
    CHECK(open_library_name(ctx, name, 42, true) == bases[libraries - 1] && !ctx.task.tail_d0,
          "OldOpenLibrary also finds records beyond 16");
    CHECK(ctx.live.size() == blocks && ctx.num_m68klibs == libraries,
          "cached opens neither reload nor duplicate their records");

#ifdef HOST_GROWING_M68KLIBS
    CHECK(live_library_tables == 1, "growth freed the superseded host tables");
    m68k_library_table_done(&ctx);
    CHECK(live_library_tables == 0 && !ctx.m68klibs && !ctx.cap_m68klibs &&
          !ctx.num_m68klibs && !ctx.reserved_m68klibs, "teardown frees the current host table");
    m68k_library_table_done(&ctx);
    CHECK(live_library_tables == 0 && ctx.live.size() == blocks, "table teardown owns only host memory");
#endif
}

static void nested_growth(bool fail_init)
{
    M68KEmuContext ctx;
    fresh(ctx);
    constexpr ULONG init = 0x20000, outer = 0x24000, added = 0x25000;
    prefill_table(ctx, 15);
    ctx.fail_library_allocation = false;
    prepare_library_struct(ctx, outer, outer + 0x100, "outer.library");
    prepare_library_struct(ctx, added, added + 0x100, "added.library");
    ctx.pending_images.push_back([](M68KEmuContext &c, ULONG h) { write_manual_resident(c, h, init); });
    ctx.on_call68k = [&](M68KEmuContext &c, ULONG, const ULONG *) {
        CHECK(c.num_m68klibs == 15 && c.reserved_m68klibs == 1, "outer init reserved a slot");
        M68KEmu_AddLibrary(&c, added);
        CHECK(c.reserved_m68klibs == 1 && m68k_library_find_base(&c, added) == 15,
              "AddLibrary grows the table without taking the outer reservation");
        CHECK(load_auto(c, "nested.library") != 0 && c.num_m68klibs == 17,
              "nested autoinit can use the grown table");
        c.task.tail_pc = 0;    /* the nested Open would consume its tail dispatch */
        return fail_init ? 0u : outer;
    };
    const ULONG base = open_library_name(ctx, "outer.library");
    if (fail_init)
    {
        CHECK(!base && !ctx.reserved_m68klibs && ctx.num_m68klibs == 15 &&
              m68k_library_find_base(&ctx, added) == -1, "failed init rolls back the added records");
        CHECK(load_auto(ctx, "after-failure.library") && ctx.num_m68klibs == 16 &&
              !ctx.bad_frees, "rolled-back slots can be reused");
        return;
    }

    CHECK(base == outer, "outer init commits its reserved slot");
    CHECK(ctx.reserved_m68klibs == 0 && ctx.num_m68klibs == 18, "all three records survive");
    const unsigned blocks = ctx.live.size();
    M68KEmu_AddLibrary(&ctx, added);
    CHECK(ctx.live.size() == blocks && ctx.num_m68klibs == 18, "AddLibrary still deduplicates by base");
    CHECK(open_library_name(ctx, "outer.library") == outer, "manual library reopens after nested growth");
    if (ctx.num_m68klibs == 18)
    {
        const UWORD slot = ctx.num_m68klibs - 1;

        check_reopen(ctx, slot, outer, ctx.m68klibs[slot].reopen);
    }
    CHECK(ctx.bad_frees == 0, "growth released no unrelated guest blocks");
}

static void allocation_failure()
{
    M68KEmuContext ctx;
    fresh(ctx);
    ctx.fail_library_allocation = true;
    CHECK(!load_auto(ctx, "first.library") && !ctx.num_m68klibs && !ctx.task.tail_pc && ctx.live.empty(),
          "failed initial table allocation leaves no record, tail or image");
    ctx.fail_library_allocation = false;
    char name[64];
    ULONG first = 0;
    for (unsigned i = 0; i < 16; ++i)
    {
        std::snprintf(name, sizeof(name), "library%02u.library", i);
        const ULONG base = load_auto(ctx, name);
        CHECK(base != 0, "initial table fills after allocation recovers");
        if (i == 0)
            first = base;
    }
    const ULONG reopen = ctx.m68klibs[0].reopen;
    const unsigned blocks = ctx.live.size();
    ctx.fail_library_allocation = true;
    CHECK(!load_auto(ctx, "retry.library") && !ctx.task.tail_pc && ctx.num_m68klibs == 16 &&
          ctx.live.size() == blocks && !ctx.bad_frees && !ctx.reserved_m68klibs,
          "growth failure gives back only the attempted load");
    CHECK(open_library_name(ctx, "library00.library") == first,
          "existing records can reopen while growth is failing");
    check_reopen(ctx, 0, first, reopen);
    ctx.fail_library_allocation = false;
    CHECK(load_auto(ctx, "retry.library") && ctx.num_m68klibs == 17,
          "a transient failure does not consume the next slot");
}

int main()
{
    unsigned failed = 0;
    const std::pair<const char *, void (*)()> cases[] = {
        {"disk loads and reopens", open_many},
        {"nested manual init", [] { nested_growth(false); }},
        {"failed nested manual init", [] { nested_growth(true); }},
        {"allocation failure and recovery", allocation_failure},
    };
    for (const auto &[name, test] : cases)
    {
        try { test(); }
        catch (const Failure &f)
        {
            std::fprintf(stderr, "FAIL [%s]: %s\n", name, f.what.c_str());
            ++failed;
        }
    }
    std::printf("m68kemu library table: %u checks, %u cases failed\n", checks, failed);
    return failed != 0;
}
