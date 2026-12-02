/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    What a 68k program gets from LoadSeg()/NewLoadSeg(). The production
    M68KEmu_SegListOut() and the record of the copies it makes are run on
    seglists as dos leaves them, with the layout of dos/bptr.h: a 68k module
    with a resident tag in its first hunk and its name in the second, as a
    plug-in of a 68k program is built, a native seglist, and the ways a copy
    can fail. What the program then does with the seglist is done by hand:
    BADDR(seg) + 4 is the first hunk, the resident tag is there and points at
    itself, its name is in the second hunk. The heap is a recording fixture,
    dos is a double (GetSegListInfo, UnLoadSeg, SetIoErr); no CPU runs. This
    is not an AROS image test.
*/
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <vector>

using UBYTE = uint8_t;
using UWORD = uint16_t;
using ULONG = uint32_t;
using LONG = int32_t;
using IPTR = uintptr_t;
using APTR = void *;
using CONST_STRPTR = const char *;
using BOOL = int;
/* a BPTR is a plain pointer on every target but m68k (AROS_FAST_BPTR) */
using BPTR = void *;
#define BADDR(a) ((APTR)(a))
#define MKBADDR(a) ((BPTR)(a))
#define BNULL ((BPTR)0)
#define TRUE 1
#define FALSE 0
#define MEMF_ANY 0u
#define MEMF_CLEAR (1u << 16)
#ifndef __WORDSIZE
#define __WORDSIZE 64
#endif

/* Tag, struct TagItem, TAG_*, GSLI_68KHUNK, GSLI_68KRELOCS, the relocation
   list, struct AROSSegment with its macros, ERROR_NO_FREE_STORE and
   M68KEMU_MAX_GUEST_SEGS, as the tree has them */
#include "loadseg_record.inc"

static const ULONG ARENA = 0x40000;
static const ULONG HEAP_BASE = 0x1000;
static std::vector<UBYTE> buffer(ARENA);

struct Failure { std::string what; };
static unsigned checks;
#define CHECK(c, label) do { ++checks; if (!(c)) throw Failure{label}; } while (0)

struct M68KEmuContext
{
    UBYTE *mem = buffer.data();
    ULONG mem_size = ARENA;
    ULONG entry_point = 0x00011110, seg_start = 0x00022220;
    bool low_guard = false, seglist_said = false;
    M68KGuestSeg guest_segs[M68KEMU_MAX_GUEST_SEGS] = {};
    UWORD num_guest_segs = 0;

    /* the fixture's own state */
    ULONG heap = HEAP_BASE;
    unsigned heap_calls = 0, fail_call = 0, bad_frees = 0, invalidations = 0, messages = 0, handles = 0;
    std::vector<BPTR> handle_values;
    bool handles_out = false;              /* m68k_bptr_out() finds no free slot */
    std::map<ULONG, ULONG> live;                    /* address and size of every block in use */
};
static M68KEmuContext *active;
static std::vector<BPTR> unloaded;                  /* what UnLoadSeg() was given */
static LONG last_ioerr;
static BPTR run_seg, add_seg;
static ULONG run_stack, run_length;
static LONG add_type;
static CONST_STRPTR run_args, add_name;
static BOOL add_ok;

static void bug(const char *, ...) { if (active) ++active->messages; }
static void m68k_log(M68KEmuContext *ctx, const char *, ...) { ++ctx->messages; }
static void m68k_low_write_trap(M68KEmuContext *, ULONG, const char *) { throw Failure{"write into the low memory guard"}; }
static void m68k_engine_invalidate(M68KEmuContext *ctx) { ++ctx->invalidations; }

struct AnyPointer
{
    void *p;
    template <typename T> operator T *() const { return static_cast<T *>(p); }
};
/* native allocations: counted, and the call a case names fails */
static int native_live;
static unsigned native_calls, native_fail;
static AnyPointer AllocVec(size_t size, ULONG)
{
    if (native_fail && ++native_calls == native_fail) return AnyPointer{nullptr};
    ++native_live;
    return AnyPointer{std::calloc(1, size ? size : 1)};
}
static void FreeVec(APTR ptr) { if (ptr) { --native_live; std::free(ptr); } }
/* C gives the APTR of AROS_SEG_DATA() to a UBYTE * without a cast; the
   production line has none, so the macro answers with an AnyPointer here */
