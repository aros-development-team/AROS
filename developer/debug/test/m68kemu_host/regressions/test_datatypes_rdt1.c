/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    RDT1: the production datatypes.library thunks and the BOOPSI stand-in code
    on ordinary picture datatype calls: NewDTObjectA
    returns an m68k stand-in whose class hook is the boopsi dispatcher (the
    real m68k_object_of), DisposeDTObject disposes it and drops its copies;
    DTM_PROCLAYOUT with a NULL GadgetInfo reaches the native object; GetDTAttrsA
    writes big-endian 32-bit values for PDTA_DestBitMap, PDTA_BitMap (BitMap
    stand-ins kept apart from FreeBitMap, refreshed when the class remakes the
    bitmap), PDTA_BitMapHeader (a 68k copy), PDTA_ColorTable (the one-byte pen
    table, as picture.datatype's ColTable[256], copied for PDTA_NumColors
    entries at a stable address), PDTA_CRegs and PDTA_ColorRegisters
    (read-only RGB32 and RGB8 snapshots), PDTA_NumColors and DTA_UserData (the
    program's raw value both ways), and returns how many it read; other tags
    are not read and nothing is written for them; objects that are no stand-in
    take the old path. RDT2: a classic planar BitMap (BMF_STANDARD, not
    interleaved, not HIDD, depth 1 to 8, bounded) gets a read snapshot of its
    planes in the program's memory, read through guest fields (Depth at +5,
    Planes[] from +8, BytesPerRow at +0); NULL and -1 planes are zeros and
    ones; every other representation keeps no Depth and no Planes; the same
    native BitMap through both attributes shares one stand-in and snapshot,
    with ownership passed on when one slot lets go; refresh, relayout,
    disposal and a failed allocation leave no stale mapping and free nothing
    twice. Exec, datatypes, the shadow table, the heap and the CPU registers are
    doubles; no CPU runs. This is not an AROS image test.
*/
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef uint8_t UBYTE; typedef uint16_t UWORD; typedef int16_t WORD; typedef uint32_t ULONG; typedef int32_t LONG;
typedef const char *CONST_STRPTR;
typedef uintptr_t IPTR; typedef int BOOL; typedef void *APTR; typedef intptr_t BPTR;
#define TRUE 1
#define FALSE 0
#define TAG_DONE 0UL
#define TAG_IGNORE 1UL
#define TAG_MORE 2UL
#define TAG_SKIP 3UL
#define MEMF_CLEAR (1UL << 16)
#define MEMF_ANY 0UL
#define M68KEMU_HANDLE_BASE 0x7F000000UL
#define M68KEMU_MAX_BOBJS 8
#define M68KEMU_MAX_BCLASSES 8
#define M68KEMU_CLASS_BLOCK 4
#define M68KEMU_CLASS_BLOCKS 2
#define DTA_UserData 0x80001073UL
#define DTA_GroupID 0x8000101fUL
#define DTA_SourceType 0x80001065UL
#define DTA_Handle 0x80001066UL
#define DTA_DataType 0x80001067UL
#define DTST_RAM 1
#define DTST_FILE 2
#define DTST_CLIPBOARD 3
#define PDTA_ModeID 0x800010c8UL
#define PDTA_BitMapHeader 0x800010c9UL
#define PDTA_BitMap 0x800010caUL
#define PDTA_ColorTable 0x800010ceUL
#define PDTA_NumColors 0x800010d1UL
#define PDTA_Remap 0x800010d3UL
#define PDTA_Screen 0x800010d4UL
#define PDTA_FreeSourceBitMap 0x800010d5UL
#define PDTA_DestBitMap 0x800010d7UL
#define PDTA_DestMode 0x800010fbUL
#define PDTA_UseFriendBitMap 0x800010ffUL
#define PDTA_MaskPlane 0x80001102UL
#define OM_GET 0x104UL
#define DTM_PROCLAYOUT 0x602UL

#include "rdt1_palette.inc"
#include "previous.inc"

struct TagItem { ULONG ti_Tag; IPTR ti_Data; };
struct Hook { APTR h_MinNode[2]; APTR h_Entry; APTR h_SubEntry; APTR h_Data; };
struct IClass { struct Hook cl_Dispatcher; struct IClass *cl_Super; const char *cl_ID; };
typedef struct IClass Class;
struct _Object { APTR o_Node[2]; Class *o_Class; };
typedef struct _Object Object;
#define OCLASS(o) ((((struct _Object *)(o)) - 1)->o_Class)
struct Gadget { WORD LeftEdge, TopEdge, Width, Height; UWORD Flags, GadgetID; };
typedef struct { ULONG MethodID; } *Msg;
struct gpLayout { ULONG MethodID; APTR gpl_GInfo; LONG gpl_Initial; };
struct BitMapHeader { UWORD bmh_Width, bmh_Height; WORD bmh_Left, bmh_Top; UBYTE bmh_Depth, bmh_Masking, bmh_Compression, bmh_Pad;
                      UWORD bmh_Transparent; UBYTE bmh_XAspect, bmh_YAspect; WORD bmh_PageWidth, bmh_PageHeight; };
typedef UBYTE *PLANEPTR;
struct BitMap { UWORD BytesPerRow, Rows; UBYTE Flags, Depth; UWORD pad; PLANEPTR Planes[8]; };
#define BMF_CLEAR (1L<<0)
#define BMF_DISPLAYABLE (1L<<1)
#define BMF_INTERLEAVED (1L<<2)
#define BMF_STANDARD (1L<<3)
#define BMF_SPECIALFMT (1L<<7)
struct Window { int dummy; };
struct Requester { int dummy; };
struct Screen { int dummy; };
struct M68KStructLayout { const char *name; ULONG m68k_size; UWORD shadow_type; };
struct ShadowEntry {
    ULONG m68k_addr; void *native_ptr; UWORD type; UBYTE saved_addr_only;
};
struct M68KEmuContext {
    UBYTE *mem; ULONG mem_size; BOOL low_guard;
    struct ShadowEntry shadow_map[64]; UWORD num_shadows;
    APTR *handles; ULONG num_handles;
    ULONG boopsi_base, boopsi_logged;
    struct M68KBitmapPlanes *bitmap_planes;
    UWORD num_libs;
    ULONG bclasses[M68KEMU_MAX_BCLASSES];
    struct M68KBoopsiObj { ULONG m68k; APTR native; ULONG strbuf, strsize, boxbuf, boxsize; APTR owned[8];
                           ULONG dt_bmh, dt_colors, dt_colorsize, dt_bm[2];
                           ULONG dt_palette[2], dt_palettesize[2]; BOOL dt_object;
                           ULONG dt_planes[2], dt_planesize[2]; UBYTE dt_own[2]; } bobjs[M68KEMU_MAX_BOBJS];
    struct M68KClassRec { struct M68KEmuContext *ctx; ULONG m68k; struct IClass *native; ULONG body; char *id; } m68kclasses[M68KEMU_CLASS_BLOCK];
    struct M68KClassRec *m68kclass_more[M68KEMU_CLASS_BLOCKS - 1];
    UWORD num_m68kclasses;
    char program_name[32];
};

#define MEM_SIZE 0x40000
/* The extra zero protects the native test double when the generated
   constructor passes a filename that has no terminator in guest memory. */
static UBYTE memory[MEM_SIZE + 1];
static struct M68KEmuContext ctx;
static ULONG regs_a[8], regs_d[8];
#define THUNK_A(n) (regs_a[n])
#define THUNK_D(n) (regs_d[n])
#define THUNK_PTR(n) m68k_to_host_or_shadow(ctx, THUNK_A(n))
static int logs, low_traps, frees_vec;
static unsigned setup_calls;
static BOOL fail_setup;
#define TEST_BOOPSI_BASE 0x2000UL

struct M68KThunkEntry { UWORD offset; IPTR (*handler)(struct M68KEmuContext *, void *); };
static IPTR thunk_boopsi_dispatch(struct M68KEmuContext *c, void *cpu) { return 0; }

static ULONG M68KEmu_SetupLibBase(struct M68KEmuContext *c, UWORD lib_id, const char *name,
                                 UWORD num_vectors, const struct M68KThunkEntry *thunks,
                                 ULONG num_thunks, const struct M68KThunkEntry *gen_thunks,
                                 ULONG num_gen_thunks)
{
    setup_calls++;
    if (fail_setup || lib_id != c->num_libs || name || num_vectors != 8 ||
        num_thunks != 1 || thunks[0].offset != 30 || thunks[0].handler != thunk_boopsi_dispatch ||
        gen_thunks || num_gen_thunks)
        return 0;
    c->num_libs++;
    return TEST_BOOPSI_BASE;
}

