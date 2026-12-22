/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.
*/
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
typedef uint8_t UBYTE;
typedef uint16_t UWORD;
typedef int16_t WORD;
typedef uint32_t ULONG;
typedef int32_t LONG;
typedef uintptr_t IPTR;
typedef int BOOL;
typedef void *APTR;
typedef char *STRPTR;
typedef const char *CONST_STRPTR;
typedef const UBYTE *RAWARG;
enum { FALSE, TRUE, MEMF_ANY = 0, MEMF_CLEAR = 1, NT_MSGPORT = 4,
       M68K_SIZEOF_WINDOW_SHADOW = 152, M68K_SIZEOF_MSGPORT = 34,
       M68K_WIN_TITLE = 32, M68K_WIN_USERPORT = 86, M68KEMU_HANDLE_BASE = 0x7f000000 };
enum { M68K_IT_FRONTPEN = 0, M68K_IT_BACKPEN = 1, M68K_IT_DRAWMODE = 2, M68K_IT_LEFTEDGE = 4,
       M68K_IT_TOPEDGE = 6, M68K_IT_ITEXTFONT = 8, M68K_IT_ITEXT = 12, M68K_IT_NEXTTEXT = 16,
       M68K_SIZEOF_TEXTATTR = 8, M68K_TA_NAME = 0, M68K_TA_YSIZE = 4, M68K_TA_STYLE = 6,
       M68K_TA_FLAGS = 7 };
enum { FIX_ES = 16, FIX_TITLE = 64, FIX_BODY = 96, FIX_BUTTONS = 128,
       FIX_STRING = 160, FIX_ARGS = 192, FIX_FLAGS = 224, FIX_REF = 256,
       FIX_HEAP = 512, FIX_INPUT = 0x14152637, FIX_OUTPUT = 0x005a8100 };
enum { FX_SYS_TEXT = 288, FX_SYS_STRINGS = 384, FX_SYS_FONT = 448, FX_SYS_FONT_NAME = 456,
       FX_SYS_WIDTH = 0x1234, FX_SYS_HEIGHT = 0x2345, FX_SYS_D3 = 0x3456 };

struct EasyStruct {
    ULONG es_StructSize, es_Flags;
    CONST_STRPTR es_Title, es_TextFormat, es_GadgetFormat;
};
struct TextAttr { STRPTR ta_Name; UWORD ta_YSize; UBYTE ta_Style, ta_Flags; };
struct IntuiText {
    UBYTE FrontPen, BackPen, DrawMode;
    WORD LeftEdge, TopEdge;
    struct TextAttr *ITextFont;
    STRPTR IText;
    struct IntuiText *NextText;
};
struct MsgPort { UBYTE mp_Flags, mp_SigBit; };
struct Window { CONST_STRPTR Title; struct MsgPort *UserPort; };
struct Message { struct MsgPort *mn_ReplyPort; };
struct IORequest { struct Message io_Message; };
struct IOAudio { struct IORequest ioa_Request; struct Message ioa_WriteMsg; };
struct M68KIoMap { struct IORequest *native; struct Window *console_window; UBYTE kind; };
struct FixtureShadow { ULONG m68k_addr; APTR native_ptr; UWORD type; };
#define M68KEMU_MAX_IOREQS 2
struct M68KEmuContext {
    struct M68KIoMap ioreqs[M68KEMU_MAX_IOREQS];
    UBYTE *mem;
    ULONG mem_size, num_handles;
    IPTR *handles;
    struct FixtureShadow shadow_map[4];
    UWORD num_shadows;
    struct M68KSysRequestText *sysrequest_texts;
};
struct Registers { ULONG a[4], d[4]; };
typedef IPTR (*FixtureThunk)(struct M68KEmuContext *, void *);

