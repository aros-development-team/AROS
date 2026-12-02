/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    Focused host regression test for 68k manual-resident library slot
    reservation when rt_Init performs nested library additions or loads, slot
    release when rt_Init fails or returns an invalid base, and base - 6
    Open-slot containment in manual library loading and AddLibrary(). No AROS
    SDK or Moira checkout is required; this is not an AROS image test.
*/
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <functional>
#include <map>
#include <string>
#include <strings.h>
#include <vector>
#include "library_constants.inc"

using UBYTE = uint8_t;
using UWORD = uint16_t;
using WORD = int16_t;
using ULONG = uint32_t;
using LONG = int32_t;
using BPTR = uintptr_t;
using APTR = void *;
using STRPTR = char *;
using BOOL = int;
#define TRUE 1
#define FALSE 0
#define BNULL 0
#define MODE_OLDFILE 1005
#define OFFSET_END 1
#define OFFSET_BEGINNING -1
#define MEMF_ANY 0
#define MEMF_PUBLIC (1 << 0)
#define MEMF_CLEAR (1 << 16)
#define LIBF_SUMUSED (1 << 2)
#define LIBF_CHANGED 2
#define LIBF_SUMMING 1
#define NT_LIBRARY 9
#if __BYTE_ORDER__ == __ORDER_BIG_ENDIAN__
#define AROS_BE2LONG(x) (x)
#else
#define AROS_BE2LONG(x) __builtin_bswap32(x)
#endif

static const ULONG ARENA = 0x40000;
static const ULONG HEAP_BASE = 0x1000;
static std::vector<UBYTE> host(ARENA);

struct Failure { std::string what; };
static unsigned checks;
#define CHECK(c, label) do { ++checks; if (!(c)) throw Failure{label}; } while (0)

struct M68KTaskState
{
    ULONG tail_pc = 0, tail_d0 = 0, tail_a0 = 0, tail_a6 = 0;
    void *cur_cpu = nullptr;
};

struct Block { ULONG size; bool image; };

struct M68KEmuContext
{
    UBYTE *mem = host.data();
    ULONG mem_size = ARENA;
    ULONG entry_point = 0x00011110, seg_start = 0x00022220;
    ULONG load_lo = 0x00033330, load_hi = 0x00044440;
    bool trace_calls = false, low_guard = false;
    ULONG m68k_sysbase = 0x0000F000;
    M68KTaskState task;
    struct { char name[64]; ULONG base, reopen; } m68klibs[16] = {};
    UWORD num_m68klibs = 0;
    UWORD reserved_m68klibs = 0;

    /* Fixture state */
    ULONG heap = HEAP_BASE, file_pos = 0;
    unsigned heap_calls = 0, wild_call = 0, bad_frees = 0, calls68k = 0, invalidations = 0;
    std::map<ULONG, Block> live;
    std::vector<std::string> logs;
    std::deque<std::function<void(M68KEmuContext &, ULONG)>> pending_images;
    std::function<ULONG(M68KEmuContext &, ULONG, const ULONG *)> on_call68k;
};

struct Process { APTR pr_WindowPtr = reinterpret_cast<APTR>(0x1234); };
static Process process;
static M68KEmuContext *active;
static LONG dos_err;

static void fixture_bug(const char *, ...) {}
#define bug(...) fixture_bug(__VA_ARGS__)

static void m68k_log(M68KEmuContext *ctx, const char *fmt, ...)
{
    char buf[256];
    va_list ap;
    va_start(ap, fmt);
    std::vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    ctx->logs.emplace_back(buf);
}

static void m68k_engine_invalidate(M68KEmuContext *ctx) { ++ctx->invalidations; }
static void m68k_low_write_trap(M68KEmuContext *, ULONG, const char *) { throw Failure{"unexpected low-memory write"}; }
static M68KTaskState *m68k_ts(M68KEmuContext *ctx) { return &ctx->task; }
static LONG IoErr() { return dos_err; }
static LONG SetIoErr(LONG err) { LONG old = dos_err; dos_err = err; return old; }
static APTR FindTask(APTR) { return &process; }
static BPTR Open(const char *, LONG) { active->file_pos = 0; return 1; }
static void Close(BPTR) {}

static LONG Seek(BPTR, LONG, LONG mode)
{
    LONG old = static_cast<LONG>(active->file_pos);
    active->file_pos = mode == OFFSET_END ? 4 : 0;
    return old;
}

static LONG Read(BPTR, APTR out, LONG size)
{
    const UBYTE hunk[] = {0, 0, 3, 0xF3};
    CHECK(size == 4, "fixture file read has expected size");
    std::memcpy(out, hunk, 4);
    active->file_pos += 4;
    return 4;
}

static APTR AllocMem(ULONG size, ULONG) { return std::malloc(size); }
static void FreeMem(APTR ptr, ULONG) { std::free(ptr); }

static STRPTR FilePart(STRPTR name)
{
    const char *p = std::strrchr(name, ':');
    const char *s = std::strrchr(p ? p + 1 : name, '/');
    return const_cast<char *>(s ? s + 1 : (p ? p + 1 : name));
}

static ULONG M68KEmu_HeapAlloc(M68KEmuContext *ctx, ULONG size, ULONG)
{
    ++ctx->heap_calls;
    if (ctx->wild_call && ctx->heap_calls == ctx->wild_call)
        return ARENA + 0x100;
    if (size > ARENA - ctx->heap)
        return 0;
    ULONG result = ctx->heap;
    ctx->heap += (size + 7) & ~7u;
    ctx->live[result] = Block{size, false};
    return result;
}

static void M68KEmu_HeapFree(M68KEmuContext *ctx, ULONG addr, ULONG size)
{
    auto it = ctx->live.find(addr);
    if (it == ctx->live.end() || it->second.size != size)
    {
        ++ctx->bad_frees;
        return;
    }
    ctx->live.erase(it);
}

