/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    Host fixture for the production OpenLibrary and OldOpenLibrary thunks.
*/
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <strings.h>
#include <initializer_list>

using ULONG = uint32_t;
using UWORD = uint16_t;
using IPTR = uintptr_t;
using STRPTR = char *;
static_assert(sizeof(ULONG) == 4, "The guest ABI needs 32-bit registers");

struct TestCPU
{
    ULONG d[8] = {}, a[8] = {};
};

struct M68KTaskState
{
    ULONG tail_pc = 0, tail_d0 = 0, tail_a0 = 0, tail_a6 = 0;
};

struct M68KEmuContext
{
    const char *name = nullptr;
    ULONG native_result = 0, class_result = 0, loader_result = 0;
    UWORD native_version = 2;
    ULONG native_calls = 0, class_calls = 0, loader_calls = 0;
    ULONG class_version = 0xFFFFFFFFu, loader_version = 0xFFFFFFFFu;
    ULONG version_address = 0, cached_version = 0;
    M68KTaskState tasks[2];
    unsigned current_task = 0;
    bool trace_calls = false;
    struct { char name[64]; ULONG base, reopen; } m68klibs[16] = {};
    UWORD num_m68klibs = 0;
    ULONG (*on_load)(M68KEmuContext *, const char *, ULONG) = nullptr;
};

static M68KTaskState *m68k_ts(M68KEmuContext *ctx)
{
    return &ctx->tasks[ctx->current_task];
}

static ULONG M68KEmu_GetD(void *cpu, int n)
{
    return static_cast<TestCPU *>(cpu)->d[n];
}

static ULONG M68KEmu_GetA(void *cpu, int n)
{
    return static_cast<TestCPU *>(cpu)->a[n];
}

static void *m68k_to_host_or_shadow(M68KEmuContext *ctx, ULONG addr)
{
    return addr == 0x100 ? const_cast<char *>(ctx->name) : nullptr;
}

#define THUNK_D(n) M68KEmu_GetD(cpu, n)
#define THUNK_A(n) M68KEmu_GetA(cpu, n)
#define THUNK_PTR(n) m68k_to_host_or_shadow(ctx, M68KEmu_GetA(cpu, n))
#define bug(...) ((void)0)

static ULONG M68KEmu_OpenLibrary(M68KEmuContext *ctx, const char *)
{
    ++ctx->native_calls;
    return ctx->native_result;
}

static bool m68k_socket_task_open(M68KEmuContext *)
{
    return true;
}

static ULONG m68k_open_class_library(M68KEmuContext *ctx, const char *, ULONG version)
{
    ++ctx->class_calls;
    ctx->class_version = version;
    return ctx->class_result;
}

static ULONG M68KEmu_LoadM68KLibrary(M68KEmuContext *ctx, const char *name, ULONG version)
{
    ++ctx->loader_calls;
    ctx->loader_version = version;
    if (ctx->on_load)
        return ctx->on_load(ctx, name, version);
    return ctx->loader_result;
}

static UWORD m68k_read16(M68KEmuContext *ctx, ULONG addr)
{
    ctx->version_address = addr;
    if (ctx->native_result && addr == ctx->native_result + 20)
        return ctx->native_version;
    return static_cast<UWORD>(ctx->cached_version);
}

static STRPTR FilePart(STRPTR path)
{
    const char *slash = std::strrchr(path, '/');
    const char *colon = std::strrchr(path, ':');
    const char *end = slash;
    if (colon && (!end || colon > end)) end = colon;
    return const_cast<char *>(end ? end + 1 : path);
}

#include "constants.inc"
#include "functions.inc"

static unsigned checks;
#define CHECK(condition) do { ++checks; if (!(condition)) { \
    std::fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #condition); \
    std::exit(1); } } while (0)

static TestCPU cpu_with(ULONG d0 = 0)
{
    TestCPU cpu;
    cpu.d[0] = d0;
    cpu.a[1] = 0x100;
    cpu.a[6] = 0x600;
    return cpu;
}

