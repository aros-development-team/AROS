/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.
*/
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <utility/tagitem.h>
#include "m68kemu_intern.h"
#include "m68kemu_thunks.h"
#define M68KEMU_HOST_WITH_MOIRA
#define m68k_input_cleanup unused_input_cleanup
#include "m68kemu_host_stubs.inc"
#undef m68k_input_cleanup
#include "m68kemu_memory.c"
#include "m68kemu_moira.cpp"
#undef TAG_DONE
#include "slider_tags.inc"

const M68KThunkEntry m68kemu_thunks_exec[] = {{0, nullptr}};
const ULONG m68kemu_thunks_exec_count = 0;
const M68KThunkEntry m68kemu_thunks_dos[] = {{0, nullptr}};
const ULONG m68kemu_thunks_dos_count = 0;
ULONG M68KEmu_OpenLibrary(M68KEmuContext *, const char *) { return 0; }
ULONG M68KEmu_LoadM68KLibrary(M68KEmuContext *, const char *, ULONG) { return 0; }
IPTR M68KEmu_GuestValue(M68KEmuContext *, ULONG, IPTR value) { return value; }

static void check(bool ok, const char *what)
{
    if (!ok)
    {
        std::fprintf(stderr, "FAIL: %s\n", what);
        std::exit(EXIT_FAILURE);
    }
}

/* Two task identities and a nonblocking lock, without a host scheduler. */
static void Forbid() {}
static void Permit() {}
void m68k_gil_hold(M68KEmuContext *ctx)
{
    check(!ctx->gil.owner, "teardown takes a free lock");
    m68k_gil_obtain(ctx);
}
BOOL m68k_gil_try_hold(M68KEmuContext *ctx, M68KInputOwner *)
{
    if (ctx->gil.owner) return FALSE;
    m68k_gil_obtain(ctx);
    return TRUE;
}
void m68k_gil_unhold(M68KEmuContext *ctx)
{
    check(ctx->gil.owner == FindTask(NULL), "only the owner releases the lock");
    m68k_gil_release(ctx);
}
static void input_remove_handlers(M68KEmuContext *, M68KEmuContext::M68KIoMap *, Task *) {}

struct StringInfo
{
    WORD MaxChars = 0;
    STRPTR Buffer = nullptr, UndoBuffer = nullptr;
};
struct Gadget
{
    Gadget *NextGadget = nullptr;
    WORD LeftEdge = 0, TopEdge = 0, Width = 0, Height = 0;
    UWORD Flags = 0, Activation = 0, GadgetType = 0, GadgetID = 0;
    APTR UserData = nullptr;
    StringInfo *SpecialInfo = nullptr;
};
struct TextAttr { CONST_STRPTR ta_Name = nullptr; UWORD ta_YSize = 0; };
struct NewGadget
{
    WORD ng_LeftEdge = 0, ng_TopEdge = 0, ng_Width = 0, ng_Height = 0;
    CONST_STRPTR ng_GadgetText = nullptr;
    TextAttr *ng_TextAttr = nullptr;
    UWORD ng_GadgetID = 0;
    ULONG ng_Flags = 0;
    APTR ng_VisualInfo = nullptr, ng_UserData = nullptr;
};

static BOOL textattr_in(M68KEmuContext *, ULONG, TextAttr *) { return FALSE; }
static TextFont *OpenFont(TextAttr *) { std::abort(); }
static TextFont *OpenDiskFont(TextAttr *) { std::abort(); }
static void CloseFont(TextFont *) { std::abort(); }
static STRPTR *gfx_own(M68KEmuContext *, ULONG) { std::abort(); }
static void gt_strinfo_sync_one(M68KEmuContext *, ULONG) { std::abort(); }
static void gt_strinfo_sync_gadget(M68KEmuContext *, ULONG) {}
static IPTR gt_labels_in(M68KEmuContext *, ULONG) { std::abort(); }
static void gt_labels_drop(M68KEmuContext *, Gadget *) {}
static void gt_generic_free(Gadget *) {}
static void gt_tags_done(M68KEmuContext *, Gadget *, TagItem *tags) { FreeVec(tags); }

