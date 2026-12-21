/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    Production loader and real Moira instruction execution. DOS, heap and
    hunk placement are recording fixtures; this is not an AROS image test.
*/
#include <algorithm>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <strings.h>
#include <vector>
#include "Moira/Moira.h"
#include "library_constants.inc"

using UBYTE = uint8_t;
using UWORD = uint16_t;
using WORD = int16_t;
using ULONG = uint32_t;
using LONG = int32_t;
using BPTR = uintptr_t;
using IPTR = uintptr_t;
using SIPTR = intptr_t;
using APTR = void *;
using STRPTR = char *;
using CONST_STRPTR = const char *;
using RAWARG = const void *;
using BOOL = int;
#define TRUE 1
#define FALSE 0
#define BNULL 0
#define MODE_OLDFILE 1005
#define OFFSET_END 1
#define OFFSET_BEGINNING -1
#define MEMF_ANY 0
#define LIBF_SUMUSED (1 << 2)
#define LIBF_CHANGED 2
#define LIBF_SUMMING 1
#define NT_LIBRARY 9
#if __BYTE_ORDER__ == __ORDER_BIG_ENDIAN__
#define AROS_BE2LONG(x) (x)
#else
#define AROS_BE2LONG(x) __builtin_bswap32(x)
#endif

static unsigned checks;
#define CHECK(c, label) do { ++checks; if (!(c)) { \
    std::fprintf(stderr, "FAIL line %d: %s\n", __LINE__, label); std::exit(1); } } while (0)
struct M68KTaskState { ULONG tail_pc = 0, tail_d0 = 0, tail_a0 = 0, tail_a6 = 0; void *cur_cpu = nullptr; };
#include "library_record_fixture.h"

struct M68KEmuContext : LibraryRecordFixture
{
    std::vector<UBYTE> storage = std::vector<UBYTE>(65536);
    UBYTE *mem = storage.data();
    ULONG mem_size = 65536, load_lo = 0, load_hi = 0, heap = 0x4000;
    ULONG entry_point = 0, seg_start = 0;
    ULONG native_seglist_handle = 0;
    ULONG opens = 0, heap_calls = 0, heap_frees = 0, file_pos = 0, calls68k = 0;
    ULONG m68k_sysbase = 0xA400;
    bool trace_calls = false, low_guard = false;
    bool add_in_init = false;   /* the init calls AddLibrary() for the base it returns */
    M68KTaskState task;
    char program_name[32] = "loader-fixture";
};
struct Process { APTR pr_WindowPtr = reinterpret_cast<APTR>(0x1234); };
static Process process;
static M68KEmuContext *active;
static char debug_line[256];
static void fixture_bug(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    std::vsnprintf(debug_line, sizeof(debug_line), fmt, ap);
    va_end(ap);
}
#define bug(...) fixture_bug(__VA_ARGS__)

/* The production logger writes through this recording log resource. */
struct Library {};
struct Node { char *ln_Name; };
static Library log_resource;
static Library *m68k_LogResBase;
static APTR m68k_loghandle;
static Node m68k_lognode;
static unsigned logs;
static ULONG last_log_flags;
static char last_log_message[256];
static void Forbid() {}
static void Permit() {}
static Library *OpenResource(const char *) { return &log_resource; }
static APTR logInitialise(Node *node) { return node; }
static void logAddEntryA(ULONG flags, APTR, CONST_STRPTR, CONST_STRPTR, ULONG, CONST_STRPTR message, RAWARG)
{
    ++logs;
    last_log_flags = flags;
    std::snprintf(last_log_message, sizeof(last_log_message), "%s", message);
}

struct ThunkCpu { ULONG d[8], a[8]; };
#define THUNK_D(n) (static_cast<ThunkCpu *>(cpu)->d[n])
#define THUNK_A(n) (static_cast<ThunkCpu *>(cpu)->a[n])
#define THUNK_PTR(n) (ctx->mem + THUNK_A(n))
struct DosPacket;
static APTR dos_native_object(M68KEmuContext *, ULONG) { return nullptr; }
static void ReplyPkt(DosPacket *, SIPTR, LONG) { std::abort(); }
static ULONG M68KEmu_OpenLibrary(M68KEmuContext *, const char *) { return 0; }
static ULONG m68k_open_class_library(M68KEmuContext *, const char *, ULONG) { return 0; }
static bool m68k_socket_task_open(M68KEmuContext *) { std::abort(); }
/* UnLoadSeg() of native dos, and the BPTR translation in front of it */
static unsigned native_unloads, dropped_handles;
static BPTR last_unload;
static BOOL UnLoadSeg(BPTR seg) { ++native_unloads; last_unload = seg; return TRUE; }
static BPTR m68k_bptr_in(M68KEmuContext *ctx, ULONG v)
{
    return v && v == ctx->native_seglist_handle ? static_cast<BPTR>(0x100000000ull + v) : BNULL;
}
static void m68k_bptr_drop(M68KEmuContext *ctx, ULONG v)
{
    if (v && v == ctx->native_seglist_handle)
    {
        ++dropped_handles;
        ctx->native_seglist_handle = 0;
    }
}
/* The library init borrows its image segList. This fixture owns no LoadSeg records. */
static BOOL M68KEmu_SegListRelease(M68KEmuContext *, ULONG) { return FALSE; }
static void m68k_engine_invalidate(M68KEmuContext *) {}    /* no engine here */
static void m68k_low_write_trap(M68KEmuContext *, ULONG, const char *) { std::abort(); }
static M68KTaskState *m68k_ts(M68KEmuContext *ctx) { return &ctx->task; }
static APTR FindTask(APTR) { return &process; }
/* the caller's DOS error, which the loader keeps across its file search */
static LONG dos_err;
static LONG IoErr() { return dos_err; }
static LONG SetIoErr(LONG err) { LONG old = dos_err; dos_err = err; return old; }
static BPTR Open(const char *, LONG) { ++active->opens; active->file_pos = 0; return 1; }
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
    CHECK(size == 4, "fixture native file read has expected size");
    std::memcpy(out, hunk, 4); active->file_pos += 4; return 4;
}
static APTR AllocMem(ULONG size, ULONG) { return std::malloc(size); }
static void FreeMem(APTR ptr, ULONG) { std::free(ptr); }
static STRPTR FilePart(STRPTR name)
{
    const char *p = std::strrchr(name, ':');
    return const_cast<char *>(p ? p + 1 : name);
}
/* One hunk at 0x1000, laid out as the loader places it: the size of its
   block and the link to the next hunk (none) are the two words before it. */
