/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    Focused host negative-control and regression suite for m68k_MakeClass and
    m68k_class_of hitting the shared M68KEMU_MAX_SHADOWS (1024) shadow table
    cap. Extracts production shadow_register/shadow_lookup/shadow_remove from
    m68kemu_thunks.c and production class_slot/class_room/class_drop/class_rec/
    class_body (and mirror_free where it exists)/native_to_m68k/m68k_class_of/m68k_MakeClass/
    m68k_FreeClass from m68kemu_boopsi.c.
*/
#include <cstdarg>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <set>
#include <string>
#include <vector>

using ULONG = uint32_t;
using UWORD = uint16_t;
using UBYTE = uint8_t;
using IPTR = uintptr_t;
using BOOL = int;
using APTR = void *;
using BPTR = uintptr_t;
using CONST_STRPTR = const char *;
using ClassID = const char *;
using HOOKFUNC = void *;

#define TRUE        1
#define FALSE       0
#define MEMF_ANY    0UL
#define MEMF_CLEAR  (1UL << 16)
#define M68KEMU_MAX_SHADOWS  1024
#define M68KEMU_MAX_BCLASSES 64
#define M68KEMU_CLASS_BLOCK  32
#define M68KEMU_CLASS_BLOCKS 32

#define THUNK_A(n) M68KEmu_GetA(cpu, n)
#define THUNK_D(n) M68KEmu_GetD(cpu, n)

struct Hook { HOOKFUNC h_Entry; APTR h_Data; };
struct IClass
{
    Hook cl_Dispatcher;
    IClass *cl_Super;
    ClassID cl_ID;
    UWORD cl_InstOffset;
    UWORD cl_InstSize;
    ULONG cl_SubclassCount;
    ULONG cl_ObjectCount;
};
typedef struct IClass Class;

struct M68KEmuContext;
struct M68KClassRec
{
    M68KEmuContext *ctx;
    ULONG m68k;
    Class *native;
    ULONG body;
    char *id;
};

struct M68KEmuContext
{
    UBYTE *mem;
    ULONG mem_size;
    BOOL low_guard;
    ULONG boopsi_base;
    ULONG bclasses[M68KEMU_MAX_BCLASSES];
    BOOL shadow_full_logged;
    M68KClassRec m68kclasses[M68KEMU_CLASS_BLOCK];
    M68KClassRec *m68kclass_more[M68KEMU_CLASS_BLOCKS - 1];
    UWORD num_m68kclasses;
    struct {
        ULONG m68k_addr;
        void *native_ptr;
        UWORD type;
        UBYTE saved_addr_only;
        UBYTE streams_valid;
        BPTR stream_native[3];
        ULONG stream_handle[3];
    } shadow_map[M68KEMU_MAX_SHADOWS];
    UWORD num_shadows;
    char program_name[32];
};

static UBYTE arena[0x40000];
static M68KEmuContext ctx = {};

static void m68k_low_write_trap(M68KEmuContext *, ULONG, const char *) {}
static void boopsi_init(M68KEmuContext *c) { if (!c->boopsi_base) c->boopsi_base = 0x1000; }
static void guest_class_gone(M68KEmuContext *, ULONG) {}

static std::vector<std::string> logs;
static void m68k_log(M68KEmuContext *, const char *fmt, ...)
{
    char b[512]; va_list ap; va_start(ap, fmt); std::vsnprintf(b, sizeof(b), fmt, ap); va_end(ap); logs.push_back(b);
}

/* Native heap / 68k heap / Intuition MakeClass + FreeClass tracking */
static std::set<void *> live_native_vecs;
static std::set<ULONG> live_68k_blocks;
static std::set<Class *> live_native_classes;
static unsigned makeclass_calls = 0, freeclass_calls = 0;

struct AnyPtr
{
    void *p;
    explicit AnyPtr(void *q) : p(q) {}
    AnyPtr(std::nullptr_t) : p(nullptr) {}   // NULL in the extracted ternaries
    template <class T> operator T *() const { return static_cast<T *>(p); }
    explicit operator bool() const { return p != nullptr; }
    bool operator!() const { return !p; }
};

static AnyPtr AllocVec(size_t n, ULONG flags)
{
    void *p = std::malloc(n);
    if (p && (flags & MEMF_CLEAR))
        std::memset(p, 0, n);
    if (p)
        live_native_vecs.insert(p);
    return AnyPtr(p);
}
static void FreeVec(void *p)
{
    if (!p) return;
    live_native_vecs.erase(p);
    std::free(p);
}