#undef AROS_SEG_DATA
#define AROS_SEG_DATA(seg) (AnyPointer{(APTR)AROS_SEG_FROMBPTR(seg)->seg_Data})

static ULONG M68KEmu_HeapAlloc(M68KEmuContext *ctx, ULONG size, ULONG flags)
{
    ++ctx->heap_calls;
    if (ctx->fail_call && ctx->heap_calls == ctx->fail_call)
        return 0;
    if (size > ARENA - ctx->heap)
        return 0;
    ULONG result = ctx->heap;
    ctx->heap += (size + 7) & ~7u;
    ctx->live[result] = size;
    if (flags & MEMF_CLEAR)
        std::memset(buffer.data() + result, 0, size);
    return result;
}
static void M68KEmu_HeapFree(M68KEmuContext *ctx, ULONG addr, ULONG size)
{
    auto it = ctx->live.find(addr);
    if (it == ctx->live.end() || it->second != size) { ++ctx->bad_frees; return; }
    ctx->live.erase(it);
}
static void CopyMem(const void *src, void *dst, size_t n)
{
    auto *p = static_cast<UBYTE *>(dst);
    if (!p || p < active->mem || size_t(p - active->mem) + n > ARENA) throw Failure{"a copy outside containment"};
    std::memcpy(dst, src, n);
}

/* ---- dos ------------------------------------------------------------------- */

struct Record
{
    bool m68k = true, answers = true;
    HunkRelocTable table{};
    std::vector<HunkRelocGroup> groups;
    std::vector<std::vector<ULONG>> offsets;
    void seal()
    {
        for (size_t i = 0; i < groups.size(); ++i)
        {
            groups[i].hrg_Count = static_cast<ULONG>(offsets[i].size());
            groups[i].hrg_Offsets = offsets[i].data();
        }
        table.hrt_Groups = static_cast<ULONG>(groups.size());
        table.hrt_Group = groups.data();
    }
};
static std::map<BPTR, Record *> registry;

static ULONG GetSegListInfo(BPTR seglist, const TagItem *tags)
{
    auto it = registry.find(seglist);
    if (!seglist || !tags || it == registry.end())
        return 0;
    ULONG count = 0;
    for (int i = 0; i < 8 && tags[i].ti_Tag != TAG_DONE; ++i)
    {
        if (tags[i].ti_Tag == GSLI_68KHUNK && tags[i].ti_Data)
        {
            *reinterpret_cast<IPTR *>(tags[i].ti_Data) = it->second->m68k ? 1 : 0;
            ++count;
        }
        if (tags[i].ti_Tag == GSLI_68KRELOCS && tags[i].ti_Data && it->second->m68k && it->second->answers)
        {
            *reinterpret_cast<HunkRelocTable **>(tags[i].ti_Data) = &it->second->table;
            ++count;
        }
    }
    return count;
}
static BOOL UnLoadSeg(BPTR seglist) { unloaded.push_back(seglist); return TRUE; }
static void SetIoErr(LONG code) { last_ioerr = code; }
static ULONG m68k_bptr_out(M68KEmuContext *ctx, BPTR b)
{
    if (!b || ctx->handles_out)
        return 0;
    ctx->handle_values.push_back(b);
    return M68KEMU_HANDLE_BASE + 4 * ctx->handles++;
}

#include "accessors.inc"
#include "loadseg_guest.inc"

static BPTR m68k_bptr_in(M68KEmuContext *ctx, ULONG v)
{
    if (v >= M68KEMU_HANDLE_BASE)
    {
        ULONG i = (v - M68KEMU_HANDLE_BASE) / 4;
        return i < ctx->handle_values.size() ? ctx->handle_values[i] : BNULL;
    }
    return reinterpret_cast<BPTR>(reinterpret_cast<IPTR>(m68k_to_host(ctx, v << 2)) >> 2);   /* MKBADDR() */
}

static LONG RunCommand(BPTR seg, ULONG stack, CONST_STRPTR args, ULONG length)
{
    run_seg = seg;
    run_stack = stack;
    run_args = args;
    run_length = length;
    return 17;
}

static BOOL AddSegment(CONST_STRPTR name, BPTR seg, LONG type)
{
    add_name = name;
    add_seg = seg;
    add_type = type;
    return add_ok;
}