static _Alignas(ULONG) UBYTE fixture_memory[1024];
static struct MsgPort fixture_userport = { 0, 7 };
static struct Window fixture_ref, fixture_req = { NULL, &fixture_userport };
static struct Window fx_sys_req = { NULL, &fixture_userport };
static struct Window *fixture_next, *fixture_polled, *fixture_freed;
static unsigned fixture_failures, fixture_builds, fixture_easies;
static unsigned fx_allocs, fx_frees, fx_sys_builds, fx_sys_frees;
static BOOL fx_omit_positive;
static struct IntuiText *fx_retained[3];
static const char *const fx_strings[] = { "Body", "Yes", "No", "Next line" };
static ULONG fixture_flags_in, fixture_waited;
#define CHECK(expr) do { if (!(expr)) { fprintf(stderr, "line %d: %s\n", __LINE__, #expr); ++fixture_failures; } } while (0)
#define THUNK_A(n) (((struct Registers *)cpu)->a[n])
#define THUNK_D(n) (((struct Registers *)cpu)->d[n])
#define THUNK_PTR(n) m68k_to_host_or_shadow(ctx, THUNK_A(n))
#define CopyMem(src, dst, len) memcpy(dst, src, len)
#define AllocMem(len, flags) fx_alloc_mem(len)
#define AllocVec(len, flags) malloc(len)
#define FreeMem(ptr, len) ((void)(len), fx_free_mem(ptr))
#define FreeVec(ptr) free(ptr)
static void *fx_alloc_mem(size_t fx_size)
{
    void *fx_ptr = calloc(1, fx_size);
    if (fx_ptr) ++fx_allocs;
    return fx_ptr;
}
static void fx_free_mem(void *fx_ptr)
{
    CHECK(fx_ptr != NULL);
    ++fx_frees;
    free(fx_ptr);
}
static void m68k_write32(struct M68KEmuContext *ctx, ULONG addr, ULONG val)
{ for (unsigned i = 0; i < 4; ++i) ctx->mem[addr + i] = val >> (24 - 8 * i); }
static ULONG shadow_register(struct M68KEmuContext *ctx, ULONG addr, APTR native, UWORD type)
{
    ctx->shadow_map[ctx->num_shadows++] = (struct FixtureShadow){ addr, native, type };
    return addr;
}
static APTR shadow_lookup(struct M68KEmuContext *ctx, ULONG addr)
{
    for (UWORD i = 0; i < ctx->num_shadows; ++i)
        if (ctx->shadow_map[i].m68k_addr == addr) return ctx->shadow_map[i].native_ptr;
    return NULL;
}
static void shadow_remove(struct M68KEmuContext *ctx, ULONG addr)
{
    for (UWORD i = 0; i < ctx->num_shadows; ++i)
        if (ctx->shadow_map[i].m68k_addr == addr)
        { ctx->shadow_map[i] = ctx->shadow_map[--ctx->num_shadows]; return; }
}
/* The tree's own way to hand a native Window to the program, and to take it back */
struct M68KStructLayout { const char *name; };
static const struct M68KStructLayout fixture_window_layout = { "Window" };
static unsigned fixture_shadowed, fixture_destroyed, fx_closed, fx_req_frees;
static BOOL fx_shadow_fail;
/* fx_shadow_fail: the program's heap has no room for the Window */
static ULONG setup_window_shadow(struct M68KEmuContext *ctx, struct Window *w)
{
    ++fixture_shadowed;
    return fx_shadow_fail ? 0 : shadow_register(ctx, FIX_HEAP, w, 1);
}
static void CloseWindow(struct Window *w)
{
    (void)w;
    ++fx_closed;
}
static ULONG m68k_window_shadow(struct M68KEmuContext *ctx, struct Window *w)
{
    ULONG mw = setup_window_shadow(ctx, w);
    if (!mw) CloseWindow(w);
    return mw;
}
static const struct M68KStructLayout *shadow_find_layout(const char *name)
{
    return strcmp(name, "Window") ? NULL : &fixture_window_layout;
}
static void shadow_destroy(struct M68KEmuContext *ctx, const struct M68KStructLayout *layout, ULONG addr)
{
    CHECK(layout == &fixture_window_layout && addr == FIX_HEAP);
    ++fixture_destroyed;
    shadow_remove(ctx, addr);
}