static void put32(M68KEmuContext &ctx, ULONG a, ULONG v)
{
    ctx.mem[a] = static_cast<UBYTE>(v >> 24);
    ctx.mem[a + 1] = static_cast<UBYTE>(v >> 16);
    ctx.mem[a + 2] = static_cast<UBYTE>(v >> 8);
    ctx.mem[a + 3] = static_cast<UBYTE>(v);
}

static void put16(M68KEmuContext &ctx, ULONG a, UWORD v)
{
    ctx.mem[a] = static_cast<UBYTE>(v >> 8);
    ctx.mem[a + 1] = static_cast<UBYTE>(v);
}

static ULONG M68KEmu_LoadHunksFromMemory(M68KEmuContext *ctx, UBYTE *, LONG)
{
    const ULONG hunk_size = 0x400;
    ULONG block = M68KEmu_HeapAlloc(ctx, hunk_size + 8, 0);
    if (!block)
        throw Failure{"fixture heap exhausted placing library image"};
    ULONG data = block + 8;
    ctx->live[block].image = true;
    put32(*ctx, block, hunk_size + 8);
    put32(*ctx, block + 4, 0);
    ctx->load_lo = data;
    ctx->load_hi = data + hunk_size;
    if (!ctx->pending_images.empty())
    {
        auto fill = std::move(ctx->pending_images.front());
        ctx->pending_images.pop_front();
        if (fill)
            fill(*ctx, data);
    }
    return data;
}

static ULONG M68KEmu_Call68k(M68KEmuContext *ctx, void *, ULONG entry, const ULONG regs[15])
{
    ++ctx->calls68k;
    if (ctx->on_call68k)
        return ctx->on_call68k(*ctx, entry, regs);
    return 0;
}

#include "accessors.inc"
#include "library_loading.inc"

static void fresh(M68KEmuContext &ctx)
{
    std::memset(host.data(), 0, host.size());
    ctx = M68KEmuContext{};
    active = &ctx;
}

static void prefill_table(M68KEmuContext &ctx, UWORD count)
{
    for (UWORD i = 0; i < count; ++i)
    {
        std::snprintf(ctx.m68klibs[i].name, sizeof(ctx.m68klibs[i].name), "pre%u.library", unsigned(i));
        ctx.m68klibs[i].base = 0x30000 + ULONG(i) * 0x100;
        ctx.m68klibs[i].reopen = 0x34000 + ULONG(i) * 0x40;
    }
    ctx.num_m68klibs = count;
    ctx.reserved_m68klibs = 0;
}

static void write_manual_resident(M68KEmuContext &ctx, ULONG hunk, ULONG init_addr)
{
    const ULONG rt = hunk + 0x20;
    put16(ctx, rt, M68K_RTC_MATCHWORD);
    put32(ctx, rt + M68K_RT_MATCHTAG, rt);
    ctx.mem[rt + M68K_RT_FLAGS] = 0;
    ctx.mem[rt + M68K_RT_VERSION] = 3;
    ctx.mem[rt + M68K_RT_TYPE] = NT_LIBRARY;
    put32(ctx, rt + M68K_RT_INIT, init_addr);
}

static void write_autoinit_resident(M68KEmuContext &ctx, ULONG hunk)
{
    const ULONG rt = hunk + 0x20, init = hunk + 0x100, funcs = hunk + 0x140, code = hunk + 0x200;
    put16(ctx, rt, M68K_RTC_MATCHWORD);
    put32(ctx, rt + M68K_RT_MATCHTAG, rt);
    ctx.mem[rt + M68K_RT_FLAGS] = M68K_RTF_AUTOINIT;
    ctx.mem[rt + M68K_RT_VERSION] = 3;
    ctx.mem[rt + M68K_RT_TYPE] = NT_LIBRARY;
    put32(ctx, rt + M68K_RT_INIT, init);
    put32(ctx, init + M68K_AUTOINIT_DATASIZE, 64);
    put32(ctx, init + M68K_AUTOINIT_FUNCTABLE, funcs);
    put32(ctx, init + M68K_AUTOINIT_DATAINIT, 0);
    put32(ctx, init + M68K_AUTOINIT_INITFUNC, 0);
    put32(ctx, funcs, code);
    put32(ctx, funcs + 4, M68K_FUNCTABLE_END);
}

static void prepare_library_struct(M68KEmuContext &ctx, ULONG base, ULONG name_addr, const char *name, UWORD version = 3)
{
    std::snprintf(reinterpret_cast<char *>(ctx.mem + name_addr), ctx.mem_size - name_addr, "%s", name);
    put32(ctx, base + M68K_LIB_LNNAME, name_addr);
    ctx.mem[base + 14] = LIBF_SUMUSED;
    put16(ctx, base + M68K_LIB_VERSION, version);
}

static unsigned count_non_image_blocks(const M68KEmuContext &ctx)
{
    unsigned n = 0;
    for (const auto &kv : ctx.live)
        if (!kv.second.image)
            ++n;
    return n;
}

static unsigned count_image_blocks(const M68KEmuContext &ctx)
{
    unsigned n = 0;
    for (const auto &kv : ctx.live)
        if (kv.second.image)
            ++n;
    return n;
}

static bool has_log_substring(const M68KEmuContext &ctx, const char *needle)
{
    for (const auto &line : ctx.logs)
        if (line.find(needle) != std::string::npos)
            return true;
    return false;
}

static unsigned cases, failed;
static void run(const char *name, const std::function<void()> &fn)
{
    ++cases;
    try
    {
        fn();
    }
    catch (const Failure &f)
    {
        ++failed;
        std::fprintf(stderr, "FAIL [%s]: %s\n", name, f.what.c_str());
    }
}

