/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    Host fixture for objects a 68k class makes in 68k memory itself instead of
    asking rootclass, through the production NewObjectA, DisposeObject,
    SetAttrsA and GetAttr thunks and the class hook, with a stand-in for the
    68k dispatcher: such an object is handed only to the 68k caller, never to
    native Intuition; the intuition functions run its methods in its own 68k
    class; unknown addresses are never taken for one; objects with a native
    counterpart behave as before; a nested NewObjectA keeps its own result; a
    full table refuses and disposes. Only an object of the class asked for,
    with its header in 68k memory, is handed out; its methods run only while
    its class lives (looked up as a class); an address shadowed as anything
    takes the old path; such an object in a tag for native code is passed as
    NULL. Native string gadgets get the surrounding tags without the program's
    edit hook, even on a superclass call. Entries go when the heap block
    holding them is freed (68k code disposing objects itself) or their class is
    freed; NewObjectA by class name works; an OM_NEW result standing for
    something other than a BOOPSI object is no object, native or 68k. An
    object a 68k class made is
    withheld where each value is translated for native code (the real
    m68k_to_native_taglist: repeated tags in both orders, TAG_SKIP, the
    numeric tags kept raw), kept in a list that goes to a 68k class's own
    dispatcher and withheld when such a list goes on to a native superclass
    that reads attributes; entries are found by their header when a block
    is freed; the real tags_in reads each item's own raw value in step with
    that walk (a repeated or skipped tag is not taken for it) and never
    takes such an object for an Image or another structure; the class
    hook's own fallback to a native superclass withholds it too.
*/
#include <algorithm>
#include <cstdarg>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <iterator>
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
using WORD = int16_t;
#include "previous.inc"

using BYTE = int8_t;
using WORD = int16_t;
using LONG = int32_t;
#define STACKED
#include "method-types.inc"
#undef STACKED
#include "bitmap-defines.inc"
#include "hook-tags.inc"

#define TRUE       1
#define FALSE      0
#define TAG_DONE   0UL
#define TAG_IGNORE 1UL
#define TAG_MORE   2UL
#define TAG_SKIP   3UL
#define OM_NEW     0x101UL
#define OM_DISPOSE 0x102UL
#define OM_SET     0x103UL
#define OM_GET     0x104UL
#define OM_ADDTAIL 0x105UL
#define OM_REMOVE  0x106UL
#define OM_NOTIFY  0x107UL
#define OM_UPDATE  0x108UL
#define M68KEMU_GOBJ_BLOCK 512
#define M68KEMU_GOBJ_BLOCKS 16
#define M68KEMU_MAX_GOBJS (M68KEMU_GOBJ_BLOCK * M68KEMU_GOBJ_BLOCKS)
#define MEMF_ANY 0UL
#define MEMF_CLEAR (1UL << 16)
#define M68KEMU_HANDLE_BASE 0x7F000000UL
#define WA_IDCMP 0x8000006aUL
#define WA_Flags 0x8000006bUL
#define SA_DisplayID 0x80000032UL
#define SA_Overscan 0x80000034UL
#define BIDTAG_SourceID 0x80000005UL
#define BIDTAG_MonitorID 0x80000006UL
#define BIDTAG_DIPFMustHave 0x80000001UL
#define BIDTAG_DIPFMustNotHave 0x80000002UL
#define ASLSM_InitialDisplayID 0x80080064UL
#define ASLSM_PropertyFlags 0x80080071UL
#define ASLSM_PropertyMask 0x80080072UL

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
#define OCLASS(o) ((reinterpret_cast<_Object *>(o) - 1)->o_Class)   /* as AROS: the header is before the object */
typedef struct { ULONG MethodID; } *Msg;
struct opSet { ULONG MethodID; TagItem *ops_AttrList; GadgetInfo *ops_GInfo; };
struct opGet { ULONG MethodID; ULONG opg_AttrID; IPTR *opg_Storage; };
struct opUpdate { ULONG MethodID; TagItem *opu_AttrList; void *opu_GInfo; ULONG opu_Flags; };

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
    BOOL tags_keep_guest;
    ULONG gobjs[M68KEMU_GOBJ_BLOCK];
    ULONG *gobj_more[M68KEMU_GOBJ_BLOCKS - 1];
    UWORD num_gobjs;
    BOOL gobjs_full_said, gobjs_bad_said, gobjs_tag_said;
    struct M68KBitmapPlanes *bitmap_planes;
    UWORD num_own_rps;
    struct { ULONG mrp; APTR rp; UBYTE seen[M68KEMU_RP_SEEN_SIZE]; } rp_seen[M68KEMU_RP_SEEN_MAX];
    UBYTE rp_seen_next;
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

alignas(ExtGadget) static UBYTE arena[0x40000];
static M68KEmuContext ctx = { arena, sizeof(arena), 0, 0, 0x4, {}, 0, "testprog", {}, 0, nullptr, 0, 0, {}, {}, 0, 0, 0, 0 };
static M68KTaskState ts_main;
static M68KTaskState *the_ts = &ts_main;
static Task *FindTask(const void *) { return nullptr; }
static M68KTaskState *m68k_ts(M68KEmuContext *) { return the_ts; }
static M68KTaskState *m68k_ts_find(M68KEmuContext *, Task *) { return the_ts; }
static void m68k_low_write_trap(M68KEmuContext *, ULONG, const char *) {}
static char *m68k_to_host(M68KEmuContext *c, ULONG a) { return reinterpret_cast<char *>(c->mem + a); }
static void boopsi_init(M68KEmuContext *) {}

static std::vector<std::string> logs, out;
static void m68k_log(M68KEmuContext *, const char *fmt, ...)
{
    char b[512]; va_list ap; va_start(ap, fmt); std::vsnprintf(b, sizeof(b), fmt, ap); va_end(ap); logs.push_back(b);
}
static void bug(const char *fmt, ...)
{
    char b[512]; va_list ap; va_start(ap, fmt); std::vsnprintf(b, sizeof(b), fmt, ap); va_end(ap); out.push_back(b);
}

/* the native side, recorded */
/* C converts shadow_lookup's void * to any pointer; this does the same for the production code compiled as C++ */
struct AnyPtr
{
    void *p;
    explicit AnyPtr(void *q) : p(q) {}
    AnyPtr(std::nullptr_t) : p(nullptr) {}
    template <class T> operator T *() const { return static_cast<T *>(p); }
    template <class T> bool operator!=(T *other) const { return p != other; }
    bool operator!() const { return !p; }
};
/* the shadow map, as m68kemu_thunks.c keeps it: the first entry for an address, of any kind */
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
static M68KClassRec *class_rec(M68KEmuContext *, Class *cl) { for (auto &r : recs) if (r.native == cl) return &r; return nullptr; }
static ULONG m68k_class_of(M68KEmuContext *, Class *cl) { return cl ? cl->m68k : 0; }
static std::map<void *, ULONG> standins;   /* native object -> its m68k stand-in */
static ULONG m68k_object_of(M68KEmuContext *, Object *o) { auto i = standins.find(o); return i == standins.end() ? 0 : i->second; }
static int native_dispose, native_setattrs, native_getattr, super_calls, keep_discards, keep_adopts, forgets;
static std::vector<IPTR> native_results;   /* what native NewObjectA got from the class hook */
static IPTR m68k_class_hook(struct Hook *h, Object *o, Msg msg);
struct Window;
struct Requester;
struct Gadget { int unused; };

#ifdef HAS_BITMAP_HANDOFF
using PLANEPTR = UBYTE *;
struct BitMap { UWORD BytesPerRow, Rows; UBYTE Flags, Depth; UWORD pad; PLANEPTR Planes[8]; };
void m68k_bitmap_detach(M68KEmuContext *c, BitMap *bm);
static BitMap bitmap, *picture_bitmap;
static UBYTE rasters[2][8];
static unsigned bitmap_frees;
static BOOL restored_at_dispatch, restored_at_free, class_bitmap_received;
static Class picture_class = { {}, nullptr, "picture.datatype", 0x0dc0 };
static struct { _Object header; alignas(_Object) Gadget gadget; } picture;
static Object *const picture_object = reinterpret_cast<Object *>(&picture.gadget);
static constexpr ULONG picture_addr = 0x6800;
static void w32(ULONG a, ULONG v);

static BOOL original_planes(const BitMap *bm)
{
    return bm == &bitmap && bm->Planes[0] == rasters[0] && bm->Planes[1] == rasters[1];
}

static void FreeBitMap(BitMap *bm)
{
    ++bitmap_frees;
    restored_at_free = original_planes(bm);
}

static IPTR picture_dispatch(Object *o, Msg msg)
{
    TagItem *tags = reinterpret_cast<opSet *>(msg)->ops_AttrList;
    for (TagItem *ti; (ti = NextTagItem(&tags)); )
    {
        if (ti->ti_Tag == PDTA_BitMap)
        {
            picture_bitmap = reinterpret_cast<BitMap *>(ti->ti_Data);
            restored_at_dispatch = original_planes(picture_bitmap) && !ctx.bitmap_planes;
        }
        else if (ti->ti_Tag == PDTA_ClassBitMap)
        {
            /* The class supplies this source bitmap and keeps ownership. */
            class_bitmap_received = ti->ti_Data == reinterpret_cast<IPTR>(&bitmap);
        }
    }
    if (msg->MethodID == OM_NEW)
    {
        picture.header.o_Class = reinterpret_cast<Class *>(o);
        add_shadow(picture_addr, picture_object, 31);
        standins[picture_object] = picture_addr;
        w32(picture_addr - 4, picture.header.o_Class->m68k);
        return reinterpret_cast<IPTR>(picture_object);
    }
    return 1;
}
#endif