static void check_request(struct Window *reference, struct EasyStruct *easy, RAWARG data)
{
    ULONG number;
    UWORD button;
    CONST_STRPTR string;
    CHECK(reference == &fixture_ref);
    CHECK(easy->es_StructSize == sizeof(*easy) && easy->es_Flags == 0x10203040);
    CHECK(easy->es_Title && !strcmp(easy->es_Title, "Title"));
    CHECK(easy->es_TextFormat && !strcmp(easy->es_TextFormat, "%ld:%s"));
    CHECK(easy->es_GadgetFormat && !strcmp(easy->es_GadgetFormat, "%d|Cancel"));
    CHECK(data != NULL);
    if (!data) return;
    memcpy(&number, data, sizeof(number));
    memcpy(&string, data + sizeof(number), sizeof(string));
    memcpy(&button, data + sizeof(number) + sizeof(string), sizeof(button));
    CHECK(number == 0x12345678 && string == (char *)fixture_memory + FIX_STRING && button == 0x1357);
}
static struct Window *BuildEasyRequestArgs(struct Window *reference, struct EasyStruct *easy, ULONG mask, RAWARG data)
{
    ++fixture_builds;
    check_request(reference, easy, data);
    CHECK(mask == FIX_INPUT);
    return fixture_next;
}
static LONG EasyRequestArgs(struct Window *reference, struct EasyStruct *easy, ULONG *mask, RAWARG data)
{
    ++fixture_easies;
    check_request(reference, easy, data);
    CHECK(easy->es_Title == (char *)fixture_memory + FIX_TITLE && mask && *mask == FIX_INPUT);
    if (mask) *mask = FIX_OUTPUT;
    return -1;
}
static LONG SysReqHandler(struct Window *request, ULONG *mask, BOOL wait)
{
    fixture_polled = request;
    fixture_waited = wait;
    if ((IPTR)request <= 1) return request ? 1 : 0;
    if (!mask) return -2;
    memcpy(&fixture_flags_in, mask, sizeof(*mask));
    const ULONG output = FIX_OUTPUT;
    memcpy(mask, &output, sizeof(*mask));
    return -1;
}

static void fx_check_text(const struct IntuiText *fx_text, unsigned fx_index)
{
    CHECK(fx_text != NULL);
    if (!fx_text) return;
    CHECK(fx_text->FrontPen == fx_index + 1 && fx_text->BackPen == 6 && fx_text->DrawMode == 2);
    CHECK(fx_text->LeftEdge == -12 && fx_text->TopEdge == 0x123);
    CHECK(fx_text->IText == (char *)fixture_memory + FX_SYS_STRINGS + 16 * fx_index);
    CHECK(fx_text->IText && !strcmp(fx_text->IText, fx_strings[fx_index]));
    CHECK(fx_text->ITextFont && fx_text->ITextFont->ta_YSize == 0x123 &&
          fx_text->ITextFont->ta_Style == 2 && fx_text->ITextFont->ta_Flags == 4);
    CHECK(fx_text->ITextFont && fx_text->ITextFont->ta_Name == (char *)fixture_memory + FX_SYS_FONT_NAME);
    if (fx_index != 0) CHECK(fx_text->NextText == NULL);
}

static void fx_check_sys_texts(struct IntuiText *fx_body, struct IntuiText *fx_positive,
                               struct IntuiText *fx_negative)
{
    fx_check_text(fx_body, 0);
    fx_check_text(fx_body ? fx_body->NextText : NULL, 3);
    if (fx_omit_positive)
        CHECK(fx_positive == NULL);
    else
        fx_check_text(fx_positive, 1);
    fx_check_text(fx_negative, 2);
}

static struct Window *BuildSysRequest(struct Window *fx_reference, struct IntuiText *fx_body,
                                      struct IntuiText *fx_positive, struct IntuiText *fx_negative,
                                      ULONG fx_mask, WORD fx_width, WORD fx_height)
{
    ++fx_sys_builds;
    CHECK(fx_reference == &fixture_ref && fx_mask == FIX_INPUT);
    CHECK(fx_width == FX_SYS_WIDTH && fx_height == FX_SYS_HEIGHT);
    fx_check_sys_texts(fx_body, fx_positive, fx_negative);
    if (fixture_next == &fx_sys_req)
    {
        fx_retained[0] = fx_body;
        fx_retained[1] = fx_positive;
        fx_retained[2] = fx_negative;
    }
    return fixture_next;
}