struct Cpu { ULONG d[8] = {}; };
#define THUNK_D(n) (static_cast<Cpu *>(cpu)->d[n])
#include "dos_thunks.inc"

/* ---- a seglist as dos leaves it ------------------------------------------- */

struct Segment
{
    std::unique_ptr<uint64_t[]> store;
    AROSSegment *seg = nullptr;
    ULONG bytes = 0;
    UBYTE *data() const { return reinterpret_cast<UBYTE *>(seg->seg_Data); }
    BPTR bptr() const { return AROS_SEG_TOBPTR(seg); }
};

struct Module
{
    std::vector<Segment> segs;
    Record record;

    explicit Module(std::initializer_list<ULONG> sizes)
    {
        for (ULONG n : sizes)
        {
            Segment s;
            s.store = std::make_unique<uint64_t[]>((n + AROS_SEG_HEADER + 7) / 8 + 1);
            s.seg = reinterpret_cast<AROSSegment *>(s.store.get());
            s.seg->seg_Size = static_cast<ULONG>(AROS_SEG_HEADER + n);
            s.seg->seg_Next = BNULL;
            s.bytes = n;
            if (!segs.empty())
                segs.back().seg->seg_Next = s.bptr();
            segs.push_back(std::move(s));
        }
        record.seal();
        registry[bptr()] = &record;
    }
    Module(const Module &) = delete;
    ~Module() { registry.erase(bptr()); }
    BPTR bptr() const { return segs[0].bptr(); }
    ULONG base32(size_t i) const { return static_cast<ULONG>(reinterpret_cast<IPTR>(segs[i].data()) & 0xFFFFFFFFu); }
    void put8(size_t i, ULONG off, UBYTE v) const { segs[i].data()[off] = v; }
    void put16(size_t i, ULONG off, UWORD v) const { put8(i, off, UBYTE(v >> 8)); put8(i, off + 1, UBYTE(v)); }
    void put32(size_t i, ULONG off, ULONG v) const { put16(i, off, UWORD(v >> 16)); put16(i, off + 2, UWORD(v)); }
    /* an absolute relocation as dos applied it: the file had "original",
       dos added the host address of the target hunk */
    void abs(size_t hunk, ULONG off, size_t target, ULONG original)
    {
        HunkRelocGroup g{};
        g.hrg_Hunk = static_cast<ULONG>(hunk);
        g.hrg_Target = static_cast<ULONG>(target);
        g.hrg_Kind = HUNKRELOC_ABS;
        record.groups.push_back(g);
        record.offsets.push_back({off});
        record.seal();
        put32(hunk, off, base32(target) + original);
    }
};

/* The benign plug-in: hunk 0 is code that starts "moveq #0,d0; rts", then a
   resident tag (struct Resident: rt_MatchWord 0x4AFC, rt_MatchTag pointing
   at the tag itself, rt_EndSkip, rt_Flags RTF_AUTOINIT, rt_Version,
   rt_Type NT_LIBRARY, rt_Pri, rt_Name, rt_IdString, rt_Init); hunk 1 holds
   the name. Every pointer of the tag is relocated, two of them at offsets
   that are not a multiple of four, as in a real module. */
static const char NAME[] = "fixture.protocol";
static const ULONG TAG = 4;
static void build_plugin(Module &m)
{
    m.put32(0, 0, 0x70004E75);                 /* moveq #0,d0 ; rts */
    m.put16(0, TAG + 0, 0x4AFC);               /* rt_MatchWord */
    m.abs(0, TAG + 2, 0, TAG);                 /* rt_MatchTag -> the tag */
    m.abs(0, TAG + 6, 0, TAG + 26);            /* rt_EndSkip -> after the tag */
    m.put8(0, TAG + 10, 0x80);                 /* rt_Flags: RTF_AUTOINIT */
    m.put8(0, TAG + 11, 30);                   /* rt_Version */
    m.put8(0, TAG + 12, 9);                    /* rt_Type: NT_LIBRARY */
    m.put8(0, TAG + 13, 0);                    /* rt_Pri */
    m.abs(0, TAG + 14, 1, 0);                  /* rt_Name -> hunk 1 */
    m.abs(0, TAG + 18, 1, 0);                  /* rt_IdString -> hunk 1 */
    m.abs(0, TAG + 22, 0, 0);                  /* rt_Init -> hunk 0 */
    std::memcpy(m.segs[1].data(), NAME, sizeof NAME);
}