static ULONG heap_cursor = 0x10000;
static unsigned heap_fail_at = 0;   /* the nth allocation from now on fails; 0: none */
static ULONG M68KEmu_HeapAlloc(M68KEmuContext *, ULONG size, ULONG)
{
    if (heap_fail_at && --heap_fail_at == 0)
        return 0;
    ULONG a = heap_cursor;
    heap_cursor += (size + 15) & ~15u;
    live_68k_blocks.insert(a);
    return a;
}
static void M68KEmu_HeapFree(M68KEmuContext *, ULONG addr, ULONG)
{
    if (!addr) return;
    live_68k_blocks.erase(addr);
}

static Class rootclass = { { nullptr, nullptr }, nullptr, "rootclass", 0, 0, 0, 0 };
static Class gadgetclass = { { nullptr, nullptr }, &rootclass, "gadgetclass", 0, 64, 0, 0 };

static Class *MakeClass(ClassID id, ClassID superID, Class *superPtr, ULONG instSize, ULONG)
{
    makeclass_calls++;
    Class *super = superPtr;
    if (!super && superID)
    {
        if (std::strcmp(superID, "rootclass") == 0) super = &rootclass;
        else if (std::strcmp(superID, "gadgetclass") == 0) super = &gadgetclass;
    }
    if (!super)
        return nullptr;
    Class *cl = new Class{};
    cl->cl_Super = super;
    cl->cl_ID = id;
    cl->cl_InstOffset = super->cl_InstOffset + super->cl_InstSize;
    cl->cl_InstSize = static_cast<UWORD>(instSize);
    super->cl_SubclassCount++;
    live_native_classes.insert(cl);
    return cl;
}

static BOOL FreeClass(Class *cl)
{
    if (!cl || !live_native_classes.count(cl))
        return FALSE;
    if (cl->cl_SubclassCount || cl->cl_ObjectCount)
        return FALSE;
    freeclass_calls++;
    if (cl->cl_Super)
        cl->cl_Super->cl_SubclassCount--;
    live_native_classes.erase(cl);
    delete cl;
    return TRUE;
}

static IPTR m68k_class_hook_stub(void) { return 0; }
#define m68k_class_hook m68k_class_hook_stub

struct FakeCpu { ULONG d[8], a[8]; };
static ULONG M68KEmu_GetD(void *cpu, int n) { return static_cast<FakeCpu *>(cpu)->d[n]; }
static ULONG M68KEmu_GetA(void *cpu, int n) { return static_cast<FakeCpu *>(cpu)->a[n]; }

#undef NULL
#define NULL nullptr
#include "intern.inc"
#include "shadow_ops.inc"
#include "boopsi.inc"

static unsigned checks = 0, failures = 0;
#define CHECK(cond) do { ++checks; if (!(cond)) { \
    ++failures; std::fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #cond); } } while (0)

static ULONG call_makeclass(ULONG a0_id, ULONG a1_superid, ULONG a2_super, ULONG d0_size)
{
    FakeCpu c = {};
    c.a[0] = a0_id;
    c.a[1] = a1_superid;
    c.a[2] = a2_super;
    c.d[0] = d0_size;
    return static_cast<ULONG>(m68k_MakeClass(&ctx, &c));
}

static BOOL call_freeclass(ULONG a0_mc)
{
    FakeCpu c = {};
    c.a[0] = a0_mc;
    return static_cast<BOOL>(m68k_FreeClass(&ctx, &c));
}

static void reset_state()
{
    for (int i = 0; i < M68KEMU_CLASS_BLOCKS - 1; i++)
        if (ctx.m68kclass_more[i])
            FreeVec(ctx.m68kclass_more[i]);
    for (Class *cl : std::vector<Class *>(live_native_classes.begin(), live_native_classes.end()))
        delete cl;
    for (void *p : std::vector<void *>(live_native_vecs.begin(), live_native_vecs.end()))
        std::free(p);
    live_native_classes.clear();
    live_native_vecs.clear();
    live_68k_blocks.clear();
    logs.clear();
    std::memset(&ctx, 0, sizeof(ctx));
    std::memset(arena, 0, sizeof(arena));
    ctx.mem = arena;
    ctx.mem_size = sizeof(arena);
    std::snprintf(ctx.program_name, sizeof(ctx.program_name), "%s", "MakeClassCapTest");
    rootclass.cl_SubclassCount = 0;
    gadgetclass.cl_SubclassCount = 0;
    makeclass_calls = freeclass_calls = 0;
    heap_cursor = 0x10000;
    heap_fail_at = 0;
}

