/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.
*/
#include <stdint.h>
#include <stdio.h>
#include <string.h>

typedef uint8_t UBYTE;
typedef uint16_t UWORD;
typedef uint32_t ULONG;
typedef intptr_t IPTR;
typedef int BOOL;

#define FALSE 0
#define TRUE 1
#define IDCMP_MENUPICK (1UL << 8)
#define IDCMP_MENUVERIFY (1UL << 13)
#define MENUHOT 1
#define MENUCANCEL 2
#define M68K_IMSG_IDCMPWINDOW 44
#define M68K_WIN_MOUSEY 12
#define M68K_WIN_MOUSEX 14

struct MsgPort;
struct Message { struct MsgPort *mn_ReplyPort; };
struct Window { int MouseY, MouseX; };
struct IntuiMessage {
    struct Message ExecMessage;
    ULONG Class, Seconds, Micros;
    UWORD Code;
    int MouseX, MouseY;
    void *IAddress;
    struct Window *IDCMPWindow;
};
struct M68KStructLayout { UWORD shadow_type; };
struct ShadowEntry {
    ULONG m68k_addr; void *native_ptr; UWORD type; UBYTE saved_addr_only;
};
struct M68KEmuContext {
    UBYTE mem[64];
    ULONG mem_size;
    struct ShadowEntry shadow_map[1];
    UWORD num_shadows, num_menumap, num_gadmap;
    BOOL trace_calls, trace_end, trace_after_msg;
    struct IntuiMessage *publishing;
};

static ULONG reply_address;
#define THUNK_A(n) reply_address
static const struct M68KStructLayout intui_layout = {7};
static struct IntuiMessage *gadtools_original;
static struct Message *replied;
static UWORD replied_code;
static unsigned syncs, failed;
#define CHECK(condition) do { \
    if (!(condition)) { fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #condition); failed++; } \
} while (0)

static void m68k_write16(struct M68KEmuContext *ctx, ULONG addr, UWORD value)
{
    ctx->mem[addr] = (UBYTE)(value >> 8);
    ctx->mem[addr + 1] = (UBYTE)value;
}

static void m68k_write32(struct M68KEmuContext *ctx, ULONG addr, ULONG value)
{
    m68k_write16(ctx, addr, (UWORD)(value >> 16));
    m68k_write16(ctx, addr + 2, (UWORD)value);
}

static const struct M68KStructLayout *shadow_find_layout(const char *name)
{
    return strcmp(name, "IntuiMessage") == 0 ? &intui_layout : NULL;
}

static ULONG shadow_create(struct M68KEmuContext *ctx, const struct M68KStructLayout *layout,
                           void *native)
{
    const struct IntuiMessage *imsg = native;
    const ULONG addr = 4;
    ctx->shadow_map[0] = (struct ShadowEntry){addr, native, layout->shadow_type, FALSE};
    ctx->num_shadows = 1;
    m68k_write32(ctx, addr + 20, imsg->Class);
    m68k_write16(ctx, addr + 24, imsg->Code);
    return addr;
}

static void *shadow_lookup(struct M68KEmuContext *ctx, ULONG addr)
{
    return ctx->num_shadows && ctx->shadow_map[0].m68k_addr == addr
        ? ctx->shadow_map[0].native_ptr : NULL;
}

static void shadow_destroy(struct M68KEmuContext *ctx, const struct M68KStructLayout *layout,
                           ULONG addr)
{
    ctx->num_shadows = 0;
}

static void ReplyMsg(struct Message *msg)
{
    replied = msg;
    replied_code = ((struct IntuiMessage *)msg)->Code;
}

/* Model the public reply's post-filter step before the original reaches Exec. */
static void GT_ReplyIMsg(struct IntuiMessage *filtered)
{
    if (gadtools_original->Class == IDCMP_MENUVERIFY)
        gadtools_original->Code = filtered->Code;
    ReplyMsg(&gadtools_original->ExecMessage);
}

static void menus_sync_back(struct M68KEmuContext *ctx) { syncs++; }
static void requester_end_on_gadgetup(struct M68KEmuContext *ctx, struct IntuiMessage *imsg) {}
static void gadget_strinfo_sync(struct M68KEmuContext *ctx) {}
static ULONG gadget_m68k(struct M68KEmuContext *ctx, void *gadget) { return 0; }
static void gadgets_sync_back(struct M68KEmuContext *ctx) {}
static BOOL m68k_wbstartup_reply(struct M68KEmuContext *ctx, ULONG addr) { return FALSE; }
static void m68k_reply(struct M68KEmuContext *ctx, ULONG addr) {}
static void bug(const char *format, ...) {}

static BOOL idcmp_linked(struct M68KEmuContext *ctx, UWORD slot, BOOL take)
{ (void)ctx; (void)slot; (void)take; return FALSE; }
static void idcmp_collected(struct M68KEmuContext *ctx, ULONG mi) { (void)ctx; (void)mi; }

#include "menuverify_code.inc"

static void check_reply(ULONG native_class, BOOL filtered_reply, UWORD guest_code)
{
    struct M68KEmuContext ctx = {.mem_size = sizeof(ctx.mem), .num_menumap = 1};
    struct IntuiMessage original = {.Class = native_class, .Code = MENUHOT};
    struct IntuiMessage filtered = original;
    struct IntuiMessage *mapped = filtered_reply ? &filtered : &original;
    const UWORD expected = native_class == IDCMP_MENUVERIFY ? guest_code : MENUHOT;

    syncs = 0;
    replied = NULL;
    gadtools_original = &original;
    reply_address = imsg_to_m68k(&ctx, mapped);
    CHECK(reply_address != 0 && syncs == 1);
    CHECK(m68k_read16(&ctx, reply_address + 24) == MENUHOT);
    m68k_write32(&ctx, reply_address + 20,
                 native_class == IDCMP_MENUVERIFY ? IDCMP_MENUPICK : IDCMP_MENUVERIFY);
    m68k_write16(&ctx, reply_address + 24, guest_code);
    if (filtered_reply)
        thunk_gadtools_GT_ReplyIMsg_t(&ctx, NULL);
    else
        thunk_exec_ReplyMsg(&ctx, NULL);
    CHECK(replied == &original.ExecMessage && replied_code == expected);
    CHECK(mapped->Code == expected);
}

int main(void)
{
    check_reply(IDCMP_MENUVERIFY, FALSE, MENUCANCEL);
    check_reply(IDCMP_MENUVERIFY, TRUE, MENUCANCEL);
    check_reply(IDCMP_MENUVERIFY, FALSE, 0xa502);
    check_reply(IDCMP_MENUVERIFY, TRUE, 0xa502);
    check_reply(IDCMP_MENUPICK, FALSE, MENUCANCEL);
    check_reply(IDCMP_MENUPICK, TRUE, MENUCANCEL);
    printf("MENUVERIFY: %u checks failed\n", failed);
    return failed ? 1 : 0;
}