static void DisposeObject(Object *o)
{
    ++native_dispose;
#ifdef HAS_BITMAP_HANDOFF
    if (o == picture_object && picture_bitmap)
    {
        FreeBitMap(picture_bitmap);
        picture_bitmap = nullptr;
    }
#else
    (void)o;
#endif
}

static Class string_class = { {}, nullptr, "string.gadget", 0x0d80 };
static struct { _Object header; alignas(_Object) Gadget gadget; } string_gadget;
static Object *const string_object = reinterpret_cast<Object *>(&string_gadget.gadget);
static std::vector<TagItem> string_tags;

static void record_string_tags(TagItem *tags)
{
    string_tags.clear();
    for (TagItem *ti; (ti = NextTagItem(&tags)); )
        string_tags.push_back(*ti);
}

static IPTR SetAttrsA(Object *o, TagItem *tags)
{
    ++native_setattrs;
    if (o == string_object)
        record_string_tags(tags);
#ifdef HAS_BITMAP_HANDOFF
    if (o == picture_object)
    {
        opSet msg = { OM_SET, tags, nullptr };
        Class *cl = OCLASS(o);
        if (class_rec(&ctx, cl))
            return m68k_class_hook(&cl->cl_Dispatcher, o, reinterpret_cast<Msg>(&msg));
        return picture_dispatch(o, reinterpret_cast<Msg>(&msg));
    }
#else
    (void)o;
    (void)tags;
#endif
    return native_setattrs;
}

static IPTR SetGadgetAttrsA(Gadget *gadget, Window *, Requester *, TagItem *tags)
{
    return SetAttrsA(reinterpret_cast<Object *>(gadget), tags);
}

static ULONG get_attr(M68KEmuContext *, ULONG, Object *, ULONG, ULONG) { return ++native_getattr; }
static IPTR DoSuperMethodA(Class *, Object *, Msg) { return ++super_calls; }

static Class link_class = { {}, nullptr, "link", 0x0d80 };
static ExtGadget *link_result;
static bool fail_after_link;

/* Model gadgetclass, including its native-width access to a dummy predecessor.
   The subclass may fail after the superclass has already linked the gadget. */
static Object *link_gadget(TagItem *tags)
{
    for (TagItem *ti; (ti = NextTagItem(&tags)); )
    {
        if (ti->ti_Tag != GA_Previous || !ti->ti_Data)
            continue;
        auto *previous = reinterpret_cast<void *>(ti->ti_Data);
        std::memcpy(&link_result->NextGadget, previous, sizeof(link_result));
        std::memcpy(previous, &link_result, sizeof(link_result));
    }
    return (fail_after_link) ? nullptr : reinterpret_cast<Object *>(link_result);
}

static IPTR CoerceMethodA(Class *cl, APTR o, Msg msg)
{
    if (cl == &link_class && msg->MethodID == OM_NEW)
        return reinterpret_cast<IPTR>(link_gadget(reinterpret_cast<opUpdate *>(msg)->opu_AttrList));
    if (cl == &string_class)
    {
        record_string_tags(reinterpret_cast<opSet *>(msg)->ops_AttrList);
        return 0;
    }
#ifdef HAS_BITMAP_HANDOFF
    if (cl == &picture_class)
        return picture_dispatch(static_cast<Object *>(o), msg);
#else
    (void)cl;
    (void)o;
    (void)msg;
#endif
    std::abort();
}
static IPTR CoerceMethod(Class *, APTR, ULONG) { std::abort(); }
static IPTR do_method(M68KEmuContext *, ULONG, Object *, ULONG, Window *, Requester *, BOOL);
static void keep_discard(M68KEmuContext *, UWORD) { keep_discards++; }
static void keep_adopt(M68KEmuContext *, UWORD, ULONG) { keep_adopts++; }
static void sync_gadget(M68KEmuContext *, ULONG, Object *) {}
static void forget_object(M68KEmuContext *, ULONG mo) { forgets++; remove_shadow(mo); }
static AnyPtr AllocVec(size_t n, ULONG) { return AnyPtr(std::calloc(1, n)); }
static void FreeVec(void *p) { std::free(p); }
static TagItem *m68k_to_native_taglist(M68KEmuContext *c, ULONG m68k_addr);
/* tags_in's translations by type: stand-ins that show which raw value each item got */
enum { WINDOW_NewMenu = 0x8f000001, LISTBROWSER_ColumnInfo, GA_TextAttr, IA_Font, LABEL_Mapping, CHOOSER_LabelArray, RADIOBUTTON_LabelArray,
       CHOOSER_Labels, LISTBROWSER_Labels, CLICKTAB_Labels, RADIOBUTTON_Labels, SPEEDBAR_Buttons, LABEL_Image, GA_Image, GA_SelectRender,
       GA_LabelImage, SBNA_Image, SBNA_SelImage, LBNCA_Image, LBNCA_SelImage, CNA_Image, TNA_Image, ICA_TARGET };
#define ICTARGET_IDCMP (~0U)   /* AROS's (~0L) compared with a 32-bit ULONG never matches on a 64-bit host; the raw ~0 case comes first anyway */
static void *marked(IPTR mark, ULONG raw) { return reinterpret_cast<void *>(mark + raw); }
static void *keep(M68KEmuContext *, ULONG, void *p) { return p; }
static void *newmenu_in(M68KEmuContext *, ULONG raw) { return marked(0x71000000, raw); }
static void *columninfo_in(M68KEmuContext *, ULONG raw) { return marked(0x72000000, raw); }
static void *strarray_in(M68KEmuContext *, ULONG raw) { return marked(0x73000000, raw); }
static void *textattr_in(M68KEmuContext *, ULONG raw) { return marked(0x7a000000, raw); }
static void *list_in(M68KEmuContext *, ULONG raw) { return marked(0x74000000, raw); }
static std::vector<ULONG> images;   /* what was copied as a struct Image */
static void *m68k_image_cached(M68KEmuContext *, ULONG raw) { images.push_back(raw); return marked(0x7b000000, raw); }
static UWORD m68k_read16(M68KEmuContext *c, ULONG a) { return UWORD(c->mem[a] << 8 | c->mem[a + 1]); }

static ULONG heap_top = 0x8000;
static std::vector<std::pair<ULONG, ULONG>> heap_free;
static ULONG M68KEmu_HeapAlloc(M68KEmuContext *, ULONG size, ULONG)
{
    for (auto i = heap_free.rbegin(); i != heap_free.rend(); ++i)
        if (i->first == size) { ULONG a = i->second; heap_free.erase(std::next(i).base()); return a; }
    ULONG a = heap_top;
    heap_top += (size + 7) & ~7u;
    return a;
}
static void M68KEmu_HeapFree(M68KEmuContext *, ULONG addr, ULONG size) { heap_free.push_back({ size, addr }); }

/* the 68k dispatchers: entry -> what it does with (A0 class, A1 message, A2 object) */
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

static Class *public_class;   /* the class FindClass finds by the name "Pub" */
static Class *constructor_override;
static Class *FindClass(const char *id) { return id && !std::strcmp(id, "Pub") ? public_class : nullptr; }
typedef const char *ClassID;
/* native Intuition NewObjectA: the class's dispatcher (the class hook for a 68k class) with OM_NEW */
static std::vector<IPTR> native_saw;   /* the data of the tags native NewObjectA got */
static Object *NewObjectA(Class *cl, unsigned char *id, TagItem *t)
{
    native_saw.clear();
    for (TagItem *s = t, *ti; (ti = NextTagItem(&s)); )
        native_saw.push_back(ti->ti_Data);
    if (!cl && id)
        cl = FindClass(reinterpret_cast<const char *>(id));
    if (cl == &link_class)
        return link_gadget(t);
    if (cl == &string_class)
    {
        record_string_tags(t);
        string_gadget.header.o_Class = cl;
        return string_object;
    }
#ifdef HAS_BITMAP_HANDOFF
    if (cl == &picture_class)
    {
        opSet m = { OM_NEW, t, nullptr };
        return reinterpret_cast<Object *>(picture_dispatch(reinterpret_cast<Object *>(cl), reinterpret_cast<Msg>(&m)));
    }
#endif
    if (!cl || !class_rec(nullptr, cl))
        return nullptr;   /* a native class: only what it got is looked at */
    if (constructor_override)
        cl = constructor_override;
    opSet m = { OM_NEW, t, nullptr };
    IPTR r = m68k_class_hook(&cl->cl_Dispatcher, reinterpret_cast<Object *>(cl), reinterpret_cast<Msg>(&m));
    native_results.push_back(r);
    return reinterpret_cast<Object *>(r);
}

#undef NULL
#define NULL nullptr
#include "intern.inc"
static BOOL method_out(M68KEmuContext *, ULONG, Msg, MethodShadows *);
static void method_done(M68KEmuContext *, const MethodShadows *);
/* No window.class objects in this fixture. */
struct WindowClose { int unused; };
static IPTR window_close_method(M68KEmuContext *, ULONG, APTR, ULONG, Class *, WindowClose *) { return TRUE; }
static BOOL window_close_finish(M68KEmuContext *, const WindowClose *) { return TRUE; }
static BOOL window_super_ready(M68KEmuContext *, ULONG, APTR, ULONG, Class *, WindowClose *) { return TRUE; }
static void window_super_finish(M68KEmuContext *, ULONG, APTR, ULONG, const WindowClose *) {}
static BOOL window_dispose_refused(const M68KTaskState *, APTR) { return FALSE; }
#include "boopsi.inc"
#include "shadow.inc"