int main()
{
    static int dummy_native[M68KEMU_MAX_SHADOWS + 4];
    const ULONG str_root = 0x4000;
    const ULONG str_gad = 0x4020;
    const ULONG str_id1 = 0x4040;
    const ULONG str_id2 = 0x4060;
    const ULONG str_id3 = 0x4080;

    auto write_strings = [&]() {
        std::snprintf(reinterpret_cast<char *>(arena + str_root), sizeof(arena) - str_root, "%s", "rootclass");
        std::snprintf(reinterpret_cast<char *>(arena + str_gad), sizeof(arena) - str_gad, "%s", "gadgetclass");
        std::snprintf(reinterpret_cast<char *>(arena + str_id1), sizeof(arena) - str_id1, "%s", "TestOrdClass");
        std::snprintf(reinterpret_cast<char *>(arena + str_id2), sizeof(arena) - str_id2, "%s", "TestCapClass");
        std::snprintf(reinterpret_cast<char *>(arena + str_id3), sizeof(arena) - str_id3, "%s", "TestEdgeClass");
    };

    /* 1: Ordinary class creation and FreeClass lifecycle */
    {
        reset_state();
        write_strings();
        ULONG mc = call_makeclass(str_id1, str_root, 0, 24);
        CHECK(mc != 0);
        Class *cl = static_cast<Class *>(shadow_lookup(&ctx, mc));
        CHECK(cl != nullptr && class_rec(&ctx, cl) != nullptr);
        CHECK(ctx.num_m68kclasses == 1 && live_native_classes.size() == 1 && rootclass.cl_SubclassCount == 1);
        ULONG msuper = m68k_read32(&ctx, mc + 24);
        CHECK(msuper != 0 && shadow_lookup(&ctx, msuper).p == &rootclass);
        CHECK(call_freeclass(mc) == TRUE);
        CHECK(ctx.num_m68kclasses == 0 && live_native_classes.empty() && live_native_vecs.empty());
        CHECK(rootclass.cl_SubclassCount == 0 && shadow_lookup(&ctx, mc).p == nullptr);
        /* rootclass stand-in remains live in 68k heap; mc itself was freed */
        CHECK(live_68k_blocks.count(mc) == 0 && live_68k_blocks.count(msuper) == 1);
    }

    /* 2: Exact 1024/1024 cap with already-shadowed super: MakeClass must fail cleanly,
       free native Class, id string, and 68k mc, leave num_m68kclasses and SubclassCount
       unchanged, and succeed cleanly on safe retry once one shadow slot is freed. */
    {
        reset_state();
        write_strings();
        boopsi_init(&ctx);
        ULONG mroot = m68k_class_of(&ctx, &rootclass);
        CHECK(mroot != 0 && ctx.num_shadows == 1);
        for (int i = 1; i < M68KEMU_MAX_SHADOWS; i++)
            CHECK(shadow_register(&ctx, 0x20000 + static_cast<ULONG>(i) * 8, &dummy_native[i], 10) != 0);
        CHECK(ctx.num_shadows == M68KEMU_MAX_SHADOWS);

        size_t vecs_before = live_native_vecs.size();
        size_t blocks_before = live_68k_blocks.size();
        ULONG failed_mc = call_makeclass(str_id2, 0, mroot, 32);
        CHECK(failed_mc == 0);
        CHECK(ctx.num_m68kclasses == 0);
        CHECK(live_native_classes.empty());
        CHECK(rootclass.cl_SubclassCount == 0);
        CHECK(live_native_vecs.size() == vecs_before);
        CHECK(live_68k_blocks.size() == blocks_before);
        CHECK(makeclass_calls == 1 && freeclass_calls == 1);
        CHECK(logs.size() == 1 && logs.back().find("more than 1024") != std::string::npos);

        /* Safe retry after freeing one unrelated shadow slot */
        shadow_remove(&ctx, 0x20000 + 8);
        CHECK(ctx.num_shadows == M68KEMU_MAX_SHADOWS - 1);
        ULONG retry_mc = call_makeclass(str_id2, 0, mroot, 32);
        CHECK(retry_mc != 0);
        Class *retry_cl = static_cast<Class *>(shadow_lookup(&ctx, retry_mc));
        CHECK(retry_cl != nullptr && class_rec(&ctx, retry_cl) != nullptr);
        CHECK(ctx.num_m68kclasses == 1 && live_native_classes.size() == 1 && rootclass.cl_SubclassCount == 1);
        CHECK(call_freeclass(retry_mc) == TRUE);
        CHECK(ctx.num_m68kclasses == 0 && live_native_classes.empty() && rootclass.cl_SubclassCount == 0);
        CHECK(live_native_vecs.size() == vecs_before && live_68k_blocks.size() == blocks_before);
    }

    /* 3: 1024/1024 cap with uncached native super ("gadgetclass" by name):
       m68k_class_of itself fails shadow_register without leaking a 68k stand-in or bclasses slot;
       MakeClass cleans up native Class, id, and mc; freeing 2 slots allows safe retry. */
    {
        reset_state();
        write_strings();
        boopsi_init(&ctx);
        for (int i = 0; i < M68KEMU_MAX_SHADOWS; i++)
            CHECK(shadow_register(&ctx, 0x20000 + static_cast<ULONG>(i) * 8, &dummy_native[i], 10) != 0);
        CHECK(ctx.num_shadows == M68KEMU_MAX_SHADOWS);

        ULONG failed_mc = call_makeclass(str_id3, str_gad, 0, 16);
        CHECK(failed_mc == 0);
        CHECK(ctx.num_m68kclasses == 0 && live_native_classes.empty() && gadgetclass.cl_SubclassCount == 0);
        CHECK(live_native_vecs.empty() && live_68k_blocks.empty() && ctx.bclasses[0] == 0);

        /* Free 1 slot: super stand-in succeeds in slot 1023, mc fails at 1024 -> mc/cl/id still cleaned */
        shadow_remove(&ctx, 0x20000);
        ULONG failed_mc2 = call_makeclass(str_id3, str_gad, 0, 16);
        CHECK(failed_mc2 == 0);
        CHECK(ctx.num_m68kclasses == 0 && live_native_classes.empty() && gadgetclass.cl_SubclassCount == 0);
        CHECK(live_native_vecs.empty());
        CHECK(ctx.bclasses[0] != 0 && shadow_lookup(&ctx, ctx.bclasses[0]).p == &gadgetclass);
        CHECK(live_68k_blocks.size() == 1); /* only the valid cached gadgetclass stand-in */

        /* Free 1 more slot: retry reuses cached gadgetclass stand-in and succeeds cleanly */
        shadow_remove(&ctx, 0x20000 + 8);
        ULONG ok_mc = call_makeclass(str_id3, str_gad, 0, 16);
        CHECK(ok_mc != 0 && shadow_lookup(&ctx, ok_mc).p != nullptr);
        CHECK(m68k_read32(&ctx, ok_mc + 24) == ctx.bclasses[0]);
        CHECK(ctx.num_m68kclasses == 1 && live_native_classes.size() == 1 && gadgetclass.cl_SubclassCount == 1);
        CHECK(call_freeclass(ok_mc) == TRUE);
        CHECK(ctx.num_m68kclasses == 0 && live_native_classes.empty() && gadgetclass.cl_SubclassCount == 0);
        CHECK(live_native_vecs.empty());
    }

    /* 4: room in the shadow table, but no memory for the stand-in of the native
       superclass: MakeClass refuses the class instead of giving it no superclass */
    {
        reset_state();
        write_strings();
        boopsi_init(&ctx);
        UWORD shadows_before = ctx.num_shadows;
        heap_fail_at = 2;   /* MakeClass's own block first, then m68k_class_of's */
        ULONG failed_mc = call_makeclass(str_id3, str_gad, 0, 16);
        CHECK(failed_mc == 0);
        CHECK(ctx.num_m68kclasses == 0 && live_native_classes.empty() && gadgetclass.cl_SubclassCount == 0);
        CHECK(live_native_vecs.empty() && live_68k_blocks.empty() && ctx.bclasses[0] == 0);
        CHECK(ctx.num_shadows == shadows_before);

        ULONG ok_mc = call_makeclass(str_id3, str_gad, 0, 16);
        CHECK(ok_mc != 0 && ctx.bclasses[0] != 0 && m68k_read32(&ctx, ok_mc + 24) == ctx.bclasses[0]);
        CHECK(shadow_lookup(&ctx, ctx.bclasses[0]).p == &gadgetclass);
        CHECK(call_freeclass(ok_mc) == TRUE && ctx.num_m68kclasses == 0 && live_native_classes.empty());
    }

    reset_state();
    std::printf("m68kemu makeclass shadow cap: %u checks, %u failed\n", checks, failures);
    return failures ? 1 : 0;
}
