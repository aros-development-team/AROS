/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    Path-aware host regression test for OpenLibrary and M68KEmu_LoadM68KLibrary():
    verifies native projections and disk search order (CurrentDir, CurrentDir/Libs, PROGDIR:,
    PROGDIR:Libs, LIBS68K:, SYS:Libs68k/, LIBS:m68k/, LIBS:), direct volume
    paths, native ELF rejection, pr_WindowPtr requester suppression, and
    IoErr() preservation across success and failure paths.
*/
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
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
using IPTR = uintptr_t;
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
static unsigned checks = 0;
static unsigned cases = 0;
static unsigned failed = 0;

struct Failure { std::string what; };
#define CHECK(c, label) do { ++checks; if (!(c)) throw Failure{label}; } while (0)

struct M68KTaskState { ULONG tail_pc = 0, tail_d0 = 0, tail_a0 = 0, tail_a6 = 0; void *cur_cpu = nullptr; };

enum class FileKind { Hunk, NativeElf, ShortMagic };

struct VirtualFile
{
    FileKind kind = FileKind::Hunk;
    UBYTE rt_version = 1;
    bool seek_fails = false;
    bool no_buffer = false;
    bool short_read = false;
};

struct OpenHandle
{
    std::string path;
    VirtualFile file;
    ULONG pos = 0;
    unsigned reads = 0;
    bool closed = false;
};

#include "library_record_fixture.h"

struct M68KEmuContext : LibraryRecordFixture
{
    std::vector<UBYTE> storage = std::vector<UBYTE>(ARENA);
    UBYTE *mem = storage.data();
    ULONG mem_size = ARENA;
    ULONG entry_point = 0x11110, seg_start = 0x22220, load_lo = 0x33330, load_hi = 0x44440;
    ULONG m68k_sysbase = 0xF000;
    bool trace_calls = false, low_guard = false;
    M68KTaskState task;
    struct { char name[64]; ULONG m68k_addr; } libs[4] = {};
    UWORD num_libs = 0;
    unsigned socket_opens = 0;

    /* Virtual DOS and recording state */
    ULONG heap = HEAP_BASE;
    std::map<std::string, VirtualFile> vfs;
    std::map<std::string, LONG> missing_errors; /* optional per-prefix/path IoErr */
    std::vector<std::string> probed_paths;
    std::vector<bool> probed_quiet;
    std::vector<OpenHandle> handles;
    std::string loaded_path;
    UBYTE loaded_rt_version = 0;
};

struct Process { APTR pr_WindowPtr = reinterpret_cast<APTR>(0x1234); };
static Process process;
static M68KEmuContext *active = nullptr;
static LONG dos_err = 0;

static void fixture_bug(const char *, ...) {}
#define bug(...) fixture_bug(__VA_ARGS__)
static void m68k_log(M68KEmuContext *, const char *, ...) {}
static void m68k_engine_invalidate(M68KEmuContext *) {}
static void m68k_low_write_trap(M68KEmuContext *, ULONG, const char *) { throw Failure{"low memory write"}; }
static M68KTaskState *m68k_ts(M68KEmuContext *ctx) { return &ctx->task; }
static ULONG M68KEmu_Call68k(M68KEmuContext *, void *, ULONG, const ULONG *) { return 0; }
static APTR FindTask(APTR) { return &process; }
static LONG IoErr() { return dos_err; }
static LONG SetIoErr(LONG err) { LONG old = dos_err; dos_err = err; return old; }

static std::string to_lower(const std::string &s)
{
    std::string out = s;
    for (char &c : out)
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    return out;
}