static TagItem *NextTagItem(TagItem **state)
{
    while (*state && (*state)->ti_Tag == TAG_IGNORE) ++*state;
    return *state && (*state)->ti_Tag != TAG_DONE ? (*state)++ : nullptr;
}

static M68KEmuContext *program;
static Gadget root, text, slider, other_text, other_slider;
static IPTR (*display)(Gadget *, WORD);
static const char *level_format;
static ULONG shown, entry;
static bool fail_create;

static Gadget *CreateGadgetA(ULONG kind, Gadget *prev, const NewGadget *ng, TagItem *tags)
{
    WORD level = 0;
    bool has_text = false;

    check(kind == SLIDER_KIND && (prev == &root || prev == &slider), "slider creation");
    Gadget *g = prev == &root ? &slider : &other_slider;
    Gadget *label = prev == &root ? &text : &other_text;
    *g = {};
    g->GadgetID = ng->ng_GadgetID;
    g->UserData = ng->ng_UserData;
    g->LeftEdge = (WORD)(ng->ng_LeftEdge + 1); /* Simulate a native layout adjustment. */
    g->TopEdge = ng->ng_TopEdge;
    g->Width = ng->ng_Width;
    g->Height = ng->ng_Height;
    display = nullptr;
    level_format = nullptr;
    while (TagItem *ti = NextTagItem(&tags))
    {
        if (ti->ti_Tag == GTSL_Level) level = (WORD)ti->ti_Data;
        if (ti->ti_Tag == GTSL_MaxLevelLen) has_text = ti->ti_Data != 0;
        if (ti->ti_Tag == GTSL_LevelFormat) level_format = reinterpret_cast<const char *>(ti->ti_Data);
        if (ti->ti_Tag != GTSL_DispFunc) continue;
        IPTR address = ti->ti_Data;
        /* Neither the host address of the 68k function nor its 68k address. */
        check(address && address - (IPTR)program->mem >= program->mem_size &&
              address != entry, "native function outside program memory");
        display = (decltype(display))address;
    }
    check(has_text || level_format, "slider has level text");
    shown = display ? (ULONG)display(g, level) : (ULONG)(LONG)level;
    if (fail_create) return nullptr;
    prev->NextGadget = label;
    label->NextGadget = g;
    return g;
}

static void GT_SetGadgetAttrsA(Gadget *g, struct Window *, struct Requester *, TagItem *tags)
{
    check(g == &slider, "update targets slider");
    while (TagItem *ti = NextTagItem(&tags))
    {
        check(ti->ti_Tag != GTSL_DispFunc, "creation-only function filtered on set");
        if (ti->ti_Tag == GTSL_Level)
            shown = (ULONG)display(g, (WORD)ti->ti_Data);
    }
}

static Gadget *CreateContext(Gadget **list)
{
    *list = &root;
    return &root;
}

static void FreeGadgets(const Gadget *g)
{
    check(g == &root, "free starts at list head");
    if (display)
        check(display(&slider, 5) == 5 && display(&other_slider, 6) == 6,
              "both registrations removed before native free");
    root.NextGadget = nullptr;
}

#include "slider_thunks.inc"

