/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    Focused host negative-control and positive regression suite for bounded
    dense-block guest-owned BOOPSI object storage (M68KEMU_GOBJ_BLOCK *
    M68KEMU_GOBJ_BLOCKS), covering growth past 512, duplicate handling, dense
    swap-remove across blocks, range/class sweeps, transient OOM refusal and
    recovery, hard-cap refusal, idempotent cleanup teardown, boundary/empty-table
    sweeps, overflow-block tag withholding, and composition with guest-memory
    OM_ADDTAIL and NextObject traversal above 512.
*/
#include <cstdarg>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <map>
#include <set>
#include <string>
#include <vector>

using ULONG = uint32_t;
using UWORD = uint16_t;
using UBYTE = uint8_t;
using IPTR = uintptr_t;
using BOOL = int;
using APTR = void *;
using CONST_STRPTR = const char *;
using WORD = int16_t;
#include "previous.inc"

#define TRUE        1
#define FALSE       0
#define TAG_DONE    0UL
#define TAG_IGNORE  1UL
#define TAG_MORE    2UL
#define TAG_SKIP    3UL
#define OM_NEW      0x101UL
#define OM_DISPOSE  0x102UL
#define OM_SET      0x103UL
#define OM_GET      0x104UL
#define OM_ADDTAIL  0x105UL
#define OM_REMOVE   0x106UL
#define OM_NOTIFY   0x107UL
#define OM_UPDATE   0x108UL
#define MEMF_ANY    0UL
#define MEMF_CLEAR  (1UL << 16)
#define M68KEMU_MAX_CLIBS 1
#define M68KEMU_MAX_BLISTS 1

#define AROS_UFH3(rt, name, a1, a2, a3) rt name(a1, a2, a3)
#define AROS_UFHA(type, name, reg) type name
#define AROS_USERFUNC_INIT
#define AROS_USERFUNC_EXIT
#define THUNK_A(n) M68KEmu_GetA(cpu, n)
#define THUNK_D(n) M68KEmu_GetD(cpu, n)

#include "gobj_constants.inc"

struct TagItem { ULONG ti_Tag; IPTR ti_Data; };
static TagItem *NextTagItem(TagItem **tp)
{
    while (*tp)
    {
        TagItem *t = *tp;
        switch (t->ti_Tag)
        {
        case TAG_DONE: *tp = nullptr; return nullptr;
        case TAG_IGNORE: *tp = t + 1; break;
        case TAG_MORE: *tp = reinterpret_cast<TagItem *>(t->ti_Data); break;
        case TAG_SKIP: *tp = t + t->ti_Data + 1; break;
        default: *tp = t + 1; return t;
        }
    }
    return nullptr;
}

struct Hook { void *h_Entry; void *h_Data; };
struct IClass { Hook cl_Dispatcher; IClass *cl_Super; const char *cl_ID; ULONG m68k; };
typedef struct IClass Class;
struct _Object { void *o_Node[2]; Class *o_Class; };
typedef struct _Object Object;
#define OCLASS(o) ((reinterpret_cast<_Object *>(o) - 1)->o_Class)
typedef struct { ULONG MethodID; } *Msg;
struct opSet { ULONG MethodID; TagItem *ops_AttrList; void *ops_GInfo; };
struct opGet { ULONG MethodID; ULONG opg_AttrID; IPTR *opg_Storage; };
struct opUpdate { ULONG MethodID; TagItem *opu_AttrList; void *opu_GInfo; ULONG opu_Flags; };
struct Window;
struct Requester;
struct Library;
struct List;

struct M68KClassRec;
struct M68KEmuContext
{
    UBYTE *mem;
    ULONG mem_size;
    BOOL low_guard;
    BOOL trace_calls;
    ULONG m68k_sysbase;
    struct { void *native; ULONG m68k; } tagorigin[8];
    UWORD num_tagorigin;
    char program_name[32];
    struct {
        ULONG m68k_addr; void *native_ptr; UWORD type;
        UBYTE saved_addr_only;
    } shadow_map[64];
    UWORD num_shadows;
    IPTR *handles;
    ULONG num_handles;
    struct { ULONG m68k; Library *native; UBYTE kind; char name[8]; } clibs[M68KEMU_MAX_CLIBS];
    struct { ULONG m68k; List *native; } blists[M68KEMU_MAX_BLISTS];
#ifdef M68KEMU_CLASS_BLOCKS
    M68KClassRec *m68kclass_more[M68KEMU_CLASS_BLOCKS - 1];
#endif
#ifdef M68KEMU_GOBJ_BLOCK
    ULONG gobjs[M68KEMU_GOBJ_BLOCK];
    ULONG *gobj_more[M68KEMU_GOBJ_BLOCKS - 1];
#else
    ULONG gobjs[M68KEMU_MAX_GOBJS];
#endif
    UWORD num_gobjs;
    BOOL tags_keep_guest;
    BOOL gobjs_full_said, gobjs_bad_said, gobjs_tag_said;
};