static void reset(M68KEmuContext &ctx)
{
    std::fill(buffer.begin(), buffer.end(), 0xCC);
    active = &ctx;
    unloaded.clear();
    last_ioerr = 0;
    run_seg = add_seg = BNULL;
    add_ok = FALSE;
    native_live = 0;
    native_calls = 0;
    native_fail = 0;
}

static std::string guest_string(M68KEmuContext &ctx, ULONG a)
{
    std::string s;
    while (a < ARENA && ctx.mem[a] && s.size() < 64) s += char(ctx.mem[a++]);
    return s;
}

/* What the program sees, read as a 68k program reads it */
static void program_sees_plugin(M68KEmuContext &ctx, ULONG seg)
{
    CHECK(seg && seg < (0x7F000000u >> 2), "the program gets a BPTR into its own memory, not a handle");
    ULONG link = seg << 2, code = link + 4;
    CHECK(m68k_in_mem(&ctx, link - 4, 8), "BADDR(seg) is in containment");
    CHECK(m68k_read32(&ctx, code) == 0x70004E75, "BADDR(seg) + 4 is the code of the first hunk");
    CHECK(m68k_read16(&ctx, code + TAG) == 0x4AFC, "the resident tag is where the module has it");
    CHECK(m68k_read32(&ctx, code + TAG + 2) == code + TAG, "rt_MatchTag points at the tag, in containment");
    CHECK(m68k_read32(&ctx, code + TAG + 6) == code + TAG + 26, "rt_EndSkip points after the tag");
    CHECK(m68k_read32(&ctx, code + TAG + 22) == code, "rt_Init points at the first hunk");
    ULONG next = m68k_read32(&ctx, link);
    CHECK(next && m68k_in_mem(&ctx, (next << 2) + 4, sizeof NAME), "the first hunk links to the second");
    CHECK(m68k_read32(&ctx, code + TAG + 14) == (next << 2) + 4, "rt_Name points at the second hunk");
    CHECK(guest_string(ctx, (next << 2) + 4) == NAME, "the name reads as the module has it");
    CHECK(m68k_read32(&ctx, (next << 2)) == 0, "the second hunk ends the list");
}

/* The record of the copy names exactly the blocks of the heap in use */
static void record_matches(M68KEmuContext &ctx, const M68KGuestSeg &r)
{
    CHECK(r.blocks && r.nblocks == ctx.live.size(), "one record entry per block in use");
    for (ULONG i = 0; i < r.nblocks; ++i)
    {
        auto it = ctx.live.find(r.blocks[2 * i]);
        CHECK(it != ctx.live.end() && it->second == r.blocks[2 * i + 1], "each with the address and size the heap gave");
    }
    CHECK(r.entry == r.blocks[0] + 8, "the entry is the data of the first block");
}

static unsigned failed, cases;
static void run(const char *name, const std::function<void()> &body)
{
    ++cases;
    try
    {
        body();
        std::printf("ok   %s\n", name);
    }
    catch (const Failure &failure)
    {
        ++failed;
        std::printf("FAIL %s: %s\n", name, failure.what.c_str());
    }
}

