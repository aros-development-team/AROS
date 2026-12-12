/*
 * Copyright (C) 2026, The AROS Development Team. All rights reserved.
 */

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef uint8_t UBYTE;
typedef int8_t BYTE;
typedef uint16_t UWORD;
typedef uint32_t ULONG, Tag;
typedef int16_t WORD, BOOL;
typedef int32_t LONG;
typedef uintptr_t IPTR, BPTR;
typedef void *APTR;
typedef char *STRPTR;
typedef const char *CONST_STRPTR;

#define TRUE 1
#define FALSE 0
#define BNULL 0
#define MEMF_CLEAR (1UL << 16)
#define bug(...) ((void)0)

struct TagItem { Tag ti_Tag; IPTR ti_Data; };

#include "asl_headers.inc"

struct M68KAslRequester;

struct M68KEmuContext {
    UBYTE *mem;
    ULONG mem_size;
    BOOL low_guard, shadow_full_logged;
    char program_name[1];
    UWORD num_shadows;
    struct { ULONG m68k_addr; void *native_ptr; UWORD type; } shadow_map[M68KEMU_MAX_SHADOWS];
    BPTR *handles;
    ULONG num_handles;
    UBYTE handle_lock[M68KEMU_MAX_HANDLES];
    struct M68KAslRequester *asl_requesters;
};

struct Registers { ULONG a[2], d[1]; };
struct M68KThunkEntry {
    ULONG lvo;
    IPTR (*thunk)(struct M68KEmuContext *, void *);
};

enum { TAGS = 0x2000, MORE = 0x2100, INPUT = M68KEMU_HEAP_BASE, HEAP = INPUT + 0x1000 };
static UBYTE memory[HEAP + 32000];
static struct M68KEmuContext ctx;
static struct { ULONG addr, size; bool live; } blocks[32];
static unsigned allocations, releases, invalid_frees, vectors;
static unsigned fail_program_at;
static ULONG next_addr;
static LONG ioerr;

static ULONG M68KEmu_GetA(void *cpu, unsigned reg) { return ((struct Registers *)cpu)->a[reg]; }
static ULONG M68KEmu_GetD(void *cpu, unsigned reg) { return ((struct Registers *)cpu)->d[reg]; }

static void *AllocVec(size_t size, ULONG flags)
{
    void *p = flags & MEMF_CLEAR ? calloc(1, size) : malloc(size);

    if (p)
        vectors++;
    return p;
}

static void FreeVec(void *p)
{
    if (p)
        vectors--;
    free(p);
}

static ULONG M68KEmu_HeapAlloc(struct M68KEmuContext *context, ULONG size, ULONG flags)
{
    ULONG addr = next_addr;

    if (allocations == fail_program_at)
        return 0;
    if (allocations == sizeof(blocks) / sizeof(blocks[0]) || size > context->mem_size - addr)
        abort();
    blocks[allocations].addr = addr;
    blocks[allocations].size = size;
    blocks[allocations].live = true;
    allocations++;
    next_addr += (size + 7) & ~7U;
    memset(context->mem + addr, (flags & MEMF_CLEAR) ? 0 : 0xcc, size);
    return addr;
}

static ULONG live_size(ULONG addr)
{
    for (unsigned i = 0; i < allocations; i++)
        if (blocks[i].addr == addr && blocks[i].live)
            return blocks[i].size;
    return 0;
}

static void M68KEmu_HeapFree(struct M68KEmuContext *context, ULONG addr, ULONG size)
{
    for (unsigned i = 0; i < allocations; i++)
        if (blocks[i].addr == addr && blocks[i].size == size && blocks[i].live)
        {
            blocks[i].live = false;
            releases++;
            memset(context->mem + addr, 0xdd, size);
            return;
        }
    invalid_frees++;
}

static IPTR M68KEmu_GuestValue(struct M68KEmuContext *context, ULONG address, IPTR translated)
{
    return translated;
}

static void m68k_low_write_trap(struct M68KEmuContext *context, ULONG address, const char *operation)
{
    abort();
}

static void m68k_log(struct M68KEmuContext *context, const char *format, ...) {}
static void SetIoErr(LONG value) { ioerr = value; }

static const struct M68KStructLayout *shadow_find_layout(const char *name)
{
    for (unsigned i = 0; i < sizeof(layouts) / sizeof(layouts[0]); i++)
        if (!strcmp(layouts[i].name, name))
            return &layouts[i];
    return NULL;
}

struct NativeRequester {
    union {
        struct FileRequester file;
        struct FontRequester font;
        struct ScreenModeRequester mode;
    } pub;
    ULONG type;
    bool live;
    UBYTE *front_pens;
    UBYTE *back_pens;
    UWORD max_front;
    UWORD max_back;
};

static struct NativeRequester native[8];
static unsigned issued, frees, requests, aborts, activates, invalid_calls, hook_tags;
static unsigned title_tags, positive_tags, file_tags, window_tags, front_pens_tags, back_pens_tags;
static IPTR seen_max_width, seen_max_height, seen_init_width;
static const char *seen_title;
static void *seen_window;
static void *seen_front_pens, *seen_back_pens;
static char seen_init_file[64];
static unsigned action;
static char oversized[5000];
static struct WBArg arg;