static ULONG M68KEmu_LoadHunksFromMemory(M68KEmuContext *ctx, UBYTE *, LONG)
{
    const UBYTE words[8] = {0, 0, 0x10, 0x08, 0, 0, 0, 0};
    std::memcpy(ctx->mem + 0x0FF8, words, sizeof(words));
    ctx->load_lo = 0x1000; ctx->load_hi = 0x2000; return 0x1000;
}
static ULONG M68KEmu_HeapAlloc(M68KEmuContext *ctx, ULONG size, ULONG)
{
    ++ctx->heap_calls;
    CHECK(size <= ctx->mem_size - ctx->heap, "fixture heap request fits");
    ULONG result = ctx->heap; ctx->heap += (size + 7) & ~7u; return result;
}
static void M68KEmu_HeapFree(M68KEmuContext *ctx, ULONG, ULONG) { ++ctx->heap_frees; }
#include "accessors.inc"

class CPU : public moira::Moira
{
    M68KEmuContext &ctx;
public:
    explicit CPU(M68KEmuContext &c) : ctx(c) { setModel(moira::Model::M68000); }
    moira::u8 read8(moira::u32 a) const override
    { CHECK(a < ctx.mem_size, "68k byte read fits"); return ctx.mem[a]; }
    moira::u16 read16(moira::u32 a) const override
    { CHECK(a + 2 <= ctx.mem_size, "68k word read fits"); return m68k_read16(&ctx, a); }
    void write8(moira::u32 a, moira::u8 v) const override
    { CHECK(a < ctx.mem_size, "68k byte write fits"); ctx.mem[a] = v; }
    void write16(moira::u32 a, moira::u16 v) const override
    { CHECK(a + 2 <= ctx.mem_size, "68k word write fits"); m68k_write16(&ctx, a, v); }
};

ULONG M68KEmu_AddLibrary(M68KEmuContext *ctx, ULONG lib);

/* M68KEmu_Call68k() as production does it: the code runs on a CPU of its
   own, with the registers given, until it returns; the result is D0. No
   thunk runs here: with add_in_init, the production AddLibrary() is called
   for the base the init returns, as the init's own call would have done
   before its RTS. */
static ULONG M68KEmu_Call68k(M68KEmuContext *ctx, void *, ULONG entry, const ULONG regs[15])
{
    ++ctx->calls68k;
    m68k_write32(ctx, 0, 0xE000);
    m68k_write32(ctx, 4, entry);
    m68k_write32(ctx, 0xDFFC, 0x300);
    CPU cpu(*ctx); cpu.reset();
    for (int i = 0; i < 8; i++) cpu.setD(i, regs[i]);
    for (int i = 0; i < 7; i++) cpu.setA(i, regs[8 + i]);
    cpu.setA(7, 0xDFFC);
    unsigned steps = 0;
    while (cpu.getPC() != 0x300 && steps++ < 64) cpu.execute();
    CHECK(cpu.getPC() == 0x300, "the init returned");
    if (ctx->add_in_init && cpu.getD(0))
        CHECK(M68KEmu_AddLibrary(ctx, cpu.getD(0)) == cpu.getD(0), "AddLibrary leaves the library in D0");
    return cpu.getD(0);
}

/* The loader calls the loggers before the runner places their bodies. */
void m68k_log(M68KEmuContext *ctx, const char *fmt, ...);
void m68k_log_info(M68KEmuContext *ctx, const char *fmt, ...);
#include "library_loading.inc"

