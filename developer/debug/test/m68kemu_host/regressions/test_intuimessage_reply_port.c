/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    The 68k copy of a native IntuiMessage and its reply port. The copy shows a reply port when the native message has one:
    the same 68k address for the same native port every time, a copy that reads as an empty MsgPort, and PutMsg() to it reaches
    the native port. A message without a reply port shows 0. ReplyMsg on a copy replies once. A copy the program frees with
    FreeVec() or FreeMem() replies its message once and leaves no entry, so the next copy at that address and its reply name
    the next message. imsg_to_m68k, the shadow table and the exec message and memory thunks are the production ones; exec, the heap and shadow_create (whose field sync writes 0 into a
    pointer field it has no entry for) are doubles. No CPU runs. This is not an AROS image test.
*/
#include <stdint.h>
#include <stdio.h>
#include <string.h>

typedef uint8_t UBYTE; typedef int8_t BYTE; typedef uint16_t UWORD; typedef int16_t WORD; typedef uint32_t ULONG;
typedef intptr_t IPTR; typedef void *APTR; typedef int BOOL;
#define TRUE 1
#define FALSE 0
#define NT_MESSAGE 5
#define NT_MSGPORT 4
#define IDCMP_MENUPICK 0x100
#define IDCMP_MENUVERIFY 0x2000
#define IDCMP_MOUSEBUTTONS 0x8
#define GENERIC_KIND 0
#define M68KEMU_MAX_GADGETS 4
#define M68K_SIZEOF_GADGET 44
#define M68K_SIZEOF_STRINGINFO 36
#define M68K_GAD_NEXT 0
#define M68K_GAD_FLAGS 12
#define M68K_GAD_SPECIAL 34
#define GTYP_GTYPEMASK 0x0007
#define GTYP_PROPGADGET 0x0003
#define GFLG_GADGIMAGE 0x0004
#define GFLG_SELECTED 0x0080
#define GFLG_DISABLED 0x0100

struct __attribute__((__may_alias__)) Node { struct Node *ln_Succ, *ln_Pred; UBYTE ln_Type; BYTE ln_Pri; char *ln_Name; };
struct __attribute__((__may_alias__)) List { struct Node *lh_Head, *lh_Tail, *lh_TailPred; UBYTE lh_Type, l_pad; };
struct MsgPort { struct Node mp_Node; UBYTE mp_Flags, mp_SigBit; void *mp_SigTask; struct List mp_MsgList; };
struct Message { struct Node mn_Node; struct MsgPort *mn_ReplyPort; UWORD mn_Length; };
struct Window { WORD MouseY, MouseX; };
struct IntuiMessage
{
    struct Message ExecMessage; ULONG Class; UWORD Code, Qualifier; APTR IAddress;
    WORD MouseX, MouseY; ULONG Seconds, Micros; struct Window *IDCMPWindow;
};

struct Gadget
{
    struct Gadget *NextGadget;
    UWORD Flags, GadgetType;
    APTR GadgetRender, SelectRender, SpecialInfo;
};
struct PropInfo { UWORD HorizPot, VertPot, HorizBody, VertBody; };

struct M68KStructLayout { const char *name; ULONG m68k_size; UWORD shadow_type; };
#define M68KEMU_MAX_SHADOWS 32
struct M68KEmuContext
{
    UBYTE mem[0x4000]; ULONG mem_size;
    struct {
        ULONG m68k_addr; void *native_ptr; UWORD type;
        UBYTE saved_addr_only; UBYTE streams_valid;
    } shadow_map[M68KEMU_MAX_SHADOWS];
    UWORD num_shadows;
    BOOL shadow_full_logged, trace_calls, trace_end, trace_after_msg;
    char program_name[16];
    struct { ULONG m68k; APTR native; struct Gadget *first; UWORD children, gt; ULONG msi; UWORD msi_maxc; } gadmap[M68KEMU_MAX_GADGETS];
    ULONG num_gadmap, num_menumap;
};

static ULONG regs_a[2], regs_d[1];
#define THUNK_A(n) regs_a[n]
#define THUNK_D(n) regs_d[n]

