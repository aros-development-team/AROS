/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    The production datatype constructor and destructor run against host
    doubles for native objects, guest memory, and the allocation table.
*/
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
#define DTA_GroupID 0x8000101fUL
#define DTA_SourceType 0x80001065UL
#define DTA_Handle 0x80001066UL
#define DTA_DataType 0x80001067UL
#define DTST_RAM 1
#define DTST_FILE 2
#define DTST_CLIPBOARD 3

struct TagItem { ULONG ti_Tag; IPTR ti_Data; };
struct Hook { APTR h_MinNode[2]; APTR h_Entry; APTR h_SubEntry; APTR h_Data; };
struct IClass { struct Hook cl_Dispatcher; struct IClass *cl_Super; const char *cl_ID; };
typedef struct IClass Class;
struct _Object { APTR o_Node[2]; Class *o_Class; };
typedef struct _Object Object;
#define OCLASS(o) ((((struct _Object *)(o)) - 1)->o_Class)
struct Gadget { WORD LeftEdge, TopEdge, Width, Height; UWORD Flags, GadgetID; };
struct Screen { int dummy; };
struct ShadowEntry { ULONG m68k_addr; void *native_ptr; UWORD type; };
struct M68KEmuContext {
    UBYTE *mem; ULONG mem_size; BOOL low_guard;
    struct ShadowEntry shadow_map[64]; UWORD num_shadows;
    APTR *handles; ULONG num_handles;
    ULONG boopsi_base, boopsi_logged;
    UWORD num_libs;
    ULONG bclasses[M68KEMU_MAX_BCLASSES];
    struct M68KBoopsiObj { ULONG m68k; APTR native; ULONG strbuf, strsize, boxbuf, boxsize; APTR owned[8]; } bobjs[M68KEMU_MAX_BOBJS];
    struct M68KClassRec { struct M68KEmuContext *ctx; ULONG m68k; struct IClass *native; ULONG body; char *id; } m68kclasses[M68KEMU_CLASS_BLOCK];
    struct M68KClassRec *m68kclass_more[M68KEMU_CLASS_BLOCKS - 1];
    UWORD num_m68kclasses;
    char program_name[32];
};

#define MEM_SIZE 0x10000
/* The extra zero protects the native test double when the generated
   constructor passes a filename that has no terminator in guest memory. */
static UBYTE memory[MEM_SIZE + 1];
static struct M68KEmuContext ctx;
static ULONG regs_a[8], regs_d[8];
#define THUNK_A(n) (regs_a[n])
#define THUNK_D(n) (regs_d[n])
#define THUNK_PTR(n) m68k_to_host_or_shadow(ctx, THUNK_A(n))
static int low_traps, frees_vec;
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
static void FreeVec(APTR p) { if (p) frees_vec++; free(p); }

/* heap double: blocks from 0x8000 upwards, 16-byte steps; each freed once */
static ULONG heap_next = 0x8000, heap_live;
static ULONG M68KEmu_HeapAlloc(struct M68KEmuContext *c, ULONG size, ULONG req)
{
    ULONG a = heap_next;
    (void)req;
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
static APTR native_handles[1];

static ULONG m68k_bptr_out(struct M68KEmuContext *c, BPTR p)
{
    native_handles[0] = (APTR)p;
    c->handles = native_handles;
    c->num_handles = 1;
    return M68KEMU_HANDLE_BASE;
}

#include "rdt1_access.inc"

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
static int disposed, new_calls;
static struct TagItem new_tags[16]; static char new_name[64];
static IPTR new_source_name;
static struct Screen screen;

static IPTR GetTagData(ULONG tag, IPTR fallback, const struct TagItem *items)
{
    for (; items && items->ti_Tag != TAG_DONE; items++)
        if (items->ti_Tag == tag)
            return items->ti_Data;
    return fallback;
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
    nobj.hdr.o_Class = &piccl;
    return (Object *)(&nobj.hdr + 1);
}
static void DisposeDTObject(APTR o) { if (o == (APTR)(&nobj.hdr + 1)) disposed++; }

#include "rdt1.inc"

static unsigned checks, failed;
#define CHECK(c, l) do { checks++; if (!(c)) { failed++; printf("FAIL %s\n", l); } } while (0)

static void put32(ULONG a, ULONG v) { m68k_write32(&ctx, a, v); }
static ULONG tags(ULONG at, const ULONG *pairs, int n) { for (int i = 0; i < n; i++) { put32(at + i * 8, pairs[i * 2]); put32(at + i * 8 + 4, pairs[i * 2 + 1]); } put32(at + n * 8, TAG_DONE); return at; }


int main(void)
{
    ctx.mem = memory;
    ctx.mem_size = MEM_SIZE;
    ctx.low_guard = TRUE;
    strcpy((char *)memory + 0x1000, "RAM:sample.iff");
    regs_d[0] = 0x1000;

    CHECK(ctx.boopsi_base == 0, "BOOPSI starts uninitialized");
    fail_setup = TRUE;
    CHECK(thunk_dt_NewDTObjectA(&ctx, NULL) == 0 && ctx.boopsi_base == 0 &&
          setup_calls == 1 && new_calls == 0 && heap_live == 0,
          "failed BOOPSI setup cannot return a stand-in");
    fail_setup = FALSE;

    ULONG mo = (ULONG)thunk_dt_NewDTObjectA(&ctx, NULL);
    CHECK(mo && bobj_of(&ctx, mo) && !strcmp(new_name, "RAM:sample.iff"),
          "a named file returns a BOOPSI stand-in");
    ULONG mc = m68k_read32(&ctx, mo - 4);
    CHECK(ctx.boopsi_base == TEST_BOOPSI_BASE && setup_calls == 2 && mc &&
          shadow_lookup(&ctx, mc) == &piccl && m68k_read32(&ctx, mc + CL_ENTRY) == TEST_BOOPSI_BASE - 30,
          "the first datatype object has an initialized BOOPSI dispatcher");
    CHECK((WORD)m68k_read16(&ctx, mo + 4) == -7 && m68k_read16(&ctx, mo + 6) == 12 &&
          m68k_read16(&ctx, mo + 8) == 320 && m68k_read16(&ctx, mo + 10) == 200 &&
          m68k_read16(&ctx, mo + 12) == 0x1234 && m68k_read16(&ctx, mo + G_GADGETID) == 0x5678,
          "the returned stand-in mirrors the native Gadget fields");
    regs_a[0] = mo;
    ULONG live = heap_live;
    thunk_dt_DisposeDTObject(&ctx, NULL);
    CHECK(disposed == 1 && !bobj_of(&ctx, mo) && !shadow_lookup(&ctx, mo),
          "disposal drops the BOOPSI registration");
    CHECK(heap_live + 1 == live, "disposal releases the allocated stand-in");
    thunk_dt_DisposeDTObject(&ctx, NULL);
    CHECK(disposed == 1, "a second disposal does nothing");

    regs_d[0] = MEM_SIZE - 2;
    memset(memory + MEM_SIZE - 2, 'x', 2);
    regs_a[0] = 0;
    CHECK(thunk_dt_NewDTObjectA(&ctx, NULL) == 0 && new_calls == 1,
          "an unterminated file name is refused before the native call");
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

    CHECK(setup_calls == 2, "later datatype objects reuse the same BOOPSI base");

    printf("m68kemu datatype object lifetime: %u checks, %u failed\n", checks, failed);
    return failed ? 1 : 0;
}