static BPTR Open(const char *path, LONG mode)
{
    CHECK(mode == MODE_OLDFILE, "Open uses MODE_OLDFILE");
    std::string p(path);
    active->probed_paths.push_back(p);
    active->probed_quiet.push_back(process.pr_WindowPtr == reinterpret_cast<APTR>(-1));

    /* Case-insensitive AmigaDOS volume/path lookup while recording exact probed path */
    std::string key = to_lower(p);
    for (const auto &kv : active->vfs)
    {
        if (to_lower(kv.first) == key)
        {
            OpenHandle h;
            h.path = p;
            h.file = kv.second;
            active->handles.push_back(h);
            return static_cast<BPTR>(active->handles.size());
        }
    }
    /* Simulate realistic DOS errors (e.g. ERROR_DEVICE_NOT_MOUNTED=218 or OBJECT_NOT_FOUND=205) */
    LONG err = 205;
    for (const auto &kv : active->missing_errors)
    {
        if (to_lower(p).rfind(to_lower(kv.first), 0) == 0)
        {
            err = kv.second;
            break;
        }
    }
    dos_err = err;
    return BNULL;
}

static void Close(BPTR fh)
{
    CHECK(fh >= 1 && fh <= active->handles.size(), "Close gets valid handle");
    CHECK(!active->handles[fh - 1].closed, "Close not called twice");
    active->handles[fh - 1].closed = true;
}

static LONG Seek(BPTR fh, LONG, LONG mode)
{
    CHECK(fh >= 1 && fh <= active->handles.size(), "Seek gets valid handle");
    OpenHandle &h = active->handles[fh - 1];
    LONG old = static_cast<LONG>(h.pos);
    if (h.file.seek_fails) { dos_err = 219; return -1; }
    h.pos = (mode == OFFSET_END) ? 8 : 0;
    return old;
}

static LONG Read(BPTR fh, APTR out, LONG size)
{
    CHECK(fh >= 1 && fh <= active->handles.size(), "Read gets valid handle");
    OpenHandle &h = active->handles[fh - 1];
    ++h.reads;
    if (h.reads == 1 && size == 4)
    {
        if (h.file.kind == FileKind::ShortMagic)
        {
            const UBYTE two[2] = {0, 0};
            std::memcpy(out, two, 2);
            h.pos += 2;
            return 2;
        }
        const UBYTE magic[4] = {
            h.file.kind == FileKind::Hunk ? static_cast<UBYTE>(0x00) : static_cast<UBYTE>(0x7F),
            h.file.kind == FileKind::Hunk ? static_cast<UBYTE>(0x00) : static_cast<UBYTE>('E'),
            h.file.kind == FileKind::Hunk ? static_cast<UBYTE>(0x03) : static_cast<UBYTE>('L'),
            h.file.kind == FileKind::Hunk ? static_cast<UBYTE>(0xF3) : static_cast<UBYTE>('F')
        };
        std::memcpy(out, magic, 4);
        h.pos += 4;
        return 4;
    }
    if (h.file.short_read) { dos_err = 223; return size / 2; }
    CHECK(size == 8, "full file read matches virtual size");
    /* Payload encodes handle index and rt_version so LoadHunksFromMemory knows which file loaded */
    UBYTE payload[8] = {0, 0, 3, 0xF3, h.file.rt_version,
                        static_cast<UBYTE>(fh & 0xFF),
                        static_cast<UBYTE>((fh >> 8) & 0xFF), 0};
    std::memcpy(out, payload, 8);
    h.pos += 8;
    return 8;
}

static APTR AllocMem(ULONG size, ULONG)
{
    /* Inspect last open handle to allow per-file no_buffer failure simulation */
    if (!active->handles.empty() && !active->handles.back().closed && active->handles.back().file.no_buffer)
    {
        dos_err = 103;
        return nullptr;
    }
    return std::malloc(size);
}

static void FreeMem(APTR ptr, ULONG) { std::free(ptr); }

/* Real AmigaDOS FilePart semantics: strip up to and including last '/' or ':' */
static STRPTR FilePart(STRPTR name)
{
    const char *slash = std::strrchr(name, '/');
    const char *colon = std::strrchr(name, ':');
    const char *p = (slash && colon) ? (slash > colon ? slash : colon) : (slash ? slash : colon);
    return const_cast<char *>(p ? p + 1 : name);
}

static ULONG M68KEmu_HeapAlloc(M68KEmuContext *ctx, ULONG size, ULONG)
{
    CHECK(size <= ctx->mem_size - ctx->heap, "fixture heap fits");
    ULONG result = ctx->heap;
    ctx->heap += (size + 7) & ~7u;
    return result;
}