struct Task;
struct M68KTaskState
{
    void *cur_cpu;
    UWORD nest_depth;
    struct { ULONG m68k; Msg native; void *obj; } msgstack[16];
    UWORD msgdepth;
#include "guest_new_fields.inc"
    UWORD nstash;
};
struct M68KClassRec { struct M68KEmuContext *ctx; ULONG m68k; struct IClass *native; ULONG body; char *id; };

/* Large 68k arena to hold >8200 distinct guest objects with 12-byte headers */
static UBYTE arena[0x100000];
static M68KEmuContext ctx = {};
static M68KTaskState ts_main = {};
static M68KTaskState *the_ts = &ts_main;
static Task *FindTask(const void *) { return nullptr; }
static M68KTaskState *m68k_ts(M68KEmuContext *) { return the_ts; }
static M68KTaskState *m68k_ts_find(M68KEmuContext *, Task *) { return the_ts; }
static void m68k_low_write_trap(M68KEmuContext *, ULONG, const char *) {}
static char *m68k_to_host(M68KEmuContext *c, ULONG a) { return reinterpret_cast<char *>(c->mem + a); }
static void boopsi_init(M68KEmuContext *) {}
static void m68k_image_cache_free(M68KEmuContext *) {}
static void CloseLibrary(Library *) {}

static std::vector<std::string> logs;
static void m68k_log(M68KEmuContext *, const char *fmt, ...)
{
    char b[512]; va_list ap; va_start(ap, fmt); std::vsnprintf(b, sizeof(b), fmt, ap); va_end(ap); logs.push_back(b);
}
static void bug(const char *, ...) {}

struct AnyPtr
{
    void *p;
    explicit AnyPtr(void *q) : p(q) {}
    AnyPtr(std::nullptr_t) : p(nullptr) {}
    template <class T> operator T *() const { return static_cast<T *>(p); }
    explicit operator bool() const { return p != nullptr; }
    bool operator!() const { return !p; }
};
static AnyPtr shadow_lookup(M68KEmuContext *c, ULONG a)
{
    for (UWORD i = 0; i < c->num_shadows; i++)
        if (c->shadow_map[i].m68k_addr == a)
            return AnyPtr(c->shadow_map[i].native_ptr);
    return AnyPtr(nullptr);
}
static void add_shadow(ULONG a, void *p, UWORD type)
{
    ctx.shadow_map[ctx.num_shadows].m68k_addr = a;
    ctx.shadow_map[ctx.num_shadows].native_ptr = p;
    ctx.shadow_map[ctx.num_shadows].type = type;
    ctx.num_shadows++;
}
static void remove_shadow(ULONG a)
{
    for (UWORD i = 0; i < ctx.num_shadows; i++)
        if (ctx.shadow_map[i].m68k_addr == a) { ctx.shadow_map[i] = ctx.shadow_map[--ctx.num_shadows]; return; }
}

static std::vector<M68KClassRec> recs;
static M68KClassRec *class_rec(M68KEmuContext *, Class *cl)
{
    for (auto &r : recs)
        if (r.native == cl)
            return &r;
    return nullptr;
}
static ULONG m68k_class_of(M68KEmuContext *, Class *cl) { return cl ? cl->m68k : 0; }
static ULONG m68k_object_of(M68KEmuContext *, Object *) { return 0; }
static IPTR do_method(M68KEmuContext *, ULONG, Object *, ULONG, Window *, Requester *, BOOL) { return 0; }
static IPTR CoerceMethodA(Class *, APTR, Msg) { return 0; }
static IPTR CoerceMethod(Class *, APTR, ULONG) { return 0; }
static IPTR DoSuperMethodA(Class *, Object *, Msg) { return 0; }
static void DisposeObject(Object *) {}
static IPTR SetAttrsA(Object *, TagItem *) { return 0; }
static ULONG get_attr(M68KEmuContext *, ULONG, Object *, ULONG, ULONG) { return 0; }
static void keep_discard(M68KEmuContext *, UWORD) {}
static void keep_adopt(M68KEmuContext *, UWORD, ULONG) {}
static void sync_gadget(M68KEmuContext *, ULONG, Object *) {}
static void forget_object(M68KEmuContext *, ULONG mo) { remove_shadow(mo); }