static ULONG execute_tail(M68KEmuContext &ctx)
{
    m68k_write32(&ctx, 0, 0xF000);
    m68k_write32(&ctx, 4, ctx.task.tail_pc);
    m68k_write32(&ctx, 0xEFFC, 0x300);
    CPU cpu(ctx); cpu.reset();
    cpu.setA(7, 0xEFFC); cpu.setA(6, 0xA600);
    cpu.setD(0, ctx.task.tail_d0); cpu.setA(0, ctx.task.tail_a0);
    unsigned steps = 0;
    while (cpu.getPC() != 0x300 && steps++ < 64) cpu.execute();
    CHECK(cpu.getPC() == 0x300, "generated init/Open sequence returned");
    CHECK(cpu.getA(6) == 0xA600 && cpu.getA(7) == 0xF000, "generated code restores A6 and stack");
    return cpu.getD(0);
}

static void run_case(UBYTE resident, int data_version, int init_version,
                     ULONG requested, bool init_fails = false)
{
    M68KEmuContext ctx; active = &ctx;
    const ULONG rt = 0x1000, init = 0x1100, funcs = 0x1200, data = 0x1300;
    m68k_write16(&ctx, rt, M68K_RTC_MATCHWORD);
    m68k_write32(&ctx, rt + M68K_RT_MATCHTAG, rt);
    ctx.mem[rt + M68K_RT_FLAGS] = M68K_RTF_AUTOINIT;
    ctx.mem[rt + M68K_RT_VERSION] = resident;
    ctx.mem[rt + M68K_RT_TYPE] = NT_LIBRARY;
    m68k_write32(&ctx, rt + M68K_RT_INIT, init);
    m68k_write32(&ctx, init + M68K_AUTOINIT_DATASIZE, 64);
    m68k_write32(&ctx, init + M68K_AUTOINIT_FUNCTABLE, funcs);
    m68k_write32(&ctx, init + M68K_AUTOINIT_DATAINIT, data_version < 0 ? 0 : data);
    m68k_write32(&ctx, init + M68K_AUTOINIT_INITFUNC,
                 init_version < 0 && !init_fails ? 0 : 0x1900);
    m68k_write32(&ctx, funcs, 0x1800); m68k_write32(&ctx, funcs + 4, 0xFFFFFFFFu);
    if (data_version >= 0)
    {
        ctx.mem[data] = 0x90; ctx.mem[data + 1] = M68K_LIB_VERSION;
        m68k_write16(&ctx, data + 2, static_cast<UWORD>(data_version));
    }
    const UWORD open[] = {0x52B9, 0, 0x2100, 0x200E, 0x4E75};
    for (unsigned i = 0; i < sizeof(open) / sizeof(open[0]); ++i)
        m68k_write16(&ctx, 0x1800 + 2 * i, open[i]);
    /* addq.l #1,$2104; move.l a0,$210C (record incoming segList BPTR before a0 is reused) */
    std::vector<UWORD> initialize = {0x52B9, 0, 0x2104, 0x23C8, 0, 0x210C};
    if (init_fails) initialize.push_back(0x7000);
    else
        initialize.insert(initialize.end(), {0x2040, 0x317C,
                          static_cast<UWORD>(init_version), M68K_LIB_VERSION});
    initialize.push_back(0x4E75);
    for (unsigned i = 0; i < initialize.size(); ++i)
        m68k_write16(&ctx, 0x1900 + 2 * i, initialize[i]);

    ULONG base = M68KEmu_LoadM68KLibrary(&ctx, "widget.library", requested);
    CHECK(process.pr_WindowPtr == reinterpret_cast<APTR>(0x1234), "native window policy restored");
    if (requested > 0xFFFFu)
    {
        CHECK(!base && !ctx.opens && !ctx.heap_calls && !ctx.num_m68klibs,
              "full-width impossible version refuses before file/heap mutation");
        return;
    }
    CHECK(base && ctx.num_m68klibs == 1, "loader prepared one reusable library");
    CHECK(!ctx.heap_frees, "a library that loads gives nothing back to the heap");
    UWORD final_version = static_cast<UWORD>(init_version >= 0 ? init_version :
                                           data_version >= 0 ? data_version : resident);
    bool accepted = !init_fails && final_version >= requested;
    CHECK(execute_tail(ctx) == (accepted ? base : 0), "cold result checks actual post-init version");
    CHECK(m68k_read32(&ctx, 0x2100) == (accepted ? 1u : 0u), "too-old cold library does not call Open");
    CHECK(m68k_read32(&ctx, 0x2104) == (init_version >= 0 || init_fails ? 1u : 0u),
          "cold initialization runs exactly when needed");
    if (init_version >= 0 || init_fails)
    {
        CHECK(m68k_read32(&ctx, 0x210C) == (0x1000 - 4) >> 2,
              "autoinit initFunc gets A0 = image segList BPTR");
        /* the library gives that segList back, from its Expunge or a failed init */
        ThunkCpu regs = {};
        const unsigned unloads = native_unloads, logged = logs;
        regs.d[1] = m68k_read32(&ctx, 0x210C);
        debug_line[0] = '\0';
        ctx.trace_calls = true;
        thunk_dos_UnLoadSeg(&ctx, &regs);
        ctx.trace_calls = false;
        CHECK(native_unloads == unloads && logs == logged + 1,
              "UnLoadSeg of the segList in A0 does not reach native dos, and says so in the log");
        CHECK((last_log_flags & LOGM_Flag_TypeMask) == LOGF_Flag_Type_Information,
              "UnLoadSeg of a segList in program memory logs Information");
        CHECK(std::strcmp(debug_line, "[m68kemu] loader-fixture: "
              "UnLoadSeg of a segList in the program's memory: left to m68kemu\n") == 0,
              "UnLoadSeg also writes the message to debug output with call tracing");
    }
    if (!init_fails)
    {
        CHECK(m68k_read16(&ctx, base + M68K_LIB_VERSION) == final_version,
              "data/init version changes are retained");
        ctx.task.tail_pc = ctx.m68klibs[0].reopen;
        ctx.task.tail_d0 = 0;
        CHECK(execute_tail(ctx) == base, "initialized library reopens for a lower request");
        CHECK(m68k_read32(&ctx, 0x2100) == (accepted ? 2u : 1u), "cached reuse calls Open once");
        CHECK(m68k_read32(&ctx, 0x2104) == (init_version >= 0 ? 1u : 0u), "cached reuse never repeats init");
    }
}