static void M68KEmu_HeapFree(M68KEmuContext *, ULONG, ULONG) {}

#include "accessors.inc"

/* Build a minimal valid RTF_AUTOINIT library image carrying the rt_version of the opened file */
static ULONG M68KEmu_LoadHunksFromMemory(M68KEmuContext *ctx, UBYTE *data, LONG size)
{
    CHECK(size == 8, "hunk buffer size");
    UBYTE ver = data[4];
    ULONG fh_idx = static_cast<ULONG>(data[5]) | (static_cast<ULONG>(data[6]) << 8);
    CHECK(fh_idx >= 1 && fh_idx <= ctx->handles.size(), "valid handle index in payload");
    ctx->loaded_path = ctx->handles[fh_idx - 1].path;
    ctx->loaded_rt_version = ver;

    ULONG block = M68KEmu_HeapAlloc(ctx, 0x400 + 8, 0);
    m68k_write32(ctx, block, 0x400 + 8);
    m68k_write32(ctx, block + 4, 0);
    ULONG base_hunk = block + 8;

    const ULONG rt = base_hunk + 0x10;
    const ULONG init = base_hunk + 0x40;
    const ULONG funcs = base_hunk + 0x60;
    const ULONG open_code = base_hunk + 0x100;

    m68k_write16(ctx, rt, M68K_RTC_MATCHWORD);
    m68k_write32(ctx, rt + M68K_RT_MATCHTAG, rt);
    ctx->mem[rt + M68K_RT_FLAGS] = M68K_RTF_AUTOINIT;
    ctx->mem[rt + M68K_RT_VERSION] = ver;
    ctx->mem[rt + M68K_RT_TYPE] = NT_LIBRARY;
    m68k_write32(ctx, rt + M68K_RT_INIT, init);

    m68k_write32(ctx, init + M68K_AUTOINIT_DATASIZE, 64);
    m68k_write32(ctx, init + M68K_AUTOINIT_FUNCTABLE, funcs);
    m68k_write32(ctx, init + M68K_AUTOINIT_DATAINIT, 0);
    m68k_write32(ctx, init + M68K_AUTOINIT_INITFUNC, 0);

    m68k_write32(ctx, funcs, open_code);
    m68k_write32(ctx, funcs + 4, 0xFFFFFFFFu);
    m68k_write16(ctx, open_code, 0x4E75); /* rts */

    ctx->entry_point = ctx->seg_start = base_hunk;
    ctx->load_lo = base_hunk;
    ctx->load_hi = base_hunk + 0x400;
    return base_hunk;
}

#include "library_loading.inc"

/* Small native catalogue. The production resolver chooses and caches its bases. */
struct M68KThunkEntry { UWORD lvo; };
struct M68KLibThunkSet { const char *name; const M68KThunkEntry *thunks; ULONG count; };
static const M68KLibThunkSet m68kemu_all_gen_libs[] = {
    {"diskfont.library", nullptr, 0}, {"intuition.library", nullptr, 0}
};
static const ULONG m68kemu_all_gen_libs_count = sizeof(m68kemu_all_gen_libs) / sizeof(*m68kemu_all_gen_libs);
static const M68KLibThunkSet m68kemu_wb_lib = {"workbench.library", nullptr, 0};
static const M68KLibThunkSet m68kemu_rexx_lib = {"rexxsyslib.library", nullptr, 0};
static const M68KLibThunkSet m68kemu_math_libs[] = {{"mathffp.library", nullptr, 0}};
static const ULONG m68kemu_math_libs_count = 1;

#define EMPTY_THUNK_TABLE(name) \
    static const M68KThunkEntry *const name = nullptr; \
    static const ULONG name##_count = 0