static void m68k_low_write_trap(struct M68KEmuContext *c, ULONG a, const char *w) { (void)c; (void)a; (void)w; low_traps++; }
static void m68k_log(struct M68KEmuContext *c, const char *f, ...) { (void)c; (void)f; logs++; }
static void FreeVec(APTR p) { if (p) frees_vec++; free(p); }
static APTR AllocVec(ULONG size, ULONG flags) { return calloc(1, size); }
static void CopyMem(const void *src, void *dst, ULONG bytes) { memcpy(dst, src, bytes); }

/* heap double: blocks from 0x8000 upwards, 16-byte steps; each freed once */
static ULONG heap_next = 0x8000, heap_live, heap_fail_size;
static ULONG M68KEmu_HeapAlloc(struct M68KEmuContext *c, ULONG size, ULONG req)
{
    ULONG a = heap_next;
    (void)req;
    if (size == heap_fail_size)
        return 0;
    if (a + size > c->mem_size)
        return 0;
    heap_next += (size + 15) & ~15UL;
    memset(c->mem + a, 0, size);
    heap_live++;
    return a;
}
static void M68KEmu_HeapFree(struct M68KEmuContext *c, ULONG a, ULONG size) { (void)c; (void)size; if (a) heap_live--; }

/* shadow table double */
static void *shadow_lookup(struct M68KEmuContext *c, ULONG a)
{
    for (UWORD i = 0; i < c->num_shadows; i++) if (c->shadow_map[i].m68k_addr == a) return c->shadow_map[i].native_ptr;
    return NULL;
}
static ULONG shadow_register(struct M68KEmuContext *c, ULONG a, void *n, UWORD t)
{
    if (c->num_shadows >= 64) return 0;
    c->shadow_map[c->num_shadows].m68k_addr = a; c->shadow_map[c->num_shadows].native_ptr = n; c->shadow_map[c->num_shadows++].type = t;
    return a;
}
static void shadow_remove(struct M68KEmuContext *c, ULONG a)
{
    for (UWORD i = 0; i < c->num_shadows; i++) if (c->shadow_map[i].m68k_addr == a) { c->shadow_map[i] = c->shadow_map[--c->num_shadows]; return; }
}
static const struct M68KStructLayout L_BITMAP = { "BitMap", 40, 35 };
static const struct M68KStructLayout *shadow_find_layout(const char *n) { return !strcmp(n, "BitMap") ? &L_BITMAP : NULL; }
static ULONG shadow_create(struct M68KEmuContext *c, const struct M68KStructLayout *l, void *n)
{
    ULONG m;
    for (UWORD i = 0; i < c->num_shadows; i++) if (c->shadow_map[i].native_ptr == n && c->shadow_map[i].type == l->shadow_type) return c->shadow_map[i].m68k_addr;
    if (!(m = M68KEmu_HeapAlloc(c, l->m68k_size, 0))) return 0;
    shadow_register(c, m, n, l->shadow_type);
    return m;
}
static void shadow_destroy(struct M68KEmuContext *c, const struct M68KStructLayout *l, ULONG a) { shadow_remove(c, a); M68KEmu_HeapFree(c, a, l->m68k_size); }
static ULONG shadow_create_by_name(struct M68KEmuContext *c, const char *name, void *n)
{
    const struct M68KStructLayout *layout = shadow_find_layout(name);
    return layout ? shadow_create(c, layout, n) : 0;
}
static int syncs;
static void shadow_sync(struct M68KEmuContext *c, const struct M68KStructLayout *l, ULONG a, void *n) { (void)c; (void)l; (void)a; (void)n; syncs++; }

static APTR native_handles[1];

static ULONG m68k_bptr_out(struct M68KEmuContext *c, BPTR p)
{
    native_handles[0] = (APTR)p;
    c->handles = native_handles;
    c->num_handles = 1;
    return M68KEMU_HANDLE_BASE;
}

#include "rdt1_access.inc"

/* m68k_to_native_taglist double: a shadow maps to its native object, an address in the program's memory becomes a host pointer */
static struct TagItem *m68k_to_native_taglist(struct M68KEmuContext *c, ULONG p)
{
    struct TagItem *t;
    int n = 0;
    if (!p) return NULL;
    t = calloc(65, sizeof(*t));
    while (p && n < 64 && m68k_in_mem(c, p, 8))
    {
        ULONG tag = m68k_read32(c, p), v = m68k_read32(c, p + 4);
        void *nat;
        if (tag == TAG_DONE) break;
        if (tag == TAG_MORE) { p = v; continue; }
        if (tag == TAG_SKIP) { p += 8 * (v + 1); continue; }
        if (tag == TAG_IGNORE) { p += 8; continue; }
        t[n].ti_Tag = tag;
        t[n].ti_Data = (nat = shadow_lookup(c, v)) ? (IPTR)nat : (v >= 0x1000 && v < c->mem_size) ? (IPTR)(c->mem + v) : v;
        n++; p += 8;
    }
    t[n].ti_Tag = TAG_DONE;
    return t;
}

/* datatypes doubles: one picture object, its native class chain, its attributes */
static Class rootcl = { .cl_ID = "rootclass" }, dtcl = { .cl_Super = &rootcl, .cl_ID = "datatypesclass" }, piccl = { .cl_Super = &dtcl, .cl_ID = "picture.datatype" };
static struct { struct _Object hdr; struct Gadget gadget; } nobj = {
    .gadget = { .LeftEdge = -7, .TopEdge = 12, .Width = 320, .Height = 200,
                .Flags = 0x1234, .GadgetID = 0x5678 }
};
static struct BitMap dest_bm, dest_bm2, src_bm, *cur_dest = &dest_bm;
static struct BitMapHeader bmh = { 168, 24, 0, 0, 5, 2, 1, 128, 31, 1, 1, 800, 600 };
static UBYTE pens[256];   /* picture.datatype's ColTable[256]: one pen per colour */
static ULONG cregs[2][256 * 3];
static struct ColorRegister colorregs[2][256];
static BOOL replace_palette_on_layout;
static unsigned palette;
static IPTR numcolors = 32, userdata, free_source; static int remake_on_layout;
static ULONG modeid;
static int disposed, layouts, new_calls, get_calls_native, set_calls;
static APTR layout_ginfo; static LONG layout_initial;
static IPTR layout_result;
static int dt_method_calls;
static struct Window *layout_window;
static struct Requester *layout_requester;
static struct TagItem new_tags[16]; static char new_name[64];
static IPTR new_source_name;
static struct Screen screen;

/* Original rasters stay available for inspection even when the baseline
   sends the wrong pointers to the native free. */
static struct BitMap allocated_bitmap, *picture_bitmap;
static UBYTE rasters[2][12];
static int bitmap_frees;
static BOOL restored_rasters;

static struct BitMap *m68k_bitmap_in(struct M68KEmuContext *c, ULONG mb, struct BitMap *scratch)
{
    return shadow_lookup(c, mb);
}

static struct BitMap *AllocBitMap(ULONG w, ULONG h, ULONG depth, ULONG flags, struct BitMap *friend)
{
    if (w != 48 || h != 2 || depth != 2 || flags != BMF_CLEAR || friend)
        return NULL;
    allocated_bitmap = (struct BitMap){
        .BytesPerRow = 6, .Rows = 2, .Depth = 2, .Flags = BMF_STANDARD,
        .Planes = { rasters[0], rasters[1] },
    };
    memset(rasters, 0, sizeof rasters);
    return &allocated_bitmap;
}

static void FreeBitMap(struct BitMap *bm)
{
    bitmap_frees++;
    restored_rasters = bm == &allocated_bitmap && bm->Planes[0] == rasters[0] &&
                       bm->Planes[1] == rasters[1];
}

static IPTR GetTagData(ULONG tag, IPTR fallback, const struct TagItem *items)
{
    for (; items && items->ti_Tag != TAG_DONE; items++)
        if (items->ti_Tag == tag)
            return items->ti_Data;
    return fallback;
}

/* The tag translator flattens control tags before returning the list. */
static struct TagItem *NextTagItem(struct TagItem **state)
{
    return *state && (*state)->ti_Tag != TAG_DONE ? (*state)++ : NULL;
}