static void bug(const char *f, ...) { (void)f; }
static void m68k_log(struct M68KEmuContext *ctx, const char *f, ...) { (void)ctx; (void)f; }
static void m68k_write32(struct M68KEmuContext *ctx, ULONG a, ULONG v)
{
    ctx->mem[a] = (UBYTE)(v >> 24); ctx->mem[a + 1] = (UBYTE)(v >> 16); ctx->mem[a + 2] = (UBYTE)(v >> 8); ctx->mem[a + 3] = (UBYTE)v;
}
static void m68k_write16(struct M68KEmuContext *ctx, ULONG a, UWORD v) { ctx->mem[a] = (UBYTE)(v >> 8); ctx->mem[a + 1] = (UBYTE)v; }
static UWORD m68k_read16(struct M68KEmuContext *ctx, ULONG a) { return (UWORD)(ctx->mem[a] << 8 | ctx->mem[a + 1]); }
static ULONG m68k_read32(struct M68KEmuContext *ctx, ULONG a)
{
    return (ULONG)ctx->mem[a] << 24 | (ULONG)ctx->mem[a + 1] << 16 | (ULONG)ctx->mem[a + 2] << 8 | ctx->mem[a + 3];
}

/* The heap: 64-byte slots, the lowest free one first, so a freed block is the next one given out. */
#define HEAP_BASE 0x1000
#define HEAP_SLOTS 64
static BOOL slot_used[HEAP_SLOTS];
static int heap_frees, bad_frees;
static ULONG M68KEmu_HeapAlloc(struct M68KEmuContext *ctx, ULONG size, ULONG req)
{
    (void)ctx; (void)req;
    if (size > 64) return 0;
    for (int i = 0; i < HEAP_SLOTS; i++)
        if (!slot_used[i]) { slot_used[i] = TRUE; return HEAP_BASE + (ULONG)i * 64; }
    return 0;
}
static void M68KEmu_HeapFree(struct M68KEmuContext *ctx, ULONG addr, ULONG size)
{
    (void)ctx; (void)size;
    if (!addr) return;
    if (addr < HEAP_BASE || (addr - HEAP_BASE) % 64 || (addr - HEAP_BASE) / 64 >= HEAP_SLOTS || !slot_used[(addr - HEAP_BASE) / 64])
        { bad_frees++; return; }
    slot_used[(addr - HEAP_BASE) / 64] = FALSE;
    heap_frees++;
}
static BOOL heap_is_free(ULONG addr) { return !slot_used[(addr - HEAP_BASE) / 64]; }

static const struct M68KStructLayout L_IMSG = {"IntuiMessage", 52, 166}, L_NMSG = {"NotifyMessage", 38, 205}, L_PORT = {"MsgPort", 34, 193};
static const struct M68KStructLayout *shadow_find_layout(const char *n)
{
    return !strcmp(n, "IntuiMessage") ? &L_IMSG : !strcmp(n, "NotifyMessage") ? &L_NMSG : !strcmp(n, "MsgPort") ? &L_PORT : NULL;
}

ULONG shadow_register(struct M68KEmuContext *ctx, ULONG m68k_addr, void *native, UWORD type);
void *shadow_lookup(struct M68KEmuContext *ctx, ULONG m68k_addr);
void shadow_remove(struct M68KEmuContext *ctx, ULONG m68k_addr);

/* shadow_create as the engine has it, with the field sync of the two layouts used here: every pointer field without an
   entry of type 0 becomes 0 (there are none), the other fields are copied */
static ULONG shadow_create(struct M68KEmuContext *ctx, const struct M68KStructLayout *layout, void *native)
{
    ULONG m = 0;
    for (UWORD i = 0; i < ctx->num_shadows; i++)
        if (ctx->shadow_map[i].native_ptr == native && ctx->shadow_map[i].type == layout->shadow_type)
            { m = ctx->shadow_map[i].m68k_addr; break; }
    if (!m)
    {
        if (!(m = M68KEmu_HeapAlloc(ctx, layout->m68k_size, 0))) return 0;
        memset(ctx->mem + m, 0, layout->m68k_size);
        if (!shadow_register(ctx, m, native, layout->shadow_type)) { M68KEmu_HeapFree(ctx, m, layout->m68k_size); return 0; }
    }
    if (layout == &L_PORT)
    {
        struct MsgPort *p = native;
        memset(ctx->mem + m, 0, 34);
        ctx->mem[m + 8] = p->mp_Node.ln_Type;
        ctx->mem[m + 14] = p->mp_Flags;
        ctx->mem[m + 15] = p->mp_SigBit;
    }
    else
    {
        struct IntuiMessage *im = native;
        memset(ctx->mem + m, 0, 20);
        ctx->mem[m + 8] = im->ExecMessage.mn_Node.ln_Type;
        m68k_write32(ctx, m + 20, im->Class);
        m68k_write32(ctx, m + 44, 0);
    }
    return m;
}
static void shadow_destroy(struct M68KEmuContext *ctx, const struct M68KStructLayout *l, ULONG a)
{
    shadow_remove(ctx, a);
    M68KEmu_HeapFree(ctx, a, l->m68k_size);
}

