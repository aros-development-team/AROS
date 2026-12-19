/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.
*/

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

#include "gtlv_defines.inc"

typedef uint8_t UBYTE;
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
struct Gadget { UWORD Flags; LONG number; };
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
    struct { ULONG m68k; APTR native; } gadmap[2];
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
    return *state && (*state)->ti_Tag != TAG_DONE ? (*state)++ : NULL;
}

static APTR gfx_own(struct M68KEmuContext *ctx, ULONG bytes)
{
    (void)ctx;
    (void)bytes;
    abort(); /* The fixture creates listviews. */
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
    (void)format;
    abort();
}

/* The StringInfo mirror has its own test: here no gadget has one. */
#ifdef HAS_GT_STRINFO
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
#endif

enum
{
    GADGET = M68KEMU_HEAP_BASE,
    NEW_GADGET = GADGET + 64,
    TAGS = NEW_GADGET + 32,
    LIST = TAGS + 32,
    CALLBACK = LIST + 16,
    INTEGER_GADGET = CALLBACK + 32,
    NUMBER_OUT = INTEGER_GADGET + 64,
    NUMBER = 100000,
};

static ULONG gt_mirror(struct M68KEmuContext *ctx, struct Gadget *g, ULONG prev, ULONG kind)
{
    if (prev != GADGET || kind != INTEGER_KIND || ctx->num_gadmap != 1)
        abort();
    ctx->gadmap[1].m68k = INTEGER_GADGET;
    ctx->gadmap[1].native = g;
    ctx->num_gadmap++;
    return INTEGER_GADGET;
}

enum { CREATE_LVO = 30, SET_LVO = 42, GET_LVO = 174, NUM_TAGS = 3 };
static unsigned seen_lvo, seen_count, checks, failures;
static struct TagItem seen[NUM_TAGS];
static struct Gadget integer_gadget;

static void record_tags(unsigned lvo, struct TagItem *tags)
{
    struct TagItem *ti;

    seen_lvo = lvo;
    while (seen_count <= NUM_TAGS && (ti = NextTagItem(&tags)))
    {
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
        record_tags(CREATE_LVO, tags);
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

static LONG GT_GetGadgetAttrsA(struct Gadget *g, struct Window *w, struct Requester *req,
                              struct TagItem *tags)
{
    (void)w;
    (void)req;
    if (g != &integer_gadget || tags[0].ti_Tag != GTIN_Number)
        return 0;
    *(IPTR *)tags[0].ti_Data = (IPTR)g->number;
    return 1;
}

#include "gtlv_thunks.inc"

static void check(BOOL condition, unsigned lvo, ULONG labels, const char *what)
{
    checks++;
    if (condition) return;
    fprintf(stderr, "LVO -%u, guest value 0x%08lx: %s\n", lvo, (unsigned long)labels, what);
    failures++;
}

static void check_tag(unsigned index, ULONG tag, IPTR data, unsigned lvo, ULONG labels,
                      const char *what)
{
    check(index < seen_count && seen[index].ti_Tag == tag && seen[index].ti_Data == data,
          lvo, labels, what);
}

static void exercise(struct M68KEmuContext *ctx, unsigned lvo, ULONG labels, IPTR expected)
{
    struct Registers regs = { .a = {GADGET}, .d = {LISTVIEW_KIND} };
    BOOL show_selected = lvo == CREATE_LVO && labels == UINT32_MAX;
    ULONG last_tag = show_selected ? GTLV_ShowSelected : GTLV_Selected;

    m68k_write32(ctx, TAGS, GTLV_Labels);
    m68k_write32(ctx, TAGS + 4, labels);
    m68k_write32(ctx, TAGS + 8, GTLV_CallBack);
    m68k_write32(ctx, TAGS + 12, CALLBACK);
    m68k_write32(ctx, TAGS + 16, last_tag);
    m68k_write32(ctx, TAGS + 20, UINT32_MAX);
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
        regs.a[3] = TAGS;
        call_set(ctx, &regs);
    }
    check(seen_lvo == lvo, lvo, labels, "native API received the call");
    check(seen_count == NUM_TAGS, lvo, labels, "exact tag count");
    check_tag(0, GTLV_Labels, expected, lvo, labels, "exact label value");
    check_tag(1, GTLV_CallBack, (IPTR)(ctx->mem + CALLBACK), lvo, labels, "following guest pointer");
    check_tag(2, last_tag, show_selected ? UINTPTR_MAX : (IPTR)UINT32_MAX,
              lvo, labels, show_selected ? "show-selected sentinel" : "32-bit selected value");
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
        tags = gt_tags_in(ctx, TAGS);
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
        struct TagItem *tags = gt_tags_in(ctx, TAGS);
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
    const unsigned vectors[] = { CREATE_LVO, SET_LVO };
    static UBYTE memory[0x20000];
    struct Gadget gadget = {0};
    struct M68KEmuContext ctx = {
        .mem = memory, .mem_size = sizeof(memory),
        .num_gadmap = 1, .gadmap = {{GADGET, &gadget}},
    };

    if (UINTPTR_MAX <= UINT32_MAX)
    {
        puts("GadTools listview tags: skipped on a 32-bit host");
        return EXIT_SUCCESS;
    }
    /* A valid empty 68k Exec list, distinct from a NULL labels pointer. */
    m68k_write32(&ctx, LIST, LIST + 4);
    m68k_write32(&ctx, LIST + 8, LIST);
    for (size_t i = 0; i < sizeof(vectors) / sizeof(vectors[0]); i++)
    {
        exercise(&ctx, vectors[i], UINT32_MAX, UINTPTR_MAX);
        exercise(&ctx, vectors[i], LIST, (IPTR)(memory + LIST));
        exercise(&ctx, vectors[i], 0, 0);
    }
    exercise_numbers(&ctx);
    exercise_edit_hooks(&ctx);
    printf("GadTools tags: %u/%u checks passed\n", checks - failures, checks);
    return failures ? EXIT_FAILURE : EXIT_SUCCESS;
}
