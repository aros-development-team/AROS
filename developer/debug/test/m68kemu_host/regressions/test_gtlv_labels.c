/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.
*/

#define _POSIX_C_SOURCE 200809L
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "gtlv_defines.inc"

typedef uint8_t UBYTE;
typedef int8_t BYTE;
typedef int16_t WORD;
typedef uint16_t UWORD;
typedef uint32_t ULONG;
typedef int32_t LONG;
typedef uintptr_t IPTR;
typedef int BOOL;
#define TRUE 1
#define FALSE 0
typedef void *APTR;
typedef char *STRPTR;
typedef const char *CONST_STRPTR;

struct TagItem { ULONG ti_Tag; IPTR ti_Data; };
struct Gadget { struct Gadget *NextGadget; UWORD Flags; LONG number; IPTR labels; };
struct Window;
struct Requester;
struct TextFont;
struct TextAttr { CONST_STRPTR ta_Name; UWORD ta_YSize; };
struct NewGadget
{
    WORD ng_LeftEdge, ng_TopEdge, ng_Width, ng_Height;
    CONST_STRPTR ng_GadgetText;
    struct TextAttr *ng_TextAttr;
    UWORD ng_GadgetID;
    ULONG ng_Flags;
    APTR ng_VisualInfo, ng_UserData;
};

struct M68KEmuContext
{
    UBYTE *mem;
    ULONG mem_size;
    BOOL low_guard, trace_calls;
    char program_name[1];
    ULONG num_handles;
    IPTR *handles;
    UWORD num_shadows;
    struct { ULONG m68k_addr; void *native_ptr; } shadow_map[1];
    ULONG num_gadmap;
    struct { ULONG m68k; APTR native; struct Gadget *first; UWORD children, gt; ULONG msi; UWORD msi_maxc; } gadmap[2];
    struct GTLabels *gt_labels;
};

struct Registers { ULONG a[4], d[1]; };
#define THUNK_A(n) (((struct Registers *)cpu)->a[n])
#define THUNK_D(n) (((struct Registers *)cpu)->d[n])

static void *AllocVec(size_t bytes, ULONG flags) { (void)flags; return calloc(1, bytes); }
static void FreeVec(void *p) { free(p); }
static void bug(const char *format, ...) { (void)format; }

static void m68k_low_write_trap(struct M68KEmuContext *ctx, ULONG addr, const char *source)
{
    (void)ctx;
    (void)addr;
    (void)source;
    abort();
}

static IPTR M68KEmu_GuestValue(struct M68KEmuContext *ctx, ULONG value, IPTR translated)
{
    (void)ctx;
    (void)value;
    return translated; /* The fixture has no guest BOOPSI objects. */
}

/* The converter flattens control tags before any native iteration. */
static struct TagItem *NextTagItem(struct TagItem **state)
{
    while (*state && (*state)->ti_Tag == TAG_IGNORE) (*state)++;
    return (*state && (*state)->ti_Tag != TAG_DONE) ? (*state)++ : NULL;
}

static APTR blocks[2]; /* Current and replacement copies can coexist during Set. */
static unsigned releases, logs;

static APTR gfx_own(struct M68KEmuContext *ctx, ULONG bytes)
{
    (void)ctx;
    for (unsigned i = 0; i < 2; i++)
        if (!blocks[i])
        {
            blocks[i] = calloc(1, bytes);
            return blocks[i];
        }
    abort();
}

static void m68k_gfx_disown(struct M68KEmuContext *ctx, APTR p)
{
    (void)ctx;
    for (unsigned i = 0; i < 2; i++)
        if (p && blocks[i] == p)
        {
            free(p);
            blocks[i] = NULL;
            releases++;
            return;
        }
    abort();
}

static BOOL textattr_in(struct M68KEmuContext *ctx, ULONG addr, struct TextAttr *attr)
{
    (void)ctx;
    if (addr) abort();
    *attr = (struct TextAttr){0};
    return 0;
}

static struct TextFont *OpenFont(struct TextAttr *attr) { (void)attr; abort(); }
static struct TextFont *OpenDiskFont(struct TextAttr *attr) { (void)attr; abort(); }
static void CloseFont(struct TextFont *font) { (void)font; abort(); }
static void m68k_log(struct M68KEmuContext *ctx, const char *format, ...)
{
    (void)ctx;
    if (!strstr(format, "GTLV_Labels")) abort();
    logs++;
}