static struct NativeRequester *find_native(APTR requester)
{
    for (unsigned i = 0; i < issued; i++)
        if (requester == &native[i].pub && native[i].live)
            return &native[i];
    invalid_calls++;
    return NULL;
}

static void parse_tags(struct NativeRequester *req, const struct TagItem *tags)
{
    for (; tags && tags->ti_Tag != TAG_DONE; tags++)
    {
        IPTR data = tags->ti_Data;
        Tag tag = tags->ti_Tag;

        if (tag == ASLFR_HookFunc || tag == ASLFR_FilterFunc ||
            tag == ASLSM_FilterFunc || tag == ASLFR_IntuiMsgFunc ||
            tag == ASLFR_TextAttr || tag == ASLFO_ModeList ||
            tag == ASLSM_CustomSMList || tag == ASLFR_GetSortBy ||
            tag == ASLFR_GetSortDrawers || tag == ASLFR_GetSortOrder)
            hook_tags++;
        if (tag == (ASLFR_TitleText))
        {
            title_tags++;
            seen_title = (const char *)data;
        }
        if (tag == (ASLFR_InitialFile))
        {
            file_tags++;
            seen_init_file[0] = 0;
            if (data)
            {
                const UBYTE *p = (const UBYTE *)data;
                if (p >= memory && p < memory + sizeof(memory))
                {
                    size_t avail = (size_t)(memory + sizeof(memory) - p);
                    size_t n = 0;

                    while (n < avail && n + 1 < sizeof(seen_init_file) && p[n])
                        n++;
                    memcpy(seen_init_file, p, n);
                    seen_init_file[n] = 0;
                }
            }
        }
        if (tag == (ASLFR_PositiveText))
            positive_tags++;
        if (tag == (ASLFR_Window))
        {
            window_tags++;
            seen_window = (void *)data;
        }
        if (tag == (ASLFO_FrontPens))
        {
            front_pens_tags++;
            seen_front_pens = (void *)data;
        }
        if (tag == (ASLFO_BackPens))
        {
            back_pens_tags++;
            seen_back_pens = (void *)data;
        }
        if (tag == (ASLSM_MaxWidth))
            seen_max_width = data;
        if (tag == (ASLFO_MaxHeight))
            seen_max_height = data;
        if (tag == (ASLFR_InitialWidth))
            seen_init_width = data;
        switch (req->type)
        {
            case ASL_FileRequest:
                if (tag == (ASLFR_InitialFile))
                    req->pub.file.fr_File = (STRPTR)data;
                if (tag == (ASLFR_InitialDrawer))
                    req->pub.file.fr_Drawer = (STRPTR)data;
                if (tag == (ASLFR_InitialPattern))
                    req->pub.file.fr_Pattern = (STRPTR)data;
                if (tag == (ASLFR_UserData))
                    req->pub.file.fr_UserData = (APTR)data;
                break;
            case ASL_FontRequest:
                if (tag == (ASLFO_InitialName))
                    req->pub.font.fo_Attr.ta_Name = req->pub.font.fo_TAttr.tta_Name = (STRPTR)data;
                if (tag == (ASLFO_InitialSize))
                    req->pub.font.fo_Attr.ta_YSize = req->pub.font.fo_TAttr.tta_YSize = (UWORD)data;
                if (tag == (ASLFO_FrontPens))
                    req->front_pens = (UBYTE *)data;
                if (tag == (ASLFO_BackPens))
                    req->back_pens = (UBYTE *)data;
                if (tag == (ASLFO_MaxFrontPen))
                    req->max_front = (UWORD)data;
                if (tag == (ASLFO_MaxBackPen))
                    req->max_back = (UWORD)data;
                if (tag == (ASLFR_UserData))
                    req->pub.font.fo_UserData = (APTR)data;
                break;
            case ASL_ScreenModeRequest:
                if (tag == (ASLSM_InitialDisplayID))
                    req->pub.mode.sm_DisplayID = (ULONG)data;
                if (tag == (ASLFR_UserData))
                    req->pub.mode.sm_UserData = (APTR)data;
                break;
        }
    }
}

static APTR AllocAslRequest(ULONG type, struct TagItem *tags)
{
    struct NativeRequester *req;

    SetIoErr(0);
    if (type > ASL_ScreenModeRequest)
        return NULL;
    if (issued == sizeof(native) / sizeof(native[0]))
        abort();
    req = &native[issued++];
    req->type = type;
    req->live = true;
    req->front_pens = NULL;
    req->back_pens = NULL;
    req->max_front = 32;
    req->max_back = 32;
    parse_tags(req, tags);
    return &req->pub;
}

static APTR AllocFileRequest(void) { return AllocAslRequest(ASL_FileRequest, NULL); }

static void FreeAslRequest(APTR requester)
{
    struct NativeRequester *req = find_native(requester);

    if (req)
    {
        req->live = false;
        frees++;
    }
}

