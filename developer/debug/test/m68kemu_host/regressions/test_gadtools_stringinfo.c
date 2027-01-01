/*
 * Copyright (C) 2026, The AROS Development Team. All rights reserved.
 *
 * Behavioural regression test for GadTools INTEGER_KIND and STRING_KIND
 * StringInfo mirroring in gt_mirror(), GT_SetGadgetAttrsA(),
 * GT_GetGadgetAttrsA(), gadget_strinfo_sync(), and FreeGadgets().
 */
#define _POSIX_C_SOURCE 200809L
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef uint8_t   UBYTE;
typedef int8_t    BYTE;
typedef uint16_t  UWORD;
typedef int16_t   WORD;
typedef uint32_t  ULONG;
typedef int32_t   LONG;
typedef uintptr_t IPTR;
typedef void     *APTR;
typedef UBYTE    *STRPTR;
typedef const char *CONST_STRPTR;
typedef int       BOOL;

#define TRUE  1
#define FALSE 0

#define BUTTON_KIND  1

#define GTYP_GTYPEMASK 0x0007
#define GTYP_STRGADGET 0x0004
#define GTYP_BOOLGADGET 0x0001
#define GACT_LONGINT      0x0800

struct TagItem { ULONG ti_Tag; IPTR ti_Data; };
struct TextAttr { STRPTR ta_Name; UWORD ta_YSize; UBYTE ta_Style; UBYTE ta_Flags; };
struct TextFont { int unused; };
struct Window { WORD MouseY, MouseX; };
struct Requester { int unused; };
struct MsgPort;
struct Message { struct MsgPort *mn_ReplyPort; };
struct IntuiMessage {
    struct Message ExecMessage;
    ULONG Class;
    UWORD Code;
    APTR IAddress;
    WORD MouseX, MouseY;
    ULONG Seconds, Micros;
    struct Window *IDCMPWindow;
};
struct M68KStructLayout { UWORD shadow_type; };

struct StringInfo {
    STRPTR Buffer;
    STRPTR UndoBuffer;
    WORD   BufferPos;
    WORD   MaxChars;
    WORD   DispPos;
    WORD   UndoPos;
    WORD   NumChars;
    WORD   DispCount;
    WORD   CLeft;
    WORD   CTop;
    APTR   Extension;
    LONG   LongInt;
    APTR   AltKeyMap;
};

struct Gadget {
    struct Gadget *NextGadget;
    WORD LeftEdge, TopEdge, Width, Height;
    UWORD Flags, Activation, GadgetType;
    APTR GadgetRender, SelectRender;
    APTR GadgetText;
    LONG MutualExclude;
    APTR SpecialInfo;
    UWORD GadgetID;
    APTR UserData;
};

struct NewGadget {
    WORD ng_LeftEdge, ng_TopEdge, ng_Width, ng_Height;
    CONST_STRPTR ng_GadgetText;
    struct TextAttr *ng_TextAttr;
    UWORD ng_GadgetID;
    ULONG ng_Flags;
    APTR  ng_VisualInfo;
    APTR  ng_UserData;
};

#include "declarations.inc"

struct M68KEmuContext {
    UBYTE *mem;
    ULONG  mem_size;
    ULONG  heap_next;
    BOOL   trace_calls, trace_after_msg;
    char   program_name[32];
    struct { ULONG m68k_addr; APTR native_ptr; UWORD type; } shadow_map[1];
    UWORD num_shadows;
    GADMAP_DECL
    struct GTLabels *gt_labels;
    ULONG  num_gadmap, num_menumap;
    struct IntuiMessage *publishing;
};

struct FakeCpu { ULONG d[8]; ULONG a[8]; };
#define THUNK_D(n) (((struct FakeCpu *)cpu)->d[n])
#define THUNK_A(n) (((struct FakeCpu *)cpu)->a[n])

/* Track which blocks remain allocated. */
struct AllocRec { ULONG addr; BOOL freed; };
static struct AllocRec g_allocs[128];
static int g_num_allocs = 0;
static int g_free_mismatches = 0;
static int g_fail_alloc_after = -1;

static ULONG M68KEmu_HeapAlloc(struct M68KEmuContext *ctx, ULONG size, ULONG flags)
{
    if (g_fail_alloc_after == 0)
        return 0;
    if (g_fail_alloc_after > 0)
        g_fail_alloc_after--;
    ULONG a = (ctx->heap_next + 7u) & ~7u;
    if (a + size > ctx->mem_size)
        return 0;
    if (flags & MEMF_CLEAR)
        memset(ctx->mem + a, 0, size);
    ctx->heap_next = a + size;
    if (g_num_allocs < 128)
    {
        g_allocs[g_num_allocs].addr = a;
        g_allocs[g_num_allocs].freed = FALSE;
        g_num_allocs++;
    }
    return a;
}

