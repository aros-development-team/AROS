/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.
    Author: Michele Dipace (@kaffeine1)
*/
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
typedef uint8_t UBYTE;
typedef uint16_t UWORD;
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
enum { FIX_ES = 16, FIX_TITLE = 64, FIX_BODY = 96, FIX_BUTTONS = 128,
       FIX_STRING = 160, FIX_ARGS = 192, FIX_FLAGS = 224, FIX_REF = 256,
       FIX_HEAP = 512, FIX_INPUT = 0x14152637, FIX_OUTPUT = 0x005a8100 };

struct EasyStruct {
    ULONG es_StructSize, es_Flags;
    CONST_STRPTR es_Title, es_TextFormat, es_GadgetFormat;
};
struct MsgPort { UBYTE mp_Flags, mp_SigBit; };
struct Window { CONST_STRPTR Title; struct MsgPort *UserPort; };
struct FixtureShadow { ULONG m68k_addr; APTR native_ptr; UWORD type; };
struct M68KEmuContext {
    UBYTE *mem;
    ULONG mem_size, num_handles;
    IPTR *handles;
    struct FixtureShadow shadow_map[4];
    UWORD num_shadows;
};
struct Registers { ULONG a[4], d[1]; };
typedef IPTR (*FixtureThunk)(struct M68KEmuContext *, void *);

static _Alignas(ULONG) UBYTE fixture_memory[1024];
static struct MsgPort fixture_userport = { 0, 7 };
static struct Window fixture_ref, fixture_req = { NULL, &fixture_userport };
static struct Window *fixture_next, *fixture_polled, *fixture_freed;
static unsigned fixture_failures, fixture_builds, fixture_easies;
static ULONG fixture_flags_in, fixture_waited;
#define CHECK(expr) do { if (!(expr)) { fprintf(stderr, "line %d: %s\n", __LINE__, #expr); ++fixture_failures; } } while (0)
#define THUNK_A(n) (((struct Registers *)cpu)->a[n])
#define THUNK_D(n) (((struct Registers *)cpu)->d[n])
#define THUNK_PTR(n) m68k_to_host_or_shadow(ctx, THUNK_A(n))
#define CopyMem(src, dst, len) memcpy(dst, src, len)
#define AllocMem(len, flags) calloc(1, len)
#define AllocVec(len, flags) malloc(len)
#define FreeMem(ptr, len) ((void)(len), free(ptr))
#define FreeVec(ptr) free(ptr)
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
static void FreeSysRequest(struct Window *request)
{
    if (request == &fixture_req) ++fx_req_frees;
    fixture_freed = request;
    /* the program's Window is still there while native frees the requester */
    if (request == &fixture_req) CHECK(!fixture_destroyed);
}

#include "buildeasyrequest.inc"

static IPTR call(struct M68KEmuContext *fixture_ctx, struct Registers *regs, ULONG lvo)
{
    FixtureThunk thunk = fixture_thunks[lvo / 6];
    return thunk ? thunk(fixture_ctx, regs) : 0;
}

int main(void)
{
    struct M68KEmuContext fixture_ctx = { .mem = fixture_memory, .mem_size = sizeof(fixture_memory) };
    struct Registers regs = { .a = { FIX_REF, FIX_ES, FIX_FLAGS, FIX_ARGS }, .d = { FIX_INPUT } };
    shadow_register(&fixture_ctx, FIX_REF, &fixture_ref, 1);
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
        call(&fixture_ctx, &regs, 372);
        CHECK(fixture_freed == &fixture_req && fixture_destroyed == 1 && fixture_ctx.num_shadows == 1);
    }
    regs = (struct Registers){ .a = { 1 } };
    CHECK(call(&fixture_ctx, &regs, 600) == 1);
    CHECK(fx_req_frees == 2 && !fx_closed);
    call(&fixture_ctx, &regs, 372);
    CHECK(fixture_freed == (struct Window *)(IPTR)1 && fixture_destroyed <= 1);
    printf("BuildEasyRequestArgs: %u checks failed\n", fixture_failures);
    return fixture_failures != 0;
}