/* A Resident without RTF_AUTOINIT: its rt_Init makes the library itself.
   The init here records its calls and registers and returns init_result.
   The base it means is ready at 0x1A00 (lib_Version 3); its Open counts
   its calls and returns 0x1A10, so that what Open returns is told from
   the base the init returned. */
static void manual_case(ULONG requested, ULONG init_at, ULONG init_result,
                        bool add_in_init = false, bool full = false)
{
    M68KEmuContext ctx; active = &ctx;
    const ULONG rt = 0x1000, base = 0x1A00;
    ctx.add_in_init = add_in_init;
    if (full) ctx.simulate_full_table();
    m68k_write32(&ctx, base + M68K_LIB_LNNAME, 0x1B00);
    std::memcpy(ctx.mem + 0x1B00, "manual.library", 15);
    m68k_write16(&ctx, rt, M68K_RTC_MATCHWORD);
    m68k_write32(&ctx, rt + M68K_RT_MATCHTAG, rt);
    ctx.mem[rt + M68K_RT_FLAGS] = 0;
    ctx.mem[rt + M68K_RT_VERSION] = 3;
    ctx.mem[rt + M68K_RT_TYPE] = NT_LIBRARY;
    m68k_write32(&ctx, rt + M68K_RT_INIT, init_at);
    /* addq.l #1,$2108; move.l d0,$2110; move.l a0,$210C; move.l a4,$2114;
       move.l a6,$2118; move.l #init_result,d0; rts */
    const UWORD init[] = {0x52B9, 0, 0x2108, 0x23C0, 0, 0x2110, 0x23C8, 0, 0x210C, 0x23CC, 0, 0x2114,
                          0x23CE, 0, 0x2118, 0x203C, static_cast<UWORD>(init_result >> 16),
                          static_cast<UWORD>(init_result), 0x4E75};
    for (unsigned i = 0; i < sizeof(init) / sizeof(init[0]); ++i)
        m68k_write16(&ctx, 0x1900 + 2 * i, init[i]);
    /* Open: addq.l #1,$2100; move.l #$1A10,d0; rts */
    const UWORD open[] = {0x52B9, 0, 0x2100, 0x203C, 0, 0x1A10, 0x4E75};
    for (unsigned i = 0; i < sizeof(open) / sizeof(open[0]); ++i)
        m68k_write16(&ctx, 0x1800 + 2 * i, open[i]);
    m68k_write16(&ctx, base - 6, M68K_OP_JMP_ABS_L);
    m68k_write32(&ctx, base - 4, 0x1800);
    m68k_write16(&ctx, base + M68K_LIB_VERSION, 3);

    ULONG got = M68KEmu_LoadM68KLibrary(&ctx, "manual.library", requested);
    CHECK(process.pr_WindowPtr == reinterpret_cast<APTR>(0x1234), "native window policy restored");
    CHECK(ctx.reserved_m68klibs == 0, "manual slot reservation is released");
    if (init_at & 1)
    {
        CHECK(!got && !ctx.calls68k && !ctx.num_m68klibs && !ctx.task.tail_pc, "an odd rt_Init is refused without running it");
        CHECK(ctx.heap_frees == 1, "the image is given back");
        return;
    }
    if (full)
    {
        CHECK(!got && !ctx.calls68k && ctx.num_m68klibs == 16 && !ctx.task.tail_pc,
              "a full table without growth: refused before the init runs, so no later open initialises it again");
        CHECK(ctx.heap_frees == 1 && ctx.heap_calls == 0, "the image is given back, nothing else was taken");
        return;
    }
    CHECK(ctx.calls68k == 1 && m68k_read32(&ctx, 0x2108) == 1, "rt_Init runs once, while the library loads");
    CHECK(m68k_read32(&ctx, 0x2110) == 0 && m68k_read32(&ctx, 0x2114) == 0, "rt_Init gets D0 = 0 and A4 = 0");
    CHECK(m68k_read32(&ctx, 0x210C) == (0x1000 - 4) >> 2, "rt_Init gets A0 = the image's segment list, a BPTR to its first link");
    CHECK(m68k_read32(&ctx, 0x2118) == ctx.m68k_sysbase, "rt_Init gets A6 = SysBase");
    if (!init_result)
    {
        CHECK(!got && !ctx.num_m68klibs && !ctx.task.tail_pc, "a failed init: nothing is recorded or queued");
        CHECK(ctx.heap_frees == 2, "a failed init: the reopen code and the image go back");
        return;
    }
    if (init_result != base)
    {
        CHECK(!got && !ctx.num_m68klibs && !ctx.task.tail_pc, "a result that is no library in memory is not recorded");
        CHECK(ctx.heap_frees == 1, "the reopen code goes back, the image stays");
        return;
    }
    CHECK(got == base && ctx.num_m68klibs == 1 && ctx.m68klibs[0].base == base, "the base the init returned is recorded, once");
    CHECK(!std::strcmp(ctx.m68klibs[0].name, "manual.library"), "under its name");
    CHECK(ctx.task.tail_pc == ctx.m68klibs[0].reopen && ctx.task.tail_d0 == requested, "Open is queued with the version asked for");
    if (add_in_init)
    {
        CHECK(ctx.heap_calls == 2 && ctx.heap_frees == 1,
              "AddLibrary's record and reopen code are kept; the loader's own reopen code goes back");
        CHECK(m68k_read16(&ctx, base + 8) >> 8 == NT_LIBRARY, "AddLibrary marked the library");
    }
    else
        CHECK(!ctx.heap_frees, "a library that loads gives nothing back to the heap");
    bool accepted = requested <= 3;
    CHECK(execute_tail(ctx) == (accepted ? 0x1A10u : 0u), "the program gets what Open returns, not the init base");
    CHECK(m68k_read32(&ctx, 0x2100) == (accepted ? 1u : 0u), "Open runs once, and only for a version the library has");
    ctx.task.tail_pc = ctx.m68klibs[0].reopen;
    ctx.task.tail_d0 = 1;
    CHECK(execute_tail(ctx) == 0x1A10, "a second OpenLibrary opens it again");
    CHECK(m68k_read32(&ctx, 0x2100) == (accepted ? 2u : 1u) && m68k_read32(&ctx, 0x2108) == 1,
          "the second OpenLibrary calls Open again and never the init");
}