static void M68KEmu_HeapFree(struct M68KEmuContext *ctx, ULONG addr, ULONG size)
{
    (void)ctx;
    (void)size;
    for (int i = 0; i < g_num_allocs; i++)
    {
        if (g_allocs[i].addr == addr && !g_allocs[i].freed)
        {
            g_allocs[i].freed = TRUE;
            return;
        }
    }
    g_free_mismatches++;
}

static BOOL m68k_in_mem(struct M68KEmuContext *ctx, ULONG addr, ULONG len)
{ return addr && addr < ctx->mem_size && len <= ctx->mem_size - addr; }
static void *m68k_to_host(struct M68KEmuContext *ctx, ULONG a)
{ return (a && a < ctx->mem_size) ? ctx->mem + a : NULL; }
static void *m68k_to_host_or_shadow(struct M68KEmuContext *ctx, ULONG a)
{ return m68k_to_host(ctx, a); }
static void *shadow_lookup(struct M68KEmuContext *ctx, ULONG a)
{ (void)ctx; (void)a; return NULL; }
static void *AllocVec(size_t bytes, ULONG flags) { (void)flags; return calloc(1, bytes); }
static void FreeVec(APTR p) { free(p); }
static IPTR M68KEmu_GuestValue(struct M68KEmuContext *ctx, ULONG a, IPTR translated)
{ (void)ctx; (void)a; return translated; }
static ULONG host_to_m68k(struct M68KEmuContext *ctx, APTR p)
{ return (ULONG)((UBYTE *)p - ctx->mem); }
static APTR gfx_own(struct M68KEmuContext *ctx, ULONG bytes)
{ (void)ctx; (void)bytes; abort(); }
static void m68k_gfx_disown(struct M68KEmuContext *ctx, APTR p)
{ (void)ctx; (void)p; abort(); }
static void bug(const char *fmt, ...) { (void)fmt; }
static void m68k_log(struct M68KEmuContext *ctx, const char *fmt, ...) { (void)ctx; (void)fmt; }
static struct TextFont *OpenFont(struct TextAttr *ta) { (void)ta; return NULL; }
static struct TextFont *OpenDiskFont(struct TextAttr *ta) { (void)ta; return NULL; }
static void CloseFont(struct TextFont *tf) { (void)tf; }
static BOOL textattr_in(struct M68KEmuContext *ctx, ULONG a, struct TextAttr *ta)
{ (void)ctx; (void)a; (void)ta; return FALSE; }
static void image_free(APTR render) { (void)render; abort(); }
static void border_free(APTR render) { (void)render; abort(); }

static const struct M68KStructLayout *shadow_find_layout(const char *name)
{
    static const struct M68KStructLayout layout = {166};
    return strcmp(name, "IntuiMessage") == 0 ? &layout : NULL;
}

static ULONG shadow_create(struct M68KEmuContext *ctx, const struct M68KStructLayout *layout, APTR native)
{
    const ULONG msg_addr = 0x1400;
    (void)native;
    if (!layout) return 0;
    memset(ctx->mem + msg_addr, 0, 52);
    return msg_addr;
}

static ULONG imsg_reply_port(struct M68KEmuContext *ctx, struct MsgPort *p)
{ (void)ctx; (void)p; return 0; }
static void gadgets_sync_back(struct M68KEmuContext *ctx) { (void)ctx; }
static void menus_sync_back(struct M68KEmuContext *ctx) { (void)ctx; }
/* classic requesters are not under test */
static BOOL requester_gadget_ended(struct M68KEmuContext *ctx, struct Gadget *g) { (void)ctx; (void)g; return FALSE; }
static void requester_end_on_gadgetup(struct M68KEmuContext *ctx, struct IntuiMessage *imsg) { (void)ctx; (void)imsg; }

static void m68k_write16(struct M68KEmuContext *ctx, ULONG addr, UWORD v)
{ ctx->mem[addr] = (UBYTE)(v >> 8); ctx->mem[addr + 1] = (UBYTE)(v & 0xFF); }
static void m68k_write32(struct M68KEmuContext *ctx, ULONG addr, ULONG v)
{
    ctx->mem[addr] = (UBYTE)(v >> 24); ctx->mem[addr + 1] = (UBYTE)(v >> 16);
    ctx->mem[addr + 2] = (UBYTE)(v >> 8); ctx->mem[addr + 3] = (UBYTE)(v & 0xFF);
}
static UWORD m68k_read16(struct M68KEmuContext *ctx, ULONG addr)
{ return (UWORD)(((UWORD)ctx->mem[addr] << 8) | ctx->mem[addr + 1]); }
static ULONG m68k_read32(struct M68KEmuContext *ctx, ULONG addr)
{
    return ((ULONG)ctx->mem[addr] << 24) | ((ULONG)ctx->mem[addr + 1] << 16) |
           ((ULONG)ctx->mem[addr + 2] << 8) | (ULONG)ctx->mem[addr + 3];
}

static struct TagItem *NextTagItem(struct TagItem **tp)
{
    struct TagItem *t = *tp;
    if (!t || t->ti_Tag == TAG_DONE) return NULL;
    *tp = t + 1;
    return t;
}