static unsigned block_allocs = 0, block_frees = 0, fail_next_alloc = 0;
static std::set<void *> tracked_blocks;
static AnyPtr AllocVec(size_t size, ULONG flags)
{
    if (fail_next_alloc) { --fail_next_alloc; return AnyPtr(nullptr); }
    void *p = std::malloc(size);
    if (p && (flags & MEMF_CLEAR))
        std::memset(p, 0, size);
    if (p)
    {
        ++block_allocs;
        tracked_blocks.insert(p);
    }
    return AnyPtr(p);
}
static void FreeVec(void *p)
{
    if (!p)
        return;
    if (tracked_blocks.erase(p))
        ++block_frees;
    std::free(p);
}

/* This fixture supplies no projected bitmaps. */
static void native_bitmap_tags(M68KEmuContext *, TagItem *) {}
static void native_hook_tags(M68KEmuContext *, TagItem *, BOOL) {}
static TagItem *tags_in(M68KEmuContext *c, ULONG mtags, ULONG)
{
    /* Use calloc directly so block_allocs counts only gobj_more blocks */
    auto *t = static_cast<TagItem *>(std::calloc(1, sizeof(TagItem)));
    if (t)
    {
        t[0].ti_Tag = TAG_DONE;
        c->tagorigin[c->num_tagorigin & 7].native = t;
        c->tagorigin[c->num_tagorigin & 7].m68k = mtags;
        c->num_tagorigin++;
    }
    return t;
}

static ULONG heap_top = 0x10000;
static ULONG M68KEmu_HeapAlloc(M68KEmuContext *, ULONG size, ULONG)
{
    ULONG a = heap_top;
    heap_top += (size + 7) & ~7u;
    if (heap_top > 0x18000)
        heap_top = 0x10000; /* recycle scratch 16/32-byte messages */
    return a;
}
static void M68KEmu_HeapFree(M68KEmuContext *, ULONG, ULONG) {}

static std::map<ULONG, std::function<ULONG(const ULONG *)>> dispatchers;
static ULONG M68KEmu_Call68k(M68KEmuContext *, void *, ULONG entry, const ULONG regs[15])
{
    the_ts->nest_depth++;
    ULONG d0 = dispatchers.count(entry) ? dispatchers[entry](regs) : 0;
    the_ts->nest_depth--;
    return d0;
}

struct FakeCpu { ULONG d[8], a[8]; };
static ULONG M68KEmu_GetD(void *cpu, int n) { return static_cast<FakeCpu *>(cpu)->d[n]; }
static ULONG M68KEmu_GetA(void *cpu, int n) { return static_cast<FakeCpu *>(cpu)->a[n]; }

static IPTR m68k_class_hook(struct Hook *h, Object *o, Msg msg);
typedef const char *ClassID;
static Class *FindClass(ClassID) { return nullptr; }
static Object *NewObjectA(Class *cl, unsigned char *, TagItem *t)
{
    if (!cl || !class_rec(nullptr, cl))
        return nullptr;
    opSet m = { OM_NEW, t, nullptr };
    return reinterpret_cast<Object *>(
        m68k_class_hook(&cl->cl_Dispatcher, reinterpret_cast<Object *>(cl), reinterpret_cast<Msg>(&m)));
}

#undef NULL
#define NULL nullptr
#include "intern.inc"
/* This fixture sends no drawing methods or GadgetInfo. */
static BOOL method_out(M68KEmuContext *, ULONG, Msg, struct MethodShadows *) { return TRUE; }
static void method_done(M68KEmuContext *, const struct MethodShadows *) {}
/* No window.class objects in this fixture. */
struct WindowClose { int unused; };
static IPTR window_close_method(M68KEmuContext *, ULONG, APTR, ULONG, Class *, WindowClose *) { return TRUE; }
static BOOL window_close_finish(M68KEmuContext *, const WindowClose *) { return TRUE; }
static BOOL window_super_ready(M68KEmuContext *, ULONG, APTR, ULONG, Class *, WindowClose *) { return TRUE; }
static void window_super_finish(M68KEmuContext *, ULONG, APTR, ULONG, const WindowClose *) {}
static BOOL window_dispose_refused(const M68KTaskState *, APTR) { return FALSE; }
#include "boopsi.inc"

static unsigned checks = 0, failures = 0;
#define CHECK(cond) do { ++checks; if (!(cond)) { \
    ++failures; std::fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #cond); } } while (0)

static void w32(ULONG a, ULONG v)
{
    arena[a] = static_cast<UBYTE>(v >> 24);
    arena[a + 1] = static_cast<UBYTE>(v >> 16);
    arena[a + 2] = static_cast<UBYTE>(v >> 8);
    arena[a + 3] = static_cast<UBYTE>(v);
}