int main()
{
    run("a 68k module comes back as a seglist the program can read", [] {
        M68KEmuContext ctx; reset(ctx);
        Module m{64, 32};
        build_plugin(m);
        ULONG seg = M68KEmu_SegListOut(&ctx, m.bptr());
        program_sees_plugin(ctx, seg);
        CHECK(unloaded.empty(), "the original DOS seglist is kept until the copy is released");
        CHECK(ctx.entry_point == 0x00011110 && ctx.seg_start == 0x00022220, "the program's entry point and segment start stay");
        CHECK(ctx.num_guest_segs == 1 && M68KEmu_SegListGuest(&ctx, seg), "the copy is recorded as the program's");
        CHECK(ctx.handles == 0 && ctx.live.size() == 2 && ctx.bad_frees == 0, "no handle, one block per hunk");
        record_matches(ctx, ctx.guest_segs[0]);
        CHECK(native_live == 1, "one native record, the loader's own table is freed");
        M68KEmu_SegListsDone(&ctx);
    });

    run("RunCommand passes the original DOS seglist and arguments", [] {
        M68KEmuContext ctx; reset(ctx);
        Module m{16}, h{16};
        ULONG seg = M68KEmu_SegListOut(&ctx, m.bptr());
        std::memcpy(ctx.mem + 0x800, "\n", 2);
        Cpu cpu;
        cpu.d[1] = seg;
        cpu.d[2] = 4096;
        cpu.d[3] = 0x800;
        cpu.d[4] = 1;
        CHECK(thunk_dos_RunCommand(&ctx, &cpu) == 17 && run_seg == m.bptr() && unloaded.empty(),
              "recorded guest seglist runs through native DOS while the original is live");
        CHECK(run_stack == 4096 && run_length == 1 && run_args == reinterpret_cast<const char *>(ctx.mem) + 0x800,
              "native DOS receives the stack size, argument pointer and length");
        cpu.d[1] = m68k_bptr_out(&ctx, h.bptr());
        CHECK(thunk_dos_RunCommand(&ctx, &cpu) == 17 && run_seg == h.bptr(),
              "a handle to a tracked 68k hunk also reaches native DOS");
        cpu.d[1] = 0x900 >> 2;
        run_seg = BNULL;
        CHECK(thunk_dos_RunCommand(&ctx, &cpu) == (IPTR)-1 && !run_seg &&
              last_ioerr == ERROR_OBJECT_WRONG_TYPE, "an unrecorded guest BPTR does not run natively");
        M68KEmu_SegListRelease(&ctx, seg);
    });

    run("AddSegment transfers only the original and only on success", [] {
        M68KEmuContext ctx; reset(ctx);
        Module m{16};
        ULONG seg = M68KEmu_SegListOut(&ctx, m.bptr());
        std::memcpy(ctx.mem + 0x800, "Dir", 4);
        Cpu cpu;
        cpu.d[1] = 0x800;
        cpu.d[2] = seg;
        cpu.d[3] = static_cast<ULONG>(-1);
        CHECK(!ADD_SEGMENT_THUNK(&ctx, &cpu) && add_seg == m.bptr() &&
              M68KEmu_SegListGuest(&ctx, seg) && unloaded.empty(),
              "a failed registration hands DOS the original and keeps ownership");
        CHECK(add_type == -1 && add_name == reinterpret_cast<const char *>(ctx.mem) + 0x800,
              "native DOS receives the name and signed type");
        add_ok = TRUE;
        CHECK(ADD_SEGMENT_THUNK(&ctx, &cpu) && add_seg == m.bptr() &&
              !M68KEmu_SegListGuest(&ctx, seg) && ctx.live.empty(),
              "a successful registration transfers the original and frees the guest copy");
        M68KEmu_SegListsDone(&ctx);
        CHECK(unloaded.empty() && native_live == 0, "context teardown leaves the resident DOS seglist alive");
        cpu.d[2] = 0x900 >> 2;
        add_seg = BNULL;
        CHECK(!ADD_SEGMENT_THUNK(&ctx, &cpu) && !add_seg, "an unrecorded guest BPTR cannot become resident");
    });

    run("UnLoadSeg of the copy gives every block back, once", [] {
        M68KEmuContext ctx; reset(ctx);
        Module m{64, 32};
        build_plugin(m);
        ULONG seg = M68KEmu_SegListOut(&ctx, m.bptr());
        unsigned inv = ctx.invalidations;
        CHECK(M68KEmu_SegListRelease(&ctx, seg), "the copy is released");
        CHECK(ctx.live.empty() && ctx.bad_frees == 0, "every block, with its own size");
        CHECK(ctx.num_guest_segs == 0 && !M68KEmu_SegListGuest(&ctx, seg), "the record goes");
        CHECK(ctx.invalidations > inv, "what an engine translated there is void");
        CHECK(!M68KEmu_SegListRelease(&ctx, seg) && ctx.bad_frees == 0, "a second UnLoadSeg frees nothing");
        CHECK(unloaded.size() == 1, "native dos is not asked again");
        CHECK(native_live == 0, "the record's native memory is given back");
    });

    run("the copy is given back by its record when the program has rewritten its size and link words", [] {
        M68KEmuContext ctx; reset(ctx);
        Module m{64, 32};
        build_plugin(m);
        ULONG seg = M68KEmu_SegListOut(&ctx, m.bptr());
        /* a program that cuts its seglist after the first hunk, as detaching
           start-up code does, and reuses the size word */
        m68k_write32(&ctx, seg << 2, 0);
        m68k_write32(&ctx, (seg << 2) - 4, 0x10);
        CHECK(M68KEmu_SegListRelease(&ctx, seg), "released");
        CHECK(ctx.live.empty() && ctx.bad_frees == 0, "both blocks, with their recorded sizes");
        CHECK(native_live == 0, "and the record");
    });

    run("a native seglist goes out as a handle, as before", [] {
        M68KEmuContext ctx; reset(ctx);
        Module m{16};
        m.record.m68k = false;
        ULONG seg = M68KEmu_SegListOut(&ctx, m.bptr());
        CHECK(seg == 0x7F000000u && ctx.handles == 1, "a handle");
        CHECK(unloaded.empty() && ctx.live.empty() && ctx.num_guest_segs == 0, "not copied, not unloaded, not recorded");
    });

    run("no seglist gives 0", [] {
        M68KEmuContext ctx; reset(ctx);
        CHECK(M68KEmu_SegListOut(&ctx, BNULL) == 0 && unloaded.empty() && ctx.handles == 0, "nothing happens");
    });

    run("a copy that runs out of memory gives 0 and keeps nothing", [] {
        M68KEmuContext ctx; reset(ctx);
        Module m{64, 32};
        build_plugin(m);
        ctx.fail_call = 2;
        ULONG seg = M68KEmu_SegListOut(&ctx, m.bptr());
        CHECK(seg == 0 && last_ioerr == ERROR_NO_FREE_STORE, "0, IoErr ERROR_NO_FREE_STORE");
        CHECK(ctx.live.empty() && ctx.bad_frees == 0, "the block placed first is given back");
        CHECK(unloaded.size() == 1 && ctx.num_guest_segs == 0, "dos's seglist is unloaded, nothing is recorded");
        CHECK(ctx.entry_point == 0x00011110 && ctx.seg_start == 0x00022220, "the program's fields stay");
    });

    run("a 68k seglist without its relocation list gives 0", [] {
        M68KEmuContext ctx; reset(ctx);
        Module m{64, 32};
        build_plugin(m);
        m.record.answers = false;
        ULONG seg = M68KEmu_SegListOut(&ctx, m.bptr());
        CHECK(seg == 0 && last_ioerr == ERROR_BAD_HUNK && ctx.live.empty(), "refused with ERROR_BAD_HUNK, nothing placed");
        CHECK(unloaded.size() == 1 && ctx.num_guest_segs == 0 && ctx.handles == 0, "unloaded, not recorded, no handle");
    });

    run("more copies than the record holds: the next one gives 0, a released slot is used again", [] {
        M68KEmuContext ctx; reset(ctx);
        std::vector<std::unique_ptr<Module>> mods;
        std::vector<ULONG> segs;
        for (int i = 0; i <= M68KEMU_MAX_GUEST_SEGS; ++i)
        {
            mods.push_back(std::make_unique<Module>(std::initializer_list<ULONG>{8}));
            segs.push_back(M68KEmu_SegListOut(&ctx, mods.back()->bptr()));
        }
        CHECK(segs.back() == 0 && last_ioerr == ERROR_NO_FREE_STORE, "the one too many gives 0");
        CHECK(ctx.num_guest_segs == M68KEMU_MAX_GUEST_SEGS && unloaded.size() == 1,
              "only the refused DOS seglist is unloaded while the record is full");
        CHECK(ctx.live.size() == size_t(M68KEMU_MAX_GUEST_SEGS), "nothing placed for the refused one");
        CHECK(M68KEmu_SegListRelease(&ctx, segs[3]), "one is released");
        Module again{8};
        CHECK(M68KEmu_SegListOut(&ctx, again.bptr()) != 0, "then one more fits");
        for (ULONG s : segs) M68KEmu_SegListRelease(&ctx, s);
        M68KEmu_SegListsDone(&ctx);
        CHECK(native_live == 0, "no native record is left");
    });

    run("a native seglist without a free handle is unloaded and gives 0", [] {
        M68KEmuContext ctx; reset(ctx);
        Module m{16};
        m.record.m68k = false;
        ctx.handles_out = true;
        CHECK(M68KEmu_SegListOut(&ctx, m.bptr()) == 0, "0");
        CHECK(unloaded.size() == 1 && unloaded[0] == m.bptr() && last_ioerr == ERROR_NO_FREE_STORE, "unloaded, ERROR_NO_FREE_STORE");
    });

    run("no native memory for the record: the new copy goes back whole", [] {
        M68KEmuContext ctx; reset(ctx);
        Module m{64, 32};
        build_plugin(m);
        native_fail = 2;                     /* the loader's own table is the first */
        CHECK(M68KEmu_SegListOut(&ctx, m.bptr()) == 0 && last_ioerr == ERROR_NO_FREE_STORE, "0, ERROR_NO_FREE_STORE");
        CHECK(ctx.live.empty() && ctx.bad_frees == 0 && ctx.num_guest_segs == 0, "no block, no record");
        CHECK(unloaded.size() == 1 && native_live == 0, "dos's seglist unloaded, no native memory kept");
    });

    run("the context ends: the records still held are given back", [] {
        M68KEmuContext ctx; reset(ctx);
        Module a{64, 32}, b{16};
        build_plugin(a);
        M68KEmu_SegListOut(&ctx, a.bptr());
        M68KEmu_SegListOut(&ctx, b.bptr());
        CHECK(ctx.num_guest_segs == 2 && native_live == 2, "two copies, two records");
        M68KEmu_SegListsDone(&ctx);
        CHECK(ctx.num_guest_segs == 0 && native_live == 0, "no record and no native memory left");
        CHECK(unloaded.size() == 2 && unloaded[0] == b.bptr() && unloaded[1] == a.bptr(),
              "context teardown unloads both originals, once each");
    });

    run("a process that frees its seglist takes the copy from the program", [] {
        M68KEmuContext ctx; reset(ctx);
        Module m{64, 32};
        build_plugin(m);
        ULONG seg = M68KEmu_SegListOut(&ctx, m.bptr());
        M68KGuestSeg child{};
        CHECK(M68KEmu_SegListTake(&ctx, seg, &child), "taken");
        record_matches(ctx, child);
        CHECK(ctx.num_guest_segs == 0 && ctx.live.size() == 2 && unloaded.empty(),
              "the child takes the guest copy and original together");
        CHECK(!M68KEmu_SegListRelease(&ctx, seg) && ctx.live.size() == 2, "the program's UnLoadSeg frees nothing now");
        M68KGuestSeg again{};
        CHECK(!M68KEmu_SegListTake(&ctx, seg, &again) && !again.blocks, "it cannot be taken twice");
        m68k_write32(&ctx, seg << 2, 0);                  /* the child's code may change its own words */
        M68KEmu_SegListFreeOwned(&ctx, &child);          /* the child's end */
        CHECK(ctx.live.empty() && ctx.bad_frees == 0 && native_live == 0, "the child gives it back whole, by the record");
        M68KEmu_SegListFreeOwned(&ctx, &child);
        CHECK(ctx.bad_frees == 0 && unloaded.size() == 1 && unloaded[0] == m.bptr(),
              "only the child's first cleanup unloads the original");
    });

    run("values that are no copy are left alone", [] {
        M68KEmuContext ctx; reset(ctx);
        Module m{64, 32};
        build_plugin(m);
        ULONG seg = M68KEmu_SegListOut(&ctx, m.bptr());
        for (ULONG v : {0u, 0x7F000010u, seg + 1, seg - 1, 0x40000000u, 0xFFFFFFFFu})
        {
            M68KGuestSeg none{};
            CHECK(!M68KEmu_SegListRelease(&ctx, v) && !M68KEmu_SegListGuest(&ctx, v) && !M68KEmu_SegListTake(&ctx, v, &none),
                  "not a copy LoadSeg made");
        }
        CHECK(ctx.live.size() == 2 && ctx.num_guest_segs == 1 && ctx.bad_frees == 0, "the real copy is untouched");
        CHECK(M68KEmu_SegListRelease(&ctx, seg) && ctx.live.empty(), "and still released by its own value");
    });

    std::printf("m68kemu LoadSeg for 68k programs: %u cases, %u failed, %u checks\n", cases, failed, checks);
    return failed ? 1 : 0;
}