/* Native GadTools + strgclass mock matching workbench/libs/gadtools/stringclass.c
   and rom/intuition/strgclass.c. */
struct NativeGTGadget {
    struct Gadget g;
    ULONG kind;
    struct StringInfo si;
    char *buf;
    char *undo;
};

static void native_set_int(struct NativeGTGadget *ng, LONG val)
{
    ng->si.LongInt = val;
    snprintf(ng->buf, (size_t)ng->si.MaxChars, "%d", (int)val);
    ng->si.NumChars = (WORD)strnlen(ng->buf, (size_t)ng->si.MaxChars);
}

static void native_set_str(struct NativeGTGadget *ng, const char *s)
{
    if (!s) s = "";
    size_t len = strnlen(s, (size_t)ng->si.MaxChars - 1);
    memcpy(ng->buf, s, len);
    ng->buf[len] = '\0';
    ng->si.NumChars = (WORD)len;
}

static struct Gadget *CreateGadgetA(ULONG kind, struct Gadget *prev,
                                    struct NewGadget *ngd, struct TagItem *tags)
{
    struct NativeGTGadget *ng = calloc(1, sizeof(*ng));
    ng->kind = kind;
    ng->g.LeftEdge = ngd->ng_LeftEdge;
    ng->g.TopEdge  = ngd->ng_TopEdge;
    ng->g.Width    = ngd->ng_Width;
    ng->g.Height   = ngd->ng_Height;
    ng->g.GadgetID = ngd->ng_GadgetID;
    ng->g.UserData = ngd->ng_UserData;
    if (prev) prev->NextGadget = &ng->g;

    if (kind == STRING_KIND || kind == INTEGER_KIND)
    {
        WORD maxc = kind == INTEGER_KIND ? 11 : 65;
        LONG num = 0;
        const char *str = NULL;
        for (struct TagItem *t = tags; t && t->ti_Tag != TAG_DONE; t++)
        {
            if (t->ti_Tag == GTST_MaxChars || t->ti_Tag == GTIN_MaxChars)
                maxc = (WORD)t->ti_Data + 1;
            else if (t->ti_Tag == GTIN_Number)
                num = (LONG)t->ti_Data;
            else if (t->ti_Tag == GTST_String)
                str = (const char *)t->ti_Data;
        }
        if (maxc <= 0) maxc = 1;
        ng->si.MaxChars = maxc;
        ng->buf = calloc(1, (size_t)maxc);
        ng->undo = calloc(1, (size_t)maxc);
        ng->si.Buffer = (STRPTR)ng->buf;
        ng->si.UndoBuffer = (STRPTR)ng->undo;
        ng->si.Extension = &ng->si;
        ng->g.GadgetType = GTYP_STRGADGET;
        ng->g.Flags = GFLG_EXTENDED | GFLG_STRINGEXTEND | GFLG_TABCYCLE;
        ng->g.SpecialInfo = &ng->si;
        if (kind == INTEGER_KIND)
        {
            ng->g.Activation = GACT_LONGINT;
            native_set_int(ng, num);
        }
        else
        {
            native_set_str(ng, str);
        }
    }
    else
    {
        ng->g.GadgetType = GTYP_BOOLGADGET;
    }
    return &ng->g;
}

static void GT_SetGadgetAttrsA(struct Gadget *g, struct Window *w,
                               struct Requester *r, struct TagItem *tags)
{
    struct NativeGTGadget *ng = (struct NativeGTGadget *)g;
    (void)w; (void)r;
    for (struct TagItem *t = tags; t && t->ti_Tag != TAG_DONE; t++)
    {
        if (t->ti_Tag == GTIN_Number && ng->kind == INTEGER_KIND)
            native_set_int(ng, (LONG)t->ti_Data);
        else if (t->ti_Tag == GTST_String && ng->kind == STRING_KIND)
            native_set_str(ng, (const char *)t->ti_Data);
        else if (t->ti_Tag == STRINGA_Buffer)
            ng->si.Buffer = (STRPTR)t->ti_Data;
        else if (t->ti_Tag == STRINGA_UndoBuffer)
            ng->si.UndoBuffer = (STRPTR)t->ti_Data;
    }
}

static LONG GT_GetGadgetAttrsA(struct Gadget *g, struct Window *w,
                               struct Requester *r, struct TagItem *tags)
{
    struct NativeGTGadget *ng = (struct NativeGTGadget *)g;
    LONG count = 0;
    (void)w; (void)r;
    for (struct TagItem *t = tags; t && t->ti_Tag != TAG_DONE; t++)
    {
        IPTR *out = (IPTR *)t->ti_Data;
        if (t->ti_Tag == GTIN_Number)
        {
            *out = (ng->g.Activation & GACT_LONGINT) ? (IPTR)(ULONG)ng->si.LongInt : 0;
            count++;
        }
        else if (t->ti_Tag == GTST_String)
        {
            *out = !(ng->g.Activation & GACT_LONGINT) ? (IPTR)ng->si.Buffer : 0;
            count++;
        }
    }
    return count;
}