int main()
{
    M68KEmuLibBase base = {};
    program = M68KEmu_CreateContext(&base);
    check(program, "context");
    program->running = TRUE;
    m68k_gil_obtain(program);
    Task *app = FindTask(NULL);
    Task input = {};
    auto *cpu = new AROSMoira(program);
    const ULONG seen = M68KEmu_HeapAlloc(program, 18, MEMF_CLEAR);
    const UWORD words[] = {
        0x206f, 4,                 /* movea.l 4(sp),a0 */
        0x227c, (UWORD)(seen >> 16), (UWORD)seen, /* movea.l #seen,a1 */
        0x22c8,                    /* move.l a0,(a1)+ */
        0x32e8, 38,                /* move.w GadgetID(a0),(a1)+ */
        0x22e8, 40,                /* move.l UserData(a0),(a1)+ */
        0x22e8, 4,                 /* move.l LeftEdge(a0),(a1)+ */
        0x22e8, 8,                 /* move.l Width(a0),(a1)+ */
        0x2008,                    /* move.l a0,d0 */
        0xd0af, 8,                 /* add.l 8(sp),d0 */
        0x0680, 0x1020, 0x3040,    /* addi.l #$10203040,d0 */
        0x4e75                     /* rts */
    };
    const ULONG bias = 0x10203040;
    ULONG code = M68KEmu_HeapAlloc(program, sizeof(words), 0);
    ULONG ng = M68KEmu_HeapAlloc(program, 32, MEMF_CLEAR);
    ULONG tags = M68KEmu_HeapAlloc(program, 40, MEMF_CLEAR);
    ULONG format = M68KEmu_HeapAlloc(program, 32, MEMF_CLEAR);
    check(seen && code && ng && tags && format, "program allocations");
    entry = code;
    for (unsigned i = 0; i < sizeof(words) / sizeof(words[0]); ++i)
        m68k_write16(program, code + i * 2, words[i]);
    m68k_write32(program, tags, GTSL_DispFunc);
    m68k_write32(program, tags + 4, code);
    m68k_write32(program, tags + 8, GTSL_Level);
    m68k_write32(program, tags + 12, (ULONG)-17);
    m68k_write32(program, tags + 16, GTSL_MaxLevelLen);
    m68k_write32(program, tags + 20, 12);
    m68k_write16(program, ng, 12);
    m68k_write16(program, ng + 2, 20);
    m68k_write16(program, ng + 4, 150);
    m68k_write16(program, ng + 6, 14);
    m68k_write16(program, ng + 16, 0x8123);
    m68k_write32(program, ng + 26, 0xfedcba98);
    cpu->setA(0, 0);
    ULONG head = (ULONG)call_context(program, cpu);
    cpu->setD(0, SLIDER_KIND);
    cpu->setA(0, head);
    cpu->setA(1, ng);
    cpu->setA(2, tags);
    ULONG mirror = (ULONG)call_create(program, cpu);
    check(mirror && display && shown == bias + mirror - 17 &&
          m68k_read32(program, seen) == mirror, "construction passes returned address and signed level");
    check(m68k_read16(program, seen + 4) == 0x8123 &&
          m68k_read32(program, seen + 6) == 0xfedcba98, "first slider ID and user data");
    check(m68k_read32(program, seen + 10) == m68k_read32(program, ng) &&
          m68k_read32(program, seen + 14) == m68k_read32(program, ng + 4) &&
          m68k_read16(program, mirror + M68K_GAD_LEFT) == 13,
          "initial geometry replaced with native geometry in the same block");
    cpu->setA(0, mirror);
    m68k_write16(program, ng + 16, 42);
    m68k_write32(program, ng + 26, 0x12345678);
    const ULONG live = program->heap_alloc_live;
    fail_create = true;
    check(!call_create(program, cpu) && display && m68k_read32(program, seen) &&
          shown == bias + m68k_read32(program, seen) - 17,
          "failed creation ran the shared function");
    check(program->heap_alloc_live == live && program->num_gadmap == 2 &&
          !M68KEmu_HeapIsExact(program, m68k_read32(program, seen), M68K_SIZEOF_GADGET) &&
          !m68k_read32(program, mirror + M68K_GAD_NEXT), "failed creation releases its mirror");
    check((ULONG)display(&slider, 6) == bias + mirror + 6 && display(&other_slider, 6) == 6,
          "failed creation removes only its pending registration");
    fail_create = false;
    std::memset(program->mem + seen, 0, 18);
    ULONG other = (ULONG)call_create(program, cpu);
    check(other && other != mirror && display && shown == bias + other - 17 &&
          m68k_read32(program, seen) == other && m68k_read16(program, seen + 4) == 42 &&
          m68k_read32(program, seen + 6) == 0x12345678, "shared function sees second slider");
    check(program->heap_alloc_live == live + 1 && m68k_read32(program, mirror + M68K_GAD_NEXT) == other,
          "one new mirror linked after successful creation");
    cpu->setA(1, 0);
    cpu->setA(3, tags);
    m68k_write32(program, tags + 12, 31);
    call_set(program, cpu);
    check(shown == bias + mirror + 31 && program->gil.owner == app &&
          m68k_read16(program, seen + 4) == 0x8123 && m68k_read32(program, seen + 6) == 0xfedcba98,
          "update returns D0 for the first slider");

    m68kemu_host_task = &input;
    check(display(&slider, 9) == 9 && program->gil.owner == app, "busy input fallback");
    m68kemu_host_task = app;
    m68k_gil_release(program);
    m68kemu_host_task = &input;
    check(display(&slider, -4) == bias + mirror - 4 && !program->gil.owner,
          "drag runs the function and releases the lock");
    m68kemu_host_task = app;
    m68k_gil_obtain(program);
    m68k_write16(program, code, 0x70fb);  /* moveq #-5,d0 */
    m68k_write16(program, code + 2, 0x4e75);
    check(display(&slider, 11) == (IPTR)(LONG)-5, "signed D0 widens to IPTR");
    m68k_write16(program, code + 2, words[1]);
    m68k_write16(program, code, 0x60fe);  /* bra.s to itself */
    check(display(&slider, 23) == 23 && !program->faulted, "instruction budget fallback");
    m68k_write16(program, code, words[0]);
    cpu->setA(0, head);
    call_free(program, cpu);
    check(display(&slider, 7) == 7 && display(&other_slider, 7) == 7 && !program->num_gadmap,
          "list free removes registrations");

    cpu->setA(1, ng);
    m68k_write32(program, tags + 24, GTSL_LevelFormat);
    m68k_write32(program, tags + 28, format);
    const ULONG idle = program->heap_alloc_live;
    auto check_format = [&](const char *fmt, bool numeric_fallback, bool with_function = true)
    {
        const size_t length = strnlen(fmt, 32);
        check(length < 32, "format fits");
        std::memcpy(program->mem + format, fmt, length + 1);
        m68k_write32(program, tags, with_function ? GTSL_DispFunc : TAG_IGNORE);
        cpu->setA(0, 0);
        cpu->setA(0, (ULONG)call_context(program, cpu));
        ULONG mg = (ULONG)call_create(program, cpu);
        check(mg && level_format && !std::strcmp(level_format, numeric_fallback ? "%ld" : fmt), fmt);
        if (numeric_fallback || !with_function)
            check(!display && shown == 31, "string format shows the plain level");
        else
            check(display && shown == bias + mg + 31, "numeric and escaped formats keep the function");
        check(m68k_read32(program, tags + 4) == code && m68k_read32(program, tags + 28) == format &&
              !std::strcmp(reinterpret_cast<const char *>(program->mem) + format, fmt), "program tags and format preserved");
        call_free(program, cpu);
        check(!program->num_gadmap && program->heap_alloc_live == idle, "format case cleaned up");
    };
    check_format("%s", true);
    check_format("%s", false, false);
    check_format("%b", true);
    check_format("%%s %-08.3ls", true);
    check_format("%4.2ib", true);
    check_format("%%%s", true);
    check_format("%%s", false);
    check_format("%ld seconds", false);
    check_format("%3ld", false);

    cpu->setA(0, 0);
    cpu->setA(0, (ULONG)call_context(program, cpu));
    ULONG reused = (ULONG)call_create(program, cpu);
    check(reused && display && shown == bias + reused + 31, "reuse native address");
    delete cpu;
    m68k_gil_release(program);
    M68KEmu_DestroyContext(program);
    check(display(&slider, 8) == 8, "context cleanup removes registration");
    std::puts("GadTools slider display function passed");
    return EXIT_SUCCESS;
}