static void FreeSysRequest(struct Window *request)
{
    if (request == &fixture_req) ++fx_req_frees;
    fixture_freed = request;
    /* the program's Window is still there while native frees the requester */
    if (request == &fixture_req) CHECK(!fixture_destroyed);
    if (request == &fx_sys_req)
    {
        ++fx_sys_frees;
        CHECK(!fixture_destroyed && fx_allocs - fx_frees == 6);
        if (fx_allocs - fx_frees == 6)
            fx_check_sys_texts(fx_retained[0], fx_retained[1], fx_retained[2]);
    }
}

static BOOL fx_refuse_close;
static BOOL m68k_console_close_window(const struct M68KEmuContext *ctx, const void *window)
{
    CHECK(window == &fixture_req || window == &fx_sys_req);
    if (fx_refuse_close)
        CHECK(ctx->sysrequest_texts && !fx_sys_frees);
    return !fx_refuse_close;
}
static BOOL fx_port_busy;
static BOOL idcmp_release_window(const struct M68KEmuContext *ctx, ULONG addr, const struct Window *window,
                                 const struct MsgPort *port, BOOL closing)
{
    CHECK(addr && window->UserPort == port && closing);
    if (fx_port_busy)
        CHECK(ctx->sysrequest_texts && !fx_sys_frees);
    return !fx_port_busy;
}
static void m68k_log(const struct M68KEmuContext *ctx, const char *format, ...) { (void)ctx; (void)format; }

#include "buildeasyrequest.inc"

static IPTR call(struct M68KEmuContext *fixture_ctx, struct Registers *regs, ULONG lvo)
{
    FixtureThunk thunk = fixture_thunks[lvo / 6];
    return thunk ? thunk(fixture_ctx, regs) : 0;
}