static void FreeGadgets(struct Gadget *g)
{
    while (g)
    {
        struct Gadget *next = g->NextGadget;
        struct NativeGTGadget *ng = (struct NativeGTGadget *)g;
        free(ng->buf);
        free(ng->undo);
        free(ng);
        g = next;
    }
}

/* No slider display function in this fixture. */
struct GTDisplay { ULONG mirror; };
static struct GTDisplay *gt_disp_begin(struct M68KEmuContext *ctx, const struct NewGadget *ng,
                                      ULONG entry, struct TagItem *ti)
{
    (void)ctx;
    (void)ng;
    (void)entry;
    (void)ti;
    abort();
}
static void gt_disp_finish(struct GTDisplay *d, const struct Gadget *g)
{
    (void)d;
    (void)g;
    abort();
}
static void gt_disp_drop(struct M68KEmuContext *ctx, const struct Gadget *g)
{
    (void)ctx;
    (void)g;
}

#include "definitions.inc"

static int g_checks = 0;
static int g_failures = 0;

#define CHECK(cond, msg) do { \
    g_checks++; \
    if (!(cond)) { \
        fprintf(stderr, "FAIL line %d: %s\n", __LINE__, (msg)); \
        g_failures++; \
    } \
} while (0)

static UBYTE g_arena[0x20000];

static void init_ctx(struct M68KEmuContext *ctx)
{
    memset(ctx, 0, sizeof(*ctx));
    memset(g_arena, 0, sizeof(g_arena));
    ctx->mem = g_arena;
    ctx->mem_size = sizeof(g_arena);
    ctx->heap_next = 0x4000;
    g_num_allocs = 0;
    g_free_mismatches = 0;
    g_fail_alloc_after = -1;
}

static ULONG write_newgadget(struct M68KEmuContext *ctx, ULONG addr, UWORD id)
{
    memset(ctx->mem + addr, 0, 30);
    m68k_write16(ctx, addr + 0, 10);
    m68k_write16(ctx, addr + 2, 20);
    m68k_write16(ctx, addr + 4, 80);
    m68k_write16(ctx, addr + 6, 14);
    m68k_write16(ctx, addr + 16, id);
    return addr;
}

static BOOL guest_string_is(struct M68KEmuContext *ctx, ULONG addr, size_t capacity,
                            const char *expected)
{
    if (!m68k_in_mem(ctx, addr, capacity))
        return FALSE;
    const char *text = (const char *)(ctx->mem + addr);
    return strnlen(text, capacity) < capacity && strncmp(text, expected, capacity) == 0;
}

static ULONG deliver_gadget_message(struct M68KEmuContext *ctx, struct Gadget *g)
{
    static struct IntuiMessage msg;
    msg = (struct IntuiMessage){ .Class = IDCMP_GADGETUP, .IAddress = g };
    ULONG mi = imsg_to_m68k(ctx, &msg);
    return mi ? m68k_read32(ctx, mi + 28) : 0;
}

static void check_plain_string(struct M68KEmuContext *ctx)
{
    enum { GADGET = 0x1500, INFO = 0x1540, BUFFER = 0x1580 };
    static struct StringInfo si;
    static struct Gadget g;
    si = (struct StringInfo){ .Buffer = ctx->mem + BUFFER, .BufferPos = 3, .MaxChars = 12,
                              .DispPos = 1, .UndoPos = 2, .NumChars = 4, .DispCount = 3,
                              .LongInt = 42 };
    g = (struct Gadget){ .GadgetType = GTYP_STRGADGET, .SpecialInfo = &si };
    ULONG idx = ctx->num_gadmap++;

    ctx->gadmap[idx].native = &g;
    ctx->gadmap[idx].m68k = GADGET;
    ctx->gadmap[idx].gt = 0;
    m68k_write32(ctx, GADGET + M68K_GAD_SPECIAL, INFO);
    m68k_write32(ctx, INFO + M68K_SI_BUFFER, BUFFER);
    m68k_write16(ctx, INFO + M68K_SI_MAXCHARS, 12);
    memcpy(ctx->mem + BUFFER, "test", sizeof("test"));

    ULONG mg = deliver_gadget_message(ctx, &g);
    ULONG msi = m68k_read32(ctx, mg + M68K_GAD_SPECIAL);
    CHECK(mg == GADGET && msi == INFO &&
          m68k_read16(ctx, msi + M68K_SI_BUFFERPOS) == 3 &&
          m68k_read16(ctx, msi + M68K_SI_DISPPOS) == 1 &&
          m68k_read16(ctx, msi + M68K_SI_UNDOPOS) == 2 &&
          m68k_read16(ctx, msi + M68K_SI_NUMCHARS) == 4 &&
          m68k_read16(ctx, msi + M68K_SI_DISPCOUNT) == 3 &&
          m68k_read32(ctx, msi + M68K_SI_LONGINT) == 42 &&
          m68k_read16(ctx, msi + M68K_SI_MAXCHARS) == 12 &&
          m68k_read32(ctx, msi + M68K_SI_BUFFER) == BUFFER && guest_string_is(ctx, BUFFER, 12, "test"),
          "message syncs a plain string gadget into its own StringInfo and buffer");
    ctx->gadmap[idx].native = NULL;
    ctx->num_gadmap--;
}