/* Standalone M68KEmu_AddLibrary() without M68KEmu_LoadM68KLibrary(): execute
   the reopen stub on Moira across version boundaries, including
   unsigned high-bit comparisons (bhi.s), verifying Open receives A6 == base
   and D0 == requested while caller A6 and stack are restored on both accept
   and reject paths. */
static void addlibrary_reopen_case(UWORD lib_ver, ULONG requested)
{
    M68KEmuContext ctx; active = &ctx;
    const ULONG base = 0x1A00;
    m68k_write32(&ctx, base + M68K_LIB_LNNAME, 0x1B00);
    std::memcpy(ctx.mem + 0x1B00, "standalone.library", 19);
    ctx.mem[base + 14] = LIBF_SUMUSED;
    m68k_write16(&ctx, base + M68K_LIB_VERSION, lib_ver);
    /* Open: addq.l #1,$2100; move.l d0,$2110; move.l a6,$2118; move.l #$1A20,d0; rts */
    const UWORD open[] = {0x52B9, 0, 0x2100, 0x23C0, 0, 0x2110, 0x23CE, 0, 0x2118,
                          0x203C, 0, 0x1A20, 0x4E75};
    for (unsigned i = 0; i < sizeof(open) / sizeof(open[0]); ++i)
        m68k_write16(&ctx, 0x1800 + 2 * i, open[i]);
    m68k_write16(&ctx, base - 6, M68K_OP_JMP_ABS_L);
    m68k_write32(&ctx, base - 4, 0x1800);

    CHECK(M68KEmu_AddLibrary(&ctx, base) == base, "AddLibrary returns base in D0");
    CHECK(ctx.num_m68klibs == 1 && ctx.m68klibs[0].base == base && ctx.m68klibs[0].reopen != 0,
          "AddLibrary recorded the library with a reopen stub");
    CHECK(!std::strcmp(ctx.m68klibs[0].name, "standalone.library"), "recorded by ln_Name");
    CHECK(ctx.heap_calls == 1 && ctx.heap_frees == 0, "one reopen block allocated");

    ctx.task.tail_pc = ctx.m68klibs[0].reopen;
    ctx.task.tail_d0 = requested;
    ctx.task.tail_a0 = 0;
    bool accepted = static_cast<UWORD>(requested & 0xFFFFu) <= lib_ver;
    CHECK(execute_tail(ctx) == (accepted ? 0x1A20u : 0u),
          "AddLibrary reopen stub enforces unsigned version check");
    CHECK(m68k_read32(&ctx, 0x2100) == (accepted ? 1u : 0u),
          "Open runs once iff requested version <= lib_Version");
    if (accepted)
    {
        CHECK(m68k_read32(&ctx, 0x2118) == base, "Open receives A6 == library base");
        CHECK(m68k_read32(&ctx, 0x2110) == requested, "Open receives requested version in D0");
    }
}

