/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    Focused host regression and negative control for thunk_boopsi_dispatch
    (boopsi pseudo-library LVO -30) handling OM_ADDTAIL / OM_REMOVE on
    guest-made BOOPSI objects targeting native rootclass, wired through
    production m68k_NewObjectA, m68k_class_hook, thunk_boopsi_dispatch,
    and m68k_NextObject from rom/m68kemu/m68kemu_boopsi.c.
*/
#include <cstdarg>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <map>
#include <string>
#include <vector>

using ULONG = uint32_t;
using UWORD = uint16_t;
using UBYTE = uint8_t;
using IPTR = uintptr_t;
using BOOL = int;
using APTR = void *;
using CONST_STRPTR = const char *;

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
#define M68KEMU_GOBJ_BLOCK  64
#define M68KEMU_GOBJ_BLOCKS 2
#define M68KEMU_MAX_GOBJS   (M68KEMU_GOBJ_BLOCK * M68KEMU_GOBJ_BLOCKS)
#define MEMF_ANY   0UL
#define MEMF_CLEAR (1UL << 16)

#define AROS_UFH3(rt, name, a1, a2, a3) rt name(a1, a2, a3)
#define AROS_UFHA(type, name, reg) type name
#define AROS_USERFUNC_INIT
#define AROS_USERFUNC_EXIT
#define THUNK_A(n) M68KEmu_GetA(cpu, n)
#define THUNK_D(n) M68KEmu_GetD(cpu, n)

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
typedef struct { ULONG MethodID; } *Msg;
struct opSet { ULONG MethodID; TagItem *ops_AttrList; void *ops_GInfo; };
struct opGet { ULONG MethodID; ULONG opg_AttrID; IPTR *opg_Storage; };
struct opUpdate { ULONG MethodID; TagItem *opu_AttrList; void *opu_GInfo; ULONG opu_Flags; };
struct Window;
struct Requester;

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
    struct { ULONG m68k_addr; void *native_ptr; UWORD type; } shadow_map[64];
    UWORD num_shadows;
    IPTR *handles;
    ULONG num_handles;
    BOOL tags_keep_guest;
    ULONG gobjs[M68KEMU_GOBJ_BLOCK];
    ULONG *gobj_more[M68KEMU_GOBJ_BLOCKS - 1];
    UWORD num_gobjs;
    BOOL gobjs_full_said, gobjs_bad_said, gobjs_tag_said;
};
struct Task;
struct M68KTaskState
{
    void *cur_cpu;
    UWORD nest_depth;
    struct { ULONG m68k; Msg native; void *obj; } msgstack[16];
    UWORD msgdepth;
    APTR gnew_class;
    UWORD gnew_depth;
    ULONG gnew;
    UWORD nstash;
};
struct M68KClassRec { struct M68KEmuContext *ctx; ULONG m68k; struct IClass *native; ULONG body; char *id; };

static UBYTE arena[0x40000];
static M68KEmuContext ctx = { arena, sizeof(arena), 0, 0, 0x4, {}, 0, "HostTest", {}, 0, nullptr, 0, 0, {}, {}, 0, 0, 0, 0 };
static M68KTaskState ts_main;
static M68KTaskState *the_ts = &ts_main;
static Task *FindTask(const void *) { return nullptr; }
static M68KTaskState *m68k_ts(M68KEmuContext *) { return the_ts; }
static M68KTaskState *m68k_ts_find(M68KEmuContext *, Task *) { return the_ts; }
static int low_write_traps = 0;
static void m68k_low_write_trap(M68KEmuContext *, ULONG, const char *) { low_write_traps++; }
static char *m68k_to_host(M68KEmuContext *c, ULONG a) { return reinterpret_cast<char *>(c->mem + a); }
static void boopsi_init(M68KEmuContext *) {}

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
static std::map<void *, ULONG> standins;
static ULONG m68k_object_of(M68KEmuContext *, Object *o) { auto i = standins.find(o); return i == standins.end() ? 0 : i->second; }

static int do_method_calls = 0;
static ULONG last_do_method_mo = 0, last_do_method_id = 0;
static IPTR do_method(M68KEmuContext *c, ULONG mo, Object *, ULONG mmsg, Window *, Requester *, BOOL)
{
    do_method_calls++;
    last_do_method_mo = mo;
    last_do_method_id = (ULONG(c->mem[mmsg]) << 24) | (ULONG(c->mem[mmsg + 1]) << 16) |
                        (ULONG(c->mem[mmsg + 2]) << 8) | ULONG(c->mem[mmsg + 3]);
    return 0x4242;
}