static void fx_test_sysrequest(struct M68KEmuContext *fx_ctx)
{
    struct Registers fx_regs = {
        .a = { FIX_REF, FX_SYS_TEXT, FX_SYS_TEXT + 20, FX_SYS_TEXT + 40 },
        .d = { FIX_INPUT, FX_SYS_WIDTH, FX_SYS_HEIGHT, FX_SYS_D3 }
    };

    strcpy((char *)fixture_memory + FX_SYS_FONT_NAME, "font");
    m68k_write32(fx_ctx, FX_SYS_FONT, FX_SYS_FONT_NAME);
    m68k_write32(fx_ctx, FX_SYS_FONT + 4, 0x01230204);
    for (unsigned fx_i = 0; fx_i < 4; ++fx_i)
    {
        const ULONG fx_text = FX_SYS_TEXT + 20 * fx_i;
        const ULONG fx_string = FX_SYS_STRINGS + 16 * fx_i;
        strcpy((char *)fixture_memory + fx_string, fx_strings[fx_i]);
        m68k_write32(fx_ctx, fx_text, ((fx_i + 1) << 24) | 0x00060200);
        m68k_write32(fx_ctx, fx_text + 4, 0xfff40123);
        m68k_write32(fx_ctx, fx_text + 8, FX_SYS_FONT);
        m68k_write32(fx_ctx, fx_text + 12, fx_string);
        m68k_write32(fx_ctx, fx_text + 16, fx_i == 0 ? FX_SYS_TEXT + 60 : 0);
    }

    for (IPTR fx_result = 0; fx_result <= 1; ++fx_result)
    {
        const unsigned fx_before = fx_frees;
        fx_omit_positive = fx_result == 1;
        if (fx_omit_positive) fx_regs.a[2] = 0;
        fixture_next = (struct Window *)fx_result;
        CHECK(call(fx_ctx, &fx_regs, 360) == fx_result);
        CHECK(fx_sys_builds == fx_result + 1 && !fixture_shadowed);
        CHECK(fx_frees - fx_before == (fx_omit_positive ? 5u : 6u));
        CHECK(fx_allocs == fx_frees && !fx_ctx->sysrequest_texts);
    }

    fx_regs.a[2] = FX_SYS_TEXT + 20;
    fx_omit_positive = FALSE;
    fixture_next = &fx_sys_req;
    const ULONG fx_window = call(fx_ctx, &fx_regs, 360);
    CHECK(fx_window == FIX_HEAP && fx_sys_builds == 3 && fixture_shadowed == 1);
    CHECK(fx_allocs - fx_frees == 6 && fx_ctx->sysrequest_texts);
    if (fx_window == FIX_HEAP)
    {
        CHECK(shadow_lookup(fx_ctx, fx_window) == &fx_sys_req);
        fx_regs.a[0] = fx_window;
        const unsigned fx_before = fx_frees;
        fx_refuse_close = TRUE;
        CHECK(!call(fx_ctx, &fx_regs, 372) && !fx_sys_frees && !fixture_destroyed);
        CHECK(fx_frees == fx_before && fx_ctx->sysrequest_texts &&
              shadow_lookup(fx_ctx, fx_window) == &fx_sys_req);
        fx_refuse_close = FALSE;
        fx_port_busy = TRUE;
        CHECK(!call(fx_ctx, &fx_regs, 372) && !fx_sys_frees && !fixture_destroyed);
        CHECK(fx_frees == fx_before && fx_ctx->sysrequest_texts &&
              shadow_lookup(fx_ctx, fx_window) == &fx_sys_req);
        fx_port_busy = FALSE;
        call(fx_ctx, &fx_regs, 372);
        CHECK(fx_sys_frees == 1 && fixture_destroyed == 1 && fx_ctx->num_shadows == 1);
        CHECK(fx_frees - fx_before == 6 && fx_allocs == fx_frees && !fx_ctx->sysrequest_texts);
        call(fx_ctx, &fx_regs, 372);
        CHECK(fx_sys_frees == 1 && fx_frees - fx_before == 6);
    }
    fixture_shadowed = fixture_destroyed = 0;

    /* no room for the program's Window: the requester is freed as one */
    fx_regs.a[0] = FIX_REF;
    fx_shadow_fail = TRUE;
    CHECK(call(fx_ctx, &fx_regs, 360) == 0 && fx_sys_builds == 4);
    CHECK(fx_sys_frees == 2 && fixture_freed == &fx_sys_req && !fx_closed);
    CHECK(fx_allocs == fx_frees && !fx_ctx->sysrequest_texts && fx_ctx->num_shadows == 1);
    fx_shadow_fail = FALSE;

    /* the program ends with the requester still open */
    CHECK(call(fx_ctx, &fx_regs, 360) == FIX_HEAP && fx_ctx->sysrequest_texts);
    CHECK(FX_DESTROY_ORDER_OK);
    struct IORequest request = { { NULL } };
    fx_ctx->ioreqs[1].native = &request;
    fx_ctx->ioreqs[1].console_window = &fx_sys_req;
    fx_destroy_requesters(fx_ctx);
    CHECK(fx_sys_frees == 2 && fx_ctx->sysrequest_texts && fx_allocs - fx_frees == 6);
    /* another device still replies to the requester's port */
    fx_ctx->ioreqs[1].console_window = NULL;
    request.io_Message.mn_ReplyPort = fx_sys_req.UserPort;
    fx_destroy_requesters(fx_ctx);
    CHECK(fx_sys_frees == 2 && fx_ctx->sysrequest_texts && fx_allocs - fx_frees == 6);
    /* so does the start message of an audio write with another main port */
    struct MsgPort fx_main_port = { 0 };
    struct IOAudio fx_write = { { { &fx_main_port } }, { fx_sys_req.UserPort } };
    fx_ctx->ioreqs[1].native = &fx_write.ioa_Request;
    fx_ctx->ioreqs[1].kind = DEV_AUDIO;
    fx_destroy_requesters(fx_ctx);
    CHECK(fx_sys_frees == 2 && fx_ctx->sysrequest_texts && fx_allocs - fx_frees == 6);
    fx_ctx->ioreqs[1].native = NULL;
    fx_destroy_requesters(fx_ctx);
    CHECK(fx_sys_frees == 3 && fixture_freed == &fx_sys_req && !fx_closed);
    CHECK(fx_allocs == fx_frees && !fx_ctx->sysrequest_texts);
    shadow_remove(fx_ctx, FIX_HEAP);
    fixture_shadowed = 0;
}