static M68KEmuContext context_with(const char *name = "widget.library")
{
    M68KEmuContext ctx;
    ctx.name = name;
    ctx.tasks[0].tail_pc = 0xAAAAAAAAu;
    ctx.tasks[0].tail_d0 = 0xBBBBBBBBu;
    ctx.tasks[0].tail_a0 = 0xCCCCCCCCu;
    ctx.tasks[0].tail_a6 = 0xDDDDDDDDu;
    return ctx;
}

static void cache(M68KEmuContext &ctx, UWORD version)
{
    ctx.num_m68klibs = 1;
    std::snprintf(ctx.m68klibs[0].name, sizeof(ctx.m68klibs[0].name),
                  "%s", "widget.library");
    ctx.m68klibs[0].base = 0x4000;
    ctx.m68klibs[0].reopen = 0x4444;
    ctx.cached_version = version;
}

static void null_and_native()
{
    auto ctx = context_with(nullptr);
    auto cpu = cpu_with(0x12340002u);
    auto saved = cpu;
    CHECK(thunk_exec_OpenLibrary(&ctx, &cpu) == 0);
    CHECK(ctx.native_calls == 0 && ctx.class_calls == 0 && ctx.loader_calls == 0);
    CHECK(std::memcmp(&cpu, &saved, sizeof cpu) == 0);
    CHECK(ctx.tasks[0].tail_a6 == 0xDDDDDDDDu);

    ctx = context_with();
    ctx.native_result = 0x3000;
    CHECK(thunk_exec_OpenLibrary(&ctx, &cpu) == 0x3000);
    CHECK(ctx.native_calls == 1 && ctx.class_calls == 0 && ctx.loader_calls == 0);
    CHECK(ctx.tasks[0].tail_a6 == 0xDDDDDDDDu);
    CHECK(std::memcmp(&cpu, &saved, sizeof cpu) == 0);
}

static void class_versions()
{
    auto ctx = context_with("layout.gadget");
    ctx.class_result = 0x3500;
    auto cpu = cpu_with(0x12340002u);
    auto saved = cpu;
    CHECK(thunk_exec_OpenLibrary(&ctx, &cpu) == 0x3500);
    CHECK(ctx.class_calls == 1 && ctx.class_version == 2);
    CHECK(ctx.loader_calls == 0 && ctx.tasks[0].tail_a6 == 0xDDDDDDDDu);
    CHECK(std::memcmp(&cpu, &saved, sizeof cpu) == 0);

    ctx = context_with("layout.gadget");
    ctx.class_result = 0x3500;
    cpu = cpu_with(0xFFFFFFFFu);
    saved = cpu;
    CHECK(thunk_exec_OldOpenLibrary(&ctx, &cpu) == 0x3500);
    CHECK(ctx.class_calls == 1 && ctx.class_version == 0);
    CHECK(ctx.loader_calls == 0);
    CHECK(std::memcmp(&cpu, &saved, sizeof cpu) == 0);
}

static void cached_versions()
{
    auto ctx = context_with("LIBS68K:WIDGET.LIBRARY");
    cache(ctx, 2);
    auto cpu = cpu_with(0x12340002u);
    auto saved = cpu;
    CHECK(thunk_exec_OpenLibrary(&ctx, &cpu) == 0x4000);
    CHECK(ctx.version_address == 0x4000 + M68K_LIB_VERSION);
    CHECK(ctx.tasks[0].tail_pc == 0x4444 && ctx.tasks[0].tail_d0 == 2);
    CHECK(ctx.tasks[0].tail_a0 == 0 && ctx.tasks[0].tail_a6 == 0x600);
    CHECK(ctx.native_calls == 1 && ctx.class_calls == 1 && ctx.loader_calls == 0);
    CHECK(ctx.class_version == 2);
    CHECK(std::memcmp(&cpu, &saved, sizeof cpu) == 0);

    ctx = context_with();
    cache(ctx, 1);
    cpu = cpu_with(2);
    CHECK(thunk_exec_OpenLibrary(&ctx, &cpu) == 0);
    CHECK(ctx.tasks[0].tail_pc == 0xAAAAAAAAu && ctx.tasks[0].tail_d0 == 0xBBBBBBBBu);
    CHECK(ctx.loader_calls == 0);

    ctx = context_with();
    cache(ctx, 1);
    cpu = cpu_with(0xFFFFFFFFu);
    saved = cpu;
    CHECK(thunk_exec_OldOpenLibrary(&ctx, &cpu) == 0x4000);
    CHECK(ctx.tasks[0].tail_pc == 0x4444 && ctx.tasks[0].tail_d0 == 0);
    CHECK(ctx.tasks[0].tail_a6 == 0x600 && ctx.loader_calls == 0);
    CHECK(std::memcmp(&cpu, &saved, sizeof cpu) == 0);
}