static void FreeFileRequest(APTR requester) { FreeAslRequest(requester); }

static BOOL AslRequest(APTR requester, struct TagItem *tags)
{
    struct NativeRequester *req = find_native(requester);

    if (!req)
        return FALSE;
    parse_tags(req, tags);
    requests++;
    switch (req->type)
    {
        case ASL_FileRequest:
        {
            struct FileRequester *fr = &req->pub.file;

            fr->fr_LeftEdge = action == 4 ? 44 : -9;
            if (action == 2)
                return FALSE;
            fr->fr_Drawer = action == 0 ? "SYS:N11" : action == 4 ? "RAM:four" : "RAM:other";
            fr->fr_File = action == 0 ? "x" : action == 1 ? "another" : action == 4 ? "four" : oversized;
            fr->fr_Pattern = action == 4 ? "#?.txt" : "#?";
            fr->fr_NumArgs = 1;
            fr->fr_ArgList = &arg;
            break;
        }
        case ASL_FontRequest:
        {
            struct FontRequester *fo = &req->pub.font;

            fo->fo_Attr.ta_Name = "sample.font";
            fo->fo_Attr.ta_YSize = 17;
            fo->fo_Attr.ta_Style = 3;
            fo->fo_TAttr.tta_Name = "sample-extended.font";
            fo->fo_TAttr.tta_YSize = 18;
            fo->fo_FrontPen = 5;
            break;
        }
        case ASL_ScreenModeRequest:
        {
            struct ScreenModeRequester *sm = &req->pub.mode;

            if (action == 2)
            {
                sm->sm_LeftEdge = 17;
                sm->sm_InfoOpened = FALSE;
                return FALSE;
            }
            sm->sm_DisplayID = 0x90010480;
            sm->sm_DisplayWidth = 1280;
            sm->sm_DisplayHeight = 720;
            sm->sm_DisplayDepth = 24;
            sm->sm_AutoScroll = TRUE;
            sm->sm_BitMapWidth = 1296;
            sm->sm_InfoOpened = TRUE;
            sm->sm_InfoLeftEdge = -3;
            break;
        }
    }
    return TRUE;
}

static BOOL RequestFile(APTR requester) { return AslRequest(requester, NULL); }

static void AbortAslRequest(APTR requester)
{
    if (find_native(requester))
        aborts++;
}

static void ActivateAslRequest(APTR requester)
{
    if (find_native(requester))
        activates++;
}

#ifdef ASL_FIXTURE_MANUAL
static void shadow_destroy(struct M68KEmuContext *context,
                           const struct M68KStructLayout *layout, ULONG addr);
#endif

#include "asl_thunks.inc"

#ifdef ASL_FIXTURE_MANUAL
/* The requester layouts have no embedded shadows. Keep the real map removal. */
static void shadow_destroy(struct M68KEmuContext *context,
                           const struct M68KStructLayout *layout, ULONG addr)
{
    shadow_remove(context, addr);
    M68KEmu_HeapFree(context, addr, layout->m68k_size);
}
#endif

static IPTR call(ULONG lvo, ULONG d0, ULONG a0, ULONG a1)
{
    struct Registers regs = { { a0, a1 }, { d0 } };

    for (unsigned i = 0; i < sizeof(tested_thunks) / sizeof(tested_thunks[0]); i++)
        if (tested_thunks[i].lvo == lvo)
            return tested_thunks[i].thunk(&ctx, &regs);
    abort();
}

static void reset(void)
{
    FreeVec(ctx.handles);
    memset(&ctx, 0, sizeof(ctx));
    memset(memory, 0, sizeof(memory));
    memset(native, 0, sizeof(native));
    ctx.mem = memory;
    ctx.mem_size = sizeof(memory);
    next_addr = HEAP;
    fail_program_at = (unsigned)-1;
    allocations = releases = invalid_frees = issued = frees = requests = 0;
    aborts = activates = invalid_calls = hook_tags = action = 0;
    title_tags = positive_tags = file_tags = window_tags = front_pens_tags = back_pens_tags = 0;
    seen_max_width = seen_max_height = seen_init_width = 0;
    seen_title = NULL;
    seen_window = NULL;
    seen_front_pens = seen_back_pens = NULL;
    seen_init_file[0] = 0;
    ioerr = -1;
}

static void tag_at(ULONG where, ULONG index, ULONG tag, ULONG data)
{
    m68k_write32(&ctx, where + 8 * index, tag);
    m68k_write32(&ctx, where + 8 * index + 4, data);
}

/* bytes of a fixture string with its terminator */
static size_t text_size(const char *text)
{
    size_t n = 0;

    while (text[n])
        n++;
    return n + 1;
}

static bool text_at(ULONG field, const char *expected)
{
    ULONG addr = m68k_read32(&ctx, field);
    size_t len = text_size(expected);

    return live_size(addr) >= len && memcmp(memory + addr, expected, len) == 0;
}