static IPTR CoerceMethodA(Class *, APTR, Msg) { return 0; }
static IPTR CoerceMethod(Class *, APTR, ULONG) { return 0; }
static IPTR DoSuperMethodA(Class *, Object *, Msg) { return 0; }
static void DisposeObject(Object *) {}
static void keep_discard(M68KEmuContext *, UWORD) {}
static void keep_adopt(M68KEmuContext *, UWORD, ULONG) {}
static void sync_gadget(M68KEmuContext *, ULONG, Object *) {}
static void forget_object(M68KEmuContext *, ULONG mo) { remove_shadow(mo); }
static TagItem *tags_in(M68KEmuContext *c, ULONG mtags, ULONG)
{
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
static AnyPtr AllocVec(size_t n, ULONG) { return AnyPtr(std::calloc(1, n)); }
static void FreeVec(void *p) { std::free(p); }

static ULONG heap_top = 0x9000;
static ULONG M68KEmu_HeapAlloc(M68KEmuContext *, ULONG size, ULONG)
{
    ULONG a = heap_top;
    heap_top += (size + 7) & ~7u;
    return a;
}
static std::vector<ULONG> freed_blocks;
static void M68KEmu_HeapFree(M68KEmuContext *, ULONG addr, ULONG)
{
    freed_blocks.push_back(addr);
}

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
#include "boopsi.inc"

static unsigned checks = 0;
static unsigned failures = 0;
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

static IPTR call_boopsi_dispatch(ULONG a0_cls, ULONG a1_mmsg, ULONG a2_obj)
{
    FakeCpu c = {};
    c.a[0] = a0_cls;
    c.a[1] = a1_mmsg;
    c.a[2] = a2_obj;
    return thunk_boopsi_dispatch(&ctx, &c);
}

static IPTR call_newobject(ULONG mc, ULONG tags)
{
    FakeCpu c = {};
    c.a[0] = mc;
    c.a[2] = tags;
    return m68k_NewObjectA(&ctx, &c);
}

static ULONG call_nextobject(ULONG pp_addr)
{
    FakeCpu c = {};
    c.a[0] = pp_addr;
    return static_cast<ULONG>(m68k_NextObject(&ctx, &c));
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
    /* Native rootclass stand-in (mc = 0x0d00) and a non-root native class (mc = 0x0d40) */
    static Class rootclass = { { nullptr, nullptr }, nullptr, "rootclass", 0x0d00 };
    static Class gadgetclass = { { nullptr, nullptr }, &rootclass, "gadgetclass", 0x0d40 };
    add_shadow(0x0d00, &rootclass, SHADOW_BCLASS);
    add_shadow(0x0d40, &gadgetclass, SHADOW_BCLASS);

    /* 68k class hierarchy: ChildClass, GroupSubclass, FreedClass, NestedGroupClass rooted at native rootclass */
    recs.reserve(8);
    Class *child_cl = make_guest_class(0x0e00, &rootclass, 0x10000);
    Class *group_cl = make_guest_class(0x0e40, &rootclass, 0x10100);
    Class *freed_cl = make_guest_class(0x0e80, &rootclass, 0x10200);
    Class *nested_cl = make_guest_class(0x0ec0, &rootclass, 0x10300);
    for (auto &r : recs)
        r.native->cl_Dispatcher.h_Data = &r;
    (void)child_cl;
    (void)group_cl;
    (void)freed_cl;
    (void)nested_cl;

    ULONG next_obj = 0x18000;
    auto alloc_guest_obj = [&](ULONG mc) {
        ULONG mo = next_obj;
        next_obj += 0x100;
        std::memset(arena + mo - O_HEADER, 0, 0x80);
        w32(mo - 4, mc);
        return mo;
    };

    /* ChildClass OM_NEW allocates guest-made object in 68k memory (no native rootclass allocation) */
    dispatchers[0x10000] = [&](const ULONG *r) -> ULONG {
        if (r32(r[9]) == OM_NEW)
            return alloc_guest_obj(0x0e00);
        return 0;
    };

    /* GroupSubclass OM_NEW: creates a guest-made Group object with embedded 68k MinList at mo+0x20,
       links two pre-created guest children (passed via tags at 0x2000) via OM_ADDTAIL -> rootclass
       (boopsi -30), then verifies both children via NextObject(). Fails (returns 0) if linking fails. */
    const ULONG mtags_group = 0x2000;
    const ULONG mmsg_addtail = 0x2400;
    const ULONG mmsg_remove = 0x2420;
    const ULONG pp_iter = 0x2440;
    ULONG group_list_addr = 0;

    dispatchers[0x10100] = [&](const ULONG *r) -> ULONG {
        if (r32(r[9]) != OM_NEW)
            return 0;
        ULONG tags = r32(r[9] + 4);
        ULONG c1 = r32(tags + 4);
        ULONG c2 = r32(tags + 12);
        ULONG grp = alloc_guest_obj(0x0e40);
        ULONG ml = grp + 0x20;
        group_list_addr = ml;
        init_minlist(ml);

        w32(mmsg_addtail, OM_ADDTAIL);
        w32(mmsg_addtail + 4, ml);
        IPTR r1 = call_boopsi_dispatch(0x0d00, mmsg_addtail, c1);
        IPTR r2 = call_boopsi_dispatch(0x0d00, mmsg_addtail, c2);
        if (!r1 || !r2)
            return 0;

        /* Walk list with production m68k_NextObject: must see c1 then c2 then 0 */
        w32(pp_iter, r32(ml));
        ULONG seen1 = call_nextobject(pp_iter);
        ULONG seen2 = call_nextobject(pp_iter);
        ULONG seen3 = call_nextobject(pp_iter);
        if (seen1 != c1 || seen2 != c2 || seen3 != 0)
            return 0;
        return grp;
    };

    /* 1: Prior standalone guest-made NewObjectA calls succeed */
    w32(0x1f00, TAG_DONE);
    ULONG c1 = static_cast<ULONG>(call_newobject(0x0e00, 0x1f00));
    ULONG c2 = static_cast<ULONG>(call_newobject(0x0e00, 0x1f00));
    CHECK(c1 != 0 && guest_owned(&ctx, c1));
    CHECK(c2 != 0 && guest_owned(&ctx, c2) && c2 != c1);

    /* 2: Group subclass NewObjectA links c1 and c2 via rootclass OM_ADDTAIL (boopsi -30).
       Without guest-list handling, thunk_boopsi_dispatch drops OM_ADDTAIL for guest-made
       objects because shadow_lookup(mo) is NULL, leaving MinList empty and failing NewObjectA. */
    w32(mtags_group + 0, 0x804226e6UL); /* child 1 */
    w32(mtags_group + 4, c1);
    w32(mtags_group + 8, 0x804226e6UL); /* child 2 */
    w32(mtags_group + 12, c2);
    w32(mtags_group + 16, TAG_DONE);
    ULONG grp = static_cast<ULONG>(call_newobject(0x0e40, mtags_group));
    CHECK(grp != 0 && guest_owned(&ctx, grp));
    CHECK(do_method_calls == 0);
    if (grp)
    {
        CHECK(r32(group_list_addr + 0) == c1 - O_HEADER);
        CHECK(r32(group_list_addr + 4) == 0);
        CHECK(r32(group_list_addr + 8) == c2 - O_HEADER);
        CHECK(r32(c1 - O_HEADER + 0) == c2 - O_HEADER);
        CHECK(r32(c1 - O_HEADER + 4) == group_list_addr);
        CHECK(r32(c2 - O_HEADER + 0) == group_list_addr + 4);
        CHECK(r32(c2 - O_HEADER + 4) == c1 - O_HEADER);
    }

    /* 3a: Arbitrary unowned same-class object outside OM_NEW is strictly rejected */
    ULONG unowned_outside = alloc_guest_obj(0x0e00);
    CHECK(!guest_owned(&ctx, unowned_outside));
    const ULONG ml_mid = 0x2500;
    init_minlist(ml_mid);
    w32(mmsg_addtail, OM_ADDTAIL);
    w32(mmsg_addtail + 4, ml_mid);
    w32(mmsg_remove, OM_REMOVE);
    CHECK(call_boopsi_dispatch(0x0d00, mmsg_addtail, unowned_outside) == 0);
    CHECK(r32(ml_mid) == ml_mid + 4 && r32(ml_mid + 8) == ml_mid);
    w32(unowned_outside - O_HEADER + 0, ml_mid + 4);
    w32(unowned_outside - O_HEADER + 4, ml_mid);
    CHECK(call_boopsi_dispatch(0x0d00, mmsg_remove, unowned_outside) == 0);
    CHECK(r32(unowned_outside - O_HEADER + 0) == ml_mid + 4 && r32(unowned_outside - O_HEADER + 4) == ml_mid);
    w32(unowned_outside - O_HEADER + 0, 0);
    w32(unowned_outside - O_HEADER + 4, 0);

    /* 3b: Real in-dispatch OM_NEW positive (nested NewObjectA child linked/walked/unlinked into
       an in-flight group's embedded MinList under low_guard) and strict guest_owned enforcement
       during active OM_NEW (unowned self, prior failed same-class object, and unowned other-class
       object are all rejected with zero mutation; once OM_NEW returns, the owned group succeeds). */
    bool nested_fail_mode = true;
    ULONG stale_same_class = 0, nested_grp_seen = 0, nested_child = 0, nested_list_addr = 0;
    bool in_new_frame_active = false;
    bool in_new_nested_child_ok = false;
    bool in_new_self_rejected = false;
    bool in_new_stale_same_class_rejected = false;
    bool in_new_other_unowned_rejected = false;

    dispatchers[0x10300] = [&](const ULONG *r) -> ULONG {
        if (r32(r[9]) != OM_NEW)
            return 0;
        ULONG self = alloc_guest_obj(0x0ec0);
        if (nested_fail_mode)
        {
            stale_same_class = self;
            return 0;
        }

        nested_grp_seen = self;
        nested_list_addr = self + 0x20;
        init_minlist(nested_list_addr);
        in_new_frame_active = (the_ts->gnew_class == nested_cl &&
                               the_ts->msgdepth > the_ts->gnew_depth &&
                               !guest_owned(&ctx, self));

        /* Positive: nested NewObjectA inside active OM_NEW produces an owned child that links,
           walks via NextObject, unlinks cleanly, and re-links onto self's embedded MinList
           even with low_guard enabled. */
        nested_child = static_cast<ULONG>(call_newobject(0x0e00, 0x1f00));
        ctx.low_guard = TRUE;
        w32(mmsg_addtail, OM_ADDTAIL);
        w32(mmsg_addtail + 4, nested_list_addr);
        IPTR r_add1 = call_boopsi_dispatch(0x0d00, mmsg_addtail, nested_child);
        w32(pp_iter, r32(nested_list_addr));
        ULONG w1 = call_nextobject(pp_iter);
        ULONG w2 = call_nextobject(pp_iter);
        IPTR r_rem1 = call_boopsi_dispatch(0x0d00, mmsg_remove, nested_child);
        bool empty_after_rem = (r32(nested_list_addr) == nested_list_addr + 4 &&
                                r32(nested_list_addr + 8) == nested_list_addr &&
                                r32(nested_child - O_HEADER) == 0 &&
                                r32(nested_child - O_HEADER + 4) == 0);
        IPTR r_add2 = call_boopsi_dispatch(0x0d00, mmsg_addtail, nested_child);
        ctx.low_guard = FALSE;
        in_new_nested_child_ok = (nested_child != 0 && guest_owned(&ctx, nested_child) &&
                                  r_add1 == TRUE && w1 == nested_child && w2 == 0 &&
                                  r_rem1 == TRUE && empty_after_rem && r_add2 == TRUE &&
                                  low_write_traps == 0);

        /* Strict ownership negatives while OM_NEW is still active: no permissive class/depth bypass */
        init_minlist(ml_mid);
        w32(mmsg_addtail, OM_ADDTAIL);
        w32(mmsg_addtail + 4, ml_mid);
        IPTR r_self_add = call_boopsi_dispatch(0x0d00, mmsg_addtail, self);
        w32(self - O_HEADER + 0, ml_mid + 4);
        w32(self - O_HEADER + 4, ml_mid);
        IPTR r_self_rem = call_boopsi_dispatch(0x0d00, mmsg_remove, self);
        in_new_self_rejected = (r_self_add == 0 && r_self_rem == 0 &&
                                r32(ml_mid) == ml_mid + 4 && r32(ml_mid + 8) == ml_mid &&
                                r32(self - O_HEADER + 0) == ml_mid + 4 &&
                                r32(self - O_HEADER + 4) == ml_mid);
        w32(self - O_HEADER + 0, 0);
        w32(self - O_HEADER + 4, 0);

        IPTR r_stale_add = call_boopsi_dispatch(0x0d00, mmsg_addtail, stale_same_class);
        w32(stale_same_class - O_HEADER + 0, ml_mid + 4);
        w32(stale_same_class - O_HEADER + 4, ml_mid);
        IPTR r_stale_rem = call_boopsi_dispatch(0x0d00, mmsg_remove, stale_same_class);
        in_new_stale_same_class_rejected = (r_stale_add == 0 && r_stale_rem == 0 &&
                                            r32(ml_mid) == ml_mid + 4 &&
                                            r32(stale_same_class - O_HEADER + 0) == ml_mid + 4 &&
                                            r32(stale_same_class - O_HEADER + 4) == ml_mid);
        w32(stale_same_class - O_HEADER + 0, 0);
        w32(stale_same_class - O_HEADER + 4, 0);

        in_new_other_unowned_rejected = (call_boopsi_dispatch(0x0d00, mmsg_addtail, unowned_outside) == 0 &&
                                         r32(ml_mid) == ml_mid + 4);
        return self;
    };

    /* Prior failing same-class OM_NEW leaves an unowned same-class block in guest memory */
    CHECK(call_newobject(0x0ec0, 0x1f00) == 0 && stale_same_class != 0 && !guest_owned(&ctx, stale_same_class));
    nested_fail_mode = false;
    ULONG nested_grp = static_cast<ULONG>(call_newobject(0x0ec0, 0x1f00));
    CHECK(nested_grp != 0 && nested_grp == nested_grp_seen && guest_owned(&ctx, nested_grp));
    CHECK(in_new_frame_active && in_new_nested_child_ok);
    CHECK(in_new_self_rejected && in_new_stale_same_class_rejected && in_new_other_unowned_rejected);
    CHECK(the_ts->gnew_class == nullptr && !guest_owned(&ctx, stale_same_class));
    CHECK(r32(nested_list_addr) == nested_child - O_HEADER && r32(nested_list_addr + 8) == nested_child - O_HEADER);

    /* Once OM_NEW returns, the now-owned group links and unlinks cleanly; stale same-class stays refused */
    w32(mmsg_addtail, OM_ADDTAIL);
    w32(mmsg_addtail + 4, ml_mid);
    CHECK(call_boopsi_dispatch(0x0d00, mmsg_addtail, nested_grp) == TRUE);
    CHECK(r32(ml_mid) == nested_grp - O_HEADER && r32(ml_mid + 8) == nested_grp - O_HEADER);
    CHECK(call_boopsi_dispatch(0x0d00, mmsg_remove, nested_grp) == TRUE);
    CHECK(r32(ml_mid) == ml_mid + 4 && r32(ml_mid + 8) == ml_mid);
    CHECK(call_boopsi_dispatch(0x0d00, mmsg_addtail, stale_same_class) == 0);
    CHECK(call_boopsi_dispatch(0x0d00, mmsg_remove, nested_child) == TRUE);
    CHECK(r32(nested_list_addr) == nested_list_addr + 4 && r32(nested_list_addr + 8) == nested_list_addr);

    /* 4: OM_REMOVE on guest-made objects: remove c1, then c2 -> restores empty MinList;
       second OM_REMOVE on unlinked object returns 0 without corrupting memory */
    w32(mmsg_remove, OM_REMOVE);
    CHECK(call_boopsi_dispatch(0x0d00, mmsg_remove, c1) == TRUE);
    CHECK(r32(c1 - O_HEADER) == 0 && r32(c1 - O_HEADER + 4) == 0);
    CHECK(r32(group_list_addr + 0) == c2 - O_HEADER);
    CHECK(r32(c2 - O_HEADER + 4) == group_list_addr);
    CHECK(call_boopsi_dispatch(0x0d00, mmsg_remove, c1) == 0); /* already unlinked */

    CHECK(call_boopsi_dispatch(0x0d00, mmsg_remove, c2) == TRUE);
    CHECK(r32(c2 - O_HEADER) == 0 && r32(c2 - O_HEADER + 4) == 0);
    CHECK(r32(group_list_addr + 0) == group_list_addr + 4);
    CHECK(r32(group_list_addr + 4) == 0);
    CHECK(r32(group_list_addr + 8) == group_list_addr + 0);

    /* 5: Valid control: native-backed (shadowed) object STILL routes to do_method unchanged */
    static int native_obj_sentinel = 1;
    const ULONG native_mo = 0x1c000;
    w32(native_mo - 4, 0x0e00);
    add_shadow(native_mo, &native_obj_sentinel, SHADOW_BOBJ);
    w32(mmsg_addtail, OM_ADDTAIL);
    w32(mmsg_addtail + 4, ml_mid);
    CHECK(call_boopsi_dispatch(0x0d00, mmsg_addtail, native_mo) == 0x4242);
    CHECK(do_method_calls == 1 && last_do_method_mo == native_mo && last_do_method_id == OM_ADDTAIL);
    CHECK(call_boopsi_dispatch(0x0d00, mmsg_remove, native_mo) == 0x4242);
    CHECK(do_method_calls == 2 && last_do_method_mo == native_mo && last_do_method_id == OM_REMOVE);
    remove_shadow(native_mo);

    /* 6: Negative/safety controls */
    /* 6a: Native shadowed struct List * must be refused for guest-made objects */
    static int native_list_sentinel = 2;
    const ULONG shadowed_ml = 0x2600;
    init_minlist(shadowed_ml);
    add_shadow(shadowed_ml, &native_list_sentinel, 99);
    w32(mmsg_addtail, OM_ADDTAIL);
    w32(mmsg_addtail + 4, shadowed_ml);
    CHECK(call_boopsi_dispatch(0x0d00, mmsg_addtail, c1) == 0);
    CHECK(r32(shadowed_ml) == shadowed_ml + 4 && r32(c1 - O_HEADER) == 0);
    remove_shadow(shadowed_ml);

    /* 6b: Non-rootclass native super (gadgetclass) must NOT run guest-list path */
    const ULONG ml_neg = 0x2640;
    init_minlist(ml_neg);
    w32(mmsg_addtail, OM_ADDTAIL);
    w32(mmsg_addtail + 4, ml_neg);
    CHECK(call_boopsi_dispatch(0x0d40, mmsg_addtail, c1) == 0);
    CHECK(r32(ml_neg) == ml_neg + 4);

    /* 6c: Owned address with bogus class at mo-4 is refused by guest_class() */
    const ULONG bogus_mo = 0x1d000;
    w32(bogus_mo - 4, 0x12345678UL);
    CHECK(guest_own(&ctx, bogus_mo) == TRUE);
    CHECK(call_boopsi_dispatch(0x0d00, mmsg_addtail, bogus_mo) == 0);
    CHECK(r32(ml_neg) == ml_neg + 4);

    /* 6d: Owned object whose 68k class was freed is refused by guest_class() */
    ULONG dead_obj = alloc_guest_obj(0x0e80);
    CHECK(guest_own(&ctx, dead_obj) == TRUE);
    remove_shadow(0x0e80);
    CHECK(call_boopsi_dispatch(0x0d00, mmsg_addtail, dead_obj) == 0);
    CHECK(r32(ml_neg) == ml_neg + 4);

    /* 6e: Odd, NULL, small, or OOB addresses for mo/ml/pred/succ are safely refused */
    CHECK(call_boopsi_dispatch(0x0d00, mmsg_addtail, 0) == 0);
    CHECK(call_boopsi_dispatch(0x0d00, mmsg_addtail, 8) == 0);
    CHECK(call_boopsi_dispatch(0x0d00, mmsg_addtail, c1 | 1) == 0);
    w32(mmsg_addtail + 4, 0);
    CHECK(call_boopsi_dispatch(0x0d00, mmsg_addtail, c1) == 0);
    w32(mmsg_addtail + 4, ml_neg | 1);
    CHECK(call_boopsi_dispatch(0x0d00, mmsg_addtail, c1) == 0);
    w32(mmsg_addtail + 4, sizeof(arena) - 4);
    CHECK(call_boopsi_dispatch(0x0d00, mmsg_addtail, c1) == 0);
    /* Corrupt mlh_TailPred (0, odd, OOB) */
    const ULONG ml_bad = 0x2680;
    w32(ml_bad + 0, ml_bad + 4);
    w32(ml_bad + 4, 0);
    w32(ml_bad + 8, 0);
    w32(mmsg_addtail + 4, ml_bad);
    CHECK(call_boopsi_dispatch(0x0d00, mmsg_addtail, c1) == 0);
    w32(ml_bad + 8, ml_bad | 1);
    CHECK(call_boopsi_dispatch(0x0d00, mmsg_addtail, c1) == 0);
    w32(ml_bad + 8, sizeof(arena) - 4);
    CHECK(call_boopsi_dispatch(0x0d00, mmsg_addtail, c1) == 0);
    /* Corrupt succ/pred on OM_REMOVE */
    w32(c1 - O_HEADER + 0, sizeof(arena) - 4);
    w32(c1 - O_HEADER + 4, ml_neg);
    CHECK(call_boopsi_dispatch(0x0d00, mmsg_remove, c1) == 0);
    w32(c1 - O_HEADER + 0, ml_neg + 4);
    w32(c1 - O_HEADER + 4, ml_neg | 1);
    CHECK(call_boopsi_dispatch(0x0d00, mmsg_remove, c1) == 0);
    CHECK(do_method_calls == 2);

    /* 6f: mo == O_HEADER (node == 0) boundary rejected even when owned, on OM_ADDTAIL and OM_REMOVE */
    w32(O_HEADER - 4, 0x0e00);
    CHECK(guest_own(&ctx, O_HEADER) == TRUE);
    w32(0, ml_neg + 4);
    w32(4, ml_neg);
    w32(mmsg_addtail, OM_ADDTAIL);
    w32(mmsg_addtail + 4, ml_neg);
    CHECK(call_boopsi_dispatch(0x0d00, mmsg_addtail, O_HEADER) == 0);
    CHECK(call_boopsi_dispatch(0x0d00, mmsg_remove, O_HEADER) == 0);
    CHECK(r32(ml_neg) == ml_neg + 4 && r32(0) == ml_neg + 4 && r32(4) == ml_neg);
    guest_disown(&ctx, O_HEADER);
    w32(O_HEADER - 4, 0);
    w32(0, 0);
    w32(4, 0);

    /* 6g: Truncated OM_ADDTAIL message at end of arena is refused before reading ml */
    const ULONG mmsg_trunc = sizeof(arena) - 4;
    w32(mmsg_trunc, OM_ADDTAIL);
    CHECK(call_boopsi_dispatch(0x0d00, mmsg_trunc, c1) == 0);

    /* 6h: OM_REMOVE rejected on non-rootclass super, owned bogus class, and owned freed class */
    w32(c1 - O_HEADER + 0, ml_neg + 4);
    w32(c1 - O_HEADER + 4, ml_neg);
    CHECK(call_boopsi_dispatch(0x0d40, mmsg_remove, c1) == 0);
    CHECK(r32(c1 - O_HEADER + 0) == ml_neg + 4 && r32(c1 - O_HEADER + 4) == ml_neg);
    w32(bogus_mo - O_HEADER + 0, ml_neg + 4);
    w32(bogus_mo - O_HEADER + 4, ml_neg);
    CHECK(call_boopsi_dispatch(0x0d00, mmsg_remove, bogus_mo) == 0);
    CHECK(r32(bogus_mo - O_HEADER + 0) == ml_neg + 4);
    guest_disown(&ctx, bogus_mo);
    w32(dead_obj - O_HEADER + 0, ml_neg + 4);
    w32(dead_obj - O_HEADER + 4, ml_neg);
    CHECK(call_boopsi_dispatch(0x0d00, mmsg_remove, dead_obj) == 0);
    CHECK(r32(dead_obj - O_HEADER + 0) == ml_neg + 4);
    guest_disown(&ctx, dead_obj);
    CHECK(do_method_calls == 2);

    /* 7: low_guard prevalidation negatives: independently exercise every single write-guard
       clause of OM_ADDTAIL (node, node+4, ml, ml+8, pred) and OM_REMOVE (node, node+4, pred,
       succ+4), proving zero partial writes and low_write_traps == 0, plus valid >= 0x400 positive */
    {
        /* Disjoint low-memory and boundary-straddling test addresses */
        const ULONG split_obj = 0x38;     /* node = 0x2C (allowed), node+4 = 0x30 (blocked) */
        const ULONG split_succ = 0x6C;    /* succ = 0x6C (allowed), succ+4 = 0x70 (blocked) */
        const ULONG split_ml = 0x188;     /* ml = 0x188 (allowed), ml+8 = 0x190 (blocked) */
        const ULONG low_ml = 0x200;       /* ml = 0x200 (blocked), ml+8 = 0x208 (blocked) */
        const ULONG low_pred = 0x220;     /* pred = 0x220 (blocked) */
        const ULONG low_succ = 0x240;     /* succ = 0x240 (blocked), succ+4 = 0x244 (blocked) */
        const ULONG low_obj = 0x26C;      /* node = 0x260 (blocked) */
        const ULONG straddle_ml = 0x3F8;  /* ml = 0x3F8 (blocked), ml+8 = 0x400 (allowed) */
        const ULONG ml_hi = 0x2700;
        const ULONG hi_succ = 0x2740;

        /* Register low_obj and split_obj as owned so ONLY low_guard rejects them */
        w32(low_obj - 4, 0x0e00);
        w32(split_obj - 4, 0x0e00);
        CHECK(guest_own(&ctx, low_obj) == TRUE && guest_own(&ctx, split_obj) == TRUE);

        ctx.low_guard = TRUE;

        /* 7a: OM_ADDTAIL with ml/ml+8 blocked: both low (0x200), ml-only blocked (0x3F8 -> 0x400),
           and ml+8-only blocked (0x188 -> 0x190) -> zero partial writes and zero traps */
        w32(ml_hi, 0x11111111UL);
        w32(c1 - O_HEADER + 0, 0x22222222UL);
        w32(c1 - O_HEADER + 4, 0x33333333UL);
        w32(mmsg_addtail, OM_ADDTAIL);

        init_minlist(low_ml);
        w32(low_ml + 8, ml_hi);
        w32(mmsg_addtail + 4, low_ml);
        CHECK(call_boopsi_dispatch(0x0d00, mmsg_addtail, c1) == 0 && low_write_traps == 0);
        CHECK(r32(c1 - O_HEADER + 0) == 0x22222222UL && r32(c1 - O_HEADER + 4) == 0x33333333UL &&
              r32(ml_hi) == 0x11111111UL && r32(low_ml + 8) == ml_hi);

        init_minlist(straddle_ml);
        w32(straddle_ml + 8, ml_hi);
        w32(mmsg_addtail + 4, straddle_ml);
        CHECK(call_boopsi_dispatch(0x0d00, mmsg_addtail, c1) == 0 && low_write_traps == 0);
        CHECK(r32(c1 - O_HEADER + 0) == 0x22222222UL && r32(c1 - O_HEADER + 4) == 0x33333333UL &&
              r32(ml_hi) == 0x11111111UL && r32(straddle_ml + 8) == ml_hi);

        init_minlist(split_ml);
        w32(split_ml + 8, ml_hi);
        w32(mmsg_addtail + 4, split_ml);
        CHECK(call_boopsi_dispatch(0x0d00, mmsg_addtail, c1) == 0 && low_write_traps == 0);
        CHECK(r32(c1 - O_HEADER + 0) == 0x22222222UL && r32(c1 - O_HEADER + 4) == 0x33333333UL &&
              r32(ml_hi) == 0x11111111UL && r32(split_ml + 8) == ml_hi);

        /* 7b: OM_ADDTAIL with pred in low memory (ml & node high) -> zero partial writes */
        init_minlist(ml_hi);
        w32(ml_hi + 8, low_pred);
        w32(low_pred, 0x44444444UL);
        w32(mmsg_addtail + 4, ml_hi);
        CHECK(call_boopsi_dispatch(0x0d00, mmsg_addtail, c1) == 0 && low_write_traps == 0);
        CHECK(r32(c1 - O_HEADER + 0) == 0x22222222UL && r32(c1 - O_HEADER + 4) == 0x33333333UL &&
              r32(low_pred) == 0x44444444UL && r32(ml_hi + 8) == low_pred);

        /* 7c: OM_ADDTAIL with node in low memory (0x260) and split boundary (node=0x2C, node+4=0x30) */
        init_minlist(ml_hi);
        w32(low_obj - O_HEADER + 0, 0x55555555UL);
        w32(low_obj - O_HEADER + 4, 0x66666666UL);
        CHECK(call_boopsi_dispatch(0x0d00, mmsg_addtail, low_obj) == 0 && low_write_traps == 0);
        CHECK(r32(low_obj - O_HEADER + 0) == 0x55555555UL && r32(low_obj - O_HEADER + 4) == 0x66666666UL &&
              r32(ml_hi) == ml_hi + 4 && r32(ml_hi + 8) == ml_hi);

        w32(split_obj - O_HEADER + 0, 0x77777777UL);
        w32(split_obj - O_HEADER + 4, 0x88888888UL);
        CHECK(call_boopsi_dispatch(0x0d00, mmsg_addtail, split_obj) == 0 && low_write_traps == 0);
        CHECK(r32(split_obj - O_HEADER + 0) == 0x77777777UL && r32(split_obj - O_HEADER + 4) == 0x88888888UL &&
              r32(ml_hi) == ml_hi + 4 && r32(ml_hi + 8) == ml_hi);

        /* 7d: OM_REMOVE with pred in low memory (node & succ high) -> zero partial writes */
        w32(ml_hi + 4, 0x99999999UL);
        w32(low_pred, 0xAAAAAAAAUL);
        w32(c1 - O_HEADER + 0, ml_hi);
        w32(c1 - O_HEADER + 4, low_pred);
        CHECK(call_boopsi_dispatch(0x0d00, mmsg_remove, c1) == 0 && low_write_traps == 0);
        CHECK(r32(low_pred) == 0xAAAAAAAAUL && r32(ml_hi + 4) == 0x99999999UL &&
              r32(c1 - O_HEADER + 0) == ml_hi && r32(c1 - O_HEADER + 4) == low_pred);

        /* 7e: OM_REMOVE with succ+4 in low memory (0x240->0x244 and split 0x6C->0x70) -> zero partial writes */
        w32(ml_hi, 0xBBBBBBBBUL);
        w32(low_succ + 4, 0xCCCCCCCCUL);
        w32(c1 - O_HEADER + 0, low_succ);
        w32(c1 - O_HEADER + 4, ml_hi);
        CHECK(call_boopsi_dispatch(0x0d00, mmsg_remove, c1) == 0 && low_write_traps == 0);
        CHECK(r32(ml_hi) == 0xBBBBBBBBUL && r32(low_succ + 4) == 0xCCCCCCCCUL &&
              r32(c1 - O_HEADER + 0) == low_succ && r32(c1 - O_HEADER + 4) == ml_hi);

        w32(split_succ + 4, 0xDDDDDDDDUL);
        w32(c1 - O_HEADER + 0, split_succ);
        w32(c1 - O_HEADER + 4, ml_hi);
        CHECK(call_boopsi_dispatch(0x0d00, mmsg_remove, c1) == 0 && low_write_traps == 0);
        CHECK(r32(ml_hi) == 0xBBBBBBBBUL && r32(split_succ + 4) == 0xDDDDDDDDUL &&
              r32(c1 - O_HEADER + 0) == split_succ && r32(c1 - O_HEADER + 4) == ml_hi);

        /* 7f: OM_REMOVE with node blocked (0x260) and split boundary (node=0x2C, node+4=0x30) -> zero partial writes */
        w32(ml_hi, 0xEEEEEEEEUL);
        w32(hi_succ + 4, 0x12121212UL);
        w32(low_obj - O_HEADER + 0, hi_succ);
        w32(low_obj - O_HEADER + 4, ml_hi);
        CHECK(call_boopsi_dispatch(0x0d00, mmsg_remove, low_obj) == 0 && low_write_traps == 0);
        CHECK(r32(ml_hi) == 0xEEEEEEEEUL && r32(hi_succ + 4) == 0x12121212UL &&
              r32(low_obj - O_HEADER + 0) == hi_succ && r32(low_obj - O_HEADER + 4) == ml_hi);

        w32(split_obj - O_HEADER + 0, hi_succ);
        w32(split_obj - O_HEADER + 4, ml_hi);
        CHECK(call_boopsi_dispatch(0x0d00, mmsg_remove, split_obj) == 0 && low_write_traps == 0);
        CHECK(r32(ml_hi) == 0xEEEEEEEEUL && r32(hi_succ + 4) == 0x12121212UL &&
              r32(split_obj - O_HEADER + 0) == hi_succ && r32(split_obj - O_HEADER + 4) == ml_hi);

        /* 7g: Valid >= 0x400 OM_ADDTAIL + OM_REMOVE succeeds cleanly under low_guard = TRUE */
        init_minlist(ml_hi);
        w32(c1 - O_HEADER + 0, 0);
        w32(c1 - O_HEADER + 4, 0);
        w32(mmsg_addtail, OM_ADDTAIL);
        w32(mmsg_addtail + 4, ml_hi);
        CHECK(call_boopsi_dispatch(0x0d00, mmsg_addtail, c1) == TRUE && low_write_traps == 0);
        CHECK(r32(ml_hi) == c1 - O_HEADER && r32(ml_hi + 8) == c1 - O_HEADER);
        CHECK(call_boopsi_dispatch(0x0d00, mmsg_remove, c1) == TRUE && low_write_traps == 0);
        CHECK(r32(ml_hi) == ml_hi + 4 && r32(ml_hi + 8) == ml_hi &&
              r32(c1 - O_HEADER + 0) == 0 && r32(c1 - O_HEADER + 4) == 0);

        ctx.low_guard = FALSE;
        guest_disown(&ctx, low_obj);
        guest_disown(&ctx, split_obj);
        w32(low_obj - 4, 0);
        w32(split_obj - 4, 0);
        w32(split_succ + 0, 0);
        w32(split_succ + 4, 0);
        w32(split_ml + 0, 0);
        w32(split_ml + 4, 0);
        w32(split_ml + 8, 0);
        w32(straddle_ml + 0, 0);
        w32(straddle_ml + 4, 0);
        w32(straddle_ml + 8, 0);
    }
    CHECK(low_write_traps == 0 && do_method_calls == 2);

    /* A nested superclass destructor must leave the outer 68k object's
       stand-in usable until the outer guest dispatcher returns. */
    static Object disposable = {};
    ULONG owned = alloc_guest_obj(0x0e00);
    ULONG dispose_msg = 0x0820;
    w32(dispose_msg, OM_DISPOSE);
    add_shadow(owned, &disposable, SHADOW_BOBJ);
    standins[&disposable] = owned;

    struct { ULONG MethodID; } native_dispose = { OM_DISPOSE };
    Msg msg = reinterpret_cast<Msg>(&native_dispose);
    dispatchers[0x10100] = [&](const ULONG *r) -> ULONG {
        CHECK(r[10] == owned && r32(r[9]) == OM_DISPOSE);
        CHECK(call_boopsi_dispatch(0x0d00, dispose_msg, owned) == 0);
        CHECK(shadow_lookup(&ctx, owned));
        return 0;
    };
    dispatchers[0x10000] = [&](const ULONG *r) -> ULONG {
        CHECK(r[10] == owned && r32(r[9]) == OM_DISPOSE);
        m68k_class_hook(&group_cl->cl_Dispatcher, &disposable, msg);
        CHECK(shadow_lookup(&ctx, owned));
        return 0;
    };
    freed_blocks.clear();
    m68k_class_hook(&child_cl->cl_Dispatcher, &disposable, msg);
    CHECK(!shadow_lookup(&ctx, owned));
    CHECK(freed_blocks.size() == 3 && freed_blocks.back() == owned - O_HEADER);
    finish_object_dispose(&ctx, owned, &disposable);
    CHECK(freed_blocks.size() == 3);

    /* An explicit superclass method can also enter without a guest frame. */
    add_shadow(owned, &disposable, SHADOW_BOBJ);
    freed_blocks.clear();
    CHECK(call_boopsi_dispatch(0x0d00, dispose_msg, owned) == 0);
    CHECK(!shadow_lookup(&ctx, owned));
    CHECK(freed_blocks.size() == 1 && freed_blocks.back() == owned - O_HEADER);

    add_shadow(owned, &disposable, SHADOW_BCLASS);
    freed_blocks.clear();
    CHECK(call_boopsi_dispatch(0x0d00, dispose_msg, owned) == 0);
    CHECK(!shadow_lookup(&ctx, owned) && freed_blocks.empty());

    for (int i = 0; i < M68KEMU_GOBJ_BLOCKS - 1; i++) { FreeVec(ctx.gobj_more[i]); ctx.gobj_more[i] = nullptr; }
    std::printf("m68kemu boopsi guest list dispatch: %u checks, %u failed\n", checks, failures);
    return failures ? 1 : 0;
}