#ifdef HAS_BITMAP_HANDOFF
static BitMap *m68k_bitmap_in(M68KEmuContext *c, ULONG addr, BitMap *) { return shadow_lookup(c, addr); }
static BitMap *AllocBitMap(ULONG width, ULONG rows, ULONG depth, ULONG flags, BitMap *friend_bitmap)
{
    if (width != 32 || rows != 2 || depth != 2 || flags != BMF_CLEAR || friend_bitmap)
        std::abort();
    std::memset(rasters, 0, sizeof(rasters));
    bitmap = {4, 2, BMF_STANDARD, 2, 0, {rasters[0], rasters[1]}};
    return &bitmap;
}
static ULONG shadow_register(M68KEmuContext *c, ULONG addr, void *p, UWORD type)
{
    if (c->num_shadows == std::size(c->shadow_map))
        return 0;
    add_shadow(addr, p, type);
    return addr;
}
static void shadow_remove(M68KEmuContext *, ULONG addr) { remove_shadow(addr); }

/* the layout rows name their field tables, which this fixture does not use */
static constexpr const M68KFieldMap *shadow_fields_GadgetInfo = nullptr;
static constexpr const M68KFieldMap *shadow_fields_DrawInfo = nullptr;
static const M68KStructLayout *shadow_find_layout(const char *name)
{
    static const M68KStructLayout layouts[] = {
#include "method-layouts.inc"
    };
    auto i = std::find_if(std::begin(layouts), std::end(layouts),
                          [name](const M68KStructLayout &l) { return !std::strcmp(name, l.name); });
    return i == std::end(layouts) ? nullptr : i;
}

static ULONG shadow_create(M68KEmuContext *c, const M68KStructLayout *layout, void *p)
{
    ULONG addr = native_to_m68k(c, p, layout->shadow_type);
    if (addr)
        return addr;
    addr = M68KEmu_HeapAlloc(c, layout->m68k_size, MEMF_CLEAR);
    return shadow_register(c, addr, p, layout->shadow_type);
}

static ULONG shadow_create_by_name(M68KEmuContext *c, const char *name, void *native)
{
    if (const auto *layout = shadow_find_layout(name))
        return shadow_create(c, layout, native);
    ULONG mb = M68KEmu_HeapAlloc(c, 40, MEMF_CLEAR);
    add_shadow(mb, native, 9);
    return mb;
}
static void shadow_destroy(M68KEmuContext *c, const M68KStructLayout *layout, ULONG mb)
{
    remove_shadow(mb);
    if (layout)
        M68KEmu_HeapFree(c, mb, layout->m68k_size);
}
static void CopyMem(const void *src, void *dst, ULONG size) { std::memcpy(dst, src, size); }
static ULONG value_to_m68k(M68KEmuContext *, IPTR value) { return (ULONG)value; }
#include "bitmap-planes.inc"
#include "bitmap-methods.inc"
#else
static IPTR do_method(M68KEmuContext *, ULONG, Object *, ULONG, Window *, Requester *, BOOL) { std::abort(); }
#endif

struct Layer {};
static RastPort *painted;
static void SetAPen(RastPort *rp, ULONG pen)
{
    painted = rp;
    rp->FgPen = static_cast<BYTE>(pen);
}
static void SetABPenDrMd(RastPort *, ULONG, ULONG, ULONG) { std::abort(); }
static void SetFont(RastPort *, TextFont *) { std::abort(); }
static void InitRastPort(RastPort *) { std::abort(); }
#include "method-functions.inc"

static unsigned checks;
#define CHECK(condition) do { ++checks; if (!(condition)) { \
    std::fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #condition); std::exit(1); } } while (0)

static void w32(ULONG a, ULONG v) { arena[a] = v >> 24; arena[a + 1] = v >> 16; arena[a + 2] = v >> 8; arena[a + 3] = v; }

/* a 68k class: its m68k IClass at mc with the dispatcher entry, a native class with the class hook, both known */
static Class *make(ULONG mc, ULONG entry)
{
    Class *cl = new Class{ { nullptr, nullptr }, nullptr, nullptr, mc };
    recs.push_back({ &ctx, mc, cl, 0, nullptr });
    cl->cl_Dispatcher.h_Data = nullptr;
    w32(mc + CL_ENTRY, entry);
    add_shadow(mc, cl, SHADOW_BCLASS);
    return cl;
}

static IPTR new_object(ULONG mc, ULONG tags = 0x2000)
{
    FakeCpu c = {};
    c.a[0] = mc;
    c.a[2] = tags;
    return m68k_NewObjectA(&ctx, &c);
}
static IPTR call(IPTR (*f)(M68KEmuContext *, void *), ULONG a0, ULONG a1 = 0, ULONG d0 = 0)
{
    FakeCpu c = {};
    c.a[0] = a0;
    c.a[1] = a1;
    c.d[0] = d0;
    return f(&ctx, &c);
}

struct Seen { ULONG cls, id, a, b, obj; };
static std::vector<Seen> seen;

static void test_invalid_previous(ULONG tags, ULONG head)
{
    /* A recording class never dereferences invalid addresses on the old path. */
    Class recorder = { {}, nullptr, "record", 0x0d40 };
    add_shadow(recorder.m68k, &recorder, SHADOW_BCLASS);
    auto refused = [&](ULONG addr) {
        native_saw.clear();
        w32(tags + 4, addr);
        CHECK(!new_object(recorder.m68k, tags) && native_saw.empty());
    };
    refused(ctx.mem_size);
    refused(ctx.mem_size - 2);
    ctx.low_guard = TRUE;
    refused(4);
    ctx.low_guard = FALSE;
    w32(head, head + 8);
    refused(head);
    w32(head, 0);
    w32(tags + 8, GA_Previous);
    w32(tags + 12, head + 8);
    w32(tags + 16, TAG_DONE);
    refused(head);
    w32(tags + 8, TAG_DONE);
    remove_shadow(recorder.m68k);
}

static void test_previous()
{
    constexpr ULONG tags = 0x3800, message = 0x3840, head = 0x30000, canary = 0x00bf5326;
    constexpr ULONG first = 0x31020, second = 0x32040, third = 0x33060;
    ExtGadget a = {}, b = {}, c = {};
    add_shadow(link_class.m68k, &link_class, SHADOW_BCLASS);
    w32(tags, GA_Previous);
    w32(tags + 4, head);
    w32(tags + 8, TAG_DONE);
    w32(head, 0);
    w32(head + 4, canary);

    link_result = &a;
    standins[&a] = first;
    CHECK(new_object(link_class.m68k, tags) == first && m68k_read32(&ctx, head) == first &&
          m68k_read32(&ctx, head + 4) == canary && !a.NextGadget);
    add_shadow(first, &a, SHADOW_BOBJ);

    link_result = &b;
    fail_after_link = true;
    CHECK(!new_object(link_class.m68k, tags) && m68k_read32(&ctx, head) == first &&
          m68k_read32(&ctx, head + 4) == canary);
    fail_after_link = false;
    /* No stand-in for b yet. A mapping failure must also leave the head alone. */
    CHECK(!new_object(link_class.m68k, tags) && m68k_read32(&ctx, head) == first &&
          m68k_read32(&ctx, head + 4) == canary);

    standins[&b] = second;
    CHECK(new_object(link_class.m68k, tags) == second && m68k_read32(&ctx, head) == second &&
          m68k_read32(&ctx, head + 4) == canary && b.NextGadget == &a &&
          m68k_read32(&ctx, second) == first);
    add_shadow(second, &b, SHADOW_BOBJ);

    /* A mapped predecessor reaches the class and passes on the inherited successor. */
    link_result = &c;
    standins[&c] = third;
    w32(tags + 4, second);
    CHECK(new_object(link_class.m68k, tags) == third && native_saw.size() == 1 &&
          native_saw.front() == reinterpret_cast<IPTR>(&b) && b.NextGadget == &c &&
          c.NextGadget == &a);

    /* A new OM_NEW message sent directly to the superclass has its own tag list. */
    remove_shadow(first);
    w32(tags + 4, head);
    w32(message, OM_NEW);
    w32(message + 4, message + 16);
    w32(message + 16, TAG_MORE);
    w32(message + 20, tags);
    FakeCpu cpu = {};
    cpu.a[0] = cpu.a[2] = link_class.m68k;
    cpu.a[1] = message;
    link_result = &a;
    w32(head, 0);
    CHECK(thunk_boopsi_dispatch(&ctx, &cpu) == first && m68k_read32(&ctx, head) == first &&
          m68k_read32(&ctx, head + 4) == canary);

    remove_shadow(second);
    remove_shadow(link_class.m68k);
    standins.erase(&c);
    standins.erase(&b);
    standins.erase(&a);
    link_result = nullptr;
    test_invalid_previous(tags, head);
}

static bool forward_edit_hook(Class *subclass, ULONG attrs, ULONG hook)
{
    /* Forward the very same OM_NEW. Only the native superclass loses the tag. */
    bool intact = false;
    const ULONG entry = m68k_read32(&ctx, subclass->m68k + CL_ENTRY);
    Class *const super = subclass->cl_Super;
    subclass->cl_Super = &string_class;
    dispatchers[entry] = [&](const ULONG *regs) -> ULONG {
        ULONG list = m68k_read32(&ctx, regs[9] + 4);
        intact = list == attrs && m68k_read32(&ctx, list + 8) == STRINGA_EditHook &&
            m68k_read32(&ctx, list + 12) == hook;
        FakeCpu cpu = {{}, {string_class.m68k, regs[9], regs[10]}};
        return static_cast<ULONG>(thunk_boopsi_dispatch(&ctx, &cpu));
    };
    new_object(subclass->m68k, attrs);
    dispatchers.erase(entry);
    subclass->cl_Super = super;
    return intact && m68k_read32(&ctx, attrs + 8) == STRINGA_EditHook &&
        m68k_read32(&ctx, attrs + 12) == hook;
}