static void disk_versions()
{
    auto ctx = context_with();
    ctx.loader_result = 0x5000;
    auto cpu = cpu_with(0x12340002u);
    auto saved = cpu;
    CHECK(thunk_exec_OpenLibrary(&ctx, &cpu) == 0x5000);
    CHECK(ctx.native_calls == 1 && ctx.class_calls == 1 && ctx.loader_calls == 1);
    CHECK(ctx.class_version == 2 && ctx.loader_version == 2);
    CHECK(ctx.tasks[0].tail_a6 == 0x600);
    CHECK(std::memcmp(&cpu, &saved, sizeof cpu) == 0);

    ctx = context_with();
    ctx.loader_result = 0x5000;
    cpu = cpu_with(0xFFFFFFFFu);
    saved = cpu;
    CHECK(thunk_exec_OpenLibrary(&ctx, &cpu) == 0x5000);
    CHECK(ctx.loader_version == 0xFFFFu);
    CHECK(std::memcmp(&cpu, &saved, sizeof cpu) == 0);

    ctx = context_with();
    ctx.loader_result = 0x5000;
    cpu = cpu_with(0xFFFFFFFFu);
    saved = cpu;
    CHECK(thunk_exec_OldOpenLibrary(&ctx, &cpu) == 0x5000);
    CHECK(ctx.class_version == 0 && ctx.loader_version == 0);
    CHECK(ctx.tasks[0].tail_a6 == 0x600);
    CHECK(std::memcmp(&cpu, &saved, sizeof cpu) == 0);

    ctx = context_with();
    cpu = cpu_with(0xABC00000u);
    CHECK(thunk_exec_OpenLibrary(&ctx, &cpu) == 0);
    CHECK(ctx.class_version == 0 && ctx.loader_version == 0);
    CHECK(ctx.tasks[0].tail_a6 == 0x600);
}

static void task_local_tail()
{
    auto ctx = context_with();
    cache(ctx, 2);
    auto cpu = cpu_with(0xAABB0002u);
    CHECK(thunk_exec_OpenLibrary(&ctx, &cpu) == 0x4000);
    auto first = ctx.tasks[0];
    CHECK(ctx.tasks[1].tail_pc == 0 && ctx.tasks[1].tail_d0 == 0);
    ctx.current_task = 1;
    cpu.a[6] = 0x660;
    cpu.d[0] = 0xFFFFFFFFu;
    auto saved = cpu;
    CHECK(thunk_exec_OldOpenLibrary(&ctx, &cpu) == 0x4000);
    CHECK(ctx.tasks[1].tail_pc == 0x4444 && ctx.tasks[1].tail_d0 == 0 &&
          ctx.tasks[1].tail_a0 == 0 && ctx.tasks[1].tail_a6 == 0x660);
    CHECK(ctx.tasks[0].tail_pc == first.tail_pc && ctx.tasks[0].tail_d0 == first.tail_d0 &&
          ctx.tasks[0].tail_a0 == first.tail_a0 && ctx.tasks[0].tail_a6 == first.tail_a6);
    CHECK(std::memcmp(&cpu, &saved, sizeof cpu) == 0);
}