static ULONG r32(ULONG a)
{
    return (ULONG(arena[a]) << 24) | (ULONG(arena[a + 1]) << 16) |
           (ULONG(arena[a + 2]) << 8) | ULONG(arena[a + 3]);
}

static void init_minlist(ULONG ml)
{
    w32(ml + 0, ml + 4);
    w32(ml + 4, 0);
    w32(ml + 8, ml + 0);
}

static IPTR call_newobject(ULONG mc, ULONG tags = 0x2000)
{
    FakeCpu c = {};
    c.a[0] = mc;
    c.a[2] = tags;
    return m68k_NewObjectA(&ctx, &c);
}

static IPTR call_dispose(ULONG mo)
{
    FakeCpu c = {};
    c.a[0] = mo;
    return m68k_DisposeObject(&ctx, &c);
}

static IPTR call_getattr(ULONG attr, ULONG mo, ULONG st)
{
    FakeCpu c = {};
    c.d[0] = attr;
    c.a[0] = mo;
    c.a[1] = st;
    return m68k_GetAttr(&ctx, &c);
}

static IPTR call_boopsi_dispatch(ULONG a0_cls, ULONG a1_mmsg, ULONG a2_obj)
{
    FakeCpu c = {};
    c.a[0] = a0_cls;
    c.a[1] = a1_mmsg;
    c.a[2] = a2_obj;
    return thunk_boopsi_dispatch(&ctx, &c);
}

static ULONG call_nextobject(ULONG pp)
{
    FakeCpu c = {};
    c.a[0] = pp;
    return static_cast<ULONG>(m68k_NextObject(&ctx, &c));
}

static void reset_ctx()
{
    m68k_boopsi_cleanup(&ctx);
    std::memset(&ctx, 0, sizeof(ctx));
    std::memset(&ts_main, 0, sizeof(ts_main));
    ctx.mem = arena;
    ctx.mem_size = sizeof(arena);
    ctx.m68k_sysbase = 0x4;
    std::snprintf(ctx.program_name, sizeof(ctx.program_name), "%s", "GobjCapTest");
    recs.clear();
    logs.clear();
    block_allocs = 0;
    block_frees = 0;
    fail_next_alloc = 0;
    tracked_blocks.clear();
}

static Class *make_guest_class(ULONG mc, Class *super, ULONG entry)
{
    Class *cl = new Class{ { nullptr, nullptr }, super, nullptr, mc };
    recs.push_back({ &ctx, mc, cl, 0, nullptr });
    w32(mc + CL_ENTRY, entry);
    add_shadow(mc, cl, SHADOW_BCLASS);
    return cl;
}