EMPTY_THUNK_TABLE(m68kemu_thunks_intuition_manual);
EMPTY_THUNK_TABLE(m68kemu_thunks_layers_manual);
EMPTY_THUNK_TABLE(m68kemu_thunks_graphics_manual);
EMPTY_THUNK_TABLE(m68kemu_thunks_gadtools_manual);
EMPTY_THUNK_TABLE(m68kemu_thunks_diskfont_manual);
EMPTY_THUNK_TABLE(m68kemu_thunks_keymap_manual);
EMPTY_THUNK_TABLE(m68kemu_thunks_utility_manual);
EMPTY_THUNK_TABLE(m68kemu_icon_manual);
EMPTY_THUNK_TABLE(m68kemu_thunks_locale_manual);
EMPTY_THUNK_TABLE(m68kemu_cx_manual);
EMPTY_THUNK_TABLE(m68kemu_thunks_cybergraphics_manual);
EMPTY_THUNK_TABLE(m68kemu_thunks_asl_manual);
EMPTY_THUNK_TABLE(m68kemu_datatypes_manual);
EMPTY_THUNK_TABLE(m68kemu_thunks_iffparse_manual);
#undef EMPTY_THUNK_TABLE

static ULONG M68KEmu_SetupLibBase(M68KEmuContext *ctx, UWORD id, const char *name, UWORD,
                                const M68KThunkEntry *, ULONG, const M68KThunkEntry *, ULONG)
{
    CHECK(id == ctx->num_libs && id < sizeof(ctx->libs) / sizeof(*ctx->libs), "projection slot fits");
    ULONG base = M68KEmu_HeapAlloc(ctx, 64, 0);
    std::snprintf(ctx->libs[id].name, sizeof(ctx->libs[id].name), "%s", name);
    ctx->libs[id].m68k_addr = base;
    ++ctx->num_libs;
    m68k_write16(ctx, base + M68K_LIB_VERSION, 34);
    return base;
}

static ULONG m68k_socket_open(M68KEmuContext *ctx, const char *name)
{
    return M68KEmu_SetupLibBase(ctx, ctx->num_libs, name, 0, nullptr, 0, nullptr, 0);
}

static BOOL m68k_socket_task_open(M68KEmuContext *ctx)
{
    ++ctx->socket_opens;
    return TRUE;
}

static ULONG m68k_open_class_library(M68KEmuContext *, const char *, ULONG) { return 0; }

struct TestCPU { const char *name; ULONG version; };
#define THUNK_PTR(n) (static_cast<TestCPU *>(cpu)->name)
#define THUNK_D(n) (static_cast<TestCPU *>(cpu)->version)
#define THUNK_A(n) (ctx->m68k_sysbase)
#include "open_library.inc"
#undef THUNK_A
#undef THUNK_D
#undef THUNK_PTR

static IPTR guest_open_library(M68KEmuContext &ctx, const char *name, ULONG version)
{
    TestCPU cpu{name, version};
    return thunk_exec_OpenLibrary(&ctx, &cpu);
}

static void check_all_closed_and_quiet(const M68KEmuContext &ctx, APTR expected_win)
{
    CHECK(process.pr_WindowPtr == expected_win, "pr_WindowPtr restored after load");
    CHECK(ctx.probed_paths.size() == ctx.probed_quiet.size(), "quiet flag recorded for every Open");
    for (bool q : ctx.probed_quiet)
        CHECK(q, "every Open() probe ran with pr_WindowPtr == -1 (no requester)");
    for (const auto &h : ctx.handles)
        CHECK(h.closed, "every opened file handle was closed");
}

static void check_paths_eq(const std::vector<std::string> &got,
                           const std::vector<std::string> &expected,
                           const char *label)
{
    if (got != expected)
    {
        std::fprintf(stderr, "  expected paths (%zu):", expected.size());
        for (const auto &s : expected) std::fprintf(stderr, " [%s]", s.c_str());
        std::fprintf(stderr, "\n  got paths      (%zu):", got.size());
        for (const auto &s : got) std::fprintf(stderr, " [%s]", s.c_str());
        std::fprintf(stderr, "\n");
        CHECK(false, label);
    }
    ++checks;
}

static void run_test(const char *name, const std::function<void()> &fn)
{
    ++cases;
    try
    {
        fn();
        std::printf("ok   %s\n", name);
    }
    catch (const Failure &f)
    {
        ++failed;
        std::fprintf(stderr, "FAIL %s: %s\n", name, f.what.c_str());
    }
}