static void native_versions()
{
    for (UWORD available : {UWORD(0), UWORD(2), UWORD(0x8000), UWORD(0xFFFF)})
    {
        for (ULONG requested : {0u, 2u, 3u, 0x8000u, 0xFFFFu, 0x12340002u})
        {
            auto ctx = context_with();
            ctx.native_result = 0x3000; ctx.native_version = available;
            ctx.class_result = 0x3500; ctx.loader_result = 0x5000;
            auto cpu = cpu_with(requested); auto saved = cpu;
            CHECK(thunk_exec_OpenLibrary(&ctx, &cpu) ==
                  (available >= UWORD(requested) ? 0x3000u : 0u));
            CHECK(ctx.native_calls == 1 && !ctx.class_calls && !ctx.loader_calls);
            CHECK(std::memcmp(&cpu, &saved, sizeof cpu) == 0);
            CHECK(thunk_exec_OldOpenLibrary(&ctx, &cpu) == 0x3000);
            CHECK(!ctx.class_calls && !ctx.loader_calls && ctx.tasks[0].tail_pc == 0xAAAAAAAAu);
        }
    }
}

static void nested_tail_a6_preserved()
{
    /* Manual Resident rt_Init runs a nested non-SysBase tail-dispatch thunk
       that mutates ts->tail_a6 before queuing the library's reopen stub. */
    {
        auto ctx = context_with("manual.library");
        ctx.on_load = [](M68KEmuContext *c, const char *, ULONG ver) -> ULONG {
            M68KTaskState *ts = m68k_ts(c);
            ts->tail_a6 = 0xDEAD0000u;
            ts->tail_pc = 0x5555u;
            ts->tail_d0 = ver;
            ts->tail_a0 = 0;
            return 0x5000u;
        };
        auto cpu = cpu_with(0x12340002u);
        auto saved = cpu;
        CHECK(thunk_exec_OpenLibrary(&ctx, &cpu) == 0x5000u);
        CHECK(ctx.loader_calls == 1 && ctx.loader_version == 2);
        CHECK(ctx.tasks[0].tail_pc == 0x5555u && ctx.tasks[0].tail_d0 == 2);
        CHECK(ctx.tasks[0].tail_a0 == 0 && ctx.tasks[0].tail_a6 == 0x600u);
        CHECK(std::memcmp(&cpu, &saved, sizeof cpu) == 0);
    }

    /* OldOpenLibrary preserves outer caller A6 across a nested tail_a6 clobber. */
    {
        auto ctx = context_with("oldmanual.library");
        ctx.on_load = [](M68KEmuContext *c, const char *, ULONG ver) -> ULONG {
            M68KTaskState *ts = m68k_ts(c);
            ts->tail_a6 = 0xBEEF0000u;
            ts->tail_pc = 0x5666u;
            ts->tail_d0 = ver;
            ts->tail_a0 = 0;
            return 0x5100u;
        };
        auto cpu = cpu_with(0xFFFFFFFFu);
        cpu.a[6] = 0x770u;
        auto saved = cpu;
        CHECK(thunk_exec_OldOpenLibrary(&ctx, &cpu) == 0x5100u);
        CHECK(ctx.loader_calls == 1 && ctx.loader_version == 0);
        CHECK(ctx.tasks[0].tail_pc == 0x5666u && ctx.tasks[0].tail_d0 == 0);
        CHECK(ctx.tasks[0].tail_a0 == 0 && ctx.tasks[0].tail_a6 == 0x770u);
        CHECK(std::memcmp(&cpu, &saved, sizeof cpu) == 0);
    }

    /* Depth-2 nested OpenLibrary with a distinct non-SysBase A6: the inner
       tail receives the inner caller's A6 while the outer reopen stub still
       restores the outer caller's original A6. */
    {
        auto ctx = context_with("outer.library");
        ctx.on_load = [](M68KEmuContext *c, const char *, ULONG ver) -> ULONG {
            c->name = "inner.library";
            c->on_load = [](M68KEmuContext *ic, const char *, ULONG iver) -> ULONG {
                M68KTaskState *its = m68k_ts(ic);
                its->tail_a6 = 0xCAFE0000u;
                its->tail_pc = 0x4444u;
                its->tail_d0 = iver;
                its->tail_a0 = 0;
                return 0x4000u;
            };
            auto inner_cpu = cpu_with(1);
            inner_cpu.a[6] = 0x9900u;
            CHECK(thunk_exec_OpenLibrary(c, &inner_cpu) == 0x4000u);
            M68KTaskState *ts = m68k_ts(c);
            CHECK(ts->tail_pc == 0x4444u && ts->tail_d0 == 1 && ts->tail_a0 == 0);
            CHECK(ts->tail_a6 == 0x9900u);
            /* Simulate the nested CPU consuming tail_pc while leaving tail_a6,
               followed by another non-SysBase tail thunk before rt_Init returns. */
            ts->tail_pc = 0;
            ts->tail_a6 = 0xDEAD0000u;
            c->name = "outer.library";
            ts->tail_pc = 0x5555u;
            ts->tail_d0 = ver;
            ts->tail_a0 = 0;
            return 0x5000u;
        };
        auto cpu = cpu_with(2);
        auto saved = cpu;
        CHECK(thunk_exec_OpenLibrary(&ctx, &cpu) == 0x5000u);
        CHECK(ctx.loader_calls == 2);
        CHECK(ctx.tasks[0].tail_pc == 0x5555u && ctx.tasks[0].tail_d0 == 2);
        CHECK(ctx.tasks[0].tail_a0 == 0 && ctx.tasks[0].tail_a6 == 0x600u);
        CHECK(std::memcmp(&cpu, &saved, sizeof cpu) == 0);
    }

    /* Task-local isolation: nested clobber on task 1 restores task 1's A6
       without altering task 0's tail state. */
    {
        auto ctx = context_with("task1.library");
        auto task0_before = ctx.tasks[0];
        ctx.current_task = 1;
        ctx.on_load = [](M68KEmuContext *c, const char *, ULONG ver) -> ULONG {
            M68KTaskState *ts = m68k_ts(c);
            ts->tail_a6 = 0xBAD00000u;
            ts->tail_pc = 0x5777u;
            ts->tail_d0 = ver;
            ts->tail_a0 = 0;
            return 0x5200u;
        };
        auto cpu = cpu_with(3);
        cpu.a[6] = 0x880u;
        CHECK(thunk_exec_OpenLibrary(&ctx, &cpu) == 0x5200u);
        CHECK(ctx.tasks[1].tail_pc == 0x5777u && ctx.tasks[1].tail_d0 == 3);
        CHECK(ctx.tasks[1].tail_a0 == 0 && ctx.tasks[1].tail_a6 == 0x880u);
        CHECK(ctx.tasks[0].tail_pc == task0_before.tail_pc &&
              ctx.tasks[0].tail_d0 == task0_before.tail_d0 &&
              ctx.tasks[0].tail_a0 == task0_before.tail_a0 &&
              ctx.tasks[0].tail_a6 == task0_before.tail_a6);
    }

    /* Failed manual load after nested tail_a6 clobber leaves no tail queued
       and restores outer caller A6. */
    {
        auto ctx = context_with("failmanual.library");
        ctx.on_load = [](M68KEmuContext *c, const char *, ULONG) -> ULONG {
            M68KTaskState *ts = m68k_ts(c);
            ts->tail_pc = 0;
            ts->tail_a6 = 0xDEAD0000u;
            return 0;
        };
        auto cpu = cpu_with(1);
        CHECK(thunk_exec_OpenLibrary(&ctx, &cpu) == 0);
        CHECK(ctx.tasks[0].tail_pc == 0 && ctx.tasks[0].tail_a6 == 0x600u);
    }
}

int main()
{
    native_versions();
    null_and_native();
    class_versions();
    cached_versions();
    disk_versions();
    task_local_tail();
    nested_tail_a6_preserved();
    std::printf("m68kemu OpenLibrary versions: %u checks, 0 failed\n", checks);
}