static void check_replaced_buffers(struct M68KEmuContext *ctx, struct NativeGTGadget *ng,
                                   ULONG mg, ULONG msi, ULONG mtags)
{
    const ULONG buffer_tags[] = { STRINGA_Buffer, STRINGA_UndoBuffer };
    const ULONG edge = ctx->mem_size - 1;
    const ULONG mbuf = m68k_read32(ctx, msi + M68K_SI_BUFFER);
    const ULONG mundo = m68k_read32(ctx, msi + M68K_SI_UNDOBUFFER);
    struct FakeCpu cpu = { .a = {mg, 0, 0, mtags} };
    UBYTE saved[M68K_SIZEOF_STRINGINFO];

    ctx->mem[edge] = 'x';
    memcpy(saved, ctx->mem + msi, sizeof(saved));
    m68k_write32(ctx, mtags + 4, edge);
    m68k_write32(ctx, mtags + 8, TAG_DONE);
    ng->si.BufferPos = 3;
    for (size_t i = 0; i < sizeof(buffer_tags) / sizeof(buffer_tags[0]); i++)
    {
        m68k_write32(ctx, mtags, buffer_tags[i]);
        thunk_gadtools_GT_SetGadgetAttrsA_g(ctx, &cpu);
        deliver_gadget_message(ctx, &ng->g);
        CHECK((ng->si.Buffer == ctx->mem + edge || ng->si.UndoBuffer == ctx->mem + edge) &&
              memcmp(saved, ctx->mem + msi, sizeof(saved)) == 0 &&
              guest_string_is(ctx, mbuf, 65, "EditedByUser") && guest_string_is(ctx, mundo, 65, ""),
              "replacing either native buffer leaves the complete snapshot intact");
        ng->si.Buffer = (STRPTR)ng->buf;
        ng->si.UndoBuffer = (STRPTR)ng->undo;
    }
    deliver_gadget_message(ctx, &ng->g);
    CHECK(m68k_read16(ctx, msi + M68K_SI_BUFFERPOS) == 3,
          "message sync resumes when both native buffers are restored");
}