/* exec doubles: who was replied how often, and where PutMsg() sent what */
static struct Message *replied_msgs[16];
static int num_replied;
static void ReplyMsg(struct Message *m) { if (num_replied < 16) replied_msgs[num_replied] = m; num_replied++; }
static int replies_of(void *m) { int n = 0; for (int i = 0; i < num_replied && i < 16; i++) n += replied_msgs[i] == m; return n; }
static struct MsgPort *put_port; static struct Message *put_msg; static int put_count, m68k_puts;
static void PutMsg(struct MsgPort *p, struct Message *m) { put_port = p; put_msg = m; put_count++; }
static void m68k_deliver(struct M68KEmuContext *ctx, ULONG port, ULONG msg, UBYTE type) { (void)ctx; (void)port; (void)msg; (void)type; m68k_puts++; }
static void m68k_reply(struct M68KEmuContext *ctx, ULONG m) { (void)ctx; (void)m; }
static BOOL m68k_wbstartup_reply(struct M68KEmuContext *ctx, ULONG m) { (void)ctx; (void)m; return FALSE; }
static BOOL m68k_fh_putmsg(struct M68KEmuContext *ctx, ULONG port, ULONG m) { (void)ctx; (void)port; (void)m; return FALSE; }

static unsigned released_gadgets, released_renders;
static void image_free(APTR render) { (void)render; released_renders++; }
static void border_free(APTR render) { (void)render; released_renders++; }

/* Mark released nodes so a stale mapping remains detectable on the next message. */
static void FreeGadgets(struct Gadget *g)
{
    for (; g; g = g->NextGadget)
    {
        released_gadgets++;
        g->Flags |= GFLG_DISABLED;
    }
}

/* the parts of the IntuiMessage copy that are not under test */
static void requester_end_on_gadgetup(struct M68KEmuContext *ctx, struct IntuiMessage *imsg) { (void)ctx; (void)imsg; }
static BOOL requester_gadget_ended(struct M68KEmuContext *ctx, struct Gadget *g) { (void)ctx; (void)g; return FALSE; }
static void requesters_drop_ended(struct M68KEmuContext *ctx) { (void)ctx; }
static void gadget_strinfo_sync(struct M68KEmuContext *ctx) { (void)ctx; }
static void gt_disp_drop(struct M68KEmuContext *ctx, struct Gadget *g)
{ (void)ctx; (void)g; }
static void gt_labels_drop(struct M68KEmuContext *ctx, struct Gadget *g)
{ (void)ctx; (void)g; } /* Only generic gadgets in this chain. */
static void menus_sync_back(struct M68KEmuContext *ctx) { (void)ctx; }

#include "imsg_reply_port.inc"

static unsigned checks, failed;
#define CHECK(c, l) do { checks++; if (!(c)) { failed++; printf("FAIL %s\n", l); } } while (0)

static struct M68KEmuContext ctx;
static struct MsgPort intui_port;
static struct IntuiMessage msg_a, msg_b, msg_c, msg_d, msg_e, msg_f;

static void native_msg(struct IntuiMessage *m, struct MsgPort *reply)
{
    memset(m, 0, sizeof *m);
    m->ExecMessage.mn_Node.ln_Type = NT_MESSAGE;
    m->ExecMessage.mn_ReplyPort = reply;
    m->Class = IDCMP_MOUSEBUTTONS;
}
static void reply_msg(ULONG m) { regs_a[1] = m; thunk_exec_ReplyMsg(&ctx, NULL); }