int main()
{
    static constexpr ULONG OUTER_INIT = 0x20000, INNER_INIT = 0x20100, FAIL_INIT = 0x20200, OK_INIT = 0x20300;
    const ULONG OUTER_BASE = 0x24000, OUTER_NAME = 0x24100;
    const ULONG NESTED_BASE = 0x25000, NESTED_NAME = 0x25100;
    const ULONG THIRD_BASE = 0x26000, THIRD_NAME = 0x26100;

    run("15/16 slots: nested AddLibrary during rt_Init cannot steal outer library slot", [&] {
        M68KEmuContext ctx;
        fresh(ctx);
        prefill_table(ctx, 15);
        prepare_library_struct(ctx, OUTER_BASE, OUTER_NAME, "outer.library");
        prepare_library_struct(ctx, NESTED_BASE, NESTED_NAME, "nested.library");
        ctx.pending_images.push_back([](M68KEmuContext &c, ULONG h) { write_manual_resident(c, h, OUTER_INIT); });
        UWORD seen_reserved = 0;
        ctx.on_call68k = [&](M68KEmuContext &c, ULONG entry, const ULONG *) -> ULONG {
            CHECK(entry == OUTER_INIT, "outer rt_Init entry matches");
            seen_reserved = c.reserved_m68klibs;
            CHECK(M68KEmu_AddLibrary(&c, NESTED_BASE) == NESTED_BASE, "nested AddLibrary returns lib in D0");
            CHECK(c.num_m68klibs == 15, "nested AddLibrary did not steal the reserved 16th slot");
            CHECK(m68k_library_find_base(&c, NESTED_BASE) == -1, "nested library was not recorded while table reserved");
            return OUTER_BASE;
        };

        ULONG got = M68KEmu_LoadM68KLibrary(&ctx, "outer.library", 2);
        CHECK(seen_reserved == 1, "one slot was reserved while rt_Init ran");
        CHECK(got == OUTER_BASE, "outer manual library loaded");
        CHECK(ctx.num_m68klibs == 16 && ctx.reserved_m68klibs == 0, "outer committed into slot 15 and released reservation");
        CHECK(m68k_library_find_base(&ctx, OUTER_BASE) == 15, "outer base recorded at index 15");
        CHECK(std::strcmp(ctx.m68klibs[15].name, "outer.library") == 0, "outer recorded under its name");
        CHECK(ctx.task.tail_pc == ctx.m68klibs[15].reopen && ctx.task.tail_d0 == 2, "outer reopen queued with version");
        CHECK(count_non_image_blocks(ctx) == 1 && ctx.bad_frees == 0, "exactly one reopen block kept, no leaks");
        CHECK(!has_log_substring(ctx, "no room to record after init"), "no post-init recording failure logged");
    });

    run("15/16 slots: nested manual LoadM68KLibrary during rt_Init is refused before nested init", [&] {
        M68KEmuContext ctx;
        fresh(ctx);
        prefill_table(ctx, 15);
        prepare_library_struct(ctx, OUTER_BASE, OUTER_NAME, "outer.library");
        ctx.pending_images.push_back([](M68KEmuContext &c, ULONG h) { write_manual_resident(c, h, OUTER_INIT); });
        ctx.pending_images.push_back([](M68KEmuContext &c, ULONG h) { write_manual_resident(c, h, INNER_INIT); });
        unsigned inner_calls = 0;
        ctx.on_call68k = [&](M68KEmuContext &c, ULONG entry, const ULONG *) -> ULONG {
            if (entry == INNER_INIT)
            {
                ++inner_calls;
                return NESTED_BASE;
            }
            CHECK(entry == OUTER_INIT && c.reserved_m68klibs == 1, "outer holds the 16th slot");
            ULONG nested = M68KEmu_LoadM68KLibrary(&c, "inner.library", 1);
            CHECK(nested == 0, "nested manual load refused while 15+1 == 16");
            CHECK(c.num_m68klibs == 15 && c.reserved_m68klibs == 1, "table and reservation preserved after nested refusal");
            return OUTER_BASE;
        };

        ULONG got = M68KEmu_LoadM68KLibrary(&ctx, "outer.library", 1);
        CHECK(inner_calls == 0 && ctx.calls68k == 1, "nested rt_Init never ran");
        CHECK(got == OUTER_BASE && ctx.num_m68klibs == 16 && ctx.reserved_m68klibs == 0, "outer succeeded into slot 15");
        CHECK(count_image_blocks(ctx) == 1 && count_non_image_blocks(ctx) == 1 && ctx.bad_frees == 0,
              "nested image freed cleanly; only outer image and reopen block remain");
    });

    run("15/16 slots: nested RTF_AUTOINIT load during rt_Init cannot steal reserved slot", [&] {
        M68KEmuContext ctx;
        fresh(ctx);
        prefill_table(ctx, 15);
        prepare_library_struct(ctx, OUTER_BASE, OUTER_NAME, "outer.library");
        ctx.pending_images.push_back([](M68KEmuContext &c, ULONG h) { write_manual_resident(c, h, OUTER_INIT); });
        ctx.pending_images.push_back([](M68KEmuContext &c, ULONG h) { write_autoinit_resident(c, h); });
        ctx.on_call68k = [&](M68KEmuContext &c, ULONG entry, const ULONG *) -> ULONG {
            CHECK(entry == OUTER_INIT, "outer rt_Init entry matches");
            ULONG nested = M68KEmu_LoadM68KLibrary(&c, "auto.library", 1);
            CHECK(nested == 0, "nested autoinit load refused while 15+1 == 16");
            CHECK(c.num_m68klibs == 15 && c.reserved_m68klibs == 1, "autoinit refusal left outer slot intact");
            return OUTER_BASE;
        };

        ULONG got = M68KEmu_LoadM68KLibrary(&ctx, "outer.library", 3);
        CHECK(got == OUTER_BASE && ctx.num_m68klibs == 16 && ctx.reserved_m68klibs == 0, "outer committed at slot 15");
        CHECK(count_image_blocks(ctx) == 1 && count_non_image_blocks(ctx) == 1 && ctx.bad_frees == 0,
              "nested autoinit hunks freed; only outer image and reopen block remain");
    });

    run("15/16 slots: self-AddLibrary(OUTER_BASE) inside rt_Init still records outer once in slot 15", [&] {
        M68KEmuContext ctx;
        fresh(ctx);
        prefill_table(ctx, 15);
        prepare_library_struct(ctx, OUTER_BASE, OUTER_NAME, "self.library");
        ctx.pending_images.push_back([](M68KEmuContext &c, ULONG h) { write_manual_resident(c, h, OUTER_INIT); });
        ctx.on_call68k = [&](M68KEmuContext &c, ULONG entry, const ULONG *) -> ULONG {
            CHECK(entry == OUTER_INIT, "outer rt_Init entry matches");
            CHECK(M68KEmu_AddLibrary(&c, OUTER_BASE) == OUTER_BASE, "self AddLibrary returns base");
            CHECK(c.mem[OUTER_BASE + 8] == NT_LIBRARY, "AddLibrary marked ln_Type");
            return OUTER_BASE;
        };

        ULONG got = M68KEmu_LoadM68KLibrary(&ctx, "self.library", 1);
        CHECK(got == OUTER_BASE && ctx.num_m68klibs == 16 && ctx.reserved_m68klibs == 0, "outer recorded in slot 15");
        CHECK(m68k_library_find_base(&ctx, OUTER_BASE) == 15, "single record for outer base");
        CHECK(count_non_image_blocks(ctx) == 1 && ctx.bad_frees == 0, "single reopen block kept, zero leaks");
    });

    run("14/16 slots: one nested AddLibrary fits alongside outer reservation, a second is refused", [&] {
        M68KEmuContext ctx;
        fresh(ctx);
        prefill_table(ctx, 14);
        prepare_library_struct(ctx, OUTER_BASE, OUTER_NAME, "outer.library");
        prepare_library_struct(ctx, NESTED_BASE, NESTED_NAME, "nested.library");
        prepare_library_struct(ctx, THIRD_BASE, THIRD_NAME, "third.library");
        ctx.pending_images.push_back([](M68KEmuContext &c, ULONG h) { write_manual_resident(c, h, OUTER_INIT); });
        ctx.on_call68k = [&](M68KEmuContext &c, ULONG entry, const ULONG *) -> ULONG {
            CHECK(entry == OUTER_INIT && c.reserved_m68klibs == 1, "outer reserved one slot");
            M68KEmu_AddLibrary(&c, NESTED_BASE);
            CHECK(c.num_m68klibs == 15 && m68k_library_find_base(&c, NESTED_BASE) == 14,
                  "first nested library recorded into unreserved slot 14");
            M68KEmu_AddLibrary(&c, THIRD_BASE);
            CHECK(c.num_m68klibs == 15 && m68k_library_find_base(&c, THIRD_BASE) == -1,
                  "second nested library refused because slot 15 is reserved for outer");
            return OUTER_BASE;
        };

        ULONG got = M68KEmu_LoadM68KLibrary(&ctx, "outer.library", 1);
        CHECK(got == OUTER_BASE && ctx.num_m68klibs == 16 && ctx.reserved_m68klibs == 0, "both nested and outer recorded");
        CHECK(m68k_library_find_base(&ctx, NESTED_BASE) == 14 && m68k_library_find_base(&ctx, OUTER_BASE) == 15,
              "nested at 14 and outer at 15");
        CHECK(count_non_image_blocks(ctx) == 2 && ctx.bad_frees == 0, "two reopen blocks kept, zero leaks");
    });

    run("14/16 slots: depth-2 nested manual loads reserve two slots and block a third", [&] {
        M68KEmuContext ctx;
        fresh(ctx);
        prefill_table(ctx, 14);
        prepare_library_struct(ctx, OUTER_BASE, OUTER_NAME, "outer.library");
        prepare_library_struct(ctx, NESTED_BASE, NESTED_NAME, "inner.library");
        prepare_library_struct(ctx, THIRD_BASE, THIRD_NAME, "third.library");
        ctx.pending_images.push_back([](M68KEmuContext &c, ULONG h) { write_manual_resident(c, h, OUTER_INIT); });
        ctx.pending_images.push_back([](M68KEmuContext &c, ULONG h) { write_manual_resident(c, h, INNER_INIT); });
        UWORD max_reserved = 0;
        ctx.on_call68k = [&](M68KEmuContext &c, ULONG entry, const ULONG *) -> ULONG {
            if (c.reserved_m68klibs > max_reserved)
                max_reserved = c.reserved_m68klibs;
            if (entry == INNER_INIT)
            {
                CHECK(c.reserved_m68klibs == 2, "two slots reserved at depth 2");
                M68KEmu_AddLibrary(&c, THIRD_BASE);
                CHECK(c.num_m68klibs == 14 && m68k_library_find_base(&c, THIRD_BASE) == -1,
                      "third library blocked while 14 + 2 == 16");
                return NESTED_BASE;
            }
            CHECK(entry == OUTER_INIT, "outer rt_Init entry matches");
            ULONG inner = M68KEmu_LoadM68KLibrary(&c, "inner.library", 1);
            CHECK(inner == NESTED_BASE && c.num_m68klibs == 15 && c.reserved_m68klibs == 1,
                  "inner committed at slot 14 leaving outer's reservation");
            return OUTER_BASE;
        };

        ULONG got = M68KEmu_LoadM68KLibrary(&ctx, "outer.library", 1);
        CHECK(max_reserved == 2, "peak reservation reached 2");
        CHECK(got == OUTER_BASE && ctx.num_m68klibs == 16 && ctx.reserved_m68klibs == 0,
              "both depth-2 libraries committed cleanly");
        CHECK(m68k_library_find_base(&ctx, NESTED_BASE) == 14 && m68k_library_find_base(&ctx, OUTER_BASE) == 15,
              "inner at 14 and outer at 15");
        CHECK(count_non_image_blocks(ctx) == 2 && ctx.bad_frees == 0, "two reopen blocks, zero leaks");
    });

    run("15/16 slots: failed rt_Init returning 0 releases reserved slot and heap blocks", [&] {
        M68KEmuContext ctx;
        fresh(ctx);
        prefill_table(ctx, 15);
        prepare_library_struct(ctx, OUTER_BASE, OUTER_NAME, "after_fail.library");
        ctx.pending_images.push_back([](M68KEmuContext &c, ULONG h) { write_manual_resident(c, h, FAIL_INIT); });
        ctx.pending_images.push_back([](M68KEmuContext &c, ULONG h) { write_manual_resident(c, h, OK_INIT); });
        ctx.on_call68k = [&](M68KEmuContext &c, ULONG entry, const ULONG *) -> ULONG {
            CHECK(c.reserved_m68klibs == 1, "slot reserved during init");
            return entry == FAIL_INIT ? 0u : OUTER_BASE;
        };

        ULONG first = M68KEmu_LoadM68KLibrary(&ctx, "failing.library", 1);
        CHECK(first == 0 && ctx.num_m68klibs == 15 && ctx.reserved_m68klibs == 0,
              "failed init released reserved slot");
        CHECK(ctx.task.tail_pc == 0 && ctx.live.empty() && ctx.bad_frees == 0,
              "failed init freed hunks and reopen block with nothing queued");

        ULONG second = M68KEmu_LoadM68KLibrary(&ctx, "after_fail.library", 1);
        CHECK(second == OUTER_BASE && ctx.num_m68klibs == 16 && ctx.reserved_m68klibs == 0,
              "subsequent library can use the released 16th slot");
        CHECK(m68k_library_find_base(&ctx, OUTER_BASE) == 15, "recorded in slot 15");
    });

    run("failed rt_Init rolls back library registrations made by the init", [&] {
        M68KEmuContext ctx;
        fresh(ctx);
        prepare_library_struct(ctx, OUTER_BASE, OUTER_NAME, "failing.library");
        prepare_library_struct(ctx, NESTED_BASE, NESTED_NAME, "nested.library");
        prefill_table(ctx, 13);
        const ULONG existing_base = ctx.m68klibs[12].base;
        ctx.pending_images.push_back([](M68KEmuContext &c, ULONG h) { write_manual_resident(c, h, FAIL_INIT); });
        ctx.on_call68k = [&](M68KEmuContext &c, ULONG, const ULONG *) -> ULONG {
            M68KEmu_AddLibrary(&c, OUTER_BASE);
            M68KEmu_AddLibrary(&c, NESTED_BASE);
            CHECK(c.num_m68klibs == 15, "both registrations are visible during init");
            return 0;
        };

        CHECK(M68KEmu_LoadM68KLibrary(&ctx, "failing.library", 1) == 0, "init failure returned");
        CHECK(ctx.num_m68klibs == 13 && ctx.reserved_m68klibs == 0, "table count rolled back");
        CHECK(m68k_library_find_base(&ctx, existing_base) == 12, "earlier library remains registered");
        CHECK(m68k_library_find_base(&ctx, OUTER_BASE) == -1 &&
              m68k_library_find_base(&ctx, NESTED_BASE) == -1, "init registrations no longer visible");
        CHECK(ctx.task.tail_pc == 0 && ctx.bad_frees == 0, "failed init queues no reopen and frees no invalid block");

        M68KEmu_AddLibrary(&ctx, NESTED_BASE);
        CHECK(ctx.num_m68klibs == 14 && m68k_library_find_base(&ctx, NESTED_BASE) == 13,
              "new registration can use the first rolled-back slot");
    });

    run("15/16 slots: invalid rt_Init result (odd or outside containment) releases reserved slot", [&] {
        for (ULONG bad_base : {ULONG(OUTER_BASE + 1), ULONG(ARENA + 0x100)})
        {
            M68KEmuContext ctx;
            fresh(ctx);
            prefill_table(ctx, 15);
            prepare_library_struct(ctx, OUTER_BASE, OUTER_NAME, "after_invalid.library");
            ctx.pending_images.push_back([](M68KEmuContext &c, ULONG h) { write_manual_resident(c, h, FAIL_INIT); });
            ctx.pending_images.push_back([](M68KEmuContext &c, ULONG h) { write_manual_resident(c, h, OK_INIT); });
            ctx.on_call68k = [&](M68KEmuContext &c, ULONG entry, const ULONG *) -> ULONG {
                CHECK(c.reserved_m68klibs == 1, "slot reserved during init");
                return entry == FAIL_INIT ? bad_base : OUTER_BASE;
            };

            ULONG first = M68KEmu_LoadM68KLibrary(&ctx, "invalid.library", 1);
            CHECK(first == 0 && ctx.num_m68klibs == 15 && ctx.reserved_m68klibs == 0,
                  "invalid init return released reserved slot");
            CHECK(ctx.task.tail_pc == 0 && count_non_image_blocks(ctx) == 0 && ctx.bad_frees == 0,
                  "reopen block freed cleanly with nothing queued");

            ULONG second = M68KEmu_LoadM68KLibrary(&ctx, "after_invalid.library", 1);
            CHECK(second == OUTER_BASE && ctx.num_m68klibs == 16 && ctx.reserved_m68klibs == 0,
                  "subsequent library succeeded into released 16th slot");
            CHECK(m68k_library_find_base(&ctx, OUTER_BASE) == 15, "recorded in slot 15");
        }
    });

    run("16/16 full table: manual, RTF_AUTOINIT, and AddLibrary all refuse cleanly", [&] {
        M68KEmuContext ctx;
        fresh(ctx);
        prefill_table(ctx, 16);
        prepare_library_struct(ctx, OUTER_BASE, OUTER_NAME, "extra.library");

        ctx.pending_images.push_back([](M68KEmuContext &c, ULONG h) { write_manual_resident(c, h, OUTER_INIT); });
        CHECK(M68KEmu_LoadM68KLibrary(&ctx, "manual17.library", 1) == 0, "manual load refused at 16/16");
        CHECK(ctx.calls68k == 0 && ctx.live.empty() && ctx.bad_frees == 0, "manual init never ran and hunks freed");

        ctx.pending_images.push_back([](M68KEmuContext &c, ULONG h) { write_autoinit_resident(c, h); });
        CHECK(M68KEmu_LoadM68KLibrary(&ctx, "auto17.library", 1) == 0, "autoinit load refused at 16/16");
        CHECK(ctx.task.tail_pc == 0 && ctx.live.empty() && ctx.bad_frees == 0, "autoinit hunks freed, nothing queued");

        CHECK(M68KEmu_AddLibrary(&ctx, OUTER_BASE) == OUTER_BASE, "AddLibrary still returns lib in D0");
        CHECK(ctx.mem[OUTER_BASE + 8] == NT_LIBRARY, "AddLibrary still marks ln_Type");
        CHECK(ctx.num_m68klibs == 16 && ctx.reserved_m68klibs == 0 && ctx.live.empty(),
              "table unchanged and no reopen block allocated at 16/16");
    });

    run("open-slot containment: manual rt_Init returning base <= 6 is refused and releases slot", [&] {
        for (ULONG bad_base : {ULONG(2), ULONG(4), ULONG(6)})
        {
            M68KEmuContext ctx;
            fresh(ctx);
            prefill_table(ctx, 15);
            prepare_library_struct(ctx, OUTER_BASE, OUTER_NAME, "after_low.library");
            ctx.pending_images.push_back([](M68KEmuContext &c, ULONG h) { write_manual_resident(c, h, FAIL_INIT); });
            ctx.pending_images.push_back([](M68KEmuContext &c, ULONG h) { write_manual_resident(c, h, OK_INIT); });
            ctx.on_call68k = [&](M68KEmuContext &c, ULONG entry, const ULONG *) -> ULONG {
                CHECK(c.reserved_m68klibs == 1, "slot reserved during init");
                return entry == FAIL_INIT ? bad_base : OUTER_BASE;
            };

            ULONG first = M68KEmu_LoadM68KLibrary(&ctx, "lowbase.library", 1);
            CHECK(first == 0 && ctx.num_m68klibs == 15 && ctx.reserved_m68klibs == 0,
                  "low base with out-of-containment Open slot refused and reservation released");
            CHECK(ctx.task.tail_pc == 0 && count_non_image_blocks(ctx) == 0 && ctx.bad_frees == 0,
                  "reopen block freed cleanly with nothing queued");
            CHECK(has_log_substring(ctx, "not a library in memory"), "invalid base logged");

            ULONG second = M68KEmu_LoadM68KLibrary(&ctx, "after_low.library", 1);
            CHECK(second == OUTER_BASE && ctx.num_m68klibs == 16 && ctx.reserved_m68klibs == 0,
                  "subsequent valid library succeeded into released 16th slot");
            CHECK(m68k_library_find_base(&ctx, OUTER_BASE) == 15, "valid library recorded in slot 15");
        }
    });

    run("open-slot containment: AddLibrary refuses base <= 6 without writing header or recording", [&] {
        for (ULONG bad_base : {ULONG(2), ULONG(4), ULONG(6)})
        {
            M68KEmuContext ctx;
            fresh(ctx);
            std::memcpy(ctx.mem + OUTER_NAME, "lowadd.library", sizeof("lowadd.library"));
            put32(ctx, bad_base + M68K_LIB_LNNAME, OUTER_NAME);
            ctx.mem[bad_base + 8] = 0x5A;
            ctx.mem[bad_base + 14] = 0xA5;

            ULONG ret = M68KEmu_AddLibrary(&ctx, bad_base);
            CHECK(ret == bad_base, "AddLibrary still returns lib in D0");
            CHECK(ctx.mem[bad_base + 8] == 0x5A && ctx.mem[bad_base + 14] == 0xA5,
                  "low-memory header bytes left untouched");
            CHECK(ctx.num_m68klibs == 0 && ctx.live.empty() && ctx.bad_frees == 0,
                  "nothing recorded and no reopen block allocated");
            CHECK(has_log_substring(ctx, "not a library in memory"), "AddLibrary rejection logged");
        }
    });

    run("open-slot containment: rt_Init calling AddLibrary(4 or 6) and returning it records nothing", [&] {
        for (ULONG bad_base : {ULONG(4), ULONG(6)})
        {
            M68KEmuContext ctx;
            fresh(ctx);
            std::memcpy(ctx.mem + OUTER_NAME, "selflow.library", sizeof("selflow.library"));
            put32(ctx, bad_base + M68K_LIB_LNNAME, OUTER_NAME);
            ctx.mem[bad_base + 8] = 0x33;
            ctx.mem[bad_base + 14] = 0x44;
            ctx.pending_images.push_back([](M68KEmuContext &c, ULONG h) { write_manual_resident(c, h, OUTER_INIT); });
            ctx.on_call68k = [&](M68KEmuContext &c, ULONG, const ULONG *) -> ULONG {
                CHECK(M68KEmu_AddLibrary(&c, bad_base) == bad_base, "nested AddLibrary returns bad_base");
                CHECK(c.num_m68klibs == 0, "nested AddLibrary refused low base");
                return bad_base;
            };

            ULONG got = M68KEmu_LoadM68KLibrary(&ctx, "selflow.library", 1);
            CHECK(got == 0 && ctx.num_m68klibs == 0 && ctx.reserved_m68klibs == 0,
                  "manual loader refused low base and released reservation");
            CHECK(ctx.mem[bad_base + 8] == 0x33 && ctx.mem[bad_base + 14] == 0x44,
                  "low-memory header bytes untouched across AddLibrary and manual init");
            CHECK(ctx.task.tail_pc == 0 && count_non_image_blocks(ctx) == 0 && ctx.bad_frees == 0,
                  "reopen block freed and nothing queued");
        }
    });

    run("open-slot containment: exact lower (6 vs 8) and upper (ARENA-34 vs ARENA-32) boundaries", [&] {
        static constexpr ULONG MIN_VALID_BASE = M68K_JT_SLOT_SIZE + 2;
        static constexpr ULONG MAX_VALID_BASE = ARENA - M68K_SIZEOF_LIBRARY;

        {
            M68KEmuContext ctx;
            fresh(ctx);
            prepare_library_struct(ctx, 6, OUTER_NAME, "base6.library");
            CHECK(M68KEmu_AddLibrary(&ctx, 6) == 6 && ctx.num_m68klibs == 0,
                  "AddLibrary refuses base 6 whose Open slot starts at 0");
            CHECK(M68KEmu_AddLibrary(&ctx, 7) == 7 && ctx.num_m68klibs == 0,
                  "AddLibrary refuses odd base 7");
        }
        {
            M68KEmuContext ctx;
            fresh(ctx);
            prepare_library_struct(ctx, MIN_VALID_BASE, OUTER_NAME, "minbase.library");
            CHECK(M68KEmu_AddLibrary(&ctx, MIN_VALID_BASE) == MIN_VALID_BASE && ctx.num_m68klibs == 1,
                  "AddLibrary accepts minimum valid base 8");
            ULONG r = ctx.m68klibs[0].reopen;
            CHECK(ctx.m68klibs[0].base == MIN_VALID_BASE && m68k_read32(&ctx, r + 4) == MIN_VALID_BASE,
                  "reopen stub embeds base 8");
            CHECK(m68k_read16(&ctx, r + 14) == 0x4EAE && m68k_read16(&ctx, r + 16) == 0xFFFA,
                  "reopen stub emits jsr -6(a6)");
        }
        {
            M68KEmuContext ctx;
            fresh(ctx);
            ctx.pending_images.push_back([](M68KEmuContext &c, ULONG h) { write_manual_resident(c, h, FAIL_INIT); });
            ctx.pending_images.push_back([](M68KEmuContext &c, ULONG h) { write_manual_resident(c, h, OK_INIT); });
            ctx.on_call68k = [&](M68KEmuContext &, ULONG entry, const ULONG *) -> ULONG {
                return entry == FAIL_INIT ? ULONG(6) : MIN_VALID_BASE;
            };
            CHECK(M68KEmu_LoadM68KLibrary(&ctx, "base6manual.library", 1) == 0 && ctx.num_m68klibs == 0,
                  "manual loader refuses base 6 whose Open slot starts at 0");
            ULONG got = M68KEmu_LoadM68KLibrary(&ctx, "minmanual.library", 1);
            CHECK(got == MIN_VALID_BASE && ctx.num_m68klibs == 1 && ctx.reserved_m68klibs == 0,
                  "manual loader accepts minimum valid base 8");
            CHECK(m68k_read32(&ctx, ctx.m68klibs[0].reopen + 4) == MIN_VALID_BASE,
                  "manual reopen stub embeds base 8");
        }
        {
            M68KEmuContext ctx;
            fresh(ctx);
            prepare_library_struct(ctx, MAX_VALID_BASE, OUTER_NAME, "maxbase.library");
            CHECK(M68KEmu_AddLibrary(&ctx, MAX_VALID_BASE + 2) == MAX_VALID_BASE + 2 && ctx.num_m68klibs == 0,
                  "AddLibrary refuses base past arena end");
            CHECK(M68KEmu_AddLibrary(&ctx, 0xFFFFFFFEu) == 0xFFFFFFFEu && ctx.num_m68klibs == 0,
                  "AddLibrary refuses wraparound base");
            CHECK(M68KEmu_AddLibrary(&ctx, MAX_VALID_BASE) == MAX_VALID_BASE && ctx.num_m68klibs == 1,
                  "AddLibrary accepts exact upper boundary base");
        }
        {
            M68KEmuContext ctx;
            fresh(ctx);
            for (ULONG bad_hi : {ULONG(MAX_VALID_BASE + 2), ULONG(0xFFFFFFFEu)})
            {
                ctx.pending_images.push_back([](M68KEmuContext &c, ULONG h) { write_manual_resident(c, h, FAIL_INIT); });
                ctx.on_call68k = [&](M68KEmuContext &, ULONG, const ULONG *) -> ULONG { return bad_hi; };
                ULONG got = M68KEmu_LoadM68KLibrary(&ctx, "hibad.library", 1);
                CHECK(got == 0 && ctx.num_m68klibs == 0 && ctx.reserved_m68klibs == 0,
                      "manual loader refuses upper out-of-bounds base");
                CHECK(ctx.task.tail_pc == 0 && count_non_image_blocks(ctx) == 0 && ctx.bad_frees == 0,
                      "reopen block freed for upper out-of-bounds base");
            }
            ctx.pending_images.push_back([](M68KEmuContext &c, ULONG h) { write_manual_resident(c, h, OK_INIT); });
            ctx.on_call68k = [&](M68KEmuContext &, ULONG, const ULONG *) -> ULONG { return MAX_VALID_BASE; };
            ULONG ok = M68KEmu_LoadM68KLibrary(&ctx, "maxmanual.library", 1);
            CHECK(ok == MAX_VALID_BASE && ctx.num_m68klibs == 1 && ctx.reserved_m68klibs == 0,
                  "manual loader accepts exact upper boundary base");
        }
    });

    run("open-slot containment: AddLibrary with low_guard enabled rejects base <= 6 before writing", [&] {
        M68KEmuContext ctx;
        fresh(ctx);
        ctx.low_guard = true;
        for (ULONG bad_base : {ULONG(2), ULONG(4), ULONG(6)})
        {
            CHECK(M68KEmu_AddLibrary(&ctx, bad_base) == bad_base,
                  "AddLibrary returns bad_base without triggering low_guard trap");
            CHECK(ctx.num_m68klibs == 0 && ctx.live.empty() && ctx.bad_frees == 0,
                  "nothing recorded or allocated under low_guard");
        }
    });

    run("reopen allocation: wild out-of-containment heap return refused cleanly in manual load and AddLibrary", [&] {
        {
            M68KEmuContext ctx;
            fresh(ctx);
            prefill_table(ctx, 15);
            ctx.wild_call = 2; /* call 1 places image hunk, call 2 is m68k_reopen_alloc */
            ctx.pending_images.push_back([](M68KEmuContext &c, ULONG h) { write_manual_resident(c, h, OUTER_INIT); });
            ULONG got = M68KEmu_LoadM68KLibrary(&ctx, "wildmanual.library", 1);
            CHECK(got == 0 && ctx.calls68k == 0, "manual load refused before rt_Init on wild reopen alloc");
            CHECK(ctx.num_m68klibs == 15 && ctx.reserved_m68klibs == 0, "table unchanged and no slot left reserved");
            CHECK(ctx.live.empty() && ctx.bad_frees == 0 && ctx.task.tail_pc == 0,
                  "image freed cleanly and wild pointer never passed to HeapFree");
        }
        {
            M68KEmuContext ctx;
            fresh(ctx);
            prepare_library_struct(ctx, OUTER_BASE, OUTER_NAME, "wildadd.library");
            ctx.wild_call = 1;
            CHECK(M68KEmu_AddLibrary(&ctx, OUTER_BASE) == OUTER_BASE, "AddLibrary still returns base in D0");
            CHECK(ctx.mem[OUTER_BASE + 8] == NT_LIBRARY, "AddLibrary still marks ln_Type");
            CHECK(ctx.num_m68klibs == 0 && ctx.reserved_m68klibs == 0 && ctx.live.empty() && ctx.bad_frees == 0,
                  "nothing recorded and wild reopen pointer never passed to HeapFree");
        }
    });

    run("14/16 slots: nested RTF_AUTOINIT fits once alongside reservation, second is refused without leak", [&] {
        M68KEmuContext ctx;
        fresh(ctx);
        prefill_table(ctx, 14);
        prepare_library_struct(ctx, OUTER_BASE, OUTER_NAME, "outer.library");
        ctx.pending_images.push_back([](M68KEmuContext &c, ULONG h) { write_manual_resident(c, h, OUTER_INIT); });
        ctx.pending_images.push_back([](M68KEmuContext &c, ULONG h) { write_autoinit_resident(c, h); });
        ctx.pending_images.push_back([](M68KEmuContext &c, ULONG h) { write_autoinit_resident(c, h); });
        ctx.on_call68k = [&](M68KEmuContext &c, ULONG entry, const ULONG *) -> ULONG {
            CHECK(entry == OUTER_INIT && c.reserved_m68klibs == 1, "outer holds one reserved slot");
            ULONG first = M68KEmu_LoadM68KLibrary(&c, "auto1.library", 1);
            CHECK(first != 0 && c.num_m68klibs == 15 && c.reserved_m68klibs == 1,
                  "first nested RTF_AUTOINIT fits into unreserved slot 14");
            CHECK(std::strcmp(c.m68klibs[14].name, "auto1.library") == 0, "auto1 recorded at slot 14");
            std::size_t live_after_first = c.live.size();
            ULONG second = M68KEmu_LoadM68KLibrary(&c, "auto2.library", 1);
            CHECK(second == 0 && c.num_m68klibs == 15 && c.reserved_m68klibs == 1,
                  "second nested RTF_AUTOINIT refused while 15 + 1 == 16");
            CHECK(c.live.size() == live_after_first && c.bad_frees == 0,
                  "refused nested RTF_AUTOINIT leaked no hunks or heap blocks");
            return OUTER_BASE;
        };

        ULONG got = M68KEmu_LoadM68KLibrary(&ctx, "outer.library", 2);
        CHECK(got == OUTER_BASE && ctx.num_m68klibs == 16 && ctx.reserved_m68klibs == 0,
              "outer committed cleanly into reserved slot 15");
        CHECK(m68k_library_find_base(&ctx, OUTER_BASE) == 15 && std::strcmp(ctx.m68klibs[15].name, "outer.library") == 0,
              "outer recorded at slot 15 alongside auto1 at slot 14");
        CHECK(ctx.task.tail_pc == ctx.m68klibs[15].reopen && ctx.task.tail_d0 == 2 && ctx.bad_frees == 0,
              "outer reopen queued cleanly with zero bad frees");
    });

    run("14/16 slots: self-AddLibrary(OUTER_BASE) under distinct ln_Name deduplicates by base", [&] {
        M68KEmuContext ctx;
        fresh(ctx);
        prefill_table(ctx, 14);
        prepare_library_struct(ctx, OUTER_BASE, OUTER_NAME, "alias.library");
        ctx.pending_images.push_back([](M68KEmuContext &c, ULONG h) { write_manual_resident(c, h, OUTER_INIT); });
        ctx.on_call68k = [&](M68KEmuContext &c, ULONG entry, const ULONG *) -> ULONG {
            CHECK(entry == OUTER_INIT && c.reserved_m68klibs == 1, "outer holds one reserved slot");
            CHECK(M68KEmu_AddLibrary(&c, OUTER_BASE) == OUTER_BASE, "self AddLibrary returns base");
            CHECK(c.num_m68klibs == 15 && m68k_library_find_base(&c, OUTER_BASE) == 14,
                  "self AddLibrary recorded base at slot 14 under ln_Name");
            return OUTER_BASE;
        };

        ULONG got = M68KEmu_LoadM68KLibrary(&ctx, "diskname.library", 4);
        CHECK(got == OUTER_BASE && ctx.num_m68klibs == 15 && ctx.reserved_m68klibs == 0,
              "outer deduplicated by base without allocating a second table slot");
        CHECK(m68k_library_find_base(&ctx, OUTER_BASE) == 14 && std::strcmp(ctx.m68klibs[14].name, "alias.library") == 0,
              "AddLibrary record retained under its ln_Name");
        CHECK(ctx.task.tail_pc == ctx.m68klibs[14].reopen && ctx.task.tail_d0 == 4,
              "outer queues the existing reopen stub with requested version");
        CHECK(count_non_image_blocks(ctx) == 1 && ctx.bad_frees == 0,
              "preallocated loader reopen block freed cleanly; single reopen block kept");
    });

    std::printf("m68kemu manual library slots: %u cases, %u checks, %u failed\n", cases, checks, failed);
    return failed ? 1 : 0;
}