int main()
{
    static Class rootclass = { { nullptr, nullptr }, nullptr, "rootclass", 0x0d00 };
    std::vector<Class *> allocated_classes;

    auto setup_classes = [&](int &disposes_a, int &disposes_b, ULONG &next_addr) {
        reset_ctx();
        add_shadow(0x0d00, &rootclass, SHADOW_BCLASS);
        recs.reserve(8);
        allocated_classes.push_back(make_guest_class(0x0e00, &rootclass, 0x3000));
        allocated_classes.push_back(make_guest_class(0x0e40, &rootclass, 0x3100));
        allocated_classes.push_back(make_guest_class(0x0e80, &rootclass, 0x3200));
        for (auto &r : recs)
            r.native->cl_Dispatcher.h_Data = &r;
        w32(0x2000, TAG_DONE);
        auto make_disp = [&](ULONG mc, int &disp_cnt) {
            return [&, mc](const ULONG *r) -> ULONG {
                ULONG id = r32(r[9]);
                if (id == OM_NEW)
                {
                    ULONG mo = next_addr;
                    next_addr += 0x40;
                    std::memset(arena + mo - O_HEADER, 0, 0x30);
                    w32(mo - 4, mc);
                    return mo;
                }
                if (id == OM_DISPOSE) { disp_cnt++; return 0; }
                if (id == OM_GET) { w32(r32(r[9] + 8), r[10] + 0x20); return 1; }
                return 0;
            };
        };
        dispatchers[0x3000] = make_disp(0x0e00, disposes_a);
        dispatchers[0x3100] = make_disp(0x0e40, disposes_b);
    };

    /* 1: Crossing 512 boundary (negative control on fixed-512 baseline, positive on blocked table):
       allocate 1600 live guest objects across 4 blocks (0..511 inline, 512..1023, 1024..1535, 1536..1599). */
    {
        int da = 0, db = 0;
        ULONG next_addr = 0x20000;
        setup_classes(da, db, next_addr);

        std::vector<ULONG> objs;
        objs.reserve(1600);
        for (int i = 0; i < 512; i++)
        {
            ULONG mo = static_cast<ULONG>(call_newobject(0x0e00));
            objs.push_back(mo);
        }
        CHECK(ctx.num_gobjs == 512 && block_allocs == 0 && logs.empty());
        for (int i = 512; i < 1600; i++)
        {
            ULONG mo = static_cast<ULONG>(call_newobject(i < 1100 ? 0x0e00 : 0x0e40));
            objs.push_back(mo);
        }
        CHECK(ctx.num_gobjs == 1600 && block_allocs == 3 && logs.empty() && da == 0 && db == 0);
        bool all_live = true;
        for (ULONG mo : objs)
            all_live = all_live && (mo != 0 && guest_owned(&ctx, mo));
        CHECK(all_live);
        CHECK(!guest_owned(&ctx, 0x1f000) && !guest_owned(&ctx, 0));

        /* 2: Duplicate handling across blocks (block 0, block 1, block 3): never duplicates or grows */
        UWORD before_n = ctx.num_gobjs;
        unsigned before_a = block_allocs;
        CHECK(guest_own(&ctx, objs[0]) == TRUE);
        CHECK(guest_own(&ctx, objs[512]) == TRUE);
        CHECK(guest_own(&ctx, objs[1599]) == TRUE);
        CHECK(guest_own(&ctx, 0) == FALSE);
        CHECK(ctx.num_gobjs == before_n && block_allocs == before_a);

        /* 3: Dispose across blocks (swap-with-last from block 3 into block 0) + double-dispose no-op */
        ULONG target0 = objs[5], tail = objs[1599];
        call_dispose(target0);
        CHECK(ctx.num_gobjs == 1599 && !guest_owned(&ctx, target0) && guest_owned(&ctx, tail) && da == 1);
        call_dispose(target0);
        CHECK(ctx.num_gobjs == 1599 && da == 1);

        /* 4: Range sweep (M68KEmu_GuestObjectsFreed) hitting consecutive entries including swapped-in tail */
        ULONG r_start = objs[1590] - O_HEADER;
        ULONG r_end = objs[1599]; /* includes objs[1590..1598] + tail already moved into slot 5 */
        M68KEmu_GuestObjectsFreed(&ctx, r_start, r_end);
        bool range_gone = true;
        for (int i = 1590; i <= 1599; i++)
            range_gone = range_gone && !guest_owned(&ctx, objs[i]);
        CHECK(range_gone && ctx.num_gobjs == 1589);
        CHECK(guest_owned(&ctx, objs[1589]) && guest_owned(&ctx, objs[0]));

        /* 5: Class sweep (guest_class_gone) removes all 0x0e40 entries (1100..1589 = 490) across blocks */
        guest_class_gone(&ctx, 0x0e40);
        CHECK(ctx.num_gobjs == 1099);
        bool only_a = true;
        for (int i = 0; i < 1100; i++)
            if (i != 5)
                only_a = only_a && guest_owned(&ctx, objs[i]);
        for (int i = 1100; i < 1600; i++)
            only_a = only_a && !guest_owned(&ctx, objs[i]);
        CHECK(only_a);

        /* 6: Shrink below 512, then regrow past 512: reuses kept overflow block (no new AllocVec) */
        for (int i = 0; i < 700; i++)
            if (i != 5)
                call_dispose(objs[i]);
        CHECK(ctx.num_gobjs == 400);
        for (int i = 0; i < 200; i++)
            CHECK(call_newobject(0x0e00) != 0);
        CHECK(ctx.num_gobjs == 600 && block_allocs == 3);

        /* 7: Context teardown frees all 3 overflow blocks cleanly and is idempotent */
        m68k_boopsi_cleanup(&ctx);
        CHECK(block_frees == 3 && ctx.num_gobjs == 0);
        m68k_boopsi_cleanup(&ctx);
        CHECK(block_frees == 3 && ctx.num_gobjs == 0);
    }

#ifdef M68KEMU_GOBJ_BLOCK
    /* 8: Transient AllocVec OOM at 512 -> 513: fails safely, disposes 513th, keeps 512 live, then recovers */
    {
        int da = 0, db = 0;
        ULONG next_addr = 0x20000;
        setup_classes(da, db, next_addr);

        std::vector<ULONG> first512;
        for (int i = 0; i < M68KEMU_GOBJ_BLOCK; i++)
            first512.push_back(static_cast<ULONG>(call_newobject(0x0e00)));
        CHECK(ctx.num_gobjs == M68KEMU_GOBJ_BLOCK && block_allocs == 0);

        fail_next_alloc = 1;
        CHECK(call_newobject(0x0e00) == 0);
        CHECK(ctx.num_gobjs == M68KEMU_GOBJ_BLOCK && ctx.gobj_more[0] == nullptr && da == 1);
        CHECK(logs.size() == 1 && logs.back().find("further ones refused") != std::string::npos);

        /* Existing 512 remain intact; once memory returns, 513th succeeds */
        bool intact = true;
        for (ULONG mo : first512)
            intact = intact && guest_owned(&ctx, mo);
        CHECK(intact);
        ULONG mo513 = static_cast<ULONG>(call_newobject(0x0e00));
        CHECK(mo513 != 0 && guest_owned(&ctx, mo513) && ctx.num_gobjs == M68KEMU_GOBJ_BLOCK + 1 && block_allocs == 1);

        m68k_boopsi_cleanup(&ctx);
        CHECK(block_frees == 1 && ctx.num_gobjs == 0);
    }

    /* 9: Hard capacity cap (M68KEMU_MAX_GOBJS = 8192): fills all 16 blocks, refuses 8193rd once */
    {
        int da = 0, db = 0;
        ULONG next_addr = 0x20000;
        setup_classes(da, db, next_addr);

        for (int i = 0; i < M68KEMU_MAX_GOBJS; i++)
        {
            ULONG mo = 0x20000 + static_cast<ULONG>(i) * 16;
            w32(mo - 4, 0x0e00);
            if (!guest_own(&ctx, mo))
            {
                CHECK(false);
                break;
            }
        }
        CHECK(ctx.num_gobjs == M68KEMU_MAX_GOBJS && block_allocs == M68KEMU_GOBJ_BLOCKS - 1 && logs.empty());
        CHECK(guest_owned(&ctx, 0x20000) && guest_owned(&ctx, 0x20000 + (M68KEMU_MAX_GOBJS - 1) * 16));

        /* 8193rd via NewObjectA: refused, logged once with M68KEMU_MAX_GOBJS, disposed cleanly */
        next_addr = 0xe0000;
        CHECK(call_newobject(0x0e00) == 0 && ctx.num_gobjs == M68KEMU_MAX_GOBJS && da == 1);
        CHECK(logs.size() == 1 && logs.back().find("more than 8192") != std::string::npos);
        CHECK(call_newobject(0x0e00) == 0 && logs.size() == 1 && da == 2);

        m68k_boopsi_cleanup(&ctx);
        CHECK(block_frees == M68KEMU_GOBJ_BLOCKS - 1 && ctx.num_gobjs == 0);
    }

    /* 10: Composition with guest-memory OM_ADDTAIL and NextObject above the 512 threshold:
       create 600 owned children, then construct a Group subclass whose OM_NEW links 6 block-1
       children via rootclass OM_ADDTAIL (boopsi -30) onto its embedded MinList and walks all 6
       children via NextObject(). */
    {
        int da = 0, db = 0;
        ULONG next_addr = 0x20000;
        setup_classes(da, db, next_addr);

        std::vector<ULONG> kids;
        for (int i = 0; i < 600; i++)
            kids.push_back(static_cast<ULONG>(call_newobject(0x0e00)));
        CHECK(ctx.num_gobjs == 600 && block_allocs == 1);

        const ULONG mmsg_add = 0x2400, pp_iter = 0x2424;
        dispatchers[0x3200] = [&](const ULONG *r) -> ULONG {
            ULONG id = r32(r[9]);
            if (id == OM_NEW)
            {
                ULONG mo = next_addr;
                next_addr += 0x80;
                std::memset(arena + mo - O_HEADER, 0, 0x60);
                w32(mo - 4, 0x0e80);
                ULONG ml = mo + 0x20;
                init_minlist(ml);
                w32(mmsg_add, OM_ADDTAIL);
                w32(mmsg_add + 4, ml);
                for (int k = 0; k < 6; k++)
                    if (call_boopsi_dispatch(0x0d00, mmsg_add, kids[550 + k]) != TRUE)
                        return 0;
                w32(pp_iter, r32(ml));
                for (int k = 0; k < 6; k++)
                    if (call_nextobject(pp_iter) != kids[550 + k])
                        return 0;
                if (call_nextobject(pp_iter) != 0)
                    return 0;
                return mo;
            }
            return 0;
        };

        ULONG grp = static_cast<ULONG>(call_newobject(0x0e80));
        CHECK(grp != 0 && guest_owned(&ctx, grp) && ctx.num_gobjs == 601);
        m68k_boopsi_cleanup(&ctx);
        CHECK(block_frees == 1 && ctx.num_gobjs == 0);
    }

    /* 11: Duplicate guest_own at OOM-blocked 512 boundary and exact 8192 hard cap:
       must return TRUE without calling AllocVec, growing num_gobjs, or logging. */
    {
        int da = 0, db = 0;
        ULONG next_addr = 0x20000;
        setup_classes(da, db, next_addr);

        std::vector<ULONG> first512;
        first512.reserve(M68KEMU_GOBJ_BLOCK);
        for (int i = 0; i < M68KEMU_GOBJ_BLOCK; i++)
            first512.push_back(static_cast<ULONG>(call_newobject(0x0e00)));
        fail_next_alloc = 1;
        CHECK(guest_own(&ctx, first512[0]) == TRUE && guest_own(&ctx, first512[M68KEMU_GOBJ_BLOCK - 1]) == TRUE);
        CHECK(ctx.num_gobjs == M68KEMU_GOBJ_BLOCK && block_allocs == 0 && fail_next_alloc == 1 &&
              !ctx.gobjs_full_said && logs.empty());
        fail_next_alloc = 0;

        setup_classes(da, db, next_addr);
        for (int i = 0; i < M68KEMU_MAX_GOBJS; i++)
        {
            ULONG mo = 0x20000 + static_cast<ULONG>(i) * 16;
            w32(mo - 4, 0x0e00);
            guest_own(&ctx, mo);
        }
        ULONG mo_first = 0x20000;
        ULONG mo_last = 0x20000 + static_cast<ULONG>(M68KEMU_MAX_GOBJS - 1) * 16;
        CHECK(guest_own(&ctx, mo_first) == TRUE && guest_own(&ctx, mo_last) == TRUE);
        CHECK(ctx.num_gobjs == M68KEMU_MAX_GOBJS && !ctx.gobjs_full_said && logs.empty());
        m68k_boopsi_cleanup(&ctx);
        CHECK(block_frees == M68KEMU_GOBJ_BLOCKS - 1 && ctx.num_gobjs == 0);
    }

    /* 12: OOM log message specificity, 2nd consecutive OOM suppression, and block-2 OOM (1024 -> 1025) */
    {
        int da = 0, db = 0;
        ULONG next_addr = 0x20000;
        setup_classes(da, db, next_addr);

        for (int i = 0; i < M68KEMU_GOBJ_BLOCK; i++)
            call_newobject(0x0e00);
        fail_next_alloc = 2;
        CHECK(call_newobject(0x0e00) == 0 && da == 1 && ctx.num_gobjs == M68KEMU_GOBJ_BLOCK && ctx.gobj_more[0] == nullptr);
        CHECK(logs.size() == 1 && logs.back().find("no memory for more than 512") != std::string::npos);
        CHECK(call_newobject(0x0e00) == 0 && da == 2 && logs.size() == 1 && ctx.gobj_more[0] == nullptr);

        for (int i = 0; i < M68KEMU_GOBJ_BLOCK; i++)
            call_newobject(0x0e00);
        CHECK(ctx.num_gobjs == 2 * M68KEMU_GOBJ_BLOCK && block_allocs == 1 &&
              ctx.gobj_more[0] != nullptr && ctx.gobj_more[1] == nullptr);
        fail_next_alloc = 1;
        CHECK(call_newobject(0x0e00) == 0 && da == 3 && ctx.num_gobjs == 2 * M68KEMU_GOBJ_BLOCK &&
              ctx.gobj_more[1] == nullptr && logs.size() == 1);
        m68k_boopsi_cleanup(&ctx);
        CHECK(block_frees == 1 && ctx.num_gobjs == 0 && ctx.gobj_more[0] == nullptr && ctx.gobj_more[1] == nullptr);
    }

    /* 13: Self-swap tail removal (i == num_gobjs - 1), cross-boundary drain (513 -> 512 -> 0),
       empty-table no-ops, and full multi-block range/class sweeps draining num_gobjs to 0 */
    {
        int da = 0, db = 0;
        ULONG next_addr = 0x20000;
        setup_classes(da, db, next_addr);

        guest_disown(&ctx, 0);
        guest_disown(&ctx, 0x20000);
        M68KEmu_GuestObjectsFreed(&ctx, 0x20000, 0x30000);
        guest_class_gone(&ctx, 0x0e00);
        CHECK(ctx.num_gobjs == 0 && !guest_owned(&ctx, 0x20000));

        std::vector<ULONG> objs;
        objs.reserve(M68KEMU_GOBJ_BLOCK + 1);
        for (int i = 0; i < M68KEMU_GOBJ_BLOCK + 1; i++)
            objs.push_back(static_cast<ULONG>(call_newobject(0x0e00)));
        guest_disown(&ctx, objs[M68KEMU_GOBJ_BLOCK]);
        CHECK(ctx.num_gobjs == M68KEMU_GOBJ_BLOCK && !guest_owned(&ctx, objs[M68KEMU_GOBJ_BLOCK]) &&
              guest_owned(&ctx, objs[M68KEMU_GOBJ_BLOCK - 1]));
        guest_disown(&ctx, objs[M68KEMU_GOBJ_BLOCK - 1]);
        CHECK(ctx.num_gobjs == M68KEMU_GOBJ_BLOCK - 1 && !guest_owned(&ctx, objs[M68KEMU_GOBJ_BLOCK - 1]) &&
              guest_owned(&ctx, objs[M68KEMU_GOBJ_BLOCK - 2]));
        for (int i = M68KEMU_GOBJ_BLOCK - 2; i >= 0; i--)
            guest_disown(&ctx, objs[i]);
        CHECK(ctx.num_gobjs == 0 && !guest_owned(&ctx, objs[0]));

        std::vector<ULONG> objs2;
        objs2.reserve(600);
        for (int i = 0; i < 600; i++)
            objs2.push_back(static_cast<ULONG>(call_newobject(0x0e00)));
        M68KEmu_GuestObjectsFreed(&ctx, objs2[0] - O_HEADER, objs2[599]);
        CHECK(ctx.num_gobjs == 0 && !guest_owned(&ctx, objs2[0]) && !guest_owned(&ctx, objs2[599]));

        std::vector<ULONG> objs3;
        objs3.reserve(600);
        for (int i = 0; i < 600; i++)
            objs3.push_back(static_cast<ULONG>(call_newobject(0x0e00)));
        guest_class_gone(&ctx, 0x0e00);
        CHECK(ctx.num_gobjs == 0 && !guest_owned(&ctx, objs3[0]) && !guest_owned(&ctx, objs3[599]));

        m68k_boopsi_cleanup(&ctx);
        CHECK(block_allocs == 1 && block_frees == 1 && ctx.num_gobjs == 0);
    }

    /* 14: Post-cleanup isolation: unzeroed inline gobjs[] entries are unreachable after m68k_boopsi_cleanup */
    {
        int da = 0, db = 0;
        ULONG next_addr = 0x20000;
        setup_classes(da, db, next_addr);

        std::vector<ULONG> objs;
        objs.reserve(600);
        for (int i = 0; i < 600; i++)
            objs.push_back(static_cast<ULONG>(call_newobject(0x0e00)));
        ULONG k0 = objs[0], k1 = objs[550];
        CHECK(ctx.num_gobjs == 600 && guest_owned(&ctx, k0) && guest_owned(&ctx, k1));
        m68k_boopsi_cleanup(&ctx);
        CHECK(ctx.num_gobjs == 0 && ctx.gobj_more[0] == nullptr && ctx.gobjs[0] == k0);
        CHECK(!guest_owned(&ctx, k0) && !guest_owned(&ctx, k1));
        guest_disown(&ctx, k0);
        CHECK(ctx.num_gobjs == 0 && block_frees == 1);
    }

    /* 15: Overflow-block (i >= 512) M68KEmu_GuestValue withholding for native tag translation */
    {
        int da = 0, db = 0;
        ULONG next_addr = 0x20000;
        setup_classes(da, db, next_addr);

        std::vector<ULONG> objs;
        objs.reserve(600);
        for (int i = 0; i < 600; i++)
            objs.push_back(static_cast<ULONG>(call_newobject(0x0e00)));
        ULONG k_hi = objs[550];
        const IPTR host_hi = reinterpret_cast<IPTR>(ctx.mem + k_hi);
        const IPTR host_other = reinterpret_cast<IPTR>(ctx.mem + 0x1f000);
        ctx.tags_keep_guest = FALSE;
        CHECK(M68KEmu_GuestValue(&ctx, k_hi, host_hi) == 0 && ctx.gobjs_tag_said && logs.size() == 1);
        CHECK(M68KEmu_GuestValue(&ctx, 0x1f000, host_other) == host_other);
        ctx.tags_keep_guest = TRUE;
        CHECK(M68KEmu_GuestValue(&ctx, k_hi, host_hi) == host_hi);
        ctx.tags_keep_guest = FALSE;
        m68k_boopsi_cleanup(&ctx);
        CHECK(block_frees == 1 && ctx.num_gobjs == 0);
    }
#endif

    for (Class *c : allocated_classes)
        delete c;
    std::printf("m68kemu boopsi gobj capacity: %u checks, %u failed\n", checks, failures);
    return failures ? 1 : 0;
}