static APTR NewDTObjectA(const void *name, struct TagItem *t)
{
    int n = 0;
    new_calls++;
    new_source_name = (IPTR)name;
    new_name[0] = '\0';
    if (name && GetTagData(DTA_SourceType, DTST_FILE, t) != DTST_CLIPBOARD)
        snprintf(new_name, sizeof(new_name), "%s", (const char *)name);
    for (; t && t->ti_Tag != TAG_DONE && n < 15; t++) new_tags[n++] = *t;
    new_tags[n].ti_Tag = TAG_DONE;
    if (!strcmp(new_name, "missing")) return NULL;
    picture_bitmap = (struct BitMap *)GetTagData(PDTA_BitMap, 0, new_tags);
    nobj.hdr.o_Class = &piccl;
    return (Object *)(&nobj.hdr + 1);
}
static void DisposeDTObject(APTR o)
{
    if (o == (APTR)(&nobj.hdr + 1))
    {
        disposed++;
        if (picture_bitmap)
        {
            FreeBitMap(picture_bitmap);
            picture_bitmap = NULL;
        }
    }
}
static ULONG GetDTAttrs(Object *o, ULONG tag, IPTR storage, ULONG end)
{
    IPTR *s = (IPTR *)storage;
    (void)end;
    if (o != (Object *)(&nobj.hdr + 1)) return 0;
    switch (tag)
    {
    case PDTA_DestBitMap: *s = (IPTR)cur_dest; return 1;
    case PDTA_BitMap: *s = (IPTR)&src_bm; return 1;
    case PDTA_BitMapHeader: *s = (IPTR)&bmh; return 1;
    case PDTA_ColorTable: *s = (IPTR)pens; return 1;
    case PDTA_CRegs: *s = (IPTR)cregs[palette]; return 1;
    case PDTA_ColorRegisters: *s = (IPTR)colorregs[palette]; return 1;
    case PDTA_NumColors: *s = numcolors; return 1;
    case PDTA_ModeID: *s = modeid; return 1;
    case DTA_UserData: *s = userdata; return 1;
    case PDTA_FreeSourceBitMap: *s = free_source; return 1;
    }
    return 0;
}
static ULONG GetAttr(ULONG tag, Object *o, IPTR *storage)
{
    return GetDTAttrs(o, tag, (IPTR)storage, TAG_DONE);
}
static ULONG attr_out(struct M68KEmuContext *c, ULONG mo, ULONG tag, IPTR v)
{
    /* No native pointer can be read as a guest palette in this fallback. */
    return v ? MEM_SIZE : 0;
}
static BOOL guest_owned(struct M68KEmuContext *c, ULONG mo) { return FALSE; }
static BOOL guest_in_new(struct M68KEmuContext *c, ULONG mo) { return FALSE; }
static ULONG guest_method(struct M68KEmuContext *c, ULONG mo, ULONG method, ULONG tag, ULONG storage) { return 0; }
static ULONG GetDTAttrsA(APTR o, struct TagItem *t) { (void)o; (void)t; get_calls_native++; return 0; }
static ULONG SetDTAttrsA(APTR o, struct Window *w, struct Requester *r, struct TagItem *t)
{
    (void)w; (void)r;
    set_calls++;
    if (o != (APTR)(&nobj.hdr + 1)) return 0;
    picture_bitmap = (struct BitMap *)GetTagData(PDTA_BitMap, (IPTR)picture_bitmap, t);
    for (; t && t->ti_Tag != TAG_DONE; t++) if (t->ti_Tag == DTA_UserData) userdata = t->ti_Data;
    return 1;
}
static IPTR DoMethodA(Object *o, Msg m)
{
    struct gpLayout *g = (struct gpLayout *)m;
    if (o != (Object *)(&nobj.hdr + 1) || m->MethodID != DTM_PROCLAYOUT) return 0;
    layouts++; layout_ginfo = g->gpl_GInfo; layout_initial = g->gpl_Initial;
    if (remake_on_layout && g->gpl_Initial)   /* as picture.datatype: FreeDest, AllocDestBM (FreeSource when asked) */
        cur_dest = cur_dest == &dest_bm ? &dest_bm2 : &dest_bm;
    if (replace_palette_on_layout)
        palette = !palette;
    return layout_result;
}

static IPTR DoDTMethodA(Object *o, struct Window *win, struct Requester *req, Msg m)
{
    uintptr_t addr = (uintptr_t)m;

    dt_method_calls++;
    layout_window = win;
    layout_requester = req;
    if (addr >= (uintptr_t)memory && addr < (uintptr_t)memory + MEM_SIZE)
        return 0;   /* Native code needs a host-order message. */
    return m->MethodID == DTM_PROCLAYOUT ? DoMethodA(o, m) : 0x321;
}

#include "rdt1.inc"

static unsigned checks, failed;
#define CHECK(c, l) do { checks++; if (!(c)) { failed++; printf("FAIL %s\n", l); } } while (0)

static void reset(void)
{
    memset(memory, 0, sizeof memory); memset(&ctx, 0, sizeof ctx);
    ctx.mem = memory; ctx.mem_size = MEM_SIZE; ctx.low_guard = TRUE;
    setup_calls = 0;
    fail_setup = FALSE;
    picture_bitmap = NULL; bitmap_frees = 0; restored_rasters = FALSE;
    layout_result = 1; dt_method_calls = 0; layout_window = NULL; layout_requester = NULL;
    modeid = 0;
    palette = 0;
    replace_palette_on_layout = FALSE;
    heap_next = 0x8000; heap_live = 0; heap_fail_size = 0; logs = low_traps = disposed = layouts = new_calls = get_calls_native = set_calls = 0;
    userdata = 0; numcolors = 32; layout_ginfo = (APTR)1; layout_initial = -5; syncs = 0; cur_dest = &dest_bm; free_source = 0; remake_on_layout = 0;
    for (int i = 0; i < 256; i++) pens[i] = (UBYTE)(200 - i);
}
static void put32(ULONG a, ULONG v) { m68k_write32(&ctx, a, v); }
static ULONG get32(ULONG a) { return m68k_read32(&ctx, a); }
static ULONG tags(ULONG at, const ULONG *pairs, int n) { for (int i = 0; i < n; i++) { put32(at + i * 8, pairs[i * 2]); put32(at + i * 8 + 4, pairs[i * 2 + 1]); } put32(at + n * 8, TAG_DONE); return at; }

static ULONG new_object(void)
{
    const ULONG scr = 0x4000;
    shadow_register(&ctx, scr, &screen, 5);
    strcpy((char *)memory + 0x1000, "RAM:sample.iff");
    ULONG t[] = { DTA_GroupID, 0x70696374, PDTA_Remap, 1, PDTA_DestMode, 1, PDTA_UseFriendBitMap, 1, PDTA_Screen, scr, PDTA_FreeSourceBitMap, 1 };
    regs_d[0] = 0x1000; regs_a[0] = tags(0x1100, t, 6);
    return (ULONG)thunk_dt_NewDTObjectA(&ctx, NULL);
}

#ifdef HAS_RDT_BITMAP_ALLOC
static void bitmap_handoff(BOOL set)
{
    const ULONG constructor_tags[] = { DTA_SourceType, DTST_RAM, DTA_GroupID, 0x70696374, TAG_MORE, 0x1600 };
    ULONG mo = 0, mb, p0, p1;
    ULONG bitmap_tags[] = { PDTA_BitMap, 0 };

    reset();
    regs_d[0] = 48; regs_d[1] = 2; regs_d[2] = 2; regs_d[3] = BMF_CLEAR; regs_a[0] = 0;
    mb = (ULONG)thunk_gfx_AllocBitMap_m(&ctx, NULL);
    p0 = get32(mb + 8); p1 = get32(mb + 12);
    CHECK(mb && p0 && p1 && ctx.bitmap_planes &&
          allocated_bitmap.Planes[0] == memory + p0 && allocated_bitmap.Planes[1] == memory + p1,
          "AllocBitMap shares both guest planes before handoff");
    if (!p0 || !p1)
        return;
    memset(memory + p0, 0xa5, sizeof rasters[0]);
    memset(memory + p1, 0x5a, sizeof rasters[1]);
    bitmap_tags[1] = mb;
    tags(0x1600, bitmap_tags, 1);
    if (set)
    {
        regs_a[0] = 0; regs_a[1] = 0; regs_a[2] = 0; regs_a[3] = 0x1600;
        CHECK(thunk_dt_SetDTAttrsA(&ctx, NULL) == 0 && ctx.bitmap_planes,
              "SetDTAttrsA with no object does not detach the bitmap");
        mo = new_object();
        ULONG live = heap_live;
        regs_a[0] = mo; regs_a[1] = 0; regs_a[2] = 0; regs_a[3] = 0x1600;
        CHECK(thunk_dt_SetDTAttrsA(&ctx, NULL) == 1 && heap_live + 1 == live,
              "SetDTAttrsA returns the guest plane block to the heap");
    }
    else
    {
        regs_d[0] = MEM_SIZE - 3;
        memset(memory + regs_d[0], 'x', 3);
        regs_a[0] = tags(0x1100, constructor_tags, 3);
        CHECK(thunk_dt_NewDTObjectA(&ctx, NULL) == 0 && ctx.bitmap_planes,
              "NewDTObjectA validates the name before detaching");
        regs_d[0] = 0;
        mo = (ULONG)thunk_dt_NewDTObjectA(&ctx, NULL);
    }
    CHECK(mo && picture_bitmap == &allocated_bitmap, "the native picture receives the AllocBitMap result");
    CHECK(!ctx.bitmap_planes && !get32(mb + 8) && !get32(mb + 12),
          "handoff drops the plane record and clears the guest plane addresses");
    regs_a[0] = mo;
    thunk_dt_DisposeDTObject(&ctx, NULL);
    CHECK(disposed == 1 && bitmap_frees == 1 && restored_rasters && !ctx.bitmap_planes,
          set ? "SetDTAttrsA: native disposal sees the original rasters and leaves no plane record"
              : "NewDTObjectA: native disposal sees the original rasters and leaves no plane record");
    for (size_t i = 0; i < sizeof rasters[0]; i++)
        CHECK(rasters[0][i] == 0xa5 && rasters[1][i] == 0x5a, "guest writes reach the original rasters");
    m68k_bitmap_cleanup(&ctx);
}
#endif