static void test_edit_hook(Class *subclass)
{
    constexpr ULONG attrs = 0x3800, message = 0x3840, mo = 0x6600;
    constexpr ULONG hook = 0x21000, text = 0x21040;
    w32(attrs, STRINGA_MaxChars);
    w32(attrs + 4, 24);
    w32(attrs + 8, STRINGA_EditHook);
    w32(attrs + 12, hook);
    w32(attrs + 16, STRINGA_TextVal);
    w32(attrs + 20, text);
    w32(attrs + 24, TAG_DONE);
    auto filtered = [] {
        return string_tags.size() == 2 && string_tags[0].ti_Tag == STRINGA_MaxChars &&
            string_tags[0].ti_Data == 24 && string_tags[1].ti_Tag == STRINGA_TextVal &&
            string_tags[1].ti_Data == reinterpret_cast<IPTR>(arena + text);
    };
    add_shadow(string_class.m68k, &string_class, SHADOW_BCLASS);
    add_shadow(mo, string_object, SHADOW_BOBJ);
    standins[string_object] = mo;
    w32(mo - 4, string_class.m68k);
    CHECK(new_object(string_class.m68k, attrs) == mo && filtered());
    string_tags.clear();
    CHECK(call(m68k_SetAttrsA, mo, attrs) && filtered());
    string_tags.clear();
    FakeCpu set = {{}, {mo, 0, 0, attrs}};
    CHECK(m68k_SetGadgetAttrsA(&ctx, &set) && filtered());
    for (ULONG method : {OM_SET, OM_UPDATE})
    {
        string_tags.clear();
        w32(message, method);
        w32(message + 4, attrs);
        FakeCpu cpu = {{}, {string_class.m68k, message, mo}};
        CHECK(thunk_boopsi_dispatch(&ctx, &cpu) && filtered());
    }
    call(m68k_DisposeObject, mo);
    standins.erase(string_object);

    string_tags.clear();
    CHECK(forward_edit_hook(subclass, attrs, hook) && filtered());

    /* The same with an entry left at the hook's address by another object. */
    int other = 0;
    string_tags.clear();
    add_shadow(hook, &other, SHADOW_BOBJ);
    CHECK(forward_edit_hook(subclass, attrs, hook) && filtered());
    remove_shadow(hook);
    remove_shadow(string_class.m68k);
}

static void test_native_hooks()
{
    constexpr ULONG attrs = 0x3800, hook = 0x21000;
    w32(attrs + 4, hook);
    w32(attrs + 8, TAG_DONE);
    for (ULONG tag : {WINDOW_IDCMPHook, PGA_DisplayHook, SA_AlphaPreCompositingHook})
    {
        w32(attrs, tag);
        TagItem *tags = tags_in(&ctx, attrs, 0);
        TagItem *state = tags;
        CHECK(tags && !NextTagItem(&state));
        FreeVec(tags);
    }
    for (ULONG tag : {GA_BackFill, WA_BackFill})
    {
        w32(attrs, tag);
        w32(attrs + 4, static_cast<ULONG>(reinterpret_cast<IPTR>(LAYERS_NOBACKFILL)));
        w32(attrs + 8, tag);
        w32(attrs + 12, hook);
        w32(attrs + 16, TAG_DONE);
        TagItem *tags = tags_in(&ctx, attrs, 0);
        CHECK(tags && tags[0].ti_Tag == tag && tags[1].ti_Tag == tag &&
              tags[0].ti_Data == reinterpret_cast<IPTR>(LAYERS_NOBACKFILL) &&
              tags[1].ti_Data == reinterpret_cast<IPTR>(LAYERS_BACKFILL));
        FreeVec(tags);
    }

    /* A list kept for a 68k class: the program's hook is known by its value,
       not by what an entry at its address names. */
    int other = 0;
    add_shadow(hook, &other, SHADOW_BOBJ);
    ctx.tags_keep_guest = TRUE;
    for (ULONG tag : {GA_BackFill, WA_BackFill, WINDOW_IDCMPHook, STRINGA_EditHook,
                      PGA_DisplayHook, SA_AlphaPreCompositingHook})
    {
        w32(attrs, tag);
        w32(attrs + 4, hook);
        w32(attrs + 8, TAG_DONE);
        TagItem *tags = tags_in(&ctx, attrs, 0);
        CHECK(tags && tags[0].ti_Tag == tag &&
              tags[0].ti_Data == reinterpret_cast<IPTR>(arena + hook));
        FreeVec(tags);
    }
    ctx.tags_keep_guest = FALSE;
    remove_shadow(hook);
}

#ifdef HAS_BITMAP_HANDOFF
static unsigned test_bitmap_handoff(Class *subclass)
{
    enum Route { SET_ATTRS, SET_GADGET_ATTRS, NEW_OBJECT, DO_METHOD, SUPER_NEW, SUPER_SET,
                 COERCE_NEW, COERCE_SET, DEST_BITMAP, CLASS_BITMAP };
    const struct { Route route; const char *name; } cases[] = {
        { SET_ATTRS, "SetAttrsA" },
        { SET_GADGET_ATTRS, "SetGadgetAttrsA" },
        { NEW_OBJECT, "NewObjectA" },
        { DO_METHOD, "DoMethod OM_SET" },
        { SUPER_NEW, "DoSuperMethod OM_NEW (forwarded message)" },
        { SUPER_SET, "DoSuperMethod OM_SET (forwarded message)" },
        { COERCE_NEW, "CoerceMethod OM_NEW (fresh message)" },
        { COERCE_SET, "CoerceMethod OM_SET (fresh message)" },
        { DEST_BITMAP, "PDTA_DestBitMap control" },
        { CLASS_BITMAP, "PDTA_ClassBitMap control" },
    };
    constexpr ULONG attrs = 0x3700, message = 0x3740, more = 0x3780;
    constexpr ULONG entry = 0x9200;
    unsigned failed = 0;
    /* Earlier cases use synthetic addresses for their objects and messages.
       Start above them, in the range where tag translation resolves shadows. */
    heap_free.clear();
    heap_top = M68KEMU_HEAP_BASE + 0x4000;
    add_shadow(picture_class.m68k, &picture_class, SHADOW_BCLASS);
    subclass->cl_Super = &picture_class;

    for (const auto &test : cases)
    {
        const bool guest = test.route >= SUPER_NEW && test.route <= COERCE_SET;
        const bool fresh = test.route == COERCE_NEW || test.route == COERCE_SET;
        const bool create = test.route == NEW_OBJECT || test.route == SUPER_NEW || test.route == COERCE_NEW;
        const bool adopts = test.route < DEST_BITMAP;
        const ULONG tag = adopts ? PDTA_BitMap : test.route == DEST_BITMAP ? PDTA_DestBitMap : PDTA_ClassBitMap;
        const ULONG mc = guest ? subclass->m68k : picture_class.m68k;
        bool guest_saw_projection = false;
        ULONG mo = 0;
        ULONG mb = 0;
        bitmap_frees = 0;
        restored_at_dispatch = restored_at_free = class_bitmap_received = FALSE;
        picture_bitmap = nullptr;

        dispatchers[entry] = [&](const ULONG *regs) -> ULONG {
            const ULONG id = m68k_read32(&ctx, regs[9]);
            const ULONG list = m68k_read32(&ctx, regs[9] + 4);
            FakeCpu cpu = {};
            cpu.a[0] = picture_class.m68k;
            cpu.a[1] = regs[9];
            cpu.a[2] = regs[10];
            if (list == attrs)
                guest_saw_projection = ctx.bitmap_planes &&
                    m68k_read32(&ctx, list) == TAG_MORE && m68k_read32(&ctx, list + 4) == more &&
                    m68k_read32(&ctx, more) == PDTA_BitMap && m68k_read32(&ctx, more + 4) == mb &&
                    bitmap.Planes[0] == arena + m68k_read32(&ctx, mb + 8) &&
                    bitmap.Planes[1] == arena + m68k_read32(&ctx, mb + 12);
            if (fresh && list == attrs)
            {
                w32(message, id);
                w32(message + 4, list);
                cpu.a[1] = message;
            }
            return (ULONG)thunk_boopsi_dispatch(&ctx, &cpu);
        };
        if (!create)
            mo = (ULONG)new_object(mc, 0);
        FakeCpu alloc = {{32, 2, 2, BMF_CLEAR}, {}};
        mb = (ULONG)thunk_gfx_AllocBitMap_m(&ctx, &alloc);
        const ULONG p0 = m68k_read32(&ctx, mb + 8), p1 = m68k_read32(&ctx, mb + 12);
        CHECK(mb >= M68KEMU_HEAP_BASE && mb < ctx.mem_size &&
              m68k_to_host_or_shadow(&ctx, mb) == &bitmap);
        CHECK(p0 && p1 && ctx.bitmap_planes && bitmap.Planes[0] == arena + p0 && bitmap.Planes[1] == arena + p1);
        std::memset(arena + p0, 0xa5, sizeof(rasters[0]));
        std::memset(arena + p1, 0x5a, sizeof(rasters[1]));
        w32(attrs, TAG_MORE);
        w32(attrs + 4, more);
        w32(more, tag);
        w32(more + 4, mb);
        w32(more + 8, TAG_DONE);

        IPTR result = 1;
        if (create)
            mo = (ULONG)new_object(mc, attrs);
        else if (test.route == SET_GADGET_ATTRS)
        {
            FakeCpu cpu = {{}, {mo, 0, 0, attrs}};
            result = m68k_SetGadgetAttrsA(&ctx, &cpu);
        }
        else if (test.route == DO_METHOD)
        {
            w32(message, OM_SET);
            w32(message + 4, attrs);
            FakeCpu cpu = {{}, {mc, message, mo}};
            result = thunk_boopsi_dispatch(&ctx, &cpu);
        }
        else
            result = call(m68k_SetAttrsA, mo, attrs);

        const bool held = ctx.bitmap_planes && bitmap.Planes[0] == arena + p0 && bitmap.Planes[1] == arena + p1;
        const bool offered = picture_bitmap == &bitmap;
        call(m68k_DisposeObject, mo);
        UBYTE expected[2][8];
        std::memset(expected[0], 0xa5, sizeof(expected[0]));
        std::memset(expected[1], 0x5a, sizeof(expected[1]));
        const bool disposed_safely = offered && restored_at_dispatch && restored_at_free &&
            bitmap_frees == 1 && !ctx.bitmap_planes && !m68k_read32(&ctx, mb + 8) &&
            !m68k_read32(&ctx, mb + 12) && !std::memcmp(rasters, expected, sizeof(rasters));
        const bool kept_by_caller = held && !offered && !bitmap_frees && ctx.bitmap_planes &&
            class_bitmap_received == (test.route == CLASS_BITMAP);
        const bool ok = mo == picture_addr && result && (!guest || guest_saw_projection) &&
            (adopts ? disposed_safely : kept_by_caller);
        std::printf("%s %s\n", ok ? "PASS" : "FAIL", test.name);
        if (!ok)
            std::printf("  object=%x result=%llu guest_projection=%d offered=%d restored_at_dispatch=%d "
                        "restored_at_free=%d frees=%u record_live=%d class_bitmap_received=%d\n",
                        mo, (unsigned long long)result, guest_saw_projection, offered, restored_at_dispatch,
                        restored_at_free, bitmap_frees, ctx.bitmap_planes != nullptr, class_bitmap_received);
        failed += !ok;
        m68k_bitmap_cleanup(&ctx);
        remove_shadow(mb);
        standins.erase(picture_object);
        dispatchers.erase(entry);
    }

    remove_shadow(picture_class.m68k);
    std::printf("m68kemu bitmap hand-back: %zu cases, %u failed\n", sizeof(cases) / sizeof(cases[0]), failed);
    return failed;
}
#endif