static void check_cut_gadget_chain(void)
{
    static struct Gadget tail = { .GadgetRender = &ctx };
    static struct Gadget helper = { .NextGadget = &tail };
    static struct Gadget head = { .NextGadget = &helper };
    static struct Gadget other = { .Flags = GFLG_SELECTED };
    static struct IntuiMessage msg;
    struct Gadget *gadgets[] = { &head, &tail, &other };

    for (ULONG i = 0; i < sizeof(gadgets) / sizeof(gadgets[0]); i++)
    {
        ctx.gadmap[i].m68k = M68KEmu_HeapAlloc(&ctx, M68K_SIZEOF_GADGET, 0);
        ctx.gadmap[i].native = gadgets[i];
        ctx.gadmap[i].gt = GENERIC_KIND + 1;
        ctx.num_gadmap++;
    }
    ULONG head_addr = ctx.gadmap[0].m68k, tail_addr = ctx.gadmap[1].m68k;
    ULONG other_addr = ctx.gadmap[2].m68k;
    m68k_write32(&ctx, head_addr + M68K_GAD_NEXT, tail_addr);
    m68k_write32(&ctx, tail_addr + M68K_GAD_NEXT, 0);
    m68k_write32(&ctx, other_addr + M68K_GAD_NEXT, 0);
    m68k_write16(&ctx, tail_addr + M68K_GAD_FLAGS, 0);
    m68k_write32(&ctx, head_addr + M68K_GAD_NEXT, 0);
    regs_a[0] = head_addr;
    thunk_gadtools_FreeGadgets_g(&ctx, NULL);
    CHECK(released_gadgets == 3 && released_renders == 1 && tail.GadgetRender == NULL,
          "native list and its rendered imagery are released across the cut mirror link");
    CHECK(ctx.num_gadmap == 1 && ctx.gadmap[0].native == &other &&
          heap_is_free(head_addr) && heap_is_free(tail_addr) && !heap_is_free(other_addr),
          "only mirrors in the released native list are removed and freed");

    native_msg(&msg, NULL);
    msg.IAddress = &other;
    ULONG mi = imsg_to_m68k(&ctx, &msg);
    CHECK(mi && m68k_read32(&ctx, mi + 28) == other_addr &&
          (m68k_read16(&ctx, other_addr + M68K_GAD_FLAGS) & GFLG_SELECTED) &&
          m68k_read16(&ctx, tail_addr + M68K_GAD_FLAGS) == 0,
          "the next message syncs the live gadget and skips the released tail");
    reply_msg(mi);
    regs_a[0] = other_addr;
    thunk_gadtools_FreeGadgets_g(&ctx, NULL);
}