static void datatype_layout_vector(void)
{
    static struct Window window;
    static struct Requester requester;
    static ULONG native_method = 0x700;
    const ULONG attrs[] = { PDTA_DestBitMap, 0x1310 };
    ULONG mo, snapshot;

    reset();
    mo = new_object();
    regs_a[0] = mo; regs_a[1] = 0; regs_a[2] = 0; regs_a[3] = 0x1200;
    put32(0x1200, DTM_PROCLAYOUT); put32(0x1204, 0); put32(0x1208, 1);
    layout_result = 0x205;
    CHECK(thunk_dt_DoDTMethodA(&ctx, NULL) == 0x205 && layouts == 1 &&
          !layout_ginfo && layout_initial == 1, "DoDTMethodA translates DTM_PROCLAYOUT and preserves its result");
    CHECK(dispatch_layout(&ctx, mo, shadow_lookup(&ctx, mo), 0x1200) == 1,
          "DoMethod keeps its boolean layout result");

    put32(0x1204, 0x4000);
    CHECK(thunk_dt_DoDTMethodA(&ctx, NULL) == 0 && layouts == 2 && !dt_method_calls,
          "DoDTMethodA refuses a guest GadgetInfo without entering native code");
    regs_a[3] = MEM_SIZE - 4; put32(regs_a[3], DTM_PROCLAYOUT);
    CHECK(thunk_dt_DoDTMethodA(&ctx, NULL) == 0 && layouts == 2 && !dt_method_calls,
          "DoDTMethodA refuses a truncated layout message");

    regs_a[2] = tags(0x1600, attrs, 1);
    CHECK(thunk_dt_GetDTAttrsA(&ctx, NULL) == 1 && get32(0x1310),
          "the datatype has a destination bitmap stand-in before relayout");
    snapshot = get32(0x1310);
    shadow_register(&ctx, 0x5000, &window, 7);
    shadow_register(&ctx, 0x5100, &requester, 7);
    regs_a[1] = 0x5000; regs_a[2] = 0x5100; regs_a[3] = 0x1200;
    put32(0x1204, 0);
    remake_on_layout = 1;
    CHECK(thunk_dt_DoDTMethodA(&ctx, NULL) == 0x205 && layouts == 3 &&
          layout_window == &window && layout_requester == &requester &&
          !shadow_lookup(&ctx, snapshot), "windowed DoDTMethodA forwards native context and retires the old bitmap");

    shadow_register(&ctx, 0x5200, &native_method, 7);
    regs_a[3] = 0x5200;
    CHECK(thunk_dt_DoDTMethodA(&ctx, NULL) == 0x321, "other native messages retain the DoDTMethodA path");
    thunk_dt_DisposeDTObject(&ctx, NULL);
}

static void datatype_mode_id(void)
{
    const ULONG attrs[] = { PDTA_ModeID, 0x1362 };

    reset();
    regs_a[0] = new_object();
    regs_a[2] = tags(0x1600, attrs, 1);
    memset(memory + 0x1360, 0x7d, 8);
    modeid = 0xfedcba98;
    CHECK(thunk_dt_GetDTAttrsA(&ctx, NULL) == 1 && get32(0x1362) == modeid &&
          memory[0x1360] == 0x7d && memory[0x1361] == 0x7d &&
          memory[0x1366] == 0x7d && memory[0x1367] == 0x7d,
          "PDTA_ModeID writes exactly one big-endian 32-bit value to even guest storage");
    modeid = 0;
    CHECK(thunk_dt_GetDTAttrsA(&ctx, NULL) == 1 && get32(0x1362) == 0,
          "PDTA_ModeID counts zero as a valid scalar");
    put32(0x1604, 0x1363);
    modeid = 0x12345678;
    CHECK(thunk_dt_GetDTAttrsA(&ctx, NULL) == 0 && get32(0x1362) == 0 &&
          memory[0x1366] == 0x7d, "PDTA_ModeID leaves odd guest storage alone");
    thunk_dt_DisposeDTObject(&ctx, NULL);
}

static BOOL palette_matches(ULONG wide, ULONG packed, ULONG count)
{
    if (!m68k_in_mem(&ctx, wide, count * 12) || !m68k_in_mem(&ctx, packed, count * 3))
        return FALSE;
    for (ULONG i = 0; i < count; i++)
    {
        const ULONG *rgb = &cregs[palette][3 * i];
        const struct ColorRegister *color = &colorregs[palette][i];
        if (get32(wide + 12 * i) != rgb[0] || get32(wide + 12 * i + 4) != rgb[1] ||
            get32(wide + 12 * i + 8) != rgb[2] || memory[packed + 3 * i] != color->red ||
            memory[packed + 3 * i + 1] != color->green || memory[packed + 3 * i + 2] != color->blue)
            return FALSE;
    }
    return TRUE;
}