static bool released(ULONG addr)
{
    const auto block = std::make_pair(ULONG{M68K_SIZEOF_RASTPORT}, addr);
    return addr && !shadow_lookup(&ctx, addr) &&
           std::find(heap_free.begin(), heap_free.end(), block) != heap_free.end();
}

static void test_image_draw(Class *cl, Object *obj)
{
    Layer clip;
    RastPort rp = {};
    rp.Layer = &clip;
    rp.cp_x = -17;
    add_shadow(0x4100, &clip, M68K_SHADOW_LAYER);
    static DrawInfo info = {};
    impDraw draw = { IM_DRAW, &rp, {-12, 27}, 0x12345678, &info, {} };
    impDraw frame = { IM_DRAWFRAME, &rp, {8, -2}, 3, &info, {319, 147} };
    ULONG port = 0;
    bool framed = false;
    painted = nullptr;
    dispatchers[0x9200] = [&](const ULONG *regs) -> ULONG {
        const ULONG m = regs[9];
        const ULONG mrp = m68k_read32(&ctx, m + 4);
        const ULONG di = m68k_read32(&ctx, m + 16);
        CHECK(mrp && shadow_lookup(&ctx, mrp).p == &rp && regs[10] == standins.at(obj));
        CHECK(di && shadow_lookup(&ctx, di).p == &info);
        if (m68k_read32(&ctx, m) == IM_DRAWFRAME)
        {
            CHECK(mrp == port && m68k_read32(&ctx, m + 8) == 0x0008fffe);
            CHECK(m68k_read16(&ctx, m + 20) == 319 && m68k_read16(&ctx, m + 22) == 147);
            framed = true;
            return 1;
        }
        port = mrp;
        CHECK(m68k_read32(&ctx, m) == IM_DRAW && m68k_read32(&ctx, m + 8) == 0xfff4001b);
        CHECK(m68k_read32(&ctx, m + 12) == draw.imp_State);
        CHECK(m68k_read32(&ctx, port) == 0x4100 && m68k_read16(&ctx, port + 36) == 0xffef);
        m68k_class_hook(&cl->cl_Dispatcher, obj, reinterpret_cast<Msg>(&frame));
        CHECK(framed && shadow_lookup(&ctx, port).p == &rp);
        FakeCpu cpu = {};
        cpu.a[1] = port;
        cpu.d[0] = 7;
        thunk_gfx_SetAPen(&ctx, &cpu);
        CHECK(painted == &rp && painted->Layer == &clip && arena[port + 25] == 7);
        return 1;
    };
    m68k_class_hook(&cl->cl_Dispatcher, obj, reinterpret_cast<Msg>(&draw));
    CHECK(rp.FgPen == 7 && released(port));
    remove_shadow(0x4100);
}

static void test_image_positions(Class *cl, Object *obj)
{
    RastPort rp = {};
    add_shadow(0x4200, &rp, SHADOW_NATIVE_RP);
    dispatchers[0x9200] = [&](const ULONG *regs) -> ULONG {
        const ULONG m = regs[9];
        const ULONG id = m68k_read32(&ctx, m);
        const bool erase = id == IM_ERASE || id == IM_ERASEFRAME;
        const ULONG point = m + ((erase) ? 8 : 4);
        if (erase)
            CHECK(m68k_read32(&ctx, m + 4) == 0x4200);
        CHECK(m68k_read32(&ctx, point) == 0xfffe0003);
        if (id == IM_ERASEFRAME || id == IM_HITFRAME)
            CHECK(m68k_read32(&ctx, point + 4) == 0x00230012);
        return 1;
    };
    for (ULONG id : {IM_ERASE, IM_ERASEFRAME})
    {
        impErase erase = {id, &rp, {-2, 3}, {35, 18}};
        m68k_class_hook(&cl->cl_Dispatcher, obj, reinterpret_cast<Msg>(&erase));
    }
    for (ULONG id : {IM_HITTEST, IM_HITFRAME})
    {
        impHitTest hit = {id, {-2, 3}, {35, 18}};
        m68k_class_hook(&cl->cl_Dispatcher, obj, reinterpret_cast<Msg>(&hit));
    }
    remove_shadow(0x4200);
}

static void test_gadget_render(Class *cl, Object *obj)
{
    RastPort original = {}, clone = {};
    static DrawInfo di = {};
    GadgetInfo gi = {};
    gi.gi_RastPort = &original;
    gi.gi_DrInfo = &di;
    gi.gi_Domain = {-1, 2, 200, 80};
    gi.gi_Pens = {3, 5};
    gpRender render = {GM_RENDER, &gi, &clone, 2};
    ULONG port = 0, source = 0, info = 0;
    dispatchers[0x9200] = [&](const ULONG *regs) -> ULONG {
        const ULONG m = regs[9];
        port = m68k_read32(&ctx, m + 8);
        info = m68k_read32(&ctx, m + 4);
        CHECK(info && shadow_lookup(&ctx, info).p == &gi);
        source = m68k_read32(&ctx, info + 12);
        CHECK(source && resolve_rp(&ctx, source) == &original);
        CHECK(port && resolve_rp(&ctx, port) == &clone && m68k_read32(&ctx, m + 12) == 2);
        CHECK(m68k_read32(&ctx, info + 20) == 0xffff0002);
        CHECK(m68k_read32(&ctx, info + 24) == 0x00c80050);
        CHECK(m68k_read16(&ctx, info + 28) == 0x0305);
        CHECK(shadow_lookup(&ctx, m68k_read32(&ctx, info + 30)).p == &di);
        return 1;
    };
    m68k_class_hook(&cl->cl_Dispatcher, obj, reinterpret_cast<Msg>(&render));
    CHECK(released(port) && released(source) && !shadow_lookup(&ctx, info));
}

static void test_gadget_info(Class *cl, Object *obj)
{
    GadgetInfo gi = {};
    gpLayout layout = {GM_LAYOUT, &gi, 1};
    gpGoInactive inactive = {GM_GOINACTIVE, &gi, 1};
    gpInput input = {GM_GOACTIVE, &gi, nullptr, nullptr, {-1, 4}, nullptr};
    opSet set = {OM_SET, nullptr, &gi};
    dispatchers[0x9200] = [&](const ULONG *regs) -> ULONG {
        const ULONG m = regs[9];
        const ULONG id = m68k_read32(&ctx, m);
        const ULONG info = m68k_read32(&ctx, m + ((id == OM_SET) ? 8 : 4));
        CHECK(info && shadow_lookup(&ctx, info).p == &gi);
        if (id == GM_LAYOUT || id == GM_GOINACTIVE)
            CHECK(m68k_read32(&ctx, m + 8) == 1);
        if (id == GM_GOACTIVE || id == GM_HANDLEINPUT)
            CHECK(m68k_read32(&ctx, m + 16) == 0xffff0004);
        return 1;
    };
    auto send = [&](auto &msg) {
        m68k_class_hook(&cl->cl_Dispatcher, obj, reinterpret_cast<Msg>(&msg));
    };
    send(layout);
    send(inactive);
    send(input);
    input.MethodID = GM_HANDLEINPUT;
    send(input);
    send(set);
}