static void run_version_cases()
{
    {
        M68KEmuContext ctx;
        ThunkCpu regs = {};
        regs.d[1] = 0x1000;
        const unsigned logged = logs;
        thunk_dos_ReplyPkt(&ctx, &regs);
        CHECK(logs == logged + 1 && (last_log_flags & LOGM_Flag_TypeMask) == LOGF_Flag_Type_Error,
              "unsupported ReplyPkt for a packet in program memory logs Error");
    }
    run_case(2, -1, -1, 3);
    run_case(2, -1, -1, 2);
    run_case(1, 5, -1, 4);
    run_case(1, -1, 5, 4);
    run_case(5, -1, 2, 4);
    run_case(2, -1, -1, 0);
    run_case(2, -1, -1, 2, true);
    run_case(1, 0x8000, -1, 2);
    run_case(2, -1, -1, 0x8000);
    run_case(1, 0x8000, -1, 0xFFFF);
    run_case(1, 0xFFFF, -1, 0x8000);
    run_case(1, -1, 0x8000, 0xFFFF);
    run_case(1, -1, 0xFFFF, 0x8000);
    run_case(2, -1, -1, 0x12340002u);
    {   /* A native segList handle still reaches DOS after the guest release check. */
        M68KEmuContext ctx;
        ThunkCpu regs = {};
        const unsigned unloads = native_unloads, logged = logs;
        ctx.native_seglist_handle = M68KEMU_HANDLE_BASE + 8;
        regs.d[1] = ctx.native_seglist_handle;
        const IPTR result = thunk_dos_UnLoadSeg(&ctx, &regs);
        CHECK(native_unloads == unloads + 1 && last_unload == static_cast<BPTR>(0x100000000ull + M68KEMU_HANDLE_BASE + 8) &&
              logs == logged, "UnLoadSeg of a native handle reaches DOS");
#ifdef FIXTURE_GUEST_SEGLIST_RELEASE
        CHECK(result == static_cast<IPTR>(DOSTRUE) && dropped_handles == 1 && ctx.native_seglist_handle == 0,
              "successful native UnLoadSeg returns DOSTRUE and retires its handle");
        CHECK(thunk_dos_UnLoadSeg(&ctx, &regs) == 0 && native_unloads == unloads + 1 && dropped_handles == 1,
              "UnLoadSeg of a released handle does not reach native dos or retire another handle");
        CHECK(logs == logged + 1 && (last_log_flags & LOGM_Flag_TypeMask) == LOGF_Flag_Type_Error,
              "UnLoadSeg of a released handle logs one Error");
        CHECK(std::strcmp(last_log_message,
              "loader-fixture: UnLoadSeg of 7f000008: not a segList the program holds") == 0,
              "UnLoadSeg Error identifies the released handle");
#else
        (void)result;
#endif
        const unsigned null_logged = logs;
        regs.d[1] = 0;
        const IPTR null_result = thunk_dos_UnLoadSeg(&ctx, &regs);
#ifdef FIXTURE_GUEST_SEGLIST_RELEASE
        CHECK(null_result == 0 && native_unloads == unloads + 1 && dropped_handles == 1 && logs == null_logged,
              "UnLoadSeg(NULL) does not call DOS or retire another handle");
#else
        (void)null_result;
        CHECK(native_unloads == unloads + 2 && last_unload == BNULL && logs == null_logged,
              "UnLoadSeg(NULL) is passed on as before");
#endif
    }
#ifdef FIXTURE_GUEST_SEGLIST_RELEASE
    {
        M68KEmuContext ctx;
        ThunkCpu regs = {};
        /* The second BPTR would wrap to byte address 4 in 32 bits. */
        const ULONG outside[] = {ctx.mem_size >> 2, 0x40000001u};
        for (const ULONG v : outside)
        {
            const unsigned logged = logs;
            regs.d[1] = v;
            thunk_dos_UnLoadSeg(&ctx, &regs);
            CHECK(logs == logged + 1 && (last_log_flags & LOGM_Flag_TypeMask) == LOGF_Flag_Type_Error,
                  "UnLoadSeg of a BPTR outside program memory logs one Error");
        }
    }
#endif
    manual_case(2, 0x1900, 0x1A00);        /* init makes the library, Open opens it */
    manual_case(5, 0x1900, 0x1A00);        /* a version the library does not have */
    manual_case(2, 0x1900, 0);             /* a failed init */
    manual_case(2, 0x1900, 0x00FF0001);    /* an init that returns no library */
    manual_case(2, 0x1901, 0x1A00);        /* an odd rt_Init */
    manual_case(2, 0x1900, 0x1A00, true);  /* the init calls AddLibrary() for the base it returns */
    manual_case(5, 0x1900, 0x1A00, true);  /* the same, for a version the library does not have */
    manual_case(2, 0x1900, 0x1A00, false, true);  /* the table is full */
    addlibrary_reopen_case(3, 2);          /* standalone AddLibrary reopen: accepted */
    addlibrary_reopen_case(3, 3);          /* exact version match */
    addlibrary_reopen_case(3, 5);          /* version too high: rejected, A6 restored */
    addlibrary_reopen_case(0x8000, 0xFFFF); /* unsigned comparison: 0xFFFF > 0x8000 rejected */
    addlibrary_reopen_case(0xFFFF, 0x8000); /* unsigned comparison: 0x8000 <= 0xFFFF accepted */
    addlibrary_reopen_case(2, 0x12340002u); /* cmp.w checks low 16 bits of requested version */
}