static void datatype_source_palette(void)
{
    const ULONG attrs[] = { PDTA_CRegs, 0x1362, PDTA_ColorRegisters, 0x1368 };
    const ULONG bad_storage[] = { 0x1363, MEM_SIZE - 2, MEM_SIZE, 0x200, 0 };
    const ULONG sentinel = 0x7d7d7d7d;

    reset();
    for (unsigned bank = 0; bank < 2; bank++)
        for (ULONG i = 0; i < 256; i++)
        {
            cregs[bank][3 * i] = 0x80000000 | (i << 8) | bank;
            cregs[bank][3 * i + 1] = 0xfedcba98 ^ i ^ bank;
            cregs[bank][3 * i + 2] = 0x89abcdef ^ (i << 16) ^ bank;
            colorregs[bank][i] = (struct ColorRegister){ (UBYTE)(0x80 + i + bank),
                                                        (UBYTE)(0xfe - i), (UBYTE)(0xde ^ i) };
        }
    ULONG mo = new_object();
    Object *o = shadow_lookup(&ctx, mo);
    regs_a[0] = mo;
    regs_a[2] = tags(0x1600, attrs, 2);
    ULONG live = heap_live;
    memset(memory + 0x1360, 0x7d, 14);
    numcolors = 0;
    CHECK(thunk_dt_GetDTAttrsA(&ctx, NULL) == 2 && !get32(0x1362) &&
          !get32(0x1368) && heap_live == live, "empty palettes return NULL without allocation");

    numcolors = 1;
    IPTR read = thunk_dt_GetDTAttrsA(&ctx, NULL);
    ULONG wide = get32(0x1362), packed = get32(0x1368);
    BOOL have_one = read == 2 && palette_matches(wide, packed, 1);
    CHECK(have_one && wide != packed && heap_live == live + 2 &&
          memory[0x1361] == 0x7d && memory[0x1366] == 0x7d &&
          memory[0x1367] == 0x7d && memory[0x136c] == 0x7d,
          "one colour uses RGB32 big-endian longs and packed RGB8 bytes with checked result stores");

    for (unsigned i = 0; i < sizeof bad_storage / sizeof bad_storage[0]; i++)
    {
        put32(0x1604, bad_storage[i]);
        put32(0x1362, sentinel);
        memset(memory + MEM_SIZE - 2, 0x7d, 2);
        memset(memory + 0x200, 0x7d, 4);
        CHECK(thunk_dt_GetDTAttrsA(&ctx, NULL) == 1 && get32(0x1362) == sentinel &&
              memory[0x1366] == 0x7d && get32(0x1368) == packed &&
              memory[MEM_SIZE - 2] == 0x7d && memory[MEM_SIZE - 1] == 0x7d &&
              get32(0x200) == sentinel && !low_traps && heap_live == live + 2,
              "GetDTAttrsA rejects invalid palette storage and still reads the other attribute");
    }
    put32(0x1604, 0x1362);

    cregs[0][1] ^= 0x4321;
    colorregs[0][0].green = 0xc3;
    CHECK(thunk_dt_GetDTAttrsA(&ctx, NULL) == 2 && get32(0x1362) == wide &&
          get32(0x1368) == packed && palette_matches(wide, packed, 1),
          "GetDTAttrsA refreshes both palettes in place when native data changes");

    regs_d[0] = PDTA_CRegs;
    regs_a[1] = 0x1372;
    cregs[0][0] ^= 0x1234;
    BOOL direct = m68k_GetAttr(&ctx, NULL) == 1 && get32(0x1372) == wide;
    regs_a[1] = 0x1373;
    CHECK(direct && m68k_GetAttr(&ctx, NULL) == 0 && get32(0x1372) == wide &&
          palette_matches(wide, packed, 1), "GetAttr refreshes the same snapshot and checks its storage");
    put32(0x1200, OM_GET);
    put32(0x1204, PDTA_ColorRegisters);
    put32(0x1208, 0x1378);
    colorregs[0][0].blue = 0xe7;
    CHECK(dispatch_get(&ctx, mo, o, 0x1200) == 1 && get32(0x1378) == packed &&
          palette_matches(wide, packed, 1), "OM_GET uses the same refreshed snapshot");

    if (have_one)
    {
        put32(wide, 0);
        memory[packed] = 0;
    }
    const ULONG set[] = { DTA_UserData, 0x1234 };
    regs_a[3] = tags(0x1620, set, 1);
    CHECK(have_one && thunk_dt_SetDTAttrsA(&ctx, NULL) == 1 && userdata == 0x1234 &&
          (cregs[0][0] & 0x80000000) && colorregs[0][0].red == 0x80,
          "SetDTAttrsA does not copy guest edits to either source palette");

    put32(0x1200, DTM_PROCLAYOUT);
    put32(0x1204, 0);
    put32(0x1208, 1);
    regs_a[3] = 0x1200;
    replace_palette_on_layout = TRUE;
    CHECK(thunk_dt_DoDTMethodA(&ctx, NULL) == 1 && palette == 1 &&
          palette_matches(wide, packed, 1) && (cregs[0][0] & 0x80000000) &&
          colorregs[0][0].red == 0x80, "layout refreshes exposed copies from replacement native arrays without copying back");

    put32(0x1362, sentinel);
    put32(0x1368, sentinel);
    numcolors = 257;
    CHECK(have_one && thunk_dt_GetDTAttrsA(&ctx, NULL) == 0 && get32(0x1362) == sentinel &&
          get32(0x1368) == sentinel && heap_live == live + 2, "oversized palettes leave both snapshots undisturbed");
    numcolors = 256;
    heap_fail_size = 3072;
    CHECK(thunk_dt_GetDTAttrsA(&ctx, NULL) == 1 && get32(0x1362) == sentinel &&
          heap_live == live + 2 && palette_matches(wide, get32(0x1368), 1),
          "failed RGB32 growth keeps the old allocation and result storage");
    heap_fail_size = 0;
    read = thunk_dt_GetDTAttrsA(&ctx, NULL);
    ULONG grown_wide = get32(0x1362), grown_packed = get32(0x1368);
    BOOL have_full = read == 2 && palette_matches(grown_wide, grown_packed, 256);
    CHECK(have_full && grown_wide != wide && grown_packed != packed && heap_live == live + 2,
          "256 colours copy all 768 components and all 256 packed entries after retry");

    numcolors = 1;
    CHECK(thunk_dt_GetDTAttrsA(&ctx, NULL) == 2 && get32(0x1362) == grown_wide &&
          get32(0x1368) == grown_packed && palette_matches(grown_wide, grown_packed, 1) &&
          !get32(grown_wide + 12) && !memory[grown_packed + 3] && heap_live == live + 2,
          "shrinking refreshes both palettes in place and clears the old tail");
    thunk_dt_DisposeDTObject(&ctx, NULL);
    CHECK(have_full && disposed == 1 && heap_live == live - 1 && !shadow_lookup(&ctx, mo),
          "disposing the datatype releases both palette allocations and the stand-in");
}