static void test_render_methods(Class *cl)
{
    Class image = {{}, nullptr, "imageclass", 0};
    Class gadget = {{}, nullptr, "gadgetclass", 0};
    Object obj = {};
    standins[&obj] = 0x4300;
    cl->cl_Super = &image;
    test_image_draw(cl, &obj);
    test_image_positions(cl, &obj);
    cl->cl_Super = &gadget;
    test_gadget_render(cl, &obj);
    test_gadget_info(cl, &obj);
    cl->cl_Super = nullptr;
    standins.erase(&obj);
    dispatchers.erase(0x9200);
}

int main()
{
    Class *g = make(0x0e00, 0x9000), *g2 = make(0x0e40, 0x9100), *h = make(0x0e80, 0x9200);
    for (auto &r : recs)
        r.native->cl_Dispatcher.h_Data = &r;
    ULONG next = 0x7000;
    auto alloc_obj = [&](ULONG mc) { ULONG mo = next; next += 0x100; w32(mo - 4, mc); return mo; };
    /* G and G2 allocate their objects themselves; their other methods are recorded */
    auto guest = [&](ULONG mc) {
        return [&, mc](const ULONG *r) -> ULONG {
            ULONG id = m68k_read32(&ctx, r[9]);
            if (id == OM_NEW)
                return alloc_obj(mc);
            seen.push_back({ r[8], id, m68k_read32(&ctx, r[9] + 4), m68k_read32(&ctx, r[9] + 8), r[10] });
            if (id == OM_GET && m68k_in_mem(&ctx, m68k_read32(&ctx, r[9] + 8), 4))
                w32(m68k_read32(&ctx, r[9] + 8), 0x55);
            return id == OM_SET ? 7u : 1u;
        };
    };
    dispatchers[0x9000] = guest(0x0e00);
    dispatchers[0x9100] = guest(0x0e40);
    /* H's root reaches native rootclass: its object has a native counterpart */
    static struct { _Object h; int body; } hobj = { { { nullptr, nullptr }, h }, 0 };   /* H's native object, with its header */
    int &hnative = hobj.body;
    dispatchers[0x9200] = [&](const ULONG *) -> ULONG { add_shadow(0x6000, &hnative, 31); standins[&hnative] = 0x6000; return 0x6000; };

    /* 1: an object G makes itself goes to the 68k caller only; native Intuition got 0 */
    IPTR mo = new_object(0x0e00);
    CHECK(mo == 0x7000 && guest_owned(&ctx, 0x7000));
    CHECK(native_results.size() == 1 && native_results[0] == 0 && native_dispose == 0 && keep_discards == 1 && keep_adopts == 0);
    CHECK(the_ts->msgdepth == 0);

    /* 2: GetAttr and SetAttrsA run OM_GET and OM_SET in G, with the program's own storage and tags */
    w32(0x3000, 0);
    CHECK(call(m68k_GetAttr, mo, 0x3000, 0x8042dc1b) == 1 && m68k_read32(&ctx, 0x3000) == 0x55);
    CHECK(seen.size() == 1 && seen[0].cls == 0x0e00 && seen[0].id == OM_GET && seen[0].a == 0x8042dc1b && seen[0].b == 0x3000 && seen[0].obj == mo);
    CHECK(call(m68k_SetAttrsA, mo, 0x2400) == 7);
    CHECK(seen.size() == 2 && seen[1].id == OM_SET && seen[1].a == 0x2400 && seen[1].b == 0 && seen[1].obj == mo);
    CHECK(native_setattrs == 0 && native_getattr == 0);

    /* 3: DisposeObject runs OM_DISPOSE in G once and forgets the object; native DisposeObject is not called */
    call(m68k_DisposeObject, mo);
    CHECK(seen.size() == 3 && seen[2].id == OM_DISPOSE && seen[2].obj == mo && !guest_owned(&ctx, mo) && native_dispose == 0);
    call(m68k_DisposeObject, mo);
    CHECK(seen.size() == 3);

    /* 4: an address it did not hand out is never taken for such an object */
    CHECK(call(m68k_SetAttrsA, 0x7800, 0x2400) == 0 && call(m68k_GetAttr, 0x7800, 0x3000, 1) == 0);
    call(m68k_DisposeObject, 0x7800);
    CHECK(seen.size() == 3 && native_setattrs == 0 && native_getattr == 0 && native_dispose == 0);

    /* 5: an object with a native counterpart behaves as before */
    mo = new_object(0x0e80);
    CHECK(mo == 0x6000 && !guest_owned(&ctx, 0x6000) && native_results.back() == (IPTR)&hnative && keep_adopts == 1);
    CHECK(call(m68k_SetAttrsA, 0x6000, 0x2400) == 1 && native_setattrs == 1 && call(m68k_GetAttr, 0x6000, 0x3000, 1) == 1 && native_getattr == 1);
    call(m68k_DisposeObject, 0x6000);
    CHECK(native_dispose == 1 && forgets == 1 && seen.size() == 3);

    /* 6: a dispatcher that returns 0: NewObjectA returns 0, nothing is kept */
    dispatchers[0x9100] = [](const ULONG *) -> ULONG { return 0; };
    CHECK(new_object(0x0e40) == 0 && !guest_owned(&ctx, 0));
    dispatchers[0x9100] = guest(0x0e40);

    /* 7: a NewObjectA from inside G's OM_NEW keeps its own result; G's own result is the outer one */
    ULONG inner = 0;
    dispatchers[0x9000] = [&](const ULONG *r) -> ULONG {
        if (m68k_read32(&ctx, r[9]) != OM_NEW)
            return 1;
        inner = (ULONG)new_object(0x0e40);
        return alloc_obj(0x0e00);
    };
    mo = new_object(0x0e00);
    CHECK(inner && guest_owned(&ctx, inner) && mo && mo != inner && guest_owned(&ctx, mo) && m68k_read32(&ctx, mo - 4) == 0x0e00);
    CHECK(the_ts->msgdepth == 0);

    /* 8: an OM_NEW the class hook runs for another class than the one asked for is not handed on */
    ULONG wrong_class_result = 0;
    dispatchers[0x9100] = [&](const ULONG *) { return wrong_class_result = alloc_obj(0x0e40); };
    constructor_override = g2;
    CHECK(new_object(0x0e00) == 0 && wrong_class_result && !guest_owned(&ctx, wrong_class_result) && logs.empty());
    constructor_override = nullptr;
    dispatchers[0x9100] = guest(0x0e40);

    /* 9: only an object of the class asked for, with its header in 68k memory, is handed out */
    dispatchers[0x9000] = [&](const ULONG *r) -> ULONG {
        return m68k_read32(&ctx, r[9]) == OM_NEW ? alloc_obj(0x0e40) : 1u;   /* an object of another class */
    };
    CHECK(new_object(0x0e00) == 0 && logs.size() == 1 && logs[0].find("not an object of its own") != std::string::npos);
    dispatchers[0x9000] = [](const ULONG *r) -> ULONG { return m68k_read32(&ctx, r[9]) == OM_NEW ? 0x7a01u : 1u; };   /* odd */
    CHECK(new_object(0x0e00) == 0 && !guest_owned(&ctx, 0x7a01));
    dispatchers[0x9000] = [](const ULONG *r) -> ULONG { return m68k_read32(&ctx, r[9]) == OM_NEW ? 4u : 1u; };   /* header outside memory */
    CHECK(new_object(0x0e00) == 0 && !guest_owned(&ctx, 4) && logs.size() == 1);

    /* 10: an address handed out before and returned again stays one entry */
    dispatchers[0x9000] = guest(0x0e00);
    mo = new_object(0x0e00);
    ULONG again = (ULONG)mo;
    dispatchers[0x9000] = [&](const ULONG *r) -> ULONG { return m68k_read32(&ctx, r[9]) == OM_NEW ? again : 1u; };
    CHECK(new_object(0x0e00) == again);
    int entries = 0;
    for (UWORD i = 0; i < ctx.num_gobjs; i++) entries += (*gobj_slot(&ctx, i) == again);
    CHECK(entries == 1);
    dispatchers[0x9000] = guest(0x0e00);

    /* 11: methods run only while the class lives, found as a class */
    size_t n = seen.size();
    remove_shadow(0x0e00);
    CHECK(call(m68k_SetAttrsA, again, 0x2400) == 0 && seen.size() == n);
    add_shadow(0x0e00, g, 42);   /* the same address registered as another kind */
    CHECK(call(m68k_GetAttr, again, 0x3000, 1) == 0 && seen.size() == n);
    remove_shadow(0x0e00);
    add_shadow(0x0e00, g, SHADOW_BCLASS);
    CHECK(call(m68k_SetAttrsA, again, 0x2400) == 7 && seen.size() == n + 1);

    /* 12: an address shadowed as anything takes the old path, even if it was handed out before */
    add_shadow(again, &hnative, 31);
    int before_native = native_setattrs;
    CHECK(call(m68k_SetAttrsA, again, 0x2400) == (IPTR)(before_native + 1) && seen.size() == n + 1);
    remove_shadow(again);

    /* 13: translated for native code each value counts by itself: such an object becomes NULL (logged once), other values as before */
    static int native_s;
    const ULONG hg = 0x20100;                          /* such an object, in the program's heap */
    w32(hg - 4, 0x0e00);
    CHECK(guest_own(&ctx, hg));
    add_shadow(0x20800, &native_s, 31);                 /* a native object's stand-in */
    std::memset(arena + 0x2d00, 0, 0x100);
    auto put = [](ULONG a, std::initializer_list<std::pair<ULONG, ULONG>> items) { for (auto &i : items) { w32(a, i.first); w32(a + 4, i.second); a += 8; } };
    size_t lt = logs.size();
    put(0x2d00, { { 0x80421000, 0x20800 }, { 0x80421000, hg }, { 0x80421000, 0x20400 }, { TAG_DONE, 0 } });
    TagItem *nt = m68k_to_native_taglist(&ctx, 0x2d00);
    CHECK(nt[0].ti_Data == (IPTR)&native_s && nt[1].ti_Data == 0 && nt[2].ti_Data == (IPTR)(ctx.mem + 0x20400) && nt[3].ti_Tag == TAG_DONE);
    CHECK(logs.size() == lt + 1 && logs.back().find("given to native code; NULL is passed instead") != std::string::npos);
    std::free(nt);
    put(0x2d00, { { 0x80421000, hg }, { 0x80421000, 0x20400 }, { TAG_DONE, 0 } });   /* the other order */
    nt = m68k_to_native_taglist(&ctx, 0x2d00);
    CHECK(nt[0].ti_Data == 0 && nt[1].ti_Data == (IPTR)(ctx.mem + 0x20400) && logs.size() == lt + 1);
    std::free(nt);
    put(0x2d00, { { TAG_SKIP, 1 }, { 0x80421000, 0x20400 }, { 0x80421001, hg }, { 0x80421002, 0x20408 }, { TAG_DONE, 0 } });
    nt = m68k_to_native_taglist(&ctx, 0x2d00);
    CHECK(nt[0].ti_Tag == 0x80421001 && nt[0].ti_Data == 0 && nt[1].ti_Tag == 0x80421002 && nt[1].ti_Data == (IPTR)(ctx.mem + 0x20408));
    std::free(nt);
    put(0x2d00, { { WA_Flags, hg }, { TAG_DONE, 0 } });   /* a numeric tag stays a number */
    nt = m68k_to_native_taglist(&ctx, 0x2d00);
    CHECK(nt[0].ti_Data == hg);
    std::free(nt);
    ctx.tags_keep_guest = TRUE;                        /* a list for a 68k class's own dispatcher keeps it */
    put(0x2d00, { { 0x80421000, hg }, { TAG_DONE, 0 } });
    nt = m68k_to_native_taglist(&ctx, 0x2d00);
    CHECK(nt[0].ti_Data == (IPTR)(ctx.mem + hg));
    ctx.tags_keep_guest = FALSE;
    /* such a list going on to a native superclass that reads attributes: withheld item by item */
    TagItem fwd[] = { { 0x80421000, (IPTR)(ctx.mem + hg) }, { 0x80421000, (IPTR)(ctx.mem + 0x20400) }, { 0x80421000, (IPTR)&native_s }, { TAG_DONE, 0 } };
    guest_list_withheld(&ctx, fwd);
    CHECK(fwd[0].ti_Data == 0 && fwd[1].ti_Data == (IPTR)(ctx.mem + 0x20400) && fwd[2].ti_Data == (IPTR)&native_s);
    std::free(nt);
    static Class rootc = { { nullptr, nullptr }, nullptr, "rootclass", 0 }, gadc = { { nullptr, nullptr }, &rootc, "gadgetclass", 0 };
    CHECK(!reads_attrs(&rootc) && reads_attrs(&gadc) && !reads_attrs(nullptr));
    /* window tags (WA_Pointer and the screens) take the same value check */
    CHECK(M68KEmu_GuestValue(&ctx, hg, (IPTR)(ctx.mem + hg)) == 0 && M68KEmu_GuestValue(&ctx, 0x20800, (IPTR)&native_s) == (IPTR)&native_s);
    CHECK(M68KEmu_GuestValue(&ctx, 0x20400, (IPTR)(ctx.mem + 0x20400)) == (IPTR)(ctx.mem + 0x20400));
    /* NewObjectA: the list a 68k class gets keeps it (the class hook gives the program's list back); a native class's has NULL */
    put(0x2d00, { { 0x80421000, hg }, { TAG_DONE, 0 } });
    dispatchers[0x9000] = guest(0x0e00);
    IPTR kept = new_object(0x0e00, 0x2d00);
    CHECK(kept && native_saw.size() == 1 && native_saw[0] == (IPTR)(ctx.mem + hg) && !ctx.tags_keep_guest);
    static Class natcl = { { nullptr, nullptr }, nullptr, "nativeclass", 0x0ec0 };
    add_shadow(0x0ec0, &natcl, SHADOW_BCLASS);
    CHECK(new_object(0x0ec0, 0x2d00) == 0 && native_saw.size() == 1 && native_saw[0] == 0 && !ctx.tags_keep_guest);

    /* tags_in reads each item's own raw value in step with that walk: repeated tags in both orders, TAG_SKIP, TAG_MORE, TAG_IGNORE */
    auto tin = [](ULONG a) { TagItem *t = tags_in(&ctx, a, 0x7000); return t; };
    put(0x2d00, { { GA_Image, 0x20800 }, { GA_Image, hg }, { GA_Image, 0x20400 }, { TAG_DONE, 0 } });
    images.clear();
    nt = tin(0x2d00);
    CHECK(nt[0].ti_Data == (IPTR)&native_s && nt[1].ti_Data == 0 && nt[2].ti_Data == (IPTR)marked(0x7b000000, 0x20400) && nt[3].ti_Tag == TAG_DONE);
    CHECK(images.size() == 1 && images[0] == 0x20400);   /* the object a 68k class made is never copied as an Image */
    std::free(nt);
    put(0x2d00, { { GA_Image, hg }, { GA_Image, 0x20800 }, { TAG_DONE, 0 } });   /* the other order: the native image is kept */
    nt = tin(0x2d00);
    CHECK(nt[0].ti_Data == 0 && nt[1].ti_Data == (IPTR)&native_s && images.size() == 1);
    std::free(nt);
    put(0x2d00, { { TAG_SKIP, 1 }, { GA_Image, 0x20400 }, { GA_Image, hg }, { GA_TextAttr, 0x20500 }, { TAG_MORE, 0x2e00 } });
    put(0x2e00, { { TAG_IGNORE, 0 }, { GA_TextAttr, 0x20600 }, { TAG_DONE, 0 } });
    nt = tin(0x2d00);
    CHECK(nt[0].ti_Tag == (ULONG)GA_Image && nt[0].ti_Data == 0 && images.size() == 1);
    CHECK(nt[1].ti_Data == (IPTR)marked(0x7a000000, 0x20500) && nt[2].ti_Data == (IPTR)marked(0x7a000000, 0x20600) && nt[3].ti_Tag == TAG_DONE);
    std::free(nt);
    ctx.tags_keep_guest = TRUE;                        /* for a 68k class's own dispatcher it stays as it is, not an Image */
    put(0x2d00, { { GA_Image, hg }, { TAG_DONE, 0 } });
    nt = tin(0x2d00);
    CHECK(nt[0].ti_Data == (IPTR)(ctx.mem + hg) && images.size() == 1);
    std::free(nt);
    ctx.tags_keep_guest = FALSE;
    CHECK(tags_in(&ctx, 0, 0x7000) == nullptr);
    put(0x2d00, { { GA_TextAttr, hg }, { TAG_DONE, 0 } });   /* nor is it a structure for the other typed tags */
    nt = tin(0x2d00);
    CHECK(nt[0].ti_Data == 0);
    std::free(nt);

    /* the class hook's own fallback to the superclass (no 68k dispatcher to run): a native one that reads attributes gets no such object */
    static M68KClassRec fr = { &ctx, 0x0f00, nullptr, 0, nullptr };
    static Class fc = { { nullptr, &fr }, &gadc, nullptr, 0x0f00 };
    fr.native = &fc;
    w32(0x0f00 + CL_ENTRY, 0);
    auto fallback = [&](Class *super, ULONG method) {
        fc.cl_Super = super;
        TagItem l[] = { { 0x80421000, (IPTR)(ctx.mem + hg) }, { 0x80421000, (IPTR)(ctx.mem + 0x20400) }, { TAG_DONE, 0 } };
        opSet m = { method, l, nullptr };
        int before = super_calls;
        m68k_class_hook(&fc.cl_Dispatcher, reinterpret_cast<Object *>(&native_s), reinterpret_cast<Msg>(&m));
        return std::make_pair(super_calls == before + 1, std::make_pair(l[0].ti_Data, l[1].ti_Data));
    };
    auto fb = fallback(&gadc, OM_SET);
    CHECK(fb.first && fb.second.first == 0 && fb.second.second == (IPTR)(ctx.mem + 0x20400));
    fb = fallback(&rootc, OM_NEW);                       /* bare rootclass reads none */
    CHECK(fb.first && fb.second.first == (IPTR)(ctx.mem + hg));
    fb = fallback(g, OM_SET);                            /* a 68k superclass keeps it */
    CHECK(fb.first && fb.second.first == (IPTR)(ctx.mem + hg));
    fb = fallback(&gadc, OM_GET);                        /* not a list method */
    CHECK(fb.first && fb.second.first == (IPTR)(ctx.mem + hg));

    /* entries are found by their header: a zero-size body ends exactly at the block's end */
    ULONG zb = 0x7f00;
    w32(zb - 4, 0x0e00);
    CHECK(guest_own(&ctx, zb));
    M68KEmu_GuestObjectsFreed(&ctx, zb - 20, zb);
    CHECK(!guest_owned(&ctx, zb));

    /* 14: NewObjectA by class name: the public class it names */
    public_class = g;
    std::strcpy(reinterpret_cast<char *>(arena + 0x2800), "Pub");
    {
        FakeCpu c = {};
        c.a[1] = 0x2800;
        c.a[2] = 0x2000;
        IPTR byname = m68k_NewObjectA(&ctx, &c);
        CHECK(byname && guest_owned(&ctx, byname) && m68k_read32(&ctx, byname - 4) == 0x0e00);
    }

    /* 15: an OM_NEW result that stands for something other than a BOOPSI object (here a class) is no object */
    dispatchers[0x9000] = [](const ULONG *r) -> ULONG { return m68k_read32(&ctx, r[9]) == OM_NEW ? 0x0e40u : 1u; };
    size_t nr = native_results.size();
    CHECK(new_object(0x0e00) == 0 && native_results.size() == nr + 1 && native_results.back() == 0 && !guest_owned(&ctx, 0x0e40));
    dispatchers[0x9000] = guest(0x0e00);

    /* 16: entries go when the program frees the heap block holding them, or their class */
    IPTR a1 = new_object(0x0e00), a2 = new_object(0x0e00), b1 = new_object(0x0e40);
    UWORD count = ctx.num_gobjs;
    M68KEmu_GuestObjectsFreed(&ctx, (ULONG)a1 - 16, (ULONG)a1 + 0x40);
    CHECK(!guest_owned(&ctx, a1) && guest_owned(&ctx, a2) && ctx.num_gobjs == count - 1);
    size_t sn = seen.size();
    CHECK(call(m68k_SetAttrsA, a1, 0x2400) == 0 && seen.size() == sn);   /* no longer run */
    guest_class_gone(&ctx, 0x0e00);
    CHECK(!guest_owned(&ctx, a2) && guest_owned(&ctx, b1));
    bool none_left = true;
    for (UWORD i = 0; i < ctx.num_gobjs; i++) {
        ULONG s = *gobj_slot(&ctx, i);
        none_left = none_left && (!s || m68k_read32(&ctx, s - 4) != 0x0e00);
    }
    CHECK(none_left);   /* none of the freed class is left */
    int left = 0;
    for (UWORD i = 0; i < ctx.num_gobjs; i++) left += (*gobj_slot(&ctx, i) != 0);
    CHECK(left == ctx.num_gobjs);
    call(m68k_DisposeObject, b1);
    CHECK(!guest_owned(&ctx, b1));

    /* 17: a full table: refused once with a log line, and the object goes back to its class */
    for (ULONG fill = 0x100000; ctx.num_gobjs < M68KEMU_MAX_GOBJS; fill += 4)
        CHECK(guest_own(&ctx, fill));
    size_t before = seen.size(), lb = logs.size();
    CHECK(new_object(0x0e00) == 0 && logs.size() == lb + 1 && logs.back().find("further ones refused") != std::string::npos);
    CHECK(seen.size() == before + 1 && seen.back().id == OM_DISPOSE);
    CHECK(new_object(0x0e00) == 0 && logs.size() == lb + 1);
    for (int i = 0; i < M68KEMU_GOBJ_BLOCKS - 1; i++) { FreeVec(ctx.gobj_more[i]); ctx.gobj_more[i] = nullptr; }
    ctx.num_gobjs = 0;
    (void)h;
    /* The constructor can use an object before it enters the guest registry. */
    const ULONG pending = alloc_obj(0x0e00);
    const ULONG other = alloc_obj(0x0e40);
    auto dispatch_g = guest(0x0e00);
    dispatchers[0x9000] = [&](const ULONG *r) -> ULONG {
        if (m68k_read32(&ctx, r[9]) != OM_NEW)
            return dispatch_g(r);
        CHECK(!guest_owned(&ctx, pending));
        const size_t before = seen.size();
        w32(0x3000, 0);
        CHECK(call(m68k_SetAttrsA, pending, 0x2400) == 7);
        CHECK(call(m68k_GetAttr, pending, 0x3000, 0x8042dc1b) == 1);
        CHECK(m68k_read32(&ctx, 0x3000) == 0x55);
        CHECK(call(m68k_SetAttrsA, other, 0x2400) == 0);
        CHECK(call(m68k_GetAttr, pending + 1, 0x3000, 1) == 0);
        call(m68k_DisposeObject, other);
        call(m68k_DisposeObject, pending);
        CHECK(seen.size() == before + 3);
        CHECK(seen[before].id == OM_SET && seen[before].obj == pending && seen[before].a == 0x2400);
        CHECK(seen[before + 1].id == OM_GET && seen[before + 1].obj == pending &&
              seen[before + 1].a == 0x8042dc1b && seen[before + 1].b == 0x3000);
        CHECK(seen[before + 2].id == OM_DISPOSE && seen[before + 2].obj == pending);
        return 0;  /* Construction was abandoned after disposing of the object. */
    };
    CHECK(new_object(0x0e00) == 0 && !guest_owned(&ctx, pending));
    const size_t after_new = seen.size();
    CHECK(call(m68k_SetAttrsA, pending, 0x2400) == 0);
    CHECK(call(m68k_GetAttr, pending, 0x3000, 1) == 0);
    call(m68k_DisposeObject, pending);
    CHECK(seen.size() == after_new);

    /* IBrowse's page OM_NEW creates a Scrollgroup whose OM_NEW uses the page. */
    const ULONG page = 0x10000, group = 0x10100;
    const ULONG root_class = 0x0f40, list = group + 0x20, list_msg = 0x3100;
    const ULONG group_tags = 0x3200, contents_tag = 0x80421261;
    static Class root = { { nullptr, nullptr }, nullptr, "rootclass", root_class };
    add_shadow(root_class, &root, SHADOW_BCLASS);
    auto list_method = [&](ULONG method, ULONG object) {
        FakeCpu cpu = {};
        cpu.a[0] = root_class;
        cpu.a[1] = list_msg;
        cpu.a[2] = object;
        w32(list_msg, method);
        w32(list_msg + 4, list);
        return thunk_boopsi_dispatch(&ctx, &cpu);
    };
    dispatchers[0x9000] = [&](const ULONG *r) -> ULONG {
        if (m68k_read32(&ctx, r[9]) != OM_NEW)
            return dispatch_g(r);
        w32(page - 4, 0x0e00);
        w32(group_tags, contents_tag);
        w32(group_tags + 4, page);
        CHECK(new_object(0x0e40, group_tags) == group && guest_owned(&ctx, group));
        CHECK(!guest_owned(&ctx, page));
        return page;
    };
    IPTR add_result = 0, remove_result = 0, get_result = 0, set_result = 0;
    bool linked = false, unlinked = false;
    dispatchers[0x9100] = [&](const ULONG *r) -> ULONG {
        const ULONG tags = m68k_read32(&ctx, r[9] + 4);
        const ULONG contents = m68k_read32(&ctx, tags + 4);
        CHECK(m68k_read32(&ctx, tags) == contents_tag && contents == page);
        w32(group - 4, 0x0e40);
        w32(list, list + 4);
        w32(list + 4, 0);
        w32(list + 8, list);
        w32(0x3000, 0);
        CHECK(!guest_owned(&ctx, contents));
        add_result = list_method(OM_ADDTAIL, contents);
        linked = m68k_read32(&ctx, list) == contents - O_HEADER &&
                 m68k_read32(&ctx, list + 8) == contents - O_HEADER;
        get_result = call(m68k_GetAttr, contents, 0x3000, 0x8042dc1b);
        set_result = call(m68k_SetAttrsA, contents, 0x2400);
        remove_result = list_method(OM_REMOVE, contents);
        unlinked = m68k_read32(&ctx, list) == list + 4 &&
                   m68k_read32(&ctx, list + 8) == list &&
                   m68k_read32(&ctx, contents - O_HEADER) == 0 &&
                   m68k_read32(&ctx, contents - O_HEADER + 4) == 0;
        return group;
    };
    CHECK(new_object(0x0e00) == page && guest_owned(&ctx, page));
    CHECK(add_result == TRUE && linked);
    CHECK(remove_result == TRUE && unlinked);
    CHECK(get_result == 1 && m68k_read32(&ctx, 0x3000) == 0x55);
    CHECK(set_result == 7);

    /* Fill the constructor stack, refuse one more request before calling
       native Intuition, then unwind and reuse the stack. */
    constexpr ULONG depth_limit = 16, depth_objects = 0x11000;
    unsigned constructors = 0;
    const size_t native_before = native_results.size();
    const int super_before = super_calls;
    dispatchers[0x9000] = [&](const ULONG *) -> ULONG {
        ULONG depth = ++constructors;
        IPTR child = new_object(0x0e00);
        CHECK(child == (depth == depth_limit ? 0 : depth_objects + depth * 0x100));
        const ULONG self = depth_objects + (depth - 1) * 0x100;
        w32(self - 4, 0x0e00);
        return self;
    };
    CHECK(new_object(0x0e00) == depth_objects && constructors == depth_limit);
    CHECK(native_results.size() == native_before + depth_limit && super_calls == super_before);
    dispatchers[0x9000] = dispatch_g;
    test_edit_hook(h);
    test_native_hooks();
    CHECK(the_ts->msgdepth == 0 && call(m68k_GetAttr, pending, 0x3000, 1) == 0);
    CHECK(new_object(0x0e00) != 0);

    test_previous();
    test_render_methods(h);
    std::printf("m68kemu guest objects: %u checks, 0 failed\n", checks);
#ifdef HAS_BITMAP_HANDOFF
    return test_bitmap_handoff(h) ? 1 : 0;
#endif
}