int main(void)
{
    struct M68KEmuContext ctx;
    struct FakeCpu cpu;

    init_ctx(&ctx);

    /* Root context gadget (as CreateContext() makes) */
    struct NativeGTGadget *root = calloc(1, sizeof(*root));
    ULONG mroot = gt_mirror(&ctx, &root->g, 0, GENERIC_KIND, 0);
    CHECK(mroot != 0, "CreateContext root mirror created");

    /* INTEGER_KIND with a number in the guest address range. */
    ULONG mng = write_newgadget(&ctx, 0x1000, 1);
    ULONG mtags = 0x1100;
    m68k_write32(&ctx, mtags + 0, GTIN_Number); m68k_write32(&ctx, mtags + 4, 100000);
    m68k_write32(&ctx, mtags + 8, TAG_DONE);    m68k_write32(&ctx, mtags + 12, 0);
    memset(&cpu, 0, sizeof(cpu));
    cpu.d[0] = INTEGER_KIND; cpu.a[0] = mroot; cpu.a[1] = mng; cpu.a[2] = mtags;
    ULONG mint = (ULONG)thunk_gadtools_CreateGadgetA_g(&ctx, &cpu);
    CHECK(mint != 0, "CreateGadgetA(INTEGER_KIND) succeeded");

    ULONG msi_int = m68k_read32(&ctx, mint + M68K_GAD_SPECIAL);
    CHECK(msi_int != 0 && m68k_in_mem(&ctx, msi_int, M68K_SIZEOF_STRINGINFO),
          "INTEGER_KIND mirror has non-NULL 68k StringInfo in SpecialInfo");
    CHECK((m68k_read16(&ctx, mint + M68K_GAD_FLAGS) & (GFLG_EXTENDED | GFLG_STRINGEXTEND | GFLG_TABCYCLE)) == 0,
          "INTEGER_KIND mirror keeps GT_MIRROR_FLAGS stripping");
    if (msi_int) {
        ULONG mbuf = m68k_read32(&ctx, msi_int + M68K_SI_BUFFER);
        ULONG mundo = m68k_read32(&ctx, msi_int + M68K_SI_UNDOBUFFER);
        CHECK((LONG)m68k_read32(&ctx, msi_int + M68K_SI_LONGINT) == 100000,
              "INTEGER_KIND StringInfo retains the original number");
        CHECK(m68k_read16(&ctx, msi_int + M68K_SI_MAXCHARS) == 11,
              "INTEGER_KIND StringInfo has the native default capacity");
        CHECK(mbuf == msi_int + M68K_SIZEOF_STRINGINFO && mundo == mbuf + 12 && ((mbuf | mundo) & 1) == 0 &&
              guest_string_is(&ctx, mbuf, 11, "100000") && guest_string_is(&ctx, mundo, 11, ""),
              "INTEGER_KIND has two aligned buffers and the original number as text");
        CHECK(m68k_read32(&ctx, msi_int + 24) == 0 && m68k_read32(&ctx, msi_int + 32) == 0,
              "StringInfo Extension and AltKeyMap are zero");
    }

    /* STRING_KIND with its default capacity. */
    ULONG mstr_init = M68KEMU_HEAP_BASE;
    memcpy(ctx.mem + mstr_init, "Initial", sizeof("Initial"));
    write_newgadget(&ctx, mng, 2);
    m68k_write32(&ctx, mtags + 0, GTST_String); m68k_write32(&ctx, mtags + 4, mstr_init);
    m68k_write32(&ctx, mtags + 8, TAG_DONE);    m68k_write32(&ctx, mtags + 12, 0);
    cpu.d[0] = STRING_KIND; cpu.a[0] = mint; cpu.a[1] = mng; cpu.a[2] = mtags;
    ULONG mstr = (ULONG)thunk_gadtools_CreateGadgetA_g(&ctx, &cpu);
    CHECK(mstr != 0, "CreateGadgetA(STRING_KIND) succeeded");
    ULONG msi_str = m68k_read32(&ctx, mstr + M68K_GAD_SPECIAL);
    CHECK(msi_str != 0 && m68k_in_mem(&ctx, msi_str, M68K_SIZEOF_STRINGINFO),
          "STRING_KIND mirror has non-NULL 68k StringInfo in SpecialInfo");
    if (msi_str) {
        ULONG mbuf = m68k_read32(&ctx, msi_str + M68K_SI_BUFFER);
        ULONG mundo = m68k_read32(&ctx, msi_str + M68K_SI_UNDOBUFFER);
        CHECK(m68k_read16(&ctx, msi_str + M68K_SI_MAXCHARS) == 65 &&
              guest_string_is(&ctx, mbuf, 65, "Initial"),
              "STRING_KIND StringInfo has the native default capacity and initial text");
        CHECK(mbuf == msi_str + M68K_SIZEOF_STRINGINFO && mundo == mbuf + 66 && ((mbuf | mundo) & 1) == 0 &&
              guest_string_is(&ctx, mundo, 65, ""),
              "STRING_KIND has two aligned buffers");
    }

    /* BUTTON_KIND gets no StringInfo. */
    write_newgadget(&ctx, mng, 3);
    m68k_write32(&ctx, mtags + 0, TAG_DONE); m68k_write32(&ctx, mtags + 4, 0);
    cpu.d[0] = BUTTON_KIND; cpu.a[0] = mstr; cpu.a[1] = mng; cpu.a[2] = mtags;
    ULONG mbtn = (ULONG)thunk_gadtools_CreateGadgetA_g(&ctx, &cpu);
    CHECK(mbtn != 0 && m68k_read32(&ctx, mbtn + M68K_GAD_SPECIAL) == 0,
          "BUTTON_KIND keeps SpecialInfo == 0");

    /* GT_SetGadgetAttrsA updates mirrored StringInfo immediately. */
    m68k_write32(&ctx, mtags + 0, GTIN_Number); m68k_write32(&ctx, mtags + 4, (ULONG)(LONG)-42);
    m68k_write32(&ctx, mtags + 8, TAG_DONE);    m68k_write32(&ctx, mtags + 12, 0);
    cpu.a[0] = mint; cpu.a[1] = 0; cpu.a[2] = 0; cpu.a[3] = mtags;
    thunk_gadtools_GT_SetGadgetAttrsA_g(&ctx, &cpu);
    if (msi_int) {
        ULONG mbuf = m68k_read32(&ctx, msi_int + M68K_SI_BUFFER);
        CHECK((LONG)m68k_read32(&ctx, msi_int + M68K_SI_LONGINT) == -42 &&
              guest_string_is(&ctx, mbuf, 11, "-42"),
              "GT_SetGadgetAttrsA(GTIN_Number, -42) updates StringInfo LongInt and Buffer");
    }

    memcpy(ctx.mem + mstr_init, "Updated", sizeof("Updated"));
    m68k_write32(&ctx, mtags + 0, GTST_String); m68k_write32(&ctx, mtags + 4, mstr_init);
    m68k_write32(&ctx, mtags + 8, TAG_DONE);    m68k_write32(&ctx, mtags + 12, 0);
    cpu.a[0] = mstr; cpu.a[3] = mtags;
    thunk_gadtools_GT_SetGadgetAttrsA_g(&ctx, &cpu);
    if (msi_str) {
        ULONG mbuf = m68k_read32(&ctx, msi_str + M68K_SI_BUFFER);
        CHECK(guest_string_is(&ctx, mbuf, 65, "Updated"),
              "GT_SetGadgetAttrsA(GTST_String) updates StringInfo Buffer");
    }

    /* A gadget message exposes the native edit through IAddress. */
    struct NativeGTGadget *nint = (struct NativeGTGadget *)gadget_native(&ctx, mint);
    struct NativeGTGadget *nstr = (struct NativeGTGadget *)gadget_native(&ctx, mstr);
    native_set_int(nint, 25);
    memcpy(nint->undo, "16", sizeof("16"));
    nint->si.BufferPos = 2;
    nint->si.DispPos = 0;
    nint->si.DispCount = 2;
    native_set_str(nstr, "EditedByUser");
    ULONG addr = deliver_gadget_message(&ctx, &nint->g);
    CHECK(addr == mint && m68k_read32(&ctx, addr + M68K_GAD_SPECIAL) == msi_int && msi_int,
          "IAddress names the integer gadget and its StringInfo");
    if (msi_int && msi_str) {
        ULONG ibuf = m68k_read32(&ctx, msi_int + M68K_SI_BUFFER);
        ULONG iundo = m68k_read32(&ctx, msi_int + M68K_SI_UNDOBUFFER);
        ULONG sbuf = m68k_read32(&ctx, msi_str + M68K_SI_BUFFER);
        CHECK((LONG)m68k_read32(&ctx, msi_int + M68K_SI_LONGINT) == 25 &&
              guest_string_is(&ctx, ibuf, 11, "25") && guest_string_is(&ctx, iundo, 11, "16") &&
              m68k_read16(&ctx, msi_int + M68K_SI_BUFFERPOS) == 2 &&
              m68k_read16(&ctx, msi_int + M68K_SI_NUMCHARS) == 2 &&
              m68k_read16(&ctx, msi_int + M68K_SI_DISPCOUNT) == 2,
              "message exposes edited integer fields and buffers");
        CHECK(guest_string_is(&ctx, sbuf, 65, "EditedByUser"),
              "the same message updates the string gadget snapshot");
        m68k_write32(&ctx, msi_int + M68K_SI_LONGINT, 8);
        memcpy(ctx.mem + ibuf, "8", sizeof("8"));
        deliver_gadget_message(&ctx, &nint->g);
        CHECK(nint->si.LongInt == 25 && strncmp(nint->buf, "25", 11) == 0 &&
              m68k_read32(&ctx, msi_int + M68K_SI_LONGINT) == 25 && guest_string_is(&ctx, ibuf, 11, "25"),
              "message replaces guest edits with the native value");
    }
    check_plain_string(&ctx);

    /* GTST_String returns the guest buffer pointer. */
    ULONG out_ptr = 0x1300;
    ULONG out_num = 0x1304;
    m68k_write32(&ctx, out_ptr, 0);
    m68k_write32(&ctx, mtags + 0, GTST_String); m68k_write32(&ctx, mtags + 4, out_ptr);
    m68k_write32(&ctx, mtags + 8, TAG_DONE);    m68k_write32(&ctx, mtags + 12, 0);
    cpu.a[0] = mstr; cpu.a[1] = 0; cpu.a[2] = 0; cpu.a[3] = mtags;
    LONG got = (LONG)thunk_gadtools_GT_GetGadgetAttrsA_g(&ctx, &cpu);
    ULONG got_sptr = m68k_read32(&ctx, out_ptr);
    CHECK(got == 1 && msi_str != 0 && got_sptr == m68k_read32(&ctx, msi_str + M68K_SI_BUFFER) &&
          guest_string_is(&ctx, got_sptr, 65, "EditedByUser"),
          "GT_GetGadgetAttrsA(GTST_String) returns 68k StringInfo Buffer address");
    if (msi_str)
        check_replaced_buffers(&ctx, nstr, mstr, msi_str, 0x1600);

    m68k_write32(&ctx, out_num, 0);
    m68k_write32(&ctx, out_ptr, 0xDEADBEEFu);
    m68k_write32(&ctx, mtags + 0, GTIN_Number); m68k_write32(&ctx, mtags + 4, out_num);
    m68k_write32(&ctx, mtags + 8, GTST_String); m68k_write32(&ctx, mtags + 12, out_ptr);
    m68k_write32(&ctx, mtags + 16, TAG_DONE);   m68k_write32(&ctx, mtags + 20, 0);
    cpu.a[0] = mint; cpu.a[3] = mtags;
    got = (LONG)thunk_gadtools_GT_GetGadgetAttrsA_g(&ctx, &cpu);
    CHECK(got == 2 && (LONG)m68k_read32(&ctx, out_num) == 25 && m68k_read32(&ctx, out_ptr) == 0,
          "GT_GetGadgetAttrsA on INTEGER_KIND returns LongInt=25 and GTST_String=0");

    /* An unterminated native buffer still yields a terminated snapshot. */
    memset(nint->buf, '9', 11);
    nint->si.MaxChars = 1000;
    deliver_gadget_message(&ctx, &nint->g);
    if (msi_int) {
        ULONG ibuf = m68k_read32(&ctx, msi_int + M68K_SI_BUFFER);
        CHECK(m68k_read16(&ctx, msi_int + M68K_SI_MAXCHARS) == 11 &&
              guest_string_is(&ctx, ibuf, 11, "9999999999"),
              "unterminated native Buffer is bounded by the creation-time capacity");
    }
    nint->si.MaxChars = 11;

    /* Sync and teardown use the recorded address and capacity. */
    if (msi_int) {
        m68k_write32(&ctx, mint + M68K_GAD_SPECIAL, 0xDEADBEEFu);
        m68k_write16(&ctx, msi_int + M68K_SI_MAXCHARS, 9999);
        native_set_int(nint, 77);
        deliver_gadget_message(&ctx, &nint->g);
        CHECK((LONG)m68k_read32(&ctx, msi_int + M68K_SI_LONGINT) == 77,
              "sync uses bridge-recorded msi/maxc even if guest overwrites SpecialInfo/MaxChars");
    }

    /* FreeGadgets releases the gadget and StringInfo mirrors. */
    cpu.a[0] = mroot;
    thunk_gadtools_FreeGadgets_g(&ctx, &cpu);
    int unfreed = 0;
    for (int i = 0; i < g_num_allocs; i++)
        if (!g_allocs[i].freed) unfreed++;
    CHECK(ctx.num_gadmap == 0 && unfreed == 0 && g_free_mismatches == 0,
          "FreeGadgets leaves no gadget or StringInfo blocks allocated");

    /* A custom integer capacity includes space for the terminator. */
    init_ctx(&ctx);
    struct NativeGTGadget *root2 = calloc(1, sizeof(*root2));
    ULONG mroot2 = gt_mirror(&ctx, &root2->g, 0, GENERIC_KIND, 0);
    m68k_write32(&ctx, mtags + 0, GTIN_MaxChars); m68k_write32(&ctx, mtags + 4, 4);
    m68k_write32(&ctx, mtags + 8, TAG_DONE);      m68k_write32(&ctx, mtags + 12, 0);
    cpu.d[0] = INTEGER_KIND; cpu.a[0] = mroot2; cpu.a[1] = mng; cpu.a[2] = mtags;
    ULONG mint2 = (ULONG)thunk_gadtools_CreateGadgetA_g(&ctx, &cpu);
    ULONG msi_int2 = m68k_read32(&ctx, mint2 + M68K_GAD_SPECIAL);
    CHECK(msi_int2 && m68k_read16(&ctx, msi_int2 + M68K_SI_MAXCHARS) == 5,
          "GTIN_MaxChars sets a custom StringInfo capacity");

    /* A gadget remains usable when its StringInfo allocation fails. */
    g_fail_alloc_after = 1; /* allow 44-byte gadget mirror, fail StringInfo block */
    write_newgadget(&ctx, mng, 10);
    memcpy(ctx.mem + mstr_init, "Initial", sizeof("Initial"));
    m68k_write32(&ctx, mtags + 0, GTST_String); m68k_write32(&ctx, mtags + 4, mstr_init);
    m68k_write32(&ctx, mtags + 8, TAG_DONE);    m68k_write32(&ctx, mtags + 12, 0);
    cpu.d[0] = STRING_KIND; cpu.a[0] = mint2; cpu.a[1] = mng; cpu.a[2] = mtags;
    ULONG mstr2 = (ULONG)thunk_gadtools_CreateGadgetA_g(&ctx, &cpu);
    CHECK(mstr2 != 0 && m68k_read32(&ctx, mstr2 + M68K_GAD_SPECIAL) == 0,
          "OOM on StringInfo allocation keeps gadget valid with SpecialInfo == 0");
    m68k_write32(&ctx, mtags + 4, out_ptr);
    m68k_write32(&ctx, out_ptr, 1);
    cpu.a[0] = mstr2; cpu.a[1] = 0; cpu.a[2] = 0; cpu.a[3] = mtags;
    got = (LONG)thunk_gadtools_GT_GetGadgetAttrsA_g(&ctx, &cpu);
    CHECK(got == 1 && m68k_read32(&ctx, out_ptr) == 0,
          "GTST_String returns zero when the native string has no mirror");
    cpu.a[0] = mroot2;
    thunk_gadtools_FreeGadgets_g(&ctx, &cpu);
    unfreed = 0;
    for (int i = 0; i < g_num_allocs; i++)
        if (!g_allocs[i].freed) unfreed++;
    CHECK(ctx.num_gadmap == 0 && unfreed == 0 && g_free_mismatches == 0,
          "OOM fallback frees cleanly in FreeGadgets");

    printf("test_gadtools_stringinfo: %d checks, %d failures\n", g_checks, g_failures);
    return g_failures ? 1 : 0;
}