int main()
{
    const APTR WIN_CUSTOM = reinterpret_cast<APTR>(0x1234);
    const std::vector<std::string> ALL_BARE = {
        "foo.library",
        "Libs/foo.library",
        "PROGDIR:foo.library",
        "PROGDIR:Libs/foo.library",
        "LIBS68K:foo.library",
        "SYS:Libs68k/foo.library",
        "LIBS:m68k/foo.library",
        "LIBS:foo.library"
    };

    struct { const char *path; const char *basename; bool path_first; } projected[] = {
        {"LIBS:diskfont.library", "diskfont.library", false},
        {"libs:intuition.library", "intuition.library", true},
        {"SYS:Libs/diskfont.library", "diskfont.library", false},
        {"sys:lIbS/diskfont.library", "diskfont.library", true},
        {"LIBS:bsdsocket.library", "bsdsocket.library", false}
    };
    for (const auto &alias : projected)
    {
        std::string title = std::string("projected library at ") + alias.path;
        run_test(title.c_str(), [&] {
            M68KEmuContext ctx; active = &ctx;
            ctx.vfs[alias.path] = {FileKind::NativeElf};
            const char *first = alias.path_first ? alias.path : alias.basename;
            const char *second = alias.path_first ? alias.basename : alias.path;
            IPTR base = guest_open_library(ctx, first, 34);
            CHECK(base != 0, "first open resolves the projected base");
            CHECK(guest_open_library(ctx, second, 34) == base, "path and bare name share one base");
            CHECK(guest_open_library(ctx, alias.path, 35) == 0, "path honors the minimum version");
            CHECK(ctx.num_libs == 1 && ctx.num_m68klibs == 0, "one projected library");
            CHECK(ctx.probed_paths.empty(), "projected name needs no disk probe");
            if (!std::strcmp(alias.basename, "bsdsocket.library"))
                CHECK(ctx.socket_opens == 2, "path alias opens the socket stack for the task");
        });
    }

    for (const char *path : {"LIBS:x.library", "PROGDIR:Libs/x.library"})
    {
        std::string title = std::string("guest library at ") + path;
        run_test(title.c_str(), [&] {
            M68KEmuContext ctx; active = &ctx;
            ctx.vfs[path] = {FileKind::Hunk, 42};
            IPTR base = guest_open_library(ctx, path, 34);
            CHECK(base != 0 && ctx.num_m68klibs == 1, "loaded a 68k library");
            CHECK(ctx.loaded_path == path, "loaded the requested file");
            CHECK(m68k_read16(&ctx, static_cast<ULONG>(base) + M68K_LIB_VERSION) == 42,
                  "base carries the hunk resident version");
            check_paths_eq(ctx.probed_paths, {path}, "only the original explicit path is probed");
        });
    }

    run_test("missing path through OpenLibrary", [&] {
        M68KEmuContext ctx; active = &ctx;
        const char *path = "PROGDIR:Libs/missing.library";
        CHECK(guest_open_library(ctx, path, 0) == 0, "missing path returns zero");
        CHECK(ctx.num_libs == 0 && ctx.num_m68klibs == 0, "no library was registered");
        check_paths_eq(ctx.probed_paths, {path}, "only the original missing path is probed");
    });

    /* 1. Direct explicit volume/assign path controls */
    run_test("direct volume path found (1 probe, no double-colon fallback)", [&] {
        M68KEmuContext ctx; active = &ctx;
        process.pr_WindowPtr = WIN_CUSTOM; dos_err = 7777;
        ctx.vfs["WORK:custom/foo.library"] = {FileKind::Hunk, 42};
        ULONG base = M68KEmu_LoadM68KLibrary(&ctx, "WORK:custom/foo.library", 0);
        CHECK(base != 0 && m68k_read16(&ctx, base + M68K_LIB_VERSION) == 42, "loaded direct path");
        CHECK(!std::strcmp(ctx.m68klibs[0].name, "foo.library"), "FilePart recorded bare name");
        check_paths_eq(ctx.probed_paths, {"WORK:custom/foo.library"}, "exact 1 direct probe");
        check_all_closed_and_quiet(ctx, WIN_CUSTOM);
        CHECK(dos_err == 7777, "IoErr preserved");
    });

    run_test("direct PROGDIR:Libs path missing does not probe malformed double-colon paths", [&] {
        M68KEmuContext ctx; active = &ctx;
        process.pr_WindowPtr = WIN_CUSTOM; dos_err = 7777;
        ctx.vfs["LIBS68K:foo.library"] = {FileKind::Hunk, 10};
        ctx.missing_errors["PROGDIR:"] = 205;
        ULONG base = M68KEmu_LoadM68KLibrary(&ctx, "PROGDIR:Libs/foo.library", 0);
        CHECK(base == 0 && ctx.num_m68klibs == 0, "missing direct path returns 0");
        check_paths_eq(ctx.probed_paths, {"PROGDIR:Libs/foo.library"}, "only direct path probed");
        check_all_closed_and_quiet(ctx, WIN_CUSTOM);
        CHECK(dos_err == 7777, "IoErr preserved on direct miss");
    });

    run_test("direct volume path pointing to native ELF is rejected without fallback", [&] {
        M68KEmuContext ctx; active = &ctx;
        process.pr_WindowPtr = nullptr; dos_err = 0;
        ctx.vfs["WORK:foo.library"] = {FileKind::NativeElf, 99};
        ULONG base = M68KEmu_LoadM68KLibrary(&ctx, "WORK:foo.library", 0);
        CHECK(base == 0 && ctx.num_m68klibs == 0, "ELF direct path returns 0");
        check_paths_eq(ctx.probed_paths, {"WORK:foo.library"}, "only direct path probed");
        check_all_closed_and_quiet(ctx, nullptr);
        CHECK(dos_err == 0, "IoErr zero preserved");
    });

    /* 2. Individual isolated-location controls for all 8 bare-name search slots */
    for (size_t idx = 0; idx < ALL_BARE.size(); ++idx)
    {
        std::string title = "bare name found only in slot " + std::to_string(idx) + " (" + ALL_BARE[idx] + ")";
        run_test(title.c_str(), [&] {
            M68KEmuContext ctx; active = &ctx;
            process.pr_WindowPtr = WIN_CUSTOM; dos_err = 7777;
            ctx.missing_errors["LIBS68K:"] = 218; /* simulate unassigned LIBS68K: */
            ctx.vfs[ALL_BARE[idx]] = {FileKind::Hunk, static_cast<UBYTE>(20 + idx)};
            ULONG base = M68KEmu_LoadM68KLibrary(&ctx, "foo.library", 0);
            CHECK(base != 0 && ctx.num_m68klibs == 1, "loaded 68k-only library");
            CHECK(m68k_read16(&ctx, base + M68K_LIB_VERSION) == static_cast<UWORD>(20 + idx),
                  "loaded exact slot version");
            CHECK(ctx.loaded_path == ALL_BARE[idx], "loaded exact slot path");
            std::vector<std::string> expected(ALL_BARE.begin(), ALL_BARE.begin() + static_cast<std::ptrdiff_t>(idx + 1));
            check_paths_eq(ctx.probed_paths, expected, "exact probe prefix order");
            check_all_closed_and_quiet(ctx, WIN_CUSTOM);
            CHECK(dos_err == 7777, "IoErr preserved across prior 205/218 misses");
        });
    }

    /* 3. Search-order precedence: every earlier slot beats every later slot */
    for (size_t hi = 0; hi + 1 < ALL_BARE.size(); ++hi)
    {
        std::string title = "precedence: " + ALL_BARE[hi] + " beats " + ALL_BARE[hi + 1];
        run_test(title.c_str(), [&] {
            M68KEmuContext ctx; active = &ctx;
            process.pr_WindowPtr = WIN_CUSTOM; dos_err = 0;
            for (size_t j = hi; j < ALL_BARE.size(); ++j)
                ctx.vfs[ALL_BARE[j]] = {FileKind::Hunk, static_cast<UBYTE>(30 + j)};
            ULONG base = M68KEmu_LoadM68KLibrary(&ctx, "foo.library", 0);
            CHECK(base != 0, "loaded higher-priority slot");
            CHECK(m68k_read16(&ctx, base + M68K_LIB_VERSION) == static_cast<UWORD>(30 + hi),
                  "higher-priority copy won");
            CHECK(ctx.loaded_path == ALL_BARE[hi], "exact winning path");
            check_all_closed_and_quiet(ctx, WIN_CUSTOM);
            CHECK(dos_err == 0, "IoErr zero preserved");
        });
    }

    /* 4. Native AArch64 ELF and short/corrupt files skipped cleanly across local & system dirs */
    run_test("native ELF in CurrentDir/Libs skipped; 68k hunk in PROGDIR:Libs loaded", [&] {
        M68KEmuContext ctx; active = &ctx;
        process.pr_WindowPtr = WIN_CUSTOM; dos_err = 7777;
        ctx.vfs["Libs/foo.library"] = {FileKind::NativeElf, 1};
        ctx.vfs["PROGDIR:Libs/foo.library"] = {FileKind::Hunk, 7};
        ULONG base = M68KEmu_LoadM68KLibrary(&ctx, "foo.library", 0);
        CHECK(base != 0 && m68k_read16(&ctx, base + M68K_LIB_VERSION) == 7, "loaded PROGDIR:Libs 68k hunk");
        check_paths_eq(ctx.probed_paths,
                       {"foo.library", "Libs/foo.library", "PROGDIR:foo.library", "PROGDIR:Libs/foo.library"},
                       "skipped ELF in CurrentDir/Libs and loaded PROGDIR:Libs");
        check_all_closed_and_quiet(ctx, WIN_CUSTOM);
        CHECK(dos_err == 7777, "IoErr preserved");
    });

    run_test("native ELF in PROGDIR:Libs and short file in LIBS68K: skipped; LIBS: hunk loaded", [&] {
        M68KEmuContext ctx; active = &ctx;
        process.pr_WindowPtr = WIN_CUSTOM; dos_err = 7777;
        ctx.vfs["PROGDIR:Libs/foo.library"] = {FileKind::NativeElf, 1};
        ctx.vfs["LIBS68K:foo.library"] = {FileKind::ShortMagic, 2};
        ctx.vfs["LIBS:foo.library"] = {FileKind::Hunk, 9};
        ULONG base = M68KEmu_LoadM68KLibrary(&ctx, "foo.library", 0);
        CHECK(base != 0 && m68k_read16(&ctx, base + M68K_LIB_VERSION) == 9, "loaded LIBS: 68k hunk");
        check_paths_eq(ctx.probed_paths, ALL_BARE, "all 8 probed with bad earlier entries skipped");
        check_all_closed_and_quiet(ctx, WIN_CUSTOM);
        CHECK(dos_err == 7777, "IoErr preserved");
    });

    run_test("all 8 missing (with native ELF in LIBS: and unassigned LIBS68K:) preserves IoErr and WindowPtr", [&] {
        M68KEmuContext ctx; active = &ctx;
        process.pr_WindowPtr = WIN_CUSTOM; dos_err = 7777;
        ctx.missing_errors["LIBS68K:"] = 218;
        ctx.vfs["LIBS:foo.library"] = {FileKind::NativeElf, 50};
        ULONG base = M68KEmu_LoadM68KLibrary(&ctx, "foo.library", 0);
        CHECK(base == 0 && ctx.num_m68klibs == 0, "returns 0 when only native ELF exists");
        check_paths_eq(ctx.probed_paths, ALL_BARE, "all 8 locations probed in order");
        check_all_closed_and_quiet(ctx, WIN_CUSTOM);
        CHECK(dos_err == 7777, "IoErr preserved");
    });

    /* 5. Relative subpath with '/' and no ':' (e.g. gadgets/foo.gadget or sub/foo.library) */
    run_test("relative subpath with '/' searches CurrentDir, CurrentDir/Libs, PROGDIR:, PROGDIR:Libs, then system", [&] {
        M68KEmuContext ctx; active = &ctx;
        process.pr_WindowPtr = WIN_CUSTOM; dos_err = 0;
        ctx.vfs["PROGDIR:sub/foo.library"] = {FileKind::Hunk, 15};
        ULONG base = M68KEmu_LoadM68KLibrary(&ctx, "sub/foo.library", 0);
        CHECK(base != 0 && m68k_read16(&ctx, base + M68K_LIB_VERSION) == 15, "loaded from PROGDIR:sub/");
        CHECK(!std::strcmp(ctx.m68klibs[0].name, "foo.library"), "FilePart stripped relative subdir");
        check_paths_eq(ctx.probed_paths,
                       {"sub/foo.library", "Libs/sub/foo.library", "PROGDIR:sub/foo.library"},
                       "relative subpath search order");
        check_all_closed_and_quiet(ctx, WIN_CUSTOM);
        CHECK(dos_err == 0, "IoErr zero preserved");
    });

    /* 6. I/O failure after PROGDIR:Libs match preserves IoErr and WindowPtr */
    run_test("seek/alloc/short-read failure on PROGDIR:Libs match preserves IoErr and WindowPtr", [&] {
        for (int mode = 0; mode < 3; ++mode)
        {
            M68KEmuContext ctx; active = &ctx;
            process.pr_WindowPtr = WIN_CUSTOM; dos_err = 7777;
            VirtualFile vf{FileKind::Hunk, 4};
            if (mode == 0) vf.seek_fails = true;
            if (mode == 1) vf.no_buffer = true;
            if (mode == 2) vf.short_read = true;
            ctx.vfs["PROGDIR:Libs/foo.library"] = vf;
            ULONG base = M68KEmu_LoadM68KLibrary(&ctx, "foo.library", 0);
            CHECK(base == 0 && ctx.num_m68klibs == 0, "failed read returns 0");
            CHECK(ctx.handles.size() == 1 && ctx.handles[0].path == "PROGDIR:Libs/foo.library",
                  "actually opened PROGDIR:Libs/foo.library before I/O failure");
            check_all_closed_and_quiet(ctx, WIN_CUSTOM);
            CHECK(dos_err == 7777, "caller IoErr preserved across seek/alloc/short-read error");
        }
    });

    /* 7. Defensive boundary cases: empty name and overlong name (no path truncation) */
    run_test("empty name returns 0 with zero probes", [&] {
        M68KEmuContext ctx; active = &ctx;
        process.pr_WindowPtr = WIN_CUSTOM; dos_err = 7777;
        ULONG base = M68KEmu_LoadM68KLibrary(&ctx, "", 0);
        CHECK(base == 0 && ctx.probed_paths.empty(), "empty name rejected before any Open()");
        CHECK(process.pr_WindowPtr == WIN_CUSTOM && dos_err == 7777, "state untouched");
    });

    run_test("overlong bare name skips prefixes that would truncate path[256]", [&] {
        M68KEmuContext ctx; active = &ctx;
        process.pr_WindowPtr = WIN_CUSTOM; dos_err = 7777;
        /* 248 chars: fits "" (248) and "Libs/" (253) and "LIBS:" (253), but overflows "PROGDIR:Libs/" (261) */
        std::string long_name(248, 'x');
        ULONG base = M68KEmu_LoadM68KLibrary(&ctx, long_name.c_str(), 0);
        CHECK(base == 0, "not found");
        for (const auto &p : ctx.probed_paths)
            CHECK(p.size() >= 248 && p.substr(p.size() - 248) == long_name,
                  "no truncated filename ever passed to Open()");
        check_paths_eq(ctx.probed_paths,
                       {long_name, "Libs/" + long_name, "LIBS:" + long_name},
                       "only non-truncating prefixes probed");
        check_all_closed_and_quiet(ctx, WIN_CUSTOM);
        CHECK(dos_err == 7777, "IoErr preserved");
    });

    std::printf("m68kemu 68k library search paths: %u cases, %u failed, %u checks\n",
                cases, failed, checks);
    return failed ? 1 : 0;
}