int main(void)
{
    ULONG mo;

    reset();
    strcpy((char *)memory + 0x1000, "RAM:sample.iff");
    regs_d[0] = 0x1000;
    CHECK(ctx.boopsi_base == 0, "BOOPSI starts uninitialized");
    fail_setup = TRUE;
    CHECK(thunk_dt_NewDTObjectA(&ctx, NULL) == 0 && ctx.boopsi_base == 0 &&
          setup_calls == 1 && new_calls == 0 && heap_live == 0,
          "failed BOOPSI setup cannot return a stand-in");
    fail_setup = FALSE;

    mo = new_object();
    ULONG mc = m68k_read32(&ctx, mo - 4);
    CHECK(ctx.boopsi_base == TEST_BOOPSI_BASE && setup_calls == 2 && mc &&
          shadow_lookup(&ctx, mc) == &piccl && m68k_read32(&ctx, mc + CL_ENTRY) == TEST_BOOPSI_BASE - 30,
          "the first datatype object has an initialized BOOPSI dispatcher");
    CHECK((WORD)m68k_read16(&ctx, mo + 4) == -7 && m68k_read16(&ctx, mo + 6) == 12 &&
          m68k_read16(&ctx, mo + 8) == 320 && m68k_read16(&ctx, mo + 10) == 200 &&
          m68k_read16(&ctx, mo + 12) == 0x1234 && m68k_read16(&ctx, mo + G_GADGETID) == 0x5678,
          "the returned stand-in mirrors the native Gadget fields");

    CHECK(mo && bobj_of(&ctx, mo) && bobj_of(&ctx, mo)->native == (APTR)(&nobj.hdr + 1), "NewDTObjectA returns a BOOPSI stand-in for the native object");
    CHECK(mo < MEM_SIZE && shadow_lookup(&ctx, mo) == (APTR)(&nobj.hdr + 1), "the stand-in is in the program's memory and resolves to the object");
    CHECK(get32(mo - 4) && shadow_lookup(&ctx, get32(mo - 4)) == &piccl && get32(get32(mo - 4) + 8) == ctx.boopsi_base - 30,
          "its class (at object - 4, as amiga.lib DoMethod reads it) is an m68k IClass whose hook is the boopsi dispatcher");
    CHECK(!strcmp(new_name, "RAM:sample.iff") && new_tags[4].ti_Tag == PDTA_Screen && new_tags[4].ti_Data == (IPTR)&screen &&
          new_tags[0].ti_Data == 0x70696374, "the name and the tags reach the native call, the screen as the native screen");
    CHECK(logs == 0, "the observed NewDTObjectA tags are not logged");
    CHECK(m68k_object_of(&ctx, (Object *)(&nobj.hdr + 1)) == mo, "the same native object keeps its stand-in");

    /* DTM_PROCLAYOUT { 0x602, NULL, 1 } through DoMethod */
    put32(0x1200, DTM_PROCLAYOUT); put32(0x1204, 0); put32(0x1208, 1);
    CHECK(dispatch_layout(&ctx, mo, (Object *)shadow_lookup(&ctx, mo), 0x1200) == 1 && layouts == 1 && layout_ginfo == NULL && layout_initial == 1,
          "DTM_PROCLAYOUT with a NULL GadgetInfo reaches the native object with the same gpl_Initial");
    put32(0x1204, 0x4000);
    CHECK(dispatch_layout(&ctx, mo, (Object *)shadow_lookup(&ctx, mo), 0x1200) == 0 && layouts == 1 && logs == 1, "a GadgetInfo from 68k code is refused and logged once");
    CHECK(dispatch_layout(&ctx, mo, (Object *)shadow_lookup(&ctx, mo), MEM_SIZE - 4) == 0 && layouts == 1, "a message running off the program's memory is refused");

    /* GetDTAttrsA PDTA_DestBitMap */
    put32(0x1300, 0xAAAAAAAA); put32(0x1304, 0xBBBBBBBB);
    { ULONG t[] = { PDTA_DestBitMap, 0x1300 }; regs_a[0] = mo; regs_a[2] = tags(0x1400, t, 1); }
    CHECK(thunk_dt_GetDTAttrsA(&ctx, NULL) == 1, "GetDTAttrsA PDTA_DestBitMap reads one attribute");
    {
        ULONG mb = get32(0x1300);
        UWORD k, type = 0;
        for (k = 0; k < ctx.num_shadows; k++) if (ctx.shadow_map[k].m68k_addr == mb) type = ctx.shadow_map[k].type;
        CHECK(mb && shadow_lookup(&ctx, mb) == &dest_bm && type &&
              type != L_BITMAP.shadow_type && type != SHADOW_FONTNAME, "the program gets a BitMap stand-in for the native destination bitmap, kept apart from FreeBitMap");
        CHECK(get32(0x1304) == 0xBBBBBBBB, "only the 4 bytes of the storage are written");
        regs_a[2] = 0x1400;
        CHECK(thunk_dt_GetDTAttrsA(&ctx, NULL) == 1 && get32(0x1300) == mb && syncs == 1, "asked again, the same stand-in, brought up to date");
        /* a new DTM_PROCLAYOUT with gpl_Initial: the class frees DestBM and allocates another */
        cur_dest = &dest_bm2;
        UWORD before = ctx.num_shadows;
        CHECK(thunk_dt_GetDTAttrsA(&ctx, NULL) == 1 && shadow_lookup(&ctx, get32(0x1300)) == &dest_bm2 && !shadow_lookup(&ctx, mb) &&
              ctx.num_shadows == before, "a remade destination bitmap gets a new stand-in and the old one goes");
        cur_dest = &dest_bm;
        CHECK(thunk_dt_GetDTAttrsA(&ctx, NULL) == 1 && shadow_lookup(&ctx, get32(0x1300)) == &dest_bm && ctx.num_shadows == before,
              "a bitmap at an address used before is mapped afresh, never through a stale entry");
    }
    /* PDTA_ColorTable, PDTA_NumColors, DTA_UserData */
    {
        ULONG t[] = { PDTA_ColorTable, 0x1310, PDTA_NumColors, 0x1314, DTA_UserData, 0x1318 };
        regs_a[0] = mo; regs_a[2] = tags(0x1500, t, 3);
        userdata = 0x00a0b0c0;
        CHECK(thunk_dt_GetDTAttrsA(&ctx, NULL) == 3, "ColorTable, NumColors and UserData: three attributes read");
        ULONG ct = get32(0x1310);
        CHECK(get32(0x1314) == 32 && get32(0x1318) == 0x00a0b0c0, "NumColors and UserData as big-endian 32-bit values");
        CHECK(ct && memory[ct] == 200 && memory[ct + 1] == 199 && memory[ct + 31] == 169 && memory[ct + 32] == 0,
              "PDTA_ColorTable is a 68k copy of the one-byte pen table, 32 entries for 32 colours");
        numcolors = 8; pens[0] = 7;
        CHECK(thunk_dt_GetDTAttrsA(&ctx, NULL) == 3 && get32(0x1310) == ct && memory[ct] == 7, "read again with fewer colours: the same address, refreshed");
        numcolors = 256;
        CHECK(thunk_dt_GetDTAttrsA(&ctx, NULL) == 3 && get32(0x1310) == ct && memory[ct + 255] == (UBYTE)(200 - 255), "and with 256 colours: still the same 256-byte block");
        numcolors = 32;
        numcolors = 300;
        put32(0x1310, 0x11111111);
        CHECK(thunk_dt_GetDTAttrsA(&ctx, NULL) == 2 && get32(0x1310) == 0x11111111, "a colour count over 256: the table is not copied and not written");
        numcolors = 0;
        CHECK(thunk_dt_GetDTAttrsA(&ctx, NULL) == 2 && get32(0x1310) == 0x11111111, "a colour count of 0: the table is not written either");
        numcolors = 32;
    }
    /* PDTA_BitMapHeader */
    {
        ULONG t[] = { PDTA_BitMapHeader, 0x1320 };
        regs_a[2] = tags(0x1600, t, 1);
        CHECK(thunk_dt_GetDTAttrsA(&ctx, NULL) == 1, "PDTA_BitMapHeader read");
        ULONG h = get32(0x1320);
        CHECK(h && m68k_read16(&ctx, h) == 168 && m68k_read16(&ctx, h + 2) == 24 && memory[h + 8] == 5 && memory[h + 9] == 2 &&
              m68k_read16(&ctx, h + 12) == 31 && m68k_read16(&ctx, h + 16) == 800 && m68k_read16(&ctx, h + 18) == 600,
              "the header is a 68k big-endian copy (bmh_Height at offset 2)");
    }
    /* PDTA_BitMap */
    {
        ULONG t[] = { PDTA_BitMap, 0x1330 };
        regs_a[2] = tags(0x1700, t, 1);
        CHECK(thunk_dt_GetDTAttrsA(&ctx, NULL) == 1 && shadow_lookup(&ctx, get32(0x1330)) == &src_bm, "PDTA_BitMap as a second BitMap stand-in");
    }
    /* an ordinary re-layout and readback: DoMethod(o, DTM_PROCLAYOUT, NULL, 1), then GetDTAttrsA */
    {
        ULONG old_dest = get32(0x1300), old_src = get32(0x1330), hdr = bobj_of(&ctx, mo)->dt_bmh, pentab = bobj_of(&ctx, mo)->dt_colors;
        remake_on_layout = 1;
        put32(0x1200, DTM_PROCLAYOUT); put32(0x1204, 0); put32(0x1208, 0);
        CHECK(dispatch_layout(&ctx, mo, (Object *)shadow_lookup(&ctx, mo), 0x1200) == 1 && shadow_lookup(&ctx, old_dest) == cur_dest &&
              shadow_lookup(&ctx, old_src) == &src_bm, "a layout without gpl_Initial that keeps DestBM keeps both stand-ins");
        put32(0x1208, 1); free_source = 0;
        CHECK(dispatch_layout(&ctx, mo, (Object *)shadow_lookup(&ctx, mo), 0x1200) == 1 && !shadow_lookup(&ctx, old_dest) &&
              shadow_lookup(&ctx, old_src) == &src_bm, "gpl_Initial remakes DestBM: its stand-in goes before the program runs again, SrcBM stays without FreeSourceBitMap");
        CHECK(hdr && pentab && hdr == bobj_of(&ctx, mo)->dt_bmh && pentab == bobj_of(&ctx, mo)->dt_colors && m68k_read16(&ctx, hdr) == 168 &&
              memory[pentab] == pens[0], "the header and pen copies stay where they were");
        { ULONG t[] = { PDTA_DestBitMap, 0x1300 }; regs_a[0] = mo; regs_a[2] = tags(0x1e00, t, 1); }
        CHECK(thunk_dt_GetDTAttrsA(&ctx, NULL) == 1 && shadow_lookup(&ctx, get32(0x1300)) == cur_dest, "the readback gets a stand-in for the new DestBM");
        free_source = 1;
        CHECK(dispatch_layout(&ctx, mo, (Object *)shadow_lookup(&ctx, mo), 0x1200) == 1 && !shadow_lookup(&ctx, get32(0x1300)) &&
              !shadow_lookup(&ctx, old_src), "with FreeSourceBitMap set the SrcBM stand-in goes too");
        CHECK(thunk_dt_GetDTAttrsA(&ctx, NULL) == 1 && shadow_lookup(&ctx, get32(0x1300)) == cur_dest, "and the next readback works again");
        { ULONG t[] = { PDTA_BitMap, 0x1330 }; regs_a[2] = tags(0x1f00, t, 1); }
        CHECK(thunk_dt_GetDTAttrsA(&ctx, NULL) == 1 && shadow_lookup(&ctx, get32(0x1330)) == &src_bm, "as does the PDTA_BitMap readback");
        remake_on_layout = 0; free_source = 0;
    }
    /* a tag not listed, unaligned and guarded storage, TAG_SKIP / TAG_IGNORE / TAG_MORE */
    {
        int before = logs;
        put32(0x1340, 0x22222222);
        ULONG t[] = { PDTA_MaskPlane, 0x1340 };
        regs_a[2] = tags(0x1800, t, 1);
        CHECK(thunk_dt_GetDTAttrsA(&ctx, NULL) == 0 && get32(0x1340) == 0x22222222 && logs == before + 1, "a tag not listed is not read, nothing written, logged once");
        CHECK(thunk_dt_GetDTAttrsA(&ctx, NULL) == 0 && logs == before + 1, "and logged only once");
        ULONG t2[] = { PDTA_NumColors, 0x1351, PDTA_NumColors, 0x0040 };
        regs_a[2] = tags(0x1900, t2, 2);
        CHECK(thunk_dt_GetDTAttrsA(&ctx, NULL) == 0 && low_traps == 0, "odd storage and storage in guarded low memory are not written");
        ULONG t3[] = { TAG_SKIP, 1, PDTA_NumColors, 0x1360, TAG_IGNORE, 0, TAG_MORE, 0x1a40 };
        tags(0x1a00, t3, 4);
        ULONG t4[] = { DTA_UserData, 0x1364 };
        tags(0x1a40, t4, 1);
        put32(0x1360, 0x33333333);
        regs_a[2] = 0x1a00;
        CHECK(thunk_dt_GetDTAttrsA(&ctx, NULL) == 1 && get32(0x1360) == 0x33333333 && get32(0x1364) == 0x00a0b0c0, "TAG_SKIP, TAG_IGNORE and TAG_MORE are followed as tag lists are");
    }
    /* SetDTAttrsA DTA_UserData is the program's own value */
    {
        ULONG t[] = { DTA_UserData, 0x2468 };
        regs_a[0] = mo; regs_a[1] = 0; regs_a[2] = 0; regs_a[3] = tags(0x1b00, t, 1);
        CHECK(thunk_dt_SetDTAttrsA(&ctx, NULL) == 1 && userdata == 0x2468, "SetDTAttrsA passes DTA_UserData as the program's raw value, not a host pointer");
        ULONG g[] = { DTA_UserData, 0x1370 };
        regs_a[2] = tags(0x1c00, g, 1);
        CHECK(thunk_dt_GetDTAttrsA(&ctx, NULL) == 1 && get32(0x1370) == 0x2468, "and GetDTAttrsA gives it back unchanged");
        /* a raw value that equals a native pointer some shadow names stays the raw value */
        shadow_register(&ctx, 0x6000, (void *)(uintptr_t)0x00a0b0c0, 22);
        put32(0x1b04, 0x00a0b0c0); regs_a[0] = mo; regs_a[3] = 0x1b00;
        CHECK(thunk_dt_SetDTAttrsA(&ctx, NULL) == 1 && userdata == 0x00a0b0c0, "a raw value that happens to equal a shadowed native pointer is stored as it is");
        regs_a[2] = 0x1c00;
        CHECK(thunk_dt_GetDTAttrsA(&ctx, NULL) == 1 && get32(0x1370) == 0x00a0b0c0, "and comes back as it is, not as that shadow");
        shadow_remove(&ctx, 0x6000);
    }
    /* DisposeDTObject: the object and everything shown for it go */
    {
        ULONG live = heap_live;
        UWORD shadows = ctx.num_shadows;
        regs_a[0] = mo;
        thunk_dt_DisposeDTObject(&ctx, NULL);
        CHECK(disposed == 1 && !bobj_of(&ctx, mo) && !shadow_lookup(&ctx, mo), "DisposeDTObject disposes the native object and forgets the stand-in");
        CHECK(!shadow_lookup(&ctx, get32(0x1300)) && !shadow_lookup(&ctx, get32(0x1330)) && ctx.num_shadows == shadows - 3,
              "both BitMap stand-ins leave the shadow table with it (native code freed the bitmaps)");
        CHECK(heap_live == live - 5, "the object, two BitMap stand-ins, header and pen table are freed");
        thunk_dt_DisposeDTObject(&ctx, NULL);
        CHECK(disposed == 1, "a second DisposeDTObject of the same address does nothing");
    }
    /* RDT2: the classic planar PDTA_BitMap as the ILBM class makes it (270 x 34, 5 planes) */
    {
        static UBYTE pl[5][34 * 34], pl2[5][34 * 34];
        static struct BitMap ilbm, special;
        ULONG m, blk, mask_ok = 1;
        ULONG live0, sh0;

        reset();
        mo = new_object();
        memset(&ilbm, 0, sizeof ilbm);
        ilbm.BytesPerRow = 34; ilbm.Rows = 34; ilbm.Depth = 5; ilbm.Flags = BMF_CLEAR | BMF_STANDARD;
        for (int p = 0; p < 5; p++) { for (int k = 0; k < 34 * 34; k++) pl[p][k] = (UBYTE)(k * (p + 3) + p); ilbm.Planes[p] = pl[p]; }
        src_bm = ilbm;   /* the object's PDTA_BitMap */
        live0 = heap_live; sh0 = ctx.num_shadows;
        { ULONG tg[] = { PDTA_BitMap, 0x1400 }; regs_a[0] = mo; regs_a[2] = tags(0x2000, tg, 1); }
        CHECK(thunk_dt_GetDTAttrsA(&ctx, NULL) == 1, "RDT2: PDTA_BitMap of a classic planar BitMap is read");
        m = get32(0x1400);
        CHECK(m && m68k_read16(&ctx, m) == 34 && m68k_read16(&ctx, m + 2) == 34 && memory[m + 4] == BMF_STANDARD && memory[m + 5] == 5 &&
              m68k_read16(&ctx, m + 6) == 0, "the stand-in has BytesPerRow, Rows, Flags (BMF_STANDARD), Depth 5 and pad 0 in 68k order");
        blk = get32(m + 8);
        CHECK(blk && blk < MEM_SIZE && get32(m + 12) == blk + 1156 && get32(m + 24) == blk + 4 * 1156 && get32(m + 28) == 0 && get32(m + 36) == 0,
              "Planes[0..4] point into one snapshot block at plane stride, Planes[5..7] are 0");
        for (int p = 0; p < 5; p++) if (memcmp(memory + blk + p * 1156, pl[p], 1156)) mask_ok = 0;
        CHECK(mask_ok, "each plane of the snapshot is the native plane, byte for byte");
        CHECK(heap_live == live0 + 2 && ctx.num_shadows == sh0 + 1, "one stand-in and one snapshot block");
        /* Read planes backwards, starting one entry beyond the last plane. */
        {
            ULONG depth = memory[m + 5], bpr = m68k_read16(&ctx, m), rows = m68k_read16(&ctx, m + 2), a6 = m + 8 + depth * 4, same = 1;
            CHECK(depth * 4 != 0 && depth <= 8, "the projected depth selects a nonzero plane count");
            for (ULONG k = 0; k < bpr * rows; k++)
            {
                UBYTE g = 0, n = 0;
                for (ULONG q = a6; q > m + 8; q -= 4) g |= memory[get32(q - 4) + k];
                for (int p = 0; p < 5; p++) n |= pl[p][k];
                if (g != n) same = 0;
            }
            CHECK(same, "a mask read through the 68k Planes[] equals the mask of the native planes");
        }
        /* refresh in place */
        pl[3][7] ^= 0x5a;
        regs_a[2] = 0x2000;
        CHECK(thunk_dt_GetDTAttrsA(&ctx, NULL) == 1 && get32(0x1400) == m && get32(m + 8) == blk && memory[blk + 3 * 1156 + 7] == pl[3][7] &&
              heap_live == live0 + 2, "a re-read keeps the stand-in and block and refreshes the bytes");
        /* the same native BitMap through PDTA_DestBitMap: one shared stand-in and snapshot */
        cur_dest = &src_bm;
        { ULONG tg[] = { PDTA_DestBitMap, 0x1404 }; regs_a[2] = tags(0x2040, tg, 1); }
        CHECK(thunk_dt_GetDTAttrsA(&ctx, NULL) == 1 && get32(0x1404) == m && heap_live == live0 + 2 && ctx.num_shadows == sh0 + 1,
              "the same native BitMap through both attributes shares the stand-in and the snapshot");
        /* the owning slot lets go first: ownership passes on, nothing is freed */
        dt_retire(&ctx, bobj_of(&ctx, mo), 0);
        CHECK(shadow_lookup(&ctx, m) == &src_bm && get32(m + 8) == blk && heap_live == live0 + 2 && bobj_of(&ctx, mo)->dt_own[1] == 1,
              "retiring the PDTA_BitMap slot leaves the shared stand-in to the PDTA_DestBitMap slot");
        regs_a[2] = 0x2040;
        CHECK(thunk_dt_GetDTAttrsA(&ctx, NULL) == 1 && get32(0x1404) == m && memory[blk + 3 * 1156 + 7] == pl[3][7], "and it still reads");
        dt_retire(&ctx, bobj_of(&ctx, mo), 1);
        CHECK(!shadow_lookup(&ctx, m) && heap_live == live0 && ctx.num_shadows == sh0, "the last slot frees the stand-in and the block once");
        /* alias again, then the non-owner goes first, then relayout retires the owner */
        regs_a[2] = 0x2000; thunk_dt_GetDTAttrsA(&ctx, NULL); m = get32(0x1400);
        regs_a[2] = 0x2040; thunk_dt_GetDTAttrsA(&ctx, NULL);
        dt_retire(&ctx, bobj_of(&ctx, mo), 1);
        CHECK(shadow_lookup(&ctx, m) == &src_bm && heap_live == live0 + 2, "retiring the sharing slot frees nothing");
        remake_on_layout = 1; free_source = 1; cur_dest = &dest_bm;
        put32(0x1200, DTM_PROCLAYOUT); put32(0x1204, 0); put32(0x1208, 1);
        dispatch_layout(&ctx, mo, (Object *)shadow_lookup(&ctx, mo), 0x1200);
        CHECK(!shadow_lookup(&ctx, m) && heap_live == live0 && ctx.num_shadows == sh0, "a relayout with FreeSourceBitMap retires the planar stand-in and its snapshot");
        remake_on_layout = 0; free_source = 0;
        /* constant planes */
        special = ilbm; special.Planes[1] = NULL; special.Planes[2] = (PLANEPTR)-1; src_bm = special;
        regs_a[2] = 0x2000;
        CHECK(thunk_dt_GetDTAttrsA(&ctx, NULL) == 1, "a BitMap with a NULL and a -1 plane is read");
        m = get32(0x1400); blk = get32(m + 8);
        {
            int zeros = 1, ones = 1;
            for (int k = 0; k < 1156; k++) { if (memory[blk + 1156 + k]) zeros = 0; if (memory[blk + 2 * 1156 + k] != 0xFF) ones = 0; }
            CHECK(zeros && ones && get32(m + 12) == blk + 1156 && get32(m + 16) == blk + 2 * 1156,
                  "a NULL plane is a plane of zeros and a -1 plane a plane of ones, both at addresses of the program");
        }
        /* representations that are not classic planar keep no Depth and no Planes */
        {
            const char *names[] = { "a HIDD bitmap", "BMF_SPECIALFMT", "BMF_INTERLEAVED", "Depth 9", "Depth 0", "odd BytesPerRow",
                                    "BytesPerRow 4096", "Rows 0", "more than the cap" };
            for (int v = 0; v < 9; v++)
            {
                char label[96];
                struct BitMap c = ilbm;
                switch (v)
                {
                case 0: c.pad = 0x6148; break;
                case 1: c.Flags |= BMF_SPECIALFMT; break;
                case 2: c.Flags |= BMF_INTERLEAVED; break;
                case 3: c.Depth = 9; break;
                case 4: c.Depth = 0; break;
                case 5: c.BytesPerRow = 35; break;
                case 6: c.BytesPerRow = 4096; break;
                case 7: c.Rows = 0; break;
                case 8: c.BytesPerRow = 4094; c.Rows = 32767; c.Depth = 8; break;
                }
                src_bm = c;
                live0 = heap_live;
                regs_a[2] = 0x2000;
                ULONG got = thunk_dt_GetDTAttrsA(&ctx, NULL);
                m = get32(0x1400);
                snprintf(label, sizeof label, "%s: read, but no Depth, no Planes and no snapshot", names[v]);
                CHECK(got == 1 && memory[m + 4] == 0 && memory[m + 5] == 0 && get32(m + 8) == 0 && bobj_of(&ctx, mo)->dt_planes[0] == 0, label);
            }
        }
        /* a failed snapshot allocation rolls the stand-in back */
        { struct BitMap other = ilbm; for (int p = 0; p < 5; p++) other.Planes[p] = pl2[p]; src_bm = other; }
        dt_retire(&ctx, bobj_of(&ctx, mo), 0);
        sh0 = ctx.num_shadows;
        heap_fail_size = 5 * 1156;
        put32(0x1400, 0xCAFEF00D); regs_a[2] = 0x2000;
        CHECK(thunk_dt_GetDTAttrsA(&ctx, NULL) == 0 && get32(0x1400) == 0xCAFEF00D && ctx.num_shadows == sh0 &&
              bobj_of(&ctx, mo)->dt_bm[0] == 0, "no snapshot block: the read is not done, nothing written, no stand-in left");
        heap_fail_size = 0;
        CHECK(thunk_dt_GetDTAttrsA(&ctx, NULL) == 1 && get32(get32(0x1400) + 8), "and the next read with memory works");
        /* a refresh whose geometry grew, without memory for it, leaves no stale mapping */
        m = get32(0x1400);
        src_bm.Rows = 30;   /* the same native BitMap, another size */
        heap_fail_size = 5 * 34 * 30;
        CHECK(thunk_dt_GetDTAttrsA(&ctx, NULL) == 0 && !shadow_lookup(&ctx, m) && bobj_of(&ctx, mo)->dt_bm[0] == 0,
              "a refresh that cannot have its new snapshot drops the stand-in instead of keeping old planes");
        heap_fail_size = 0; src_bm.Rows = 34;
        /* disposal frees every snapshot once */
        regs_a[2] = 0x2000; thunk_dt_GetDTAttrsA(&ctx, NULL);
        regs_a[0] = mo;
        thunk_dt_DisposeDTObject(&ctx, NULL);
        CHECK(!bobj_of(&ctx, mo) && ctx.num_shadows <= 2, "dispose drops the planar stand-in");
        memset(&src_bm, 0, sizeof src_bm);
    }

    /* a failed NewDTObjectA; objects that are no stand-in take the old path */
    reset();
    {
        const ULONG bad[] = { GA_Previous, MEM_SIZE - 2 };

        regs_d[0] = 0x1000;
        regs_a[0] = tags(0x1100, bad, 1);
        CHECK(!thunk_dt_NewDTObjectA(&ctx, NULL) && !new_calls,
              "NewDTObjectA refuses a truncated head before forwarding to NewObjectA");
    }
    strcpy((char *)memory + 0x1000, "missing");
    regs_d[0] = 0x1000; regs_a[0] = 0;
    CHECK(thunk_dt_NewDTObjectA(&ctx, NULL) == 0 && ctx.num_shadows == 0, "a failed NewDTObjectA returns 0 and makes no stand-in");
    regs_d[0] = MEM_SIZE - 3; memset(memory + MEM_SIZE - 3, 'x', 3);
    CHECK(thunk_dt_NewDTObjectA(&ctx, NULL) == 0 && new_calls == 1, "a name running off the program's memory is not passed");
    shadow_register(&ctx, 0x5000, (APTR)(&nobj.hdr + 1), 22);
    { ULONG t[] = { PDTA_NumColors, 0x1380 }; regs_a[0] = 0x5000; regs_a[2] = tags(0x1d00, t, 1); }
    put32(0x1380, 0x44444444);
    CHECK(thunk_dt_GetDTAttrsA(&ctx, NULL) == 0 && get_calls_native == 1 && get32(0x1380) == 0x44444444, "an object that is no stand-in takes the old GetDTAttrsA path");
    regs_a[0] = 0x5000;
    thunk_dt_DisposeDTObject(&ctx, NULL);
    CHECK(disposed == 1, "and the old DisposeDTObject path");

    reset();
    {
        const ULONG clipboard[] = { DTA_SourceType, DTST_CLIPBOARD };
        const ULONG ram[] = { DTA_SourceType, DTST_RAM, DTA_GroupID, 0x70696374 };
        const ULONG handle[] = { DTA_Handle, 0x5000 };
        const struct { const ULONG *items; int count; ULONG name; IPTR expected; } cases[] = {
            { clipboard, 1, 0, 0 }, { clipboard, 1, 3, 3 },
            { ram, 2, 0, 0 }, { handle, 1, 0, 0 }
        };
        shadow_register(&ctx, 0x5000, &screen, 5);
        for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++)
        {
            regs_d[0] = cases[i].name;
            regs_a[0] = tags(0x1100, cases[i].items, cases[i].count);
            mo = (ULONG)thunk_dt_NewDTObjectA(&ctx, NULL);
            CHECK(mo && new_source_name == cases[i].expected, "clipboard unit or absent name reaches the native call");
            ULONG live = heap_live;
            regs_a[0] = mo;
            thunk_dt_DisposeDTObject(&ctx, NULL);
            CHECK(heap_live + 1 == live, "disposal releases the object stand-in and keeps the class records");
        }
    }

    CHECK(setup_calls == 1, "later datatype objects reuse the same BOOPSI base");
#ifdef HAS_RDT_BITMAP_ALLOC
    bitmap_handoff(FALSE);
    bitmap_handoff(TRUE);
#endif
    datatype_layout_vector();
    datatype_mode_id();
    datatype_source_palette();
    printf("m68kemu datatypes RDT1: %u checks, %u failed\n", checks, failed);
    return failed ? 1 : 0;
}