static unsigned checks, failures;
#define CHECK(expr) do { \
    checks++; \
    if (!(expr)) { failures++; fprintf(stderr, "line %d: %s\n", __LINE__, #expr); } \
} while (0)

static void file_results(void)
{
    ULONG req, old_file, old_drawer, old_pattern;

    reset();
    memcpy(memory + INPUT, "initial", sizeof("initial"));
    memcpy(memory + INPUT + 16, "SYS:", sizeof("SYS:"));
    memcpy(memory + INPUT + 32, "#?.info", sizeof("#?.info"));
    tag_at(TAGS, 0, ASLFR_InitialFile, INPUT);
    tag_at(TAGS, 1, ASLFR_InitialDrawer, INPUT + 16);
    tag_at(TAGS, 2, ASLFR_InitialPattern, INPUT + 32);
    tag_at(TAGS, 3, ASLFR_UserData, 11);
    tag_at(TAGS, 4, TAG_MORE, MORE);
    tag_at(MORE, 0, TAG_SKIP, 1);
    tag_at(MORE, 1, ASLFR_UserData, 99);
    tag_at(MORE, 2, ASLFR_UserData, INPUT + 128);
    tag_at(MORE, 3, ASLFR_HookFunc, INPUT + 64);
    tag_at(MORE, 4, ASLFR_FilterFunc, INPUT + 80);
    tag_at(MORE, 5, ASLFR_TextAttr, INPUT + 96);
    tag_at(MORE, 6, ASLFO_ModeList, INPUT + 112);
    tag_at(MORE, 7, ASLSM_CustomSMList, INPUT + 144);
    tag_at(MORE, 8, ASLFR_GetSortBy, INPUT + 160);
    tag_at(MORE, 9, ASLFR_GetSortDrawers, INPUT + 164);
    tag_at(MORE, 10, ASLFR_GetSortOrder, INPUT + 168);

    req = (ULONG)call(48, ASL_FileRequest, TAGS, 0);
    CHECK(m68k_in_mem(&ctx, req, 56) && live_size(req) == 56);
    CHECK(ctx.num_shadows == 1 && ctx.shadow_map[0].m68k_addr == req &&
          ctx.shadow_map[0].type == layouts[0].shadow_type &&
          m68k_to_host_or_shadow(&ctx, req) == &native[0].pub);
    CHECK(text_at(req + 4, "initial") && text_at(req + 8, "SYS:") && text_at(req + 52, "#?.info"));
    CHECK(m68k_read32(&ctx, req + 40) == INPUT + 128);
    CHECK((IPTR)native[0].pub.file.fr_UserData == INPUT + 128);
    CHECK(hook_tags == 0);

    m68k_write32(&ctx, req + 40, 0xfedcba98);
    CHECK(call(60, 0, req, 0) == TRUE);
    CHECK(text_at(req + 8, "SYS:N11") && text_at(req + 4, "x") && text_at(req + 52, "#?"));
    CHECK(m68k_read32(&ctx, req + 32) == 0 && m68k_read32(&ctx, req + 36) == 0);
    CHECK(m68k_read32(&ctx, req + 40) == 0xfedcba98);
    old_file = m68k_read32(&ctx, req + 4);
    old_drawer = m68k_read32(&ctx, req + 8);
    old_pattern = m68k_read32(&ctx, req + 52);
    m68k_write32(&ctx, req + 4, INPUT); /* the private ownership record still knows old_file */
    action = 1;
    CHECK(call(60, 0, req, 0) == TRUE && text_at(req + 8, "RAM:other") && text_at(req + 4, "another"));
    /* fr_File and fr_Drawer changed; fr_Pattern stayed "#?" so its block stays in place. */
    CHECK(allocations == 9 && releases == 5 && invalid_frees == 0 &&
          !live_size(old_file) && !live_size(old_drawer) &&
          live_size(old_pattern) != 0 && m68k_read32(&ctx, req + 52) == old_pattern);

    /* Cancelled request with unchanged strings updates geometry and UserData
       as native ASL does, while keeping all three string blocks in place. */
    old_file = m68k_read32(&ctx, req + 4);
    old_drawer = m68k_read32(&ctx, req + 8);
    old_pattern = m68k_read32(&ctx, req + 52);
    action = 2;
    m68k_write16(&ctx, req + 22, 200);
    tag_at(TAGS, 0, ASLFR_InitialFile, old_file);
    tag_at(TAGS, 1, ASLFR_UserData, 0);
    tag_at(TAGS, 2, TAG_DONE, 0);
    {
        unsigned allocs_before = allocations, rels_before = releases;

        CHECK(call(60, 0, req, TAGS) == FALSE);
        CHECK(strcmp(seen_init_file, "another") == 0);
        CHECK(m68k_read32(&ctx, req + 4) == old_file &&
              m68k_read32(&ctx, req + 8) == old_drawer &&
              m68k_read32(&ctx, req + 52) == old_pattern);
        CHECK(text_at(req + 4, "another") && text_at(req + 8, "RAM:other") &&
              text_at(req + 52, "#?"));
        CHECK((WORD)m68k_read16(&ctx, req + 22) == -9);
        CHECK(m68k_read32(&ctx, req + 40) == 0 && native[0].pub.file.fr_UserData == NULL);
        CHECK(allocations == allocs_before && releases == rels_before);
    }

    /* Cancelled request that changes InitialFile replaces only fr_File. */
    memcpy(memory + INPUT + 64, "cancel-init", sizeof("cancel-init"));
    tag_at(TAGS, 0, ASLFR_InitialFile, INPUT + 64);
    tag_at(TAGS, 1, TAG_DONE, 0);
    CHECK(call(60, 0, req, TAGS) == FALSE);
    CHECK(text_at(req + 4, "cancel-init") && !live_size(old_file));
    CHECK(m68k_read32(&ctx, req + 8) == old_drawer &&
          m68k_read32(&ctx, req + 52) == old_pattern);

    old_file = m68k_read32(&ctx, req + 4);
    action = 0;
    seen_init_file[0] = 0;
    tag_at(TAGS, 0, ASLFR_InitialFile, old_file);
    tag_at(TAGS, 1, ASLFR_UserData, 0);
    tag_at(TAGS, 2, TAG_DONE, 0);
    CHECK(call(60, 0, req, TAGS) == TRUE);
    CHECK(strcmp(seen_init_file, "cancel-init") == 0);
    CHECK(!live_size(old_file) && !live_size(old_drawer) &&
          m68k_read32(&ctx, req + 52) == old_pattern);
    CHECK(text_at(req + 4, "x") && text_at(req + 8, "SYS:N11") &&
          (WORD)m68k_read16(&ctx, req + 22) == -9);
    CHECK(m68k_read32(&ctx, req + 40) == 0 && native[0].pub.file.fr_UserData == NULL);

    call(54, 0, req, 0);
    CHECK(frees == 1 && ctx.num_shadows == 0 && allocations == releases &&
          !vectors && !invalid_frees);
    call(54, 0, req, 0);
    CHECK(frees == 1 && invalid_calls == 0);
}

static void tag_translation(void)
{
    ULONG req, handle;

    reset();
    /* Unterminated string at end of program memory must be dropped, while a
       large numeric ASL tag in the program heap address range stays numeric.
       FrontPens without MaxFrontPen needs native's 32-byte default. */
    memset(memory + ctx.mem_size - 8, 'A', 8);
    tag_at(TAGS, 0, ASLSM_MaxWidth, INPUT + 16);
    tag_at(TAGS, 1, ASLFO_MaxHeight, INPUT + 32);
    tag_at(TAGS, 2, ASLFR_InitialWidth, INPUT + 48);
    tag_at(TAGS, 3, ASLFR_TitleText, ctx.mem_size - 8);
    tag_at(TAGS, 4, ASLFR_PositiveText, ctx.mem_size);
    tag_at(TAGS, 5, ASLFR_Window, INPUT + 16);
    tag_at(TAGS, 6, ASLFO_FrontPens, ctx.mem_size - 16);
    tag_at(TAGS, 7, ASLFO_BackPens, ctx.mem_size - 16);
    tag_at(TAGS, 8, TAG_DONE, 0);

    req = (ULONG)call(48, ASL_FileRequest, TAGS, 0);
    CHECK(live_size(req) == 56);
    CHECK(seen_max_width == INPUT + 16 && seen_max_height == INPUT + 32 &&
          seen_init_width == INPUT + 48);
    CHECK(title_tags == 0 && positive_tags == 0 &&
          window_tags == 0 && front_pens_tags == 0 && back_pens_tags == 0);

    /* NUL-terminated string at end of program memory, NULL string, valid
       shadow/handle objects, and exact 32-byte default pen table pass. */
    memcpy(memory + ctx.mem_size - 4, "ok!", 4);
    handle = m68k_native_out(&ctx, &arg);
    tag_at(TAGS, 0, ASLFR_TitleText, ctx.mem_size - 4);
    tag_at(TAGS, 1, ASLFR_InitialFile, 0);
    tag_at(TAGS, 2, ASLFR_Window, req);
    tag_at(TAGS, 3, ASLFO_FrontPens, ctx.mem_size - 32);
    tag_at(TAGS, 4, TAG_DONE, 0);
    CHECK(call(60, 0, req, TAGS) == TRUE);
    CHECK(title_tags == 1 && seen_title && strcmp(seen_title, "ok!") == 0);
    CHECK(file_tags == 1 && window_tags == 1 && seen_window == &native[0].pub);
    CHECK(front_pens_tags == 1 && seen_front_pens == memory + ctx.mem_size - 32);

    /* Explicit MaxFrontPen/MaxBackPen (even after FrontPens/BackPens) bounds
       the table size; oversized counts drop tables that do not fit. */
    tag_at(TAGS, 0, ASLFO_FrontPens, ctx.mem_size - 40);
    tag_at(TAGS, 1, ASLFO_MaxFrontPen, 64);
    tag_at(TAGS, 2, ASLFO_BackPens, ctx.mem_size - 4);
    tag_at(TAGS, 3, ASLFO_MaxBackPen, 8);
    tag_at(TAGS, 4, TAG_DONE, 0);
    CHECK(call(60, 0, req, TAGS) == TRUE);
    CHECK(front_pens_tags == 1 && back_pens_tags == 0);

    tag_at(TAGS, 0, ASLFO_FrontPens, ctx.mem_size - 64);
    tag_at(TAGS, 1, ASLFO_MaxFrontPen, 64);
    tag_at(TAGS, 2, ASLFO_BackPens, ctx.mem_size - 8);
    tag_at(TAGS, 3, ASLFO_MaxBackPen, 8);
    tag_at(TAGS, 4, TAG_DONE, 0);
    CHECK(call(60, 0, req, TAGS) == TRUE);
    CHECK(front_pens_tags == 2 && seen_front_pens == memory + ctx.mem_size - 64);
    CHECK(back_pens_tags == 1 && seen_back_pens == memory + ctx.mem_size - 8);

    tag_at(TAGS, 0, ASLFO_FrontPens, INPUT + 16);
    tag_at(TAGS, 1, ASLFO_MaxFrontPen, 65535);
    tag_at(TAGS, 2, TAG_DONE, 0);
    CHECK(call(60, 0, req, TAGS) == TRUE);
    CHECK(front_pens_tags == 2);

    tag_at(TAGS, 0, ASLFR_Window, handle);
    tag_at(TAGS, 1, TAG_DONE, 0);
    CHECK(call(60, 0, req, TAGS) == TRUE);
    CHECK(window_tags == 2 && seen_window == &arg);

    tag_at(TAGS, 0, ASLFR_Window, 0);
    tag_at(TAGS, 1, TAG_DONE, 0);
    CHECK(call(60, 0, req, TAGS) == TRUE);
    CHECK(window_tags == 3 && seen_window == NULL);

    call(54, 0, req, 0);
    CHECK(frees == 1 && ctx.num_shadows == 0 &&
          vectors == (unsigned)(ctx.handles != NULL) && !invalid_frees);
}

static void legacy_and_foreign(void)
{
    ULONG req, str, foreign;

    reset();
    req = (ULONG)call(30, 0, 0, 0);
    CHECK(live_size(req) == 56 && m68k_to_host_or_shadow(&ctx, req) == &native[0].pub);
    action = 3;
    memset(oversized, 'q', sizeof(oversized));
    CHECK(call(42, 0, req, 0) == TRUE);
    str = m68k_read32(&ctx, req + 4);
    CHECK(live_size(str) == 4096 && memory[str] == 'q' &&
          memory[str + 4094] == 'q' && memory[str + 4095] == 0);
    call(78, 0, req, 0);
    call(84, 0, req, 0);
    CHECK(aborts == 1 && activates == 1);

    call(36, 0, req, 0);
    CHECK(frees == 1 && allocations == 4 && releases == 4 && ctx.num_shadows == 0);
    CHECK(call(42, 0, INPUT, 0) == FALSE);
    foreign = m68k_native_out(&ctx, &arg);
    CHECK(foreign >= M68KEMU_HANDLE_BASE && call(60, 0, foreign, 0) == FALSE);
    call(54, 0, INPUT, 0);
    call(36, 0, req, 0);
    call(78, 0, INPUT, 0);
    call(84, 0, req, 0);
    CHECK(requests == 1 && frees == 1 && aborts == 1 && activates == 1 && invalid_calls == 0);
}

static void font_and_mode(void)
{
    ULONG fo, sm;

    reset();
    memcpy(memory + INPUT, "initial.font", sizeof("initial.font"));
    tag_at(TAGS, 0, ASLFO_InitialName, INPUT);
    tag_at(TAGS, 1, ASLFO_InitialSize, 12);
    fo = (ULONG)call(48, ASL_FontRequest, TAGS, 0);
    CHECK(live_size(fo) == 44 && text_at(fo + 8, "initial.font") && m68k_read16(&ctx, fo + 12) == 12);
    CHECK(m68k_read32(&ctx, fo + 8) != 0 && m68k_read32(&ctx, fo + 8) == m68k_read32(&ctx, fo + 32));
    m68k_write32(&ctx, fo + 20, 0x76543210);
    CHECK(call(60, 0, fo, 0) == TRUE);
    CHECK(text_at(fo + 8, "sample.font") && m68k_read16(&ctx, fo + 12) == 17 &&
          (live_size(fo) == 44 && memory[fo + 14] == 3 && memory[fo + 16] == 5));
    CHECK(text_at(fo + 32, "sample-extended.font") && m68k_read16(&ctx, fo + 36) == 18);
    CHECK(m68k_read32(&ctx, fo + 20) == 0x76543210);

    tag_at(TAGS, 0, ASLSM_InitialDisplayID, INPUT + 16);
    tag_at(TAGS, 1, ASLFR_UserData, 0x7f000004);
    sm = (ULONG)call(48, ASL_ScreenModeRequest, TAGS, 0);
    CHECK(live_size(sm) == 48 && m68k_read32(&ctx, sm) == INPUT + 16);
    CHECK(m68k_read32(&ctx, sm + 44) == 0x7f000004);
    m68k_write32(&ctx, sm + 44, 0x124578ab);
    CHECK(call(60, 0, sm, 0) == TRUE);
    CHECK(m68k_read32(&ctx, sm) == 0x90010480 && m68k_read32(&ctx, sm + 4) == 1280 &&
          m68k_read32(&ctx, sm + 8) == 720 && m68k_read16(&ctx, sm + 12) == 24);
    CHECK(m68k_read16(&ctx, sm + 16) == TRUE && m68k_read32(&ctx, sm + 18) == 1296 &&
          m68k_read16(&ctx, sm + 34) == TRUE && (WORD)m68k_read16(&ctx, sm + 36) == -3);
    CHECK(m68k_read32(&ctx, sm + 44) == 0x124578ab);

    /* Cancelled screen-mode request still copies back initial ID, geometry, and InfoOpened. */
    action = 2;
    tag_at(TAGS, 0, ASLSM_InitialDisplayID, 0x12340000);
    tag_at(TAGS, 1, TAG_DONE, 0);
    CHECK(call(60, 0, sm, TAGS) == FALSE);
    CHECK(m68k_read32(&ctx, sm) == 0x12340000 &&
          (WORD)m68k_read16(&ctx, sm + 26) == 17 &&
          m68k_read16(&ctx, sm + 34) == FALSE);
    action = 0;

    teardown_asl(&ctx);
    CHECK(frees == 2 && ctx.num_shadows == 0 && allocations == 5 && releases == 5 && !vectors);
    teardown_asl(&ctx);
    CHECK(frees == 2 && !invalid_frees && !invalid_calls);
}

static void allocation_failure(void)
{
    reset();
    CHECK(call(48, 3, 0, 0) == 0 && issued == 0 && ioerr == 0);
    ctx.num_shadows = M68KEMU_MAX_SHADOWS;
    CHECK(call(48, ASL_FileRequest, 0, 0) == 0 && ioerr == ERROR_NO_FREE_STORE);
    CHECK(issued == 1 && frees == 1 && allocations == 1 && releases == 1 && !vectors);
    ctx.num_shadows = 0;
    teardown_asl(&ctx);
    CHECK(invalid_calls == 0 && invalid_frees == 0);
}

static void string_failure(void)
{
    ULONG req, old_file, old_drawer, old_pattern;

    /* Initial request OOM rolls back the partial allocation and leaves shadow clear. */
    reset();
    req = (ULONG)call(30, 0, 0, 0);
    fail_program_at = 2;
    CHECK(call(42, 0, req, 0) == FALSE && ioerr == ERROR_NO_FREE_STORE);
    CHECK(m68k_read32(&ctx, req + 4) == 0 && m68k_read32(&ctx, req + 8) == 0 &&
          m68k_read32(&ctx, req + 52) == 0 && allocations == 2 && releases == 1);
    fail_program_at = (unsigned)-1;
    CHECK(call(42, 0, req, 0) == TRUE && text_at(req + 4, "x") &&
          text_at(req + 8, "SYS:N11") && text_at(req + 52, "#?"));
    m68k_write32(&ctx, req + 40, 0x11223344);

    /* Failing at each string allocation step on reuse leaves all previous
       strings, fields, and UserData intact with zero leaked blocks. */
    old_file = m68k_read32(&ctx, req + 4);
    old_drawer = m68k_read32(&ctx, req + 8);
    old_pattern = m68k_read32(&ctx, req + 52);
    tag_at(TAGS, 0, ASLFR_UserData, 0xdeadbeef);
    tag_at(TAGS, 1, TAG_DONE, 0);
    action = 4;
    for (unsigned step = 0; step < 3; step++)
    {
        fail_program_at = allocations + step;
        CHECK(call(60, 0, req, TAGS) == FALSE && ioerr == ERROR_NO_FREE_STORE);
        CHECK(m68k_read32(&ctx, req + 4) == old_file &&
              m68k_read32(&ctx, req + 8) == old_drawer &&
              m68k_read32(&ctx, req + 52) == old_pattern);
        CHECK(text_at(req + 4, "x") && text_at(req + 8, "SYS:N11") &&
              text_at(req + 52, "#?"));
        CHECK((WORD)m68k_read16(&ctx, req + 22) == -9 &&
              m68k_read32(&ctx, req + 40) == 0x11223344);
        CHECK(allocations - releases == 4 && !invalid_frees);
    }
    fail_program_at = (unsigned)-1;
    CHECK(call(60, 0, req, TAGS) == TRUE &&
          text_at(req + 4, "four") && text_at(req + 8, "RAM:four") &&
          text_at(req + 52, "#?.txt") && (WORD)m68k_read16(&ctx, req + 22) == 44 &&
          m68k_read32(&ctx, req + 40) == 0xdeadbeef);
    CHECK(!live_size(old_file) && !live_size(old_drawer) && !live_size(old_pattern));
    call(54, 0, req, 0);
    CHECK(frees == 1 && allocations == releases && !invalid_frees && !vectors);

    reset();
    memcpy(memory + INPUT, "initial", sizeof("initial"));
    memcpy(memory + INPUT + 16, "SYS:", sizeof("SYS:"));
    tag_at(TAGS, 0, ASLFR_InitialFile, INPUT);
    tag_at(TAGS, 1, ASLFR_InitialDrawer, INPUT + 16);
    fail_program_at = 2;
    CHECK(call(48, ASL_FileRequest, TAGS, 0) == 0 && ioerr == ERROR_NO_FREE_STORE &&
          issued == 1 && frees == 1 && allocations == 2 && releases == 2 &&
          ctx.num_shadows == 0 && !vectors);
}

static void font_pen_bounds_across_calls(void)
{
    ULONG req;

    /* Path (a): MaxFrontPen/MaxBackPen raised at AllocAslRequest() govern a
       FrontPens/BackPens table passed only at a later AslRequest(). */
    reset();
    tag_at(TAGS, 0, ASLFO_MaxFrontPen, 200);
    tag_at(TAGS, 1, ASLFO_MaxBackPen, 120);
    tag_at(TAGS, 2, TAG_DONE, 0);
    req = (ULONG)call(48, ASL_FontRequest, TAGS, 0);
    CHECK(req != 0 && native[0].max_front == 200 && native[0].max_back == 120 &&
          native[0].front_pens == NULL && native[0].back_pens == NULL);

    /* 50 bytes before end of memory fits default 32, but not 200 or 120. */
    tag_at(TAGS, 0, ASLFO_FrontPens, ctx.mem_size - 50);
    tag_at(TAGS, 1, ASLFO_BackPens, ctx.mem_size - 50);
    tag_at(TAGS, 2, TAG_DONE, 0);
    CHECK(call(60, 0, req, TAGS) == TRUE);
    CHECK(native[0].front_pens == NULL && native[0].back_pens == NULL);

    /* Tables that actually fit the stored 200/120 counts pass. */
    tag_at(TAGS, 0, ASLFO_FrontPens, ctx.mem_size - 200);
    tag_at(TAGS, 1, ASLFO_BackPens, ctx.mem_size - 120);
    tag_at(TAGS, 2, TAG_DONE, 0);
    CHECK(call(60, 0, req, TAGS) == TRUE);
    CHECK(native[0].front_pens == memory + ctx.mem_size - 200 &&
          native[0].back_pens == memory + ctx.mem_size - 120);
    call(54, 0, req, 0);
    CHECK(frees == 1 && allocations == releases && !invalid_frees);

    /* Path (b): FrontPens/BackPens accepted at AllocAslRequest() with default
       32 are cleared in native ASL when a later AslRequest() raises the max
       count past the stored table's room in program memory. */
    reset();
    tag_at(TAGS, 0, ASLFO_FrontPens, ctx.mem_size - 40);
    tag_at(TAGS, 1, ASLFO_BackPens, ctx.mem_size - 64);
    tag_at(TAGS, 2, TAG_DONE, 0);
    req = (ULONG)call(48, ASL_FontRequest, TAGS, 0);
    CHECK(req != 0 && native[0].front_pens == memory + ctx.mem_size - 40 &&
          native[0].back_pens == memory + ctx.mem_size - 64);

    /* Raising max to 64 keeps back_pens (64 bytes fit) but clears front_pens
       (only 40 bytes left). */
    tag_at(TAGS, 0, ASLFO_MaxFrontPen, 64);
    tag_at(TAGS, 1, ASLFO_MaxBackPen, 64);
    tag_at(TAGS, 2, TAG_DONE, 0);
    CHECK(call(60, 0, req, TAGS) == TRUE);
    CHECK(native[0].max_front == 64 && native[0].max_back == 64 &&
          native[0].front_pens == NULL &&
          native[0].back_pens == memory + ctx.mem_size - 64);

    /* Raising MaxBackPen further to 255 now clears back_pens as well. */
    tag_at(TAGS, 0, ASLFO_MaxBackPen, 255);
    tag_at(TAGS, 1, TAG_DONE, 0);
    CHECK(call(60, 0, req, TAGS) == TRUE);
    CHECK(native[0].max_back == 255 && native[0].back_pens == NULL);

    /* A small valid table near the end of memory still works when MaxFrontPen
       is lowered to match (not rejected by a fixed 65535 bound). */
    tag_at(TAGS, 0, ASLFO_FrontPens, ctx.mem_size - 16);
    tag_at(TAGS, 1, ASLFO_MaxFrontPen, 16);
    tag_at(TAGS, 2, TAG_DONE, 0);
    CHECK(call(60, 0, req, TAGS) == TRUE);
    CHECK(native[0].max_front == 16 && native[0].front_pens == memory + ctx.mem_size - 16);
    call(54, 0, req, 0);
    CHECK(frees == 1 && allocations == releases && !invalid_frees);
}

int main(void)
{
    file_results();
    tag_translation();
    font_pen_bounds_across_calls();
    legacy_and_foreign();
    font_and_mode();
    allocation_failure();
    string_failure();
    reset();
    printf("ASL requester: %u checks, %u failures\n", checks, failures);
    return failures ? EXIT_FAILURE : EXIT_SUCCESS;
}