int main(void)
{
    ULONG ma, mb, mc, md, me, mf, plain, rp;
    int frees;

    ctx.mem_size = sizeof ctx.mem;
    intui_port.mp_Node.ln_Type = NT_MSGPORT;
    intui_port.mp_Flags = 0;
    intui_port.mp_SigBit = 9;
    native_msg(&msg_a, &intui_port); native_msg(&msg_b, &intui_port);
    native_msg(&msg_c, NULL); native_msg(&msg_d, &intui_port);
    native_msg(&msg_e, &intui_port); native_msg(&msg_f, &intui_port);

    ma = imsg_to_m68k(&ctx, &msg_a);
    rp = m68k_read32(&ctx, ma + 14);
    CHECK(ma && rp, "a copy of a message with a reply port shows one");
    CHECK(rp && shadow_lookup(&ctx, rp) == &intui_port, "the reply port copy names the native port");
    CHECK(rp && ctx.mem[rp + 8] == NT_MSGPORT, "it reads as a MsgPort");
    CHECK(rp && ctx.mem[rp + 15] == 9, "with the native signal bit");
    CHECK(rp && m68k_read32(&ctx, rp + 20) == rp + 24 && m68k_read32(&ctx, rp + 24) == 0 && m68k_read32(&ctx, rp + 28) == rp + 20,
          "and an empty message list");

    mb = imsg_to_m68k(&ctx, &msg_b);
    CHECK(mb && mb != ma, "a second message gets a copy of its own");
    CHECK(rp && m68k_read32(&ctx, mb + 14) == rp, "the same native port is the same 68k port");
    {
        unsigned ports = 0;
        for (UWORD i = 0; i < ctx.num_shadows; i++) ports += ctx.shadow_map[i].native_ptr == &intui_port;
        CHECK(ports == 1, "one entry for the reply port, not one per message");
    }

    mc = imsg_to_m68k(&ctx, &msg_c);
    CHECK(mc && m68k_read32(&ctx, mc + 14) == 0, "a message without a reply port shows 0");

    reply_msg(mb);
    CHECK(replies_of(&msg_b) == 1 && num_replied == 1, "ReplyMsg on a copy replies that message once");
    CHECK(shadow_lookup(&ctx, mb) == NULL && heap_is_free(mb), "and its copy is gone");
    CHECK(rp && shadow_lookup(&ctx, rp) == &intui_port, "the reply port copy stays for the next message");

    md = imsg_to_m68k(&ctx, &msg_d);
    regs_a[0] = m68k_read32(&ctx, md + 14); regs_a[1] = md;
    thunk_exec_PutMsg_m(&ctx, NULL);
    CHECK(put_count == 1 && put_port == &intui_port && put_msg == &msg_d.ExecMessage && m68k_puts == 0,
          "PutMsg() by hand to mn_ReplyPort reaches the native port with the native message");

    /* the program frees a copy instead of replying to it */
    frees = heap_frees;
    regs_a[1] = ma;
    thunk_exec_FreeVec(&ctx, NULL);
    CHECK(replies_of(&msg_a) == 1, "FreeVec() of a copy replies its native message once");
    CHECK(shadow_lookup(&ctx, ma) == NULL, "and leaves no entry for the freed block");
    CHECK(heap_frees == frees + 1 && heap_is_free(ma), "the block itself is freed once");

    me = imsg_to_m68k(&ctx, &msg_e);
    CHECK(me == ma, "the next copy is given the freed address");
    CHECK(shadow_lookup(&ctx, me) == &msg_e, "and that address names the next message");
    reply_msg(me);
    CHECK(replies_of(&msg_e) == 1 && replies_of(&msg_a) == 1, "ReplyMsg on it replies the next message, not the freed one again");
    CHECK(shadow_lookup(&ctx, me) == NULL, "after the reply no entry is left at that address");

    mf = imsg_to_m68k(&ctx, &msg_f);
    frees = heap_frees;
    regs_a[1] = mf; regs_d[0] = 52;
    thunk_exec_FreeMem(&ctx, NULL);
    CHECK(replies_of(&msg_f) == 1 && shadow_lookup(&ctx, mf) == NULL && heap_frees == frees + 1,
          "FreeMem() of a copy replies once, drops the entry and frees the block");

    plain = M68KEmu_HeapAlloc(&ctx, 16, 0);
    {
        int replies = num_replied;
        regs_a[1] = plain;
        thunk_exec_FreeVec(&ctx, NULL);
        CHECK(num_replied == replies && heap_is_free(plain), "FreeVec() of other memory replies nothing");
    }
    CHECK(rp && shadow_lookup(&ctx, rp) == &intui_port, "the reply port copy outlives the messages");
    CHECK(replies_of(&msg_b) == 1 && replies_of(&msg_c) == 0 && replies_of(&msg_d) == 0, "no message was replied twice or by mistake");

    check_cut_gadget_chain();
    CHECK(bad_frees == 0, "no block was freed that the heap did not hand out");
    /* Stand in for publication of a new process port at the old native address. */
    for (UWORD i = 0; i < ctx.num_shadows; i++)
        if (ctx.shadow_map[i].m68k_addr == rp)
            ctx.shadow_map[i].saved_addr_only = TRUE;
    ULONG fresh = M68KEmu_HeapAlloc(&ctx, L_PORT.m68k_size, 0);
    CHECK(fresh && shadow_register(&ctx, fresh, &intui_port, L_PORT.shadow_type) &&
          imsg_reply_port(&ctx, &intui_port) == fresh && shadow_lookup(&ctx, rp) == &intui_port,
          "port readback uses the replacement while the saved address still translates");
    printf("m68kemu IntuiMessage reply port: %u checks, %u failed\n", checks, failed);
    return failed ? 1 : 0;
}