static constexpr ULONG name_addr = 0x1B00, init_code = 0x1900, open_code = 0x1800;
static constexpr ULONG init_calls = 0x2104, open_calls = 0x2100;
static constexpr UWORD init_poison = 0x20, open_poison = 0x40;
static unsigned failures;

/* Guest code: addq.l #1,counter; trash D1-D7 and A0-A5 with moveq/movea. */
static ULONG emit_clobber(M68KEmuContext &ctx, ULONG pc, ULONG counter, UWORD poison)
{
    m68k_write16(&ctx, pc, 0x52B9);
    m68k_write32(&ctx, pc + 2, counter);
    pc += 6;
    for (UWORD i = 1; i < 8; ++i, pc += 2)
        m68k_write16(&ctx, pc, 0x7000 | (i << 9) | (poison + i));
    for (UWORD i = 0; i < 6; ++i, pc += 6)
    {
        m68k_write16(&ctx, pc, 0x207C | (i << 9));
        m68k_write32(&ctx, pc + 2, poison + i);
    }
    return pc;
}

enum class Init { Auto, Fail, None, Manual };

static void install_register_library(M68KEmuContext &ctx, Init kind, bool open_fails = false)
{
    constexpr ULONG rt = 0x1000, table = 0x1100, funcs = 0x1200, manual_base = 0x1A00;
    std::copy_n("registers.library", sizeof("registers.library"), ctx.mem + name_addr);
    m68k_write16(&ctx, rt, M68K_RTC_MATCHWORD);
    m68k_write32(&ctx, rt + M68K_RT_MATCHTAG, rt);
    ctx.mem[rt + M68K_RT_TYPE] = NT_LIBRARY;
    ctx.mem[rt + M68K_RT_VERSION] = 7;
    if (kind == Init::Manual)
    {
        m68k_write32(&ctx, rt + M68K_RT_INIT, init_code);
        m68k_write16(&ctx, manual_base + M68K_LIB_VERSION, 3);
        m68k_write16(&ctx, manual_base - 6, M68K_OP_JMP_ABS_L);
        m68k_write32(&ctx, manual_base - 4, open_code);
    }
    else
    {
        ctx.mem[rt + M68K_RT_FLAGS] = M68K_RTF_AUTOINIT;
        m68k_write32(&ctx, rt + M68K_RT_INIT, table);
        m68k_write32(&ctx, table + M68K_AUTOINIT_DATASIZE, 64);
        m68k_write32(&ctx, table + M68K_AUTOINIT_FUNCTABLE, funcs);
        m68k_write32(&ctx, table + M68K_AUTOINIT_INITFUNC, kind == Init::None ? 0 : init_code);
        m68k_write32(&ctx, funcs, open_code);
        m68k_write32(&ctx, funcs + 4, 0xFFFFFFFFu);
    }

    ULONG pc = init_code;
    if (kind == Init::Auto)
    {
        /* movea.l d0,a0; move.w #3,lib_Version(a0) */
        m68k_write16(&ctx, pc, 0x2040);
        m68k_write16(&ctx, pc + 2, 0x317C);
        m68k_write16(&ctx, pc + 4, 3);
        m68k_write16(&ctx, pc + 6, M68K_LIB_VERSION);
        pc += 8;
    }
    pc = emit_clobber(ctx, pc, init_calls, init_poison);
    if (kind == Init::Manual)
    {
        m68k_write16(&ctx, pc, 0x203C);     /* move.l #manual_base,d0 */
        m68k_write32(&ctx, pc + 2, manual_base);
        pc += 6;
    }
    if (kind == Init::Fail)
    {
        m68k_write16(&ctx, pc, 0x7000);     /* moveq #0,d0 */
        pc += 2;
    }
    m68k_write16(&ctx, pc, 0x4E75);        /* rts */

    pc = emit_clobber(ctx, open_code, open_calls, open_poison);
    m68k_write16(&ctx, pc, open_fails ? 0x7000 : 0x200E); /* moveq #0,d0 / move.l a6,d0 */
    m68k_write16(&ctx, pc + 2, 0x4E75);    /* rts */
}

static bool check_open_case(bool ok, const char *path, const char *message)
{
    ++checks;
    if (!ok)
    {
        ++failures;
        std::fprintf(stderr, "FAIL %s: %s\n", path, message);
    }
    return ok;
}

static void check_register(const char *path, char bank, unsigned reg, ULONG got, ULONG expected)
{
    ++checks;
    if (got != expected)
    {
        ++failures;
        std::fprintf(stderr, "FAIL %s: %c%u = %08x, expected %08x\n", path, bank, reg, got, expected);
    }
}

