/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.
    Author: Michele Dipace (@kaffeine1)
*/

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

#include "gtlv_defines.inc"

typedef uint8_t UBYTE;
typedef int16_t WORD;
typedef uint16_t UWORD;
typedef uint32_t ULONG;
typedef uintptr_t IPTR;
typedef int BOOL;
typedef void *APTR;
typedef char *STRPTR;
typedef const char *CONST_STRPTR;

struct TagItem { ULONG ti_Tag; IPTR ti_Data; };
struct Gadget { UWORD Flags; };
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
    struct { ULONG m68k; APTR native; } gadmap[1];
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

static ULONG gt_mirror(struct M68KEmuContext *ctx, struct Gadget *g, ULONG prev, ULONG kind)
{
    (void)ctx;
    (void)g;
    (void)prev;
    (void)kind;
    abort(); /* The native creation stub stops after receiving the tags. */
}

enum { CREATE_LVO = 30, SET_LVO = 42, NUM_TAGS = 3 };
static unsigned seen_lvo, seen_count, checks, failures;
static struct TagItem seen[NUM_TAGS];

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
    return NULL;
}

static void GT_SetGadgetAttrsA(struct Gadget *g, struct Window *w, struct Requester *req,
                              struct TagItem *tags)
{
    (void)w;
    (void)req;
    if (g)
        record_tags(SET_LVO, tags);
}

#include "gtlv_thunks.inc"

static void check(BOOL condition, unsigned lvo, ULONG labels, const char *what)
{
    checks++;
    if (condition) return;
    fprintf(stderr, "LVO -%u, guest labels 0x%08lx: %s\n", lvo, (unsigned long)labels, what);
    failures++;
}

static void check_tag(unsigned index, ULONG tag, IPTR data, unsigned lvo, ULONG labels,
                      const char *what)
{
    check(index < seen_count && seen[index].ti_Tag == tag && seen[index].ti_Data == data,
          lvo, labels, what);
}

enum
{
    GADGET = M68KEMU_HEAP_BASE,
    NEW_GADGET = GADGET + 64,
    TAGS = NEW_GADGET + 32,
    LIST = TAGS + 32,
    CALLBACK = LIST + 16,
};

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

int main(void)
{
    const unsigned vectors[] = { CREATE_LVO, SET_LVO };
    static UBYTE memory[CALLBACK + 32];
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
    printf("GadTools listview tags: %u/%u checks passed\n", checks - failures, checks);
    return failures ? EXIT_FAILURE : EXIT_SUCCESS;
}