int main(void)
{
    struct M68KEmuContext fixture_ctx = { .mem = fixture_memory, .mem_size = sizeof(fixture_memory) };
    struct Registers regs = { .a = { FIX_REF, FIX_ES, FIX_FLAGS, FIX_ARGS }, .d = { FIX_INPUT } };
    shadow_register(&fixture_ctx, FIX_REF, &fixture_ref, 1);
    fx_test_sysrequest(&fixture_ctx);
    strcpy((char *)fixture_memory + FIX_TITLE, "Title");
    strcpy((char *)fixture_memory + FIX_BODY, "%ld:%s");
    strcpy((char *)fixture_memory + FIX_BUTTONS, "%d|Cancel");
    const ULONG guest_easy[] = { 20, 0x10203040, FIX_TITLE, FIX_BODY, FIX_BUTTONS };
    for (unsigned i = 0; i < sizeof(guest_easy) / sizeof(*guest_easy); ++i)
        m68k_write32(&fixture_ctx, FIX_ES + 4 * i, guest_easy[i]);
    m68k_write32(&fixture_ctx, FIX_ARGS, 0x12345678);
    m68k_write32(&fixture_ctx, FIX_ARGS + 4, FIX_STRING);
    m68k_write32(&fixture_ctx, FIX_ARGS + 8, 0x13570000);
    m68k_write32(&fixture_ctx, FIX_FLAGS, FIX_INPUT);
    CHECK(call(&fixture_ctx, &regs, 588) == (IPTR)(ULONG)-1 && fixture_easies == 1);
    CHECK(m68k_read32(&fixture_ctx, FIX_FLAGS) == FIX_OUTPUT);
    for (IPTR sentinel = 0; sentinel <= 1; ++sentinel)
    {
        fixture_next = (struct Window *)sentinel;
        CHECK(call(&fixture_ctx, &regs, 594) == sentinel && fixture_builds == sentinel + 1 && !fixture_shadowed);
    }
    /* no room for the program's Window: the requester is freed as one */
    fixture_next = &fixture_req;
    fx_shadow_fail = TRUE;
    CHECK(call(&fixture_ctx, &regs, 594) == 0 && fixture_builds == 3);
    CHECK(fx_req_frees == 1 && fixture_freed == &fixture_req && !fx_closed);
    CHECK(fixture_ctx.num_shadows == 1 && !fixture_destroyed);
    fx_shadow_fail = FALSE;
    fixture_shadowed = 0;
    ULONG requester = call(&fixture_ctx, &regs, 594);
    CHECK(requester == FIX_HEAP && fixture_builds == 4 && fixture_shadowed == 1);
    if (requester == FIX_HEAP)
    {
        regs = (struct Registers){ .a = { requester, FIX_FLAGS }, .d = { TRUE } };
        m68k_write32(&fixture_ctx, FIX_FLAGS, FIX_INPUT);
        CHECK(call(&fixture_ctx, &regs, 600) == (IPTR)-1);
        CHECK(fixture_polled == &fixture_req && fixture_waited && fixture_flags_in == FIX_INPUT);
        CHECK(!memcmp(fixture_memory + FIX_FLAGS, "\x00\x5a\x81\x00", 4));
        regs = (struct Registers){ .a = { requester } };
        CHECK(call(&fixture_ctx, &regs, 600) == (IPTR)-2 && !fixture_waited);
        const unsigned fx_before = fx_frees;
        call(&fixture_ctx, &regs, 372);
        CHECK(fixture_freed == &fixture_req && fixture_destroyed == 1 && fixture_ctx.num_shadows == 1);
        CHECK(fx_frees == fx_before);
    }
    regs = (struct Registers){ .a = { 1 } };
    CHECK(call(&fixture_ctx, &regs, 600) == 1);
    CHECK(fx_req_frees == 2 && !fx_closed);
    call(&fixture_ctx, &regs, 372);
    CHECK(fixture_freed == (struct Window *)(IPTR)1 && fixture_destroyed <= 1);
    printf("System requesters: %u checks failed\n", fixture_failures);
    return fixture_failures != 0;
}