/* The StringInfo mirror has its own test: here no gadget has one. */
static void gt_strinfo_sync_gadget(struct M68KEmuContext *ctx, ULONG mg)
{
    (void)ctx;
    (void)mg;
}

static ULONG gt_strinfo_buf(struct M68KEmuContext *ctx, ULONG mg)
{
    (void)ctx;
    (void)mg;
    return 0;
}

enum
{
    GADGET = M68KEMU_HEAP_BASE,
    NEW_GADGET = GADGET + 64,
    TAGS = NEW_GADGET + 32,
    LIST = TAGS + 32,
    CALLBACK = LIST + 16,
    INTEGER_GADGET = CALLBACK + 32,
    NUMBER_OUT = INTEGER_GADGET + 64,
    VIEW = NUMBER_OUT + 4,
    FIRST = VIEW + M68K_SIZEOF_GADGET,
    SECOND = FIRST + M68K_SIZEOF_NODE,
    THIRD = SECOND + M68K_SIZEOF_NODE,
    NAMES = THIRD + M68K_SIZEOF_NODE,
    NUMBER = 100000,
};

static ULONG gt_mirror(struct M68KEmuContext *ctx, struct Gadget *g, ULONG prev, ULONG kind, ULONG mg)
{
    if (mg || prev != GADGET || ctx->num_gadmap != 1)
        abort();
    ctx->gadmap[1].m68k = (kind == INTEGER_KIND) ? INTEGER_GADGET : VIEW;
    ctx->gadmap[1].native = g;
    ctx->gadmap[1].gt = kind + 1;
    ctx->num_gadmap++;
    return ctx->gadmap[1].m68k;
}

enum { CREATE_LVO = 30, FREE_LVO = 36, SET_LVO = 42, GET_LVO = 174, NUM_TAGS = 2 };
static unsigned seen_lvo, seen_count, checks, failures;
static struct TagItem seen[NUM_TAGS];
static struct Gadget integer_gadget, view;

static void gt_generic_free(struct Gadget *g) { (void)g; abort(); }
static void M68KEmu_HeapFree(struct M68KEmuContext *ctx, ULONG addr, ULONG size)
{
    (void)ctx;
    if (addr != VIEW || size != M68K_SIZEOF_GADGET) abort();
}

static void FreeGadgets(const struct Gadget *g)
{
    if (g != &view) abort();
    view.labels = 0;
}

static void record_tags(unsigned lvo, struct TagItem *tags)
{
    struct TagItem *ti;

    seen_lvo = lvo;
    seen_count = 0;
    while (seen_count <= NUM_TAGS && (ti = NextTagItem(&tags)))
    {
        if (ti->ti_Tag == GTLV_Labels)
            view.labels = ti->ti_Data;
        if (seen_count < NUM_TAGS)
            seen[seen_count] = *ti;
        seen_count++;
    }
}

static struct Gadget *CreateGadgetA(ULONG kind, struct Gadget *prev, struct NewGadget *ng,
                                    struct TagItem *tags)
{
    (void)ng;
    if (kind == LISTVIEW_KIND && prev)
    {
        record_tags(CREATE_LVO, tags);
        prev->NextGadget = &view;
        return &view;
    }
    if (kind == INTEGER_KIND && prev && tags && tags[0].ti_Tag == GTIN_Number)
    {
        integer_gadget.number = (LONG)tags[0].ti_Data;
        return &integer_gadget;
    }
    return NULL;
}

static void GT_SetGadgetAttrsA(struct Gadget *g, struct Window *w, struct Requester *req,
                              struct TagItem *tags)
{
    (void)w;
    (void)req;
    if (g == &integer_gadget && tags && tags[0].ti_Tag == GTIN_Number)
        g->number = (LONG)tags[0].ti_Data;
    else if (g)
        record_tags(SET_LVO, tags);
}