static void check_open_registers(M68KEmuContext &ctx, const char *path, UWORD version,
                                 bool dispatch, bool success, ULONG inits, ULONG opens, UWORD poison = 0)
{
    constexpr ULONG stack = 0xF000, return_pc = 0x300;
    active = &ctx;
    ThunkCpu regs = {};
    for (unsigned i = 0; i < 8; ++i)
    {
        regs.d[i] = 0xD0000000u | (0x1234u + i);
        regs.a[i] = 0xA0000000u | (0x5678u + i);
    }
    regs.d[0] = version;
    regs.a[1] = name_addr;
    regs.a[6] = ctx.m68k_sysbase;
    const ThunkCpu sentinels = regs;
    ULONG result = thunk_exec_OpenLibrary(&ctx, &regs);
    if (!check_open_case((ctx.task.tail_pc != 0) == dispatch, path,
                         dispatch ? "OpenLibrary did not queue a guest trampoline"
                                  : "OpenLibrary unexpectedly queued a guest trampoline"))
        return;
    if (dispatch)
    {
        m68k_write32(&ctx, 0, stack);
        m68k_write32(&ctx, 4, ctx.task.tail_pc);
        m68k_write32(&ctx, stack - 4, return_pc);
        CPU cpu(ctx); cpu.reset();
        for (unsigned i = 0; i < 8; ++i) cpu.setD(i, regs.d[i]);
        for (unsigned i = 0; i < 7; ++i) cpu.setA(i, regs.a[i]);
        /* The production dispatcher enters the tail with these arguments. */
        cpu.setD(0, ctx.task.tail_d0);
        cpu.setA(0, ctx.task.tail_a0);
        cpu.setA(6, ctx.task.tail_a6);
        cpu.setA(7, stack - 4);
        ctx.task.tail_pc = 0;
        unsigned steps = 0;
        while (cpu.getPC() != return_pc && steps++ < 64) cpu.execute();
        if (!check_open_case(cpu.getPC() == return_pc && cpu.getA(7) == stack, path,
                             "guest trampoline did not return with the caller's stack"))
            return;
        for (unsigned i = 2; i < 8; ++i) regs.d[i] = cpu.getD(i);
        for (unsigned i = 2; i < 7; ++i) regs.a[i] = cpu.getA(i);
        if (poison)
        {
            check_register(path, 'D', 1, cpu.getD(1), poison + 1);
            check_register(path, 'A', 0, cpu.getA(0), poison);
            check_register(path, 'A', 1, cpu.getA(1), poison + 1);
        }
        result = cpu.getD(0);
    }
    for (unsigned i = 2; i < 8; ++i) check_register(path, 'D', i, regs.d[i], sentinels.d[i]);
    for (unsigned i = 2; i < 7; ++i) check_register(path, 'A', i, regs.a[i], sentinels.a[i]);
    check_open_case(success ? ctx.num_m68klibs == 1 && result && result == ctx.m68klibs[0].base
                            : result == 0,
                    path, "unexpected OpenLibrary result");
    check_open_case(m68k_read32(&ctx, init_calls) == inits && m68k_read32(&ctx, open_calls) == opens,
                    path, "unexpected init or Open call count");
}

static void run_open_register_cases()
{
    M68KEmuContext disk;
    install_register_library(disk, Init::Auto);
    check_open_registers(disk, "first load", 3, true, true, 1, 1, open_poison);
    check_open_registers(disk, "cached reopen", 3, true, true, 1, 2, open_poison);
    check_open_registers(disk, "cached version reject", 4, false, false, 1, 2);
    check_open_case(disk.opens == 1, "cached reopen", "cached calls reloaded the library");

    M68KEmuContext cold_reject;
    install_register_library(cold_reject, Init::Auto);
    check_open_registers(cold_reject, "first-load version reject", 4, true, false, 1, 0, init_poison);
    check_open_registers(cold_reject, "reopen after first-load reject", 3, true, true, 1, 1, open_poison);

    M68KEmuContext init_failure;
    install_register_library(init_failure, Init::Fail);
    check_open_registers(init_failure, "init returns zero", 3, true, false, 1, 0, init_poison);

    M68KEmuContext open_failure;
    install_register_library(open_failure, Init::None, true);
    check_open_registers(open_failure, "no init, Open returns zero", 3, true, false, 0, 1, open_poison);

    M68KEmuContext manual, manual_reject;
    install_register_library(manual, Init::Manual);
    check_open_registers(manual, "manual resident first Open", 3, true, true, 1, 1, open_poison);
    install_register_library(manual_reject, Init::Manual);
    check_open_registers(manual_reject, "manual resident version reject", 4, true, false, 1, 0);
}

int main()
{
    run_open_register_cases();
#ifdef TEST_OPEN_REGISTERS_ONLY
    const char *suite = "library Open registers";
#else
    run_version_cases();
    const char *suite = "loaded-library versions";
#endif
    std::printf("m68kemu %s: %u checks, %u failed\n", suite, checks, failures);
    return failures != 0;
}
