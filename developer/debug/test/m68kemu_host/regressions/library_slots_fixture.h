/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    Host/DOS stubs and synthetic library images shared by the library slot tests.
*/
#ifndef LIBRARY_SLOTS_FIXTURE_H
#define LIBRARY_SLOTS_FIXTURE_H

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

#include "library_record_fixture.h"

struct M68KEmuContext : LibraryRecordFixture
{
    UBYTE *mem = host.data();
    ULONG mem_size = ARENA;
    ULONG entry_point = 0x00011110, seg_start = 0x00022220;
    ULONG load_lo = 0x00033330, load_hi = 0x00044440;
    bool trace_calls = false, low_guard = false;
    ULONG m68k_sysbase = 0x0000F000;
    M68KTaskState task;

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
    library_allocation_owner = &ctx;
    active = &ctx;
}

static void prefill_table(M68KEmuContext &ctx, UWORD count)
{
    ctx.simulate_full_table(count);
    for (UWORD i = 0; i < count; ++i)
    {
        std::snprintf(ctx.m68klibs[i].name, sizeof(ctx.m68klibs[i].name), "pre%u.library", unsigned(i));
        ctx.m68klibs[i].base = 0x30000 + ULONG(i) * 0x100;
        ctx.m68klibs[i].reopen = 0x34000 + ULONG(i) * 0x40;
    }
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

#endif