static LONG GT_GetGadgetAttrsA(const struct Gadget *g, struct Window *w, struct Requester *req,
                              struct TagItem *tags)
{
    (void)w;
    (void)req;
    if (g == &view && tags[0].ti_Tag == GTLV_Labels)
    {
        *(IPTR *)tags[0].ti_Data = view.labels;
        return 1;
    }
    if (g != &integer_gadget || tags[0].ti_Tag != GTIN_Number)
        return 0;
    *(IPTR *)tags[0].ti_Data = (IPTR)g->number;
    return 1;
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

#include "gtlv_thunks.inc"

static void check(BOOL condition, unsigned lvo, ULONG labels, const char *what)
{
    checks++;
    if (condition) return;
    fprintf(stderr, "LVO -%u, program value 0x%08lx: %s\n", lvo, (unsigned long)labels, what);
    failures++;
}

static void check_tag(unsigned index, ULONG tag, IPTR data, unsigned lvo, ULONG labels,
                      const char *what)
{
    check(index < seen_count && seen[index].ti_Tag == tag && seen[index].ti_Data == data,
          lvo, labels, what);
}

static void exercise(struct M68KEmuContext *ctx, unsigned lvo, ULONG labels)
{
    struct Registers regs = { .a = {GADGET}, .d = {LISTVIEW_KIND} };
    BOOL show = lvo == CREATE_LVO;
    ULONG last_tag = (show) ? GTLV_ShowSelected : GTLV_Selected;
    ULONG value = (show && labels == LIST) ? GADGET : UINT32_MAX;

    m68k_write32(ctx, TAGS, GTLV_Labels);
    m68k_write32(ctx, TAGS + 4, labels);
    m68k_write32(ctx, TAGS + 8, GTLV_CallBack);
    m68k_write32(ctx, TAGS + 12, CALLBACK);
    m68k_write32(ctx, TAGS + 16, last_tag);
    m68k_write32(ctx, TAGS + 20, value);
    m68k_write32(ctx, TAGS + 24, TAG_DONE);

    seen_lvo = seen_count = 0;
    if (lvo == CREATE_LVO)
    {
        regs.a[1] = NEW_GADGET;
        regs.a[2] = TAGS;
        call_create(ctx, &regs);
    }
    else
    {
        regs.a[0] = VIEW;
        regs.a[3] = TAGS;
        call_set(ctx, &regs);
    }
    check(seen_lvo == lvo, lvo, labels, "native API received the call");
    check(seen_count == NUM_TAGS, lvo, labels, "68k callback omitted");
    if (!labels || labels == UINT32_MAX)
        check_tag(0, GTLV_Labels, (labels) ? UINTPTR_MAX : 0, lvo, labels, "exact label value");
    IPTR expected = (show) ? UINTPTR_MAX : (IPTR)UINT32_MAX;
    if (value == GADGET) expected = (IPTR)ctx->gadmap[0].native;
    check_tag(1, last_tag, expected, lvo, labels, (show) ? "show-selected" : "32-bit selected");
}

/* Only follow a native pointer retained in a live allocation. */
static BOOL matches(const char *middle)
{
    struct List *list = (struct List *)view.labels;
    if (!list || (list != blocks[0] && list != blocks[1]) || list->lh_Tail)
        return FALSE;
    struct Node *node = list->lh_Head, *prev = (struct Node *)&list->lh_Head;
    struct Node *tail = (struct Node *)&list->lh_Tail;
    if (middle)
    {
        const char *names[] = {"one", middle, "three"};
        for (size_t i = 0; i < sizeof(names) / sizeof(names[0]); i++)
        {
            if (!node || node == tail || node->ln_Pred != prev || !node->ln_Name ||
                strcmp(node->ln_Name, names[i]))
                return FALSE;
            prev = node;
            node = node->ln_Succ;
        }
    }
    return node == tail && list->lh_TailPred == prev;
}

static void put_node(struct M68KEmuContext *ctx, ULONG p, ULONG prev, ULONG next, ULONG name)
{
    m68k_write32(ctx, p, next);
    m68k_write32(ctx, p + 4, prev);
    m68k_write32(ctx, p + 10, name);
}

static void populate(struct M68KEmuContext *ctx)
{
    static const char text[] = "one\0two\0three";
    memcpy(ctx->mem + NAMES, text, sizeof(text));
    m68k_write32(ctx, LIST, FIRST);
    m68k_write32(ctx, LIST + 8, THIRD);
    put_node(ctx, FIRST, LIST, SECOND, NAMES);
    put_node(ctx, SECOND, FIRST, THIRD, NAMES + 4);
    put_node(ctx, THIRD, SECOND, LIST + 4, NAMES + 8);
}

static void check_get(struct M68KEmuContext *ctx, const char *middle)
{
    struct Registers regs = { .a = {VIEW, 0, 0, TAGS} };
    m68k_write32(ctx, TAGS, GTLV_Labels);
    m68k_write32(ctx, TAGS + 4, NUMBER_OUT);
    m68k_write32(ctx, TAGS + 8, TAG_DONE);
    m68k_write32(ctx, NUMBER_OUT, 0);
    check(call_get(ctx, &regs) == 1 && m68k_read32(ctx, NUMBER_OUT) == LIST && matches(middle),
          GET_LVO, LIST, "native copy maps back to the program list");
}

static void refused(struct M68KEmuContext *ctx, ULONG addr, const char *what)
{
    unsigned before = logs;
    exercise(ctx, SET_LVO, addr);
    check(!view.labels && logs == before + 1 && !blocks[0] && !blocks[1], SET_LVO, addr, what);
}

static void stale_backlinks(struct M68KEmuContext *ctx)
{
    populate(ctx);
    m68k_write32(ctx, THIRD + 4, FIRST);
    exercise(ctx, SET_LVO, LIST);
    check(matches("two"), SET_LVO, LIST, "native predecessor rebuilt from forward links");

    populate(ctx);
    m68k_write32(ctx, LIST + 8, FIRST);
    exercise(ctx, SET_LVO, LIST);
    check(matches("two"), SET_LVO, LIST, "native tail predecessor rebuilt from forward links");
}

static void corrupt_lists(struct M68KEmuContext *ctx)
{
    refused(ctx, ctx->mem_size - 4, "short list header");
    m68k_write32(ctx, THIRD, SECOND);
    refused(ctx, LIST, "loop");
    m68k_write32(ctx, THIRD, 0);
    refused(ctx, LIST, "missing tail sentinel");
    m68k_write32(ctx, THIRD, ctx->mem_size - 2);
    refused(ctx, LIST, "short node");
    m68k_write32(ctx, THIRD, LIST + 4);
    m68k_write32(ctx, THIRD + 10, ctx->mem_size - 1);
    ctx->mem[ctx->mem_size - 1] = 'x';
    refused(ctx, LIST, "unterminated name");
}

static void exercise_lists(struct M68KEmuContext *ctx)
{
    struct Registers regs = { .a = {VIEW} };
    populate(ctx);
    exercise(ctx, CREATE_LVO, LIST);
    check(matches("two"), CREATE_LVO, LIST, "native links and names in order");
    check_get(ctx, "two");
    memcpy(ctx->mem + NAMES + 4, "TWO", 4);
    check(matches("two"), CREATE_LVO, LIST, "name bytes are independent");
    exercise(ctx, SET_LVO, UINT32_MAX);
    check(view.labels == UINTPTR_MAX && releases == 1 && !blocks[0] && !blocks[1],
          SET_LVO, UINT32_MAX, "detach releases the copy");
    memcpy(ctx->mem + NAMES + 4, "new", 4);
    exercise(ctx, SET_LVO, LIST);
    check(matches("new"), SET_LVO, LIST, "same address reattaches edited names");
    check_get(ctx, "new");

    m68k_write32(ctx, LIST, LIST + 4);
    m68k_write32(ctx, LIST + 8, LIST);
    exercise(ctx, SET_LVO, LIST);
    check(matches(NULL) && releases == 2, SET_LVO, LIST, "replacement by a native empty list");
    check_get(ctx, NULL);
    exercise(ctx, SET_LVO, 0);
    check(!view.labels && releases == 3 && !blocks[0] && !blocks[1],
          SET_LVO, 0, "NULL releases the empty list");

    populate(ctx);
    m68k_write32(ctx, SECOND + 10, 0);
    exercise(ctx, SET_LVO, LIST);
    check(matches(""), SET_LVO, LIST, "a node without a name gets an empty one");

    stale_backlinks(ctx);
    populate(ctx);
    corrupt_lists(ctx);
    populate(ctx);
    exercise(ctx, SET_LVO, LIST);
    unsigned before = releases;
    call_free(ctx, &regs);
    check(releases == before + 1 && !blocks[0] && !blocks[1] && ctx->num_gadmap == 1,
          FREE_LVO, LIST, "FreeGadgets releases the attached list and mirror");
}

static void exercise_edit_hooks(struct M68KEmuContext *ctx)
{
    const ULONG hooks[] = { GTST_EditHook, GTIN_EditHook, STRINGA_EditHook };

    for (size_t i = 0; i < sizeof(hooks) / sizeof(hooks[0]); i++)
    {
        struct TagItem *tags;

        m68k_write32(ctx, TAGS, hooks[i]);
        m68k_write32(ctx, TAGS + 4, CALLBACK);
        m68k_write32(ctx, TAGS + 8, GTST_MaxChars);
        m68k_write32(ctx, TAGS + 12, 24);
        m68k_write32(ctx, TAGS + 16, TAG_DONE);
        tags = gt_tags_in(ctx, TAGS, NULL, NULL);
        check(tags && tags[0].ti_Tag == TAG_IGNORE && tags[0].ti_Data == 0 &&
              tags[1].ti_Tag == GTST_MaxChars && tags[1].ti_Data == 24 &&
              tags[2].ti_Tag == TAG_DONE,
              SET_LVO, hooks[i], "program edit hook not passed on");
        FreeVec(tags);
    }
}

static void exercise_numbers(struct M68KEmuContext *ctx)
{
    const ULONG numeric_tags[] = {
        GTIN_MaxChars, GTST_MaxChars, GTNM_Number, GTSL_Min, GTSL_Max, GTSL_Level,
        GTSL_MaxPixelLen, GTSC_Top, GTSC_Total, GTSC_Visible, GTLV_Top, GTLV_Selected,
        GTLV_MakeVisible, GTCY_Active, GTMX_Active, GTPA_Color, GTPA_ColorOffset, GTPA_NumColors,
    };
    struct Registers regs = { .a = {GADGET, NEW_GADGET, TAGS}, .d = {INTEGER_KIND} };
    m68k_write32(ctx, TAGS, GTIN_Number);
    m68k_write32(ctx, TAGS + 4, NUMBER);
    m68k_write32(ctx, TAGS + 8, TAG_DONE);
    ULONG mg = (ULONG)call_create(ctx, &regs);
    check(mg == INTEGER_GADGET && integer_gadget.number == NUMBER,
          CREATE_LVO, NUMBER, "integer gadget receives the number on creation");

    regs = (struct Registers){ .a = {mg, 0, 0, TAGS} };
    m68k_write32(ctx, TAGS + 4, NUMBER_OUT);
    check(call_get(ctx, &regs) == 1 && m68k_read32(ctx, NUMBER_OUT) == NUMBER,
          GET_LVO, NUMBER, "integer number round-trips through GetGadgetAttrsA");
    m68k_write32(ctx, TAGS + 4, 115200);
    call_set(ctx, &regs);
    check(integer_gadget.number == 115200, SET_LVO, 115200,
          "integer gadget receives the number on update");

    /* Check transport before the native class applies its own range. */
    for (size_t i = 0; i < sizeof(numeric_tags) / sizeof(numeric_tags[0]); i++)
    {
        m68k_write32(ctx, TAGS, numeric_tags[i]);
        m68k_write32(ctx, TAGS + 4, NUMBER);
        struct TagItem *tags = gt_tags_in(ctx, TAGS, NULL, NULL);
        check(tags && tags[0].ti_Data == NUMBER, SET_LVO, numeric_tags[i],
              "numeric tag retains its 32-bit value");
        FreeVec(tags);
    }

    /* The same tag ID is a pointer for a file requester. */
    m68k_write32(ctx, TAGS, ASLFR_InitialPattern);
    m68k_write32(ctx, TAGS + 4, CALLBACK);
    struct TagItem *tags = m68k_to_native_taglist(ctx, TAGS);
    check(tags && tags[0].ti_Data == (IPTR)(ctx->mem + CALLBACK), SET_LVO, CALLBACK,
          "file requester pattern still translates as a pointer");
    FreeVec(tags);
}

int main(void)
{
    static UBYTE memory[0x20000];
    struct Gadget gadget = {0};
    struct M68KEmuContext ctx = {
        .mem = memory, .mem_size = sizeof(memory),
        .num_gadmap = 1,
        .gadmap = {{.m68k = GADGET, .native = &gadget, .gt = STRING_KIND + 1}},
    };

    if (UINTPTR_MAX <= UINT32_MAX)
    {
        puts("GadTools listview tags: skipped on a 32-bit host");
        return EXIT_SUCCESS;
    }
    exercise_lists(&ctx);
    struct Registers regs = { .a = {VIEW} };
    exercise(&ctx, CREATE_LVO, UINT32_MAX);
    call_free(&ctx, &regs);
    exercise(&ctx, CREATE_LVO, 0);
    call_free(&ctx, &regs);
    m68k_write32(&ctx, LIST, LIST + 4);
    m68k_write32(&ctx, LIST + 8, LIST);
    exercise(&ctx, CREATE_LVO, LIST);
    check(matches(NULL), CREATE_LVO, LIST, "creation with native empty list");
    call_free(&ctx, &regs);
    exercise_numbers(&ctx);
    exercise_edit_hooks(&ctx);
    printf("GadTools tags: %u/%u checks passed\n", checks - failures, checks);
    return failures ? EXIT_FAILURE : EXIT_SUCCESS;
}
