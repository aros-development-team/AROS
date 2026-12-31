/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    The 68k copy of a native IntuiMessage and its reply port. The copy shows a reply port when the native message has one:
    the same 68k address for the same native port every time, a copy that reads as an empty MsgPort, and PutMsg() to it reaches
    the native port. A message without a reply port shows 0. ReplyMsg on a copy replies once. A copy the program frees with
    FreeVec() or FreeMem() replies its message once and leaves no entry, so the next copy at that address and its reply name
    the next message. Window ports also expose the native head to programs polling their own list.
    The fixture uses the production thunks, port twins and shadow table with doubles for native calls,
    the heap and layout conversion. No CPU runs.
*/
#include <stdint.h>
#include "imsg_constants.inc"
#include <stdio.h>
#include <string.h>

typedef uint8_t UBYTE; typedef int8_t BYTE; typedef uint16_t UWORD; typedef int16_t WORD; typedef uint32_t ULONG;
typedef intptr_t IPTR; typedef void *APTR; typedef int BOOL;
#define TRUE 1
#define FALSE 0
#define NT_MESSAGE 5
#define NT_MSGPORT 4
#define IDCMP_SIZEVERIFY 0x1
#define IDCMP_GADGETUP 0x40
#define IDCMP_REQVERIFY 0x800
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
struct Task { int id; };
struct Image;
struct Border;
struct Screen;
struct DrawInfo { struct Image *dri_CheckMark; };
struct Window {
    WORD MouseY, MouseX;
    struct MsgPort *UserPort, *WindowPort;
    ULONG IDCMPFlags;
    struct Image *CheckMark;
    struct Screen *WScreen;
};
struct NotifyMessage { struct Message nm_ExecMessage; ULONG nm_Class; UWORD nm_Code; APTR nm_NReq; };
#define NOTIFY_CLASS 0x40000000
#define NOTIFY_CODE 0x1234
#define PA_SIGNAL 0
#define PA_IGNORE 2
#define MEMF_PUBLIC 1
#define MEMF_CLEAR 2
#define M68KEMU_MAX_OWNED_PORTS 4
struct M68KChipset { BOOL active; };
struct M68KTaskState { UBYTE cause_depth; };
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
    UBYTE mem[0x6000]; ULONG mem_size;
    struct { struct Task *owner; } gil;
    struct M68KChipset chipset;
    struct M68KTaskState state;
    BOOL low_guard, faulted, forbid, disable, removed;
    struct MsgPort *retired_twins, *owned_ports[M68KEMU_MAX_OWNED_PORTS];
    struct IntuiMessage *publishing;
    struct Message *wb_startup;
    UWORD num_port_twins, num_owned_ports, num_requesters;
    ULONG pubports[16];
    struct {
        ULONG m68k_addr; void *native_ptr; UWORD type;
        UBYTE saved_addr_only, streams_valid, program_window, idcmp_owed; ULONG idcmp_port;
    } shadow_map[M68KEMU_MAX_SHADOWS];
    UWORD num_shadows;
    BOOL shadow_full_logged, trace_calls, trace_end, trace_after_msg;
    char program_name[16];
    struct { ULONG m68k; APTR native; struct Gadget *first; UWORD children, gt; ULONG msi; UWORD msi_maxc; } gadmap[M68KEMU_MAX_GADGETS];
    ULONG num_gadmap, num_menumap;
    struct { APTR nr; ULONG m68k; } notify[1];
    UWORD num_notify;
};

static ULONG regs_a[2], regs_d[2];
#define THUNK_A(n) regs_a[n]
#define THUNK_D(n) regs_d[n]
#define THUNK_PTR(n) shadow_lookup(ctx, THUNK_A(n))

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

/* The heap: 256-byte slots, the lowest free one first, so a freed block is the next one given out. */
#define HEAP_BASE 0x1000
#define HEAP_SLOTS 64
#define SLOT_SIZE 256
void m68k_port_twins_freed(struct M68KEmuContext *ctx, ULONG start, ULONG end);
static BOOL slot_used[HEAP_SLOTS];
static int heap_frees, bad_frees;
static BOOL fail_conversion;
static ULONG M68KEmu_HeapAlloc(struct M68KEmuContext *ctx, ULONG size, ULONG req)
{
    (void)ctx; (void)req;
    if (size > SLOT_SIZE) return 0;
    for (int i = 0; i < HEAP_SLOTS; i++)
        if (!slot_used[i]) { slot_used[i] = TRUE; return HEAP_BASE + (ULONG)i * SLOT_SIZE; }
    return 0;
}
static void M68KEmu_HeapFree(struct M68KEmuContext *ctx, ULONG addr, ULONG size)
{
    (void)ctx; (void)size;
    if (!addr) return;
    if (addr < HEAP_BASE || (addr - HEAP_BASE) % SLOT_SIZE || (addr - HEAP_BASE) / SLOT_SIZE >= HEAP_SLOTS || !slot_used[(addr - HEAP_BASE) / SLOT_SIZE])
        { bad_frees++; return; }
    if (ctx->num_port_twins) m68k_port_twins_freed(ctx, addr, addr + SLOT_SIZE);
    slot_used[(addr - HEAP_BASE) / SLOT_SIZE] = FALSE;
    heap_frees++;
}
static BOOL heap_is_free(ULONG addr) { return !slot_used[(addr - HEAP_BASE) / SLOT_SIZE]; }

static const struct M68KStructLayout L_WINDOW = {"Window", M68K_SIZEOF_WINDOW_SHADOW, M68K_SHADOW_WINDOW};
static const struct M68KStructLayout L_IMSG = {"IntuiMessage", 52, 166}, L_NMSG = {"NotifyMessage", 38, 205}, L_PORT = {"MsgPort", 34, 193};
static const struct M68KStructLayout *shadow_find_layout(const char *n)
{
    if (!strcmp(n, "Window")) return &L_WINDOW;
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
    if (fail_conversion && layout == &L_IMSG) return 0;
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
        m68k_write16(ctx, m + 18, im->ExecMessage.mn_Length);
        if (layout == &L_NMSG) return m;
        m68k_write32(ctx, m + 20, im->Class);
        m68k_write16(ctx, m + 24, im->Code);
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
static void image_free(struct Image *render) { (void)render; released_renders++; }
static void border_free(struct Border *render) { (void)render; released_renders++; }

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
/* Only that the state is copied back, for which message, and when. */
static struct IntuiMessage *gadget_end;
static int gadget_ends, replies_at_end;
static void requester_end_on_gadgetup(const struct M68KEmuContext *ctx, struct IntuiMessage *imsg)
{
    if (ctx->publishing) return;
    gadget_end = imsg;
    gadget_ends++;
    replies_at_end = num_replied;
}
static BOOL requester_gadget_ended(struct M68KEmuContext *ctx, struct Gadget *g) { (void)ctx; (void)g; return FALSE; }
/* Model only the table compaction when synchronized twins are released. */
static ULONG ended[1];
static void requesters_drop_ended(struct M68KEmuContext *ctx)
{
    while (ctx->num_requesters)
        shadow_remove(ctx, ended[--ctx->num_requesters]);
}
static int string_syncs;
static void gadget_strinfo_sync(struct M68KEmuContext *ctx) { (void)ctx; string_syncs++; }
static void gt_disp_drop(struct M68KEmuContext *ctx, struct Gadget *g)
{ (void)ctx; (void)g; }
static void gt_labels_drop(struct M68KEmuContext *ctx, struct Gadget *g)
{ (void)ctx; (void)g; } /* Only generic gadgets in this chain. */
static void menus_sync_back(struct M68KEmuContext *ctx) { (void)ctx; }

/* A native list with Exec sentinels. WaitTOF can deliver an event during
   the wait. An unexpected blocking call records the error and returns. */
static struct Task owner, other_task, *current;
static struct MsgPort twin, user_port;
static struct IntuiMessage *on_frame, *filtered, *consumed, replacement;
static ULONG signals;
static int waits, native_gets, deletes, closes, replies_at_delete, lock_depth;
static BOOL busy, armed, unregistered;
static int detaches, drains, disables, deletes_before_modify;
static struct IntuiMessage *on_disable;
static BOOL detached_at_strip;

static void new_list(struct List *l)
{
    l->lh_Head = (struct Node *)&l->lh_Tail;
    l->lh_Tail = NULL;
    l->lh_TailPred = (struct Node *)&l->lh_Head;
}
#define NEWLIST(l) new_list(l)
static BOOL IsListEmpty(const struct List *l) { return l->lh_Head == (const struct Node *)&l->lh_Tail; }
static void Remove(struct Node *n)
{
    n->ln_Pred->ln_Succ = n->ln_Succ;
    n->ln_Succ->ln_Pred = n->ln_Pred;
}
static void AddHead(struct List *l, struct Node *n)
{
    n->ln_Pred = (struct Node *)&l->lh_Head;
    n->ln_Succ = l->lh_Head;
    l->lh_Head->ln_Pred = n;
    l->lh_Head = n;
}
static void enqueue(struct IntuiMessage *im)
{
    struct MsgPort *port = im->IDCMPWindow->UserPort;
    struct List *l = &port->mp_MsgList;
    struct Node *n = &im->ExecMessage.mn_Node;
    n->ln_Pred = l->lh_TailPred;
    n->ln_Succ = (struct Node *)&l->lh_Tail;
    l->lh_TailPred->ln_Succ = n;
    l->lh_TailPred = n;
    signals |= 1UL << port->mp_SigBit;
}
static struct Message *GetMsg(struct MsgPort *port)
{
    native_gets++;
    struct Node *n = port->mp_MsgList.lh_Head;
    if (!n->ln_Succ) return NULL;
    Remove(n);
    return (struct Message *)n;
}
static struct Message *WaitPort(const struct MsgPort *port) { waits++; return NULL; }
static void Disable(void)
{
    lock_depth++;
    disables++;
    if (on_disable) detached_at_strip = !on_disable->IDCMPWindow->UserPort;
}
static void Enable(void) { lock_depth--; }
static void WaitTOF(void) { if (on_frame) { enqueue(on_frame); on_frame = NULL; } }
static ULONG SetSignal(ULONG bits, ULONG mask)
{
    ULONG old = signals;
    signals = (signals & ~mask) | (bits & mask);
    return old;
}
static struct Task *FindTask(const char *name) { return current; }
static APTR AllocVec(ULONG size, ULONG flags) { memset(&twin, 0, sizeof twin); return &twin; }
static void FreeVec(APTR ptr) {}
static struct MsgPort *CreateMsgPort(void) { return &user_port; }
static void DeleteMsgPort(const struct MsgPort *p) { deletes++; replies_at_delete = num_replied; }
static BOOL ModifyIDCMP(struct Window *w, ULONG flags)
{
    if (!flags)
    {
        deletes_before_modify = deletes;
        if (on_disable)
        {
            /* A native sender sees either the port or a detached window. */
            if (w->UserPort) enqueue(on_disable);
            else ReplyMsg(&on_disable->ExecMessage);
            on_disable = NULL;
        }
    }
    if (!flags && w->UserPort) { DeleteMsgPort(w->UserPort); w->UserPort = NULL; }
    w->IDCMPFlags = flags;
    return TRUE;
}
static void CloseWindow(struct Window *w)
{
    closes++;
    if (!w->UserPort) return;
    struct IntuiMessage *im;
    while ((im = (struct IntuiMessage *)GetMsg(w->UserPort)))
    {
        drains++;
        im->IDCMPWindow = NULL;
        im->Code = im->Qualifier = 0;
        ReplyMsg(&im->ExecMessage);
    }
    DeleteMsgPort(w->UserPort);
}
static struct DrawInfo *GetScreenDrawInfo(const struct Screen *s) { return NULL; }
static void FreeScreenDrawInfo(const struct Screen *s, const struct DrawInfo *d) {}
static int ends_at_filter;
static struct IntuiMessage *GT_FilterIMsg(struct IntuiMessage *im)
{
    filtered = im;
    ends_at_filter = gadget_ends;
    if (im == consumed) return NULL;
    replacement = *im;
    replacement.Code++;
    return &replacement;
}
static struct IntuiMessage *GT_GetIMsg(struct MsgPort *port)
{
    struct IntuiMessage *im;
    while ((im = (struct IntuiMessage *)GetMsg(port)))
    {
        struct IntuiMessage *result = GT_FilterIMsg(im);
        if (result) return result;
        ReplyMsg(&im->ExecMessage);
    }
    return NULL;
}
static void GT_ReplyIMsg(const struct IntuiMessage *im)
{
    if (im == &replacement) ReplyMsg(&filtered->ExecMessage);
}

static struct M68KTaskState *m68k_ts_find(struct M68KEmuContext *ctx, const struct Task *task) { return unregistered ? NULL : &ctx->state; }
static BOOL m68k_task_removed(const struct M68KEmuContext *ctx) { return ctx->removed; }
static BOOL m68k_chipset_irq_active_for(const struct M68KChipset *chip, const struct Task *task) { return chip->active; }
static BOOL m68k_chipset_wait_armed(const struct M68KEmuContext *ctx, const void *cpu) { return armed; }
static void m68k_delay_ticks(const struct M68KEmuContext *ctx, ULONG ticks) { WaitTOF(); }
static ULONG m68k_wait_sigs(struct M68KEmuContext *ctx, ULONG mask)
{
    waits++;
    WaitTOF();
    if (!(signals & mask)) ctx->faulted = TRUE;
    return SetSignal(0, mask) & mask;
}
static void m68k_gil_release(const struct M68KEmuContext *ctx) {}
static void m68k_gil_obtain(const struct M68KEmuContext *ctx) {}
static void m68k_window_flags_in(const struct M68KEmuContext *ctx) {}
static BOOL m68k_port_is_68k(const struct M68KEmuContext *ctx, ULONG mp) { return FALSE; }
static ULONG m68k_port_wait(const struct M68KEmuContext *ctx, ULONG mp) { return 0; }
static ULONG m68k_port_getmsg(const struct M68KEmuContext *ctx, ULONG mp) { return 0; }
static ULONG m68k_ioreq_of(const struct M68KEmuContext *ctx, APTR native) { return 0; }
static ULONG m68k_ioreq_getmsg(const struct M68KEmuContext *ctx, const struct Message *msg) { return 0; }
static ULONG m68k_msg_from_native(const struct M68KEmuContext *ctx, const struct Message *msg) { return 0; }
static ULONG m68k_wbstartup_in(const struct M68KEmuContext *ctx, const struct Message *msg) { return 0; }
static BOOL m68k_devices_detach_port(const struct M68KEmuContext *ctx, const struct MsgPort *port) { detaches++; return !busy; }
static BOOL msgport_is_embedded_proc_port(const struct M68KEmuContext *ctx, ULONG mp) { return FALSE; }
static BOOL strip_detach_window(const struct M68KEmuContext *ctx, const struct Window *w) { return TRUE; }
static void grow_forget(const struct M68KEmuContext *ctx, const struct Window *w) {}
static void requesters_close_window(const struct M68KEmuContext *ctx, ULONG mw) {}

/* Only the window entry and its port are needed here. */
static void window_userport_sync(struct M68KEmuContext *ctx, ULONG mw, struct Window *w);
static BOOL idcmp_linked(struct M68KEmuContext *ctx, UWORD slot, BOOL take);
static void idcmp_collected(struct M68KEmuContext *ctx, ULONG mi);
BOOL m68k_idcmp_delete(struct M68KEmuContext *ctx, struct MsgPort *port);
/* No window here has a console unit. */
static BOOL m68k_console_close_window(const struct M68KEmuContext *ctx, const void *window) { (void)ctx; (void)window; return TRUE; }
static void m68k_console_refresh(const struct M68KEmuContext *ctx) { (void)ctx; }
static ULONG setup_window_shadow(struct M68KEmuContext *ctx, struct Window *w)
{
    ULONG mw = M68KEmu_HeapAlloc(ctx, M68K_SIZEOF_WINDOW_SHADOW, MEMF_CLEAR);
    if (!mw || !shadow_register(ctx, mw, w, M68K_SHADOW_WINDOW)) return 0;
    window_userport_sync(ctx, mw, w);
    return mw;
}

#include "imsg_reply_port.inc"

static unsigned checks, failed;
#define CHECK(c, l) do { checks++; if (!(c)) { failed++; printf("FAIL %s\n", l); } } while (0)

static struct M68KEmuContext ctx;
static struct MsgPort intui_port;
static struct IntuiMessage msg_a, msg_b, msg_c, msg_d, msg_e, msg_f;

static void native_msg(struct IntuiMessage *m, struct MsgPort *reply)
{
    memset(m, 0, sizeof *m);
    m->ExecMessage.mn_Length = sizeof *m;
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

enum PortKind { COPIED, TWIN, OWNED, SYSTEM_REQUEST, CLASS_WINDOW };
static struct Window win[2];
static ULONG mw[2], mp;

static ULONG head(void) { return m68k_read32(&ctx, mp + 20); }
static BOOL empty(void)
{
    return head() == mp + 24 && !m68k_read32(&ctx, mp + 24) && m68k_read32(&ctx, mp + 28) == mp + 20;
}
static ULONG get(void) { regs_a[0] = mp; return thunk_exec_GetMsg(&ctx, NULL); }
static BOOL change(unsigned i, ULONG flags)
{
    regs_a[0] = mw[i]; regs_d[0] = flags;
    return thunk_intuition_ModifyIDCMP_p(&ctx, NULL);
}
static void close_window(unsigned i) { regs_a[0] = mw[i]; thunk_intuition_CloseWindow(&ctx, NULL); }

static void reset_ports(void)
{
    memset(&ctx, 0, sizeof ctx);
    memset(slot_used, 0, sizeof slot_used);
    memset(win, 0, sizeof win);
    memset(&user_port, 0, sizeof user_port);
    ctx.mem_size = sizeof ctx.mem;
    ctx.gil.owner = current = &owner;
    signals = waits = native_gets = num_replied = deletes = closes = replies_at_delete = 0;
    on_frame = consumed = filtered = NULL;
    on_disable = NULL;
    deletes_before_modify = 0;
    detached_at_strip = fail_conversion = FALSE;
    armed = busy = unregistered = FALSE;
    detaches = drains = disables = 0;
    user_port.mp_SigTask = current;
    user_port.mp_SigBit = 9;
    new_list(&user_port.mp_MsgList);
}

static void setup_port(enum PortKind kind)
{
    reset_ports();
    if (kind == TWIN)
    {
        mp = M68KEmu_HeapAlloc(&ctx, M68K_SIZEOF_MSGPORT, 0);
        ctx.mem[mp + 8] = NT_MSGPORT;
        ctx.mem[mp + 15] = 9;
        m68k_write32(&ctx, mp + 20, mp + 24);
        m68k_write32(&ctx, mp + 28, mp + 20);
    }
    else if (kind == OWNED)
        mp = m68k_msgport_own(&ctx, &user_port);
    for (unsigned i = 0; i < (kind == TWIN ? 2u : 1u); i++)
    {
        win[i].WindowPort = &intui_port;
        if (kind != TWIN && kind != OWNED) win[i].UserPort = &user_port;
        if (kind == SYSTEM_REQUEST) mw[i] = setup_window_shadow(&ctx, &win[i]);
        else if (kind == CLASS_WINDOW) mw[i] = m68k_window_shadow(&ctx, &win[i]);
        else mw[i] = program_window_shadow(&ctx, &win[i]);
        if (win[i].UserPort)
            mp = m68k_read32(&ctx, mw[i] + M68K_WIN_USERPORT);
        else
            m68k_write32(&ctx, mw[i] + M68K_WIN_USERPORT, mp);
        if (kind != SYSTEM_REQUEST && kind != CLASS_WINDOW)
            CHECK(change(i, IDCMP_MOUSEBUTTONS) && win[i].UserPort == shadow_lookup(&ctx, mp),
                  "ModifyIDCMP attaches the program port or keeps the copied port");
    }
    native_msg(&msg_a, &intui_port); msg_a.IDCMPWindow = &win[0];
    native_msg(&msg_b, &intui_port); msg_b.IDCMPWindow = &win[kind == TWIN];
    CHECK(empty(), "the program list starts empty");
}

static void check_shared_copy(void)
{
    for (int close = 0; close < 2; close++)
    {
        setup_port(COPIED);
        win[1].WindowPort = &intui_port;
        mw[1] = program_window_shadow(&ctx, &win[1]);
        m68k_write32(&ctx, mw[1] + M68K_WIN_USERPORT, mp);
        CHECK(change(1, IDCMP_MOUSEBUTTONS) && win[1].UserPort == win[0].UserPort &&
              !ctx.num_port_twins && !ctx.num_owned_ports, "both windows use Intuition's port");
        msg_b.IDCMPWindow = &win[1];
        enqueue(&msg_a);
        enqueue(&msg_b);
        if (close) close_window(0);
        else CHECK(change(0, 0), "disable the first window");
        CHECK(closes == close && !detaches && !deletes && !win[0].UserPort &&
              win[1].UserPort == &user_port && shadow_lookup(&ctx, mp) == &user_port &&
              !heap_is_free(mp) && replies_of(&msg_a) == 1 && !replies_of(&msg_b) &&
              user_port.mp_MsgList.lh_Head == &msg_b.ExecMessage.mn_Node,
              "only the first window's input is stripped and the shared copy survives");
        ULONG mi = get();
        CHECK(shadow_lookup(&ctx, mi) == &msg_b, "the survivor collects its queued input");
        reply_msg(mi);

        native_msg(&msg_c, &intui_port);
        msg_c.IDCMPWindow = &win[1];
        enqueue(&msg_c);
        thunk_gfx_WaitTOF_m(&ctx, NULL);
        mi = head();
        CHECK(shadow_lookup(&ctx, mi) == &msg_c && m68k_read32(&ctx, mi + M68K_IMSG_IDCMPWINDOW) == mw[1],
              "the survivor publishes new input on the original port");
        CHECK(get() == mi && empty(), "GetMsg collects the survivor's linked copy");
        reply_msg(mi);
        native_msg(&msg_d, &intui_port);
        msg_d.IDCMPWindow = &win[1];
        enqueue(&msg_d);
        close_window(1);
        CHECK(detaches == 1 && drains == 1 && deletes == 1 && !shadow_lookup(&ctx, mp) && heap_is_free(mp) &&
              replies_of(&msg_b) == 1 && replies_of(&msg_c) == 1 && replies_of(&msg_d) == 1,
              "only the last window drains and deletes the port and releases the copy");
    }
}

static void check_cleared_userport(void)
{
    for (int disable = 0; disable < 2; disable++)
    {
        setup_port(TWIN);
        enqueue(&msg_a);
        enqueue(&msg_b);
        ctx.forbid = TRUE;
        CHECK(empty() && twin.mp_MsgList.lh_TailPred == &msg_b.ExecMessage.mn_Node,
              "the program sees an empty list while the second window has native input");
        m68k_write32(&ctx, mw[1] + M68K_WIN_USERPORT, 0);
        if (disable) CHECK(change(1, 0), "disable the second window after clearing UserPort");
        ctx.forbid = FALSE;
        close_window(1);

        CHECK(closes == 1 && !deletes && win[0].UserPort == &twin &&
              shadow_lookup(&ctx, mp) == &twin && !heap_is_free(mp),
              "closing the second window preserves the shared program port");
        CHECK(empty() && replies_of(&msg_b) == 1 && !replies_of(&msg_a) &&
              twin.mp_MsgList.lh_Head == &msg_a.ExecMessage.mn_Node &&
              msg_a.ExecMessage.mn_Node.ln_Succ == (struct Node *)&twin.mp_MsgList.lh_Tail &&
              twin.mp_MsgList.lh_TailPred == &msg_a.ExecMessage.mn_Node,
              "only the first window's input remains queued after close");

        regs_a[0] = mp;
        ULONG mi = thunk_gadtools_GT_GetIMsg_t(&ctx, NULL);
        CHECK(mi && filtered == &msg_a && m68k_read32(&ctx, mi + M68K_IMSG_IDCMPWINDOW) == mw[0] &&
              IsListEmpty(&twin.mp_MsgList), "GadTools delivers the first window's pending input");
        regs_a[1] = mi;
        thunk_gadtools_GT_ReplyIMsg_t(&ctx, NULL);
        CHECK(replies_of(&msg_a) == 1 && replies_of(&msg_b) == 1, "each message is replied once");
    }
}

static void check_broken_queue(void)
{
    setup_port(TWIN);
    enqueue(&msg_b);
    enqueue(&msg_a);
    struct Node *first = &msg_b.ExecMessage.mn_Node;
    struct Node *last = &msg_a.ExecMessage.mn_Node;
    struct Node *tail = last->ln_Succ;
    last->ln_Succ = first;
    idcmp_strip(&twin, &win[0]);
    CHECK(!lock_depth && !num_replied && twin.mp_MsgList.lh_Head == first &&
          first->ln_Succ == last && last->ln_Succ == first,
          "strip stops before removing a matching node that closes a cycle");
    last->ln_Succ = NULL;
    idcmp_strip(&twin, &win[0]);
    CHECK(!lock_depth && !num_replied && first->ln_Succ == last && !last->ln_Succ,
          "strip stops at a missing successor");
    last->ln_Succ = tail;
    first->ln_Pred = NULL;
    idcmp_strip(&twin, &win[0]);
    CHECK(!lock_depth && !num_replied && first->ln_Succ == last && !first->ln_Pred,
          "a broken head predecessor stops the walk before the matching node");
    first->ln_Pred = (struct Node *)&twin.mp_MsgList.lh_Head;
    idcmp_strip(&twin, &win[0]);
    CHECK(replies_of(&msg_a) == 1 && GetMsg(&twin) == &msg_b.ExecMessage && !lock_depth,
          "repairing the links lets the same strip reach the matching node");
}

static void check_port_release(void)
{
    setup_port(COPIED);
    ULONG stale = M68KEmu_HeapAlloc(&ctx, M68K_SIZEOF_MSGPORT, 0);
    shadow_register(&ctx, stale, &user_port, 4);
    close_window(0);
    CHECK(deletes == 1 && !shadow_lookup(&ctx, mp) && heap_is_free(mp) &&
          shadow_lookup(&ctx, stale) == &user_port && !heap_is_free(stale),
          "private close drops its own copy even with a later stale entry");

    setup_port(COPIED);
    msg_a.Class = IDCMP_REQVERIFY;
    msg_a.Code = msg_a.Qualifier = 1;
    enqueue(&msg_a);
    on_disable = &msg_b;
    CHECK(change(0, 0) && detached_at_strip && deletes_before_modify == 1 &&
          deletes == 1 && replies_at_delete == 1 && replies_of(&msg_a) == 1 &&
          !msg_a.IDCMPWindow && !msg_a.Code && !msg_a.Qualifier &&
          replies_of(&msg_b) == 1 && IsListEmpty(&user_port.mp_MsgList) &&
          !shadow_lookup(&ctx, mp) && !win[0].UserPort,
          "private disable detaches before stripping and deletes before native disable");

    setup_port(CLASS_WINDOW);
    CHECK(change(0, 0) && !deletes_before_modify && deletes == 1 && !disables,
          "native disable still deletes an unmarked window's port");

    setup_port(TWIN);
    native_msg(&msg_c, &intui_port);
    msg_c.IDCMPWindow = &win[0];
    enqueue(&msg_a); enqueue(&msg_b); enqueue(&msg_c);
    CHECK(change(0, 0) && !deletes && !detaches && num_replied == 2 &&
          replied_msgs[0] == &msg_a.ExecMessage && replied_msgs[1] == &msg_c.ExecMessage &&
          GetMsg(&twin) == &msg_b.ExecMessage && IsListEmpty(&twin.mp_MsgList),
          "strip preserves another window's message and replies in queue order");

    setup_port(OWNED);
    enqueue(&msg_a);
    close_window(0);
    CHECK(!deletes && !detaches && replies_of(&msg_a) == 1 && shadow_lookup(&ctx, mp) == &user_port,
          "closing a window keeps a program-created port alive");
}

/* A program can write another address over a UserPort it shares with
   nobody. The native port is still the program's. */
static void check_replaced_port(void)
{
    setup_port(TWIN);
    close_window(1);
    enqueue(&msg_a);
    m68k_write32(&ctx, mw[0] + M68K_WIN_USERPORT, M68KEmu_HeapAlloc(&ctx, M68K_SIZEOF_MSGPORT, 0));
    close_window(0);
    CHECK(closes == 2 && !deletes && !detaches && !drains && replies_of(&msg_a) == 1 &&
          shadow_lookup(&ctx, mp) == &twin && IsListEmpty(&twin.mp_MsgList),
          "closing after replacing UserPort leaves the program's port alive");
}

static void check_native_readers(void)
{
    setup_port(SYSTEM_REQUEST);
    msg_a.Class = IDCMP_GADGETUP;
    enqueue(&msg_a);
    thunk_gfx_WaitTOF_m(&ctx, NULL);
    CHECK(empty() && sysreqhandler_getmsg(&win[0], FALSE) == &msg_a && !waits,
          "SysReqHandler still reads the first gadget event without waiting");
    ReplyMsg(&msg_a.ExecMessage);
    enqueue(&msg_b);
    thunk_gfx_WaitTOF_m(&ctx, NULL);
    CloseWindow(&win[0]); /* native drain during FreeSysRequest */
    CHECK(empty() && drains == 1 && replies_of(&msg_b) == 1,
          "a second event is still on the native port at requester teardown");

    setup_port(CLASS_WINDOW);
    enqueue(&msg_a);
    thunk_gfx_WaitTOF_m(&ctx, NULL);
    CHECK(empty() && GetMsg(win[0].UserPort) == &msg_a.ExecMessage,
          "the native GetMsg in WM_HANDLEINPUT sees the first event");
    ReplyMsg(&msg_a.ExecMessage);

    setup_port(CLASS_WINDOW);
    mw[0] = program_window_shadow(&ctx, &win[0]);
    mp = m68k_read32(&ctx, mw[0] + M68K_WIN_USERPORT);
    enqueue(&msg_a);
    thunk_gfx_WaitTOF_m(&ctx, NULL);
    CHECK(shadow_lookup(&ctx, head()) == &msg_a && m68k_read32(&ctx, head() + 44) == mw[0],
          "a reused class address publishes for the new window");
    reply_msg(get());

    setup_port(COPIED);
    win[1].UserPort = win[0].UserPort;
    win[1].WindowPort = &intui_port;
    mw[1] = m68k_window_shadow(&ctx, &win[1]);
    enqueue(&msg_a);
    thunk_dos_Delay(&ctx, NULL);
    CHECK(empty() && GetMsg(win[1].UserPort) == &msg_a.ExecMessage,
          "a native class sharing the program port keeps the entire queue");
    ReplyMsg(&msg_a.ExecMessage);
}

static void check_verify(void)
{
    const ULONG classes[] = { IDCMP_MENUVERIFY, IDCMP_SIZEVERIFY, IDCMP_REQVERIFY };
    for (unsigned i = 0; i < sizeof classes / sizeof classes[0]; i++)
    {
        setup_port(COPIED);
        msg_a.Class = classes[i];
        enqueue(&msg_a); enqueue(&msg_b);
        thunk_gfx_WaitTOF_m(&ctx, NULL);
        CHECK(empty() && !num_replied && user_port.mp_MsgList.lh_Head == &msg_a.ExecMessage.mn_Node,
              "verification stays native and blocks publication of later input");
        ULONG mi = get();
        CHECK(shadow_lookup(&ctx, mi) == &msg_a && !num_replied, "GetMsg takes the verify request first");
        m68k_write16(&ctx, mi + 24, 7);
        reply_msg(mi);
        CHECK(replies_of(&msg_a) == 1 && (i || msg_a.Code == 7), "ordinary verification reply and menu writeback");
        reply_msg(get());
    }

    setup_port(COPIED);
    msg_b.Class = IDCMP_MENUVERIFY;
    enqueue(&msg_a); enqueue(&msg_b);
    thunk_gfx_WaitTOF_m(&ctx, NULL);
    close_window(0);
    CHECK(empty() && drains == 2 && replies_of(&msg_a) == 1 && replies_of(&msg_b) == 1,
          "private close returns the published head and leaves verification for Intuition's drain");

    for (int path = 0; path < 4; path++)
    {
        setup_port(path == 0 ? COPIED : path == 1 ? TWIN : OWNED);
        msg_a.Class = IDCMP_REQVERIFY;
        msg_a.Code = msg_a.Qualifier = 1;
        enqueue(&msg_a);
        thunk_gfx_WaitTOF_m(&ctx, NULL);
        CHECK(empty() && !num_replied, "verification stays pending until teardown");
        if (path == 0) CHECK(change(0, 0), "disable with a pending verify");
        if (path == 1) { regs_a[1] = mp; thunk_exec_FreeVec(&ctx, NULL); }
        if (path == 2) m68k_msgport_destroy(&ctx, mp);
        if (path == 3) close_window(0);
        CHECK(replies_of(&msg_a) == 1 && !msg_a.IDCMPWindow && !msg_a.Code && !msg_a.Qualifier,
              "discarded verification cannot start an action on the window");
    }
}

static void check_poll(enum PortKind kind)
{
    setup_port(kind);
    on_frame = &msg_a;
    thunk_gfx_WaitTOF_m(&ctx, NULL);
    ULONG mi = head();
    CHECK(mi != mp + 24 && shadow_lookup(&ctx, mi) == &msg_a && ctx.mem[mi + 8] == NT_MESSAGE &&
          m68k_read32(&ctx, mi + 44) == mw[0] && m68k_read32(&ctx, mi) == mp + 24 &&
          m68k_read32(&ctx, mi + 4) == mp + 20 && m68k_read32(&ctx, mp + 28) == mi &&
          m68k_read16(&ctx, mi + 18) == L_IMSG.m68k_size,
          "WaitTOF links the arriving mouse message between the two sentinels");
    CHECK(IsListEmpty(&win[0].UserPort->mp_MsgList) && signals == (1UL << 9),
          "the native head moved and its signal remains set");
    regs_a[0] = mp;
    CHECK(thunk_exec_WaitPort(&ctx, NULL) == mi && !waits && head() == mi,
          "WaitPort returns the published head without sleeping or removing it");
    CHECK(get() == mi && empty() && !get(), "GetMsg returns that address once and repairs both list ends");
    reply_msg(mi);
    CHECK(num_replied == 1 && replies_of(&msg_a) == 1 && !shadow_lookup(&ctx, mi),
          "ReplyMsg reaches the original once and drops its mapping");
}

static void check_linked_copy(void)
{
    for (int release = 0; release < 2; release++)
    {
        setup_port(COPIED);
        enqueue(&msg_a);
        thunk_gfx_WaitTOF_m(&ctx, NULL);
        ULONG mi = head();
        regs_a[0] = mp;
        CHECK(thunk_exec_WaitPort(&ctx, NULL) == mi && !waits && head() == mi,
              "WaitPort returns a linked copy without taking it");
        if (release)
        {
            regs_a[1] = mi;
            regs_d[0] = L_IMSG.m68k_size;
            thunk_exec_FreeMem(&ctx, NULL);
        }
        else
            reply_msg(mi);
        CHECK(empty() && replies_of(&msg_a) == 1 && !shadow_lookup(&ctx, mi) && heap_is_free(mi),
              "FreeMem and ReplyMsg unlink before releasing a linked copy");
    }
}

/* What Intuition did for a published message is copied back when the
   program has it, before the reply that lets it free the gadgets. */
static void check_collected(void)
{
    for (int path = 0; path < 5; path++)
    {
        setup_port(COPIED);
        msg_a.Class = IDCMP_GADGETUP;
        enqueue(&msg_a);
        gadget_ends = 0;
        gadget_end = NULL;
        thunk_gfx_WaitTOF_m(&ctx, NULL);
        ULONG mi = head();
        CHECK(shadow_lookup(&ctx, mi) == &msg_a && !gadget_ends, "publication leaves the requester alone");
        regs_a[1] = mi;
        if (path == 0)
            CHECK(get() == mi && gadget_ends == 1, "GetMsg copies the state back");
        else if (path == 1)
            thunk_exec_Remove_m(&ctx, NULL);
        CHECK(!num_replied, "the message is the program's until its reply");
        regs_a[1] = mi;
        regs_d[0] = L_IMSG.m68k_size;
        if (path < 3)
            reply_msg(mi);
        else if (path == 3)
            thunk_exec_FreeMem(&ctx, NULL);
        else
            thunk_gadtools_GT_ReplyIMsg_t(&ctx, NULL);
        CHECK(gadget_ends == 1 && gadget_end == &msg_a && !replies_at_end &&
              replies_of(&msg_a) == 1 && !shadow_lookup(&ctx, mi) && heap_is_free(mi),
              "the state is copied back once, before the reply");
    }

    setup_port(COPIED);
    msg_a.Class = IDCMP_GADGETUP;
    enqueue(&msg_a);
    gadget_ends = 0;
    thunk_gfx_WaitTOF_m(&ctx, NULL);
    regs_a[0] = mp;
    ULONG mi = thunk_gadtools_GT_GetIMsg_t(&ctx, NULL);
    CHECK(shadow_lookup(&ctx, mi) == &replacement && !ends_at_filter && gadget_ends == 1 &&
          gadget_end == &replacement, "the requester stays until GadTools has read the message's gadget");
    regs_a[1] = mi;
    thunk_gadtools_GT_ReplyIMsg_t(&ctx, NULL);
    CHECK(gadget_ends == 1 && replies_of(&msg_a) == 1, "GadTools gets its own reply");
}

static void check_order(void)
{
    setup_port(TWIN);
    CHECK(win[0].UserPort == &twin && win[1].UserPort == &twin && ctx.num_port_twins == 1,
          "two windows use one native twin");
    enqueue(&msg_b); enqueue(&msg_a);
    thunk_gfx_WaitTOF_m(&ctx, NULL);
    ULONG first = head();
    thunk_gfx_WaitTOF_m(&ctx, NULL);
    CHECK(head() == first && shadow_lookup(&ctx, first) == &msg_b && m68k_read32(&ctx, first + 44) == mw[1] &&
          twin.mp_MsgList.lh_Head == &msg_a.ExecMessage.mn_Node, "the second window's earlier message stays first");
    CHECK(get() == first && !native_gets, "the published head precedes the remaining native queue");
    ULONG second = get();
    CHECK(shadow_lookup(&ctx, second) == &msg_a && !get(), "the next native message follows once");
    reply_msg(first); reply_msg(second);
    CHECK(replies_of(&msg_a) == 1 && replies_of(&msg_b) == 1, "both original messages replied once");

    setup_port(COPIED);
    enqueue(&msg_a); enqueue(&msg_b);
    first = get(); second = get();
    CHECK(shadow_lookup(&ctx, first) == &msg_a && shadow_lookup(&ctx, second) == &msg_b &&
          native_gets == 2 && empty() && !get(), "GetMsg alone still takes the native queue directly in order");
    reply_msg(first); reply_msg(second);
    CHECK(num_replied == 2 && replies_of(&msg_a) == 1 && replies_of(&msg_b) == 1, "ordinary replies unchanged");
}

static void check_twin_restart(void)
{
    struct MsgPort survivor = { 0 };
    setup_port(TWIN);
    ULONG keep = M68KEmu_HeapAlloc(&ctx, M68K_SIZEOF_MSGPORT, 0);
    ULONG second = mp + 64;  /* another port in the same heap slot */
    survivor.mp_SigTask = &owner;
    enqueue(&msg_a);
    thunk_gfx_WaitTOF_m(&ctx, NULL);
    ULONG mi = head();
    CHECK(shadow_lookup(&ctx, mi) == &msg_a, "the first twin holds a linked copy");

    /* Put both twins after the copy. Dropping the copy moves the last
       twin behind the cursor, past a survivor already counted. */
    shadow_remove(&ctx, mp);
    shadow_register(&ctx, keep, &survivor, SHADOW_PORT_TWIN);
    ctx.num_port_twins++;
    shadow_register(&ctx, mp, &twin, SHADOW_PORT_TWIN);
    shadow_register(&ctx, second, &user_port, SHADOW_PORT_TWIN);
    ctx.num_port_twins++;
    M68KEmu_HeapFree(&ctx, mp, SLOT_SIZE);
    CHECK(!shadow_lookup(&ctx, mp) && !shadow_lookup(&ctx, second) &&
          twin.mp_Flags == PA_IGNORE && user_port.mp_Flags == PA_IGNORE &&
          !twin.mp_SigTask && !user_port.mp_SigTask,
          "the restarted walk disarms both twins in the released slot");
    CHECK(ctx.num_port_twins == 1 && shadow_lookup(&ctx, keep) == &survivor &&
          survivor.mp_SigTask == &owner && replies_of(&msg_a) == 1 &&
          !shadow_lookup(&ctx, mi) && heap_is_free(mi),
          "the restart counts the survivor once and retires the linked copy once");
}

static void check_teardown(void)
{
    for (int clear = 0; clear < 2; clear++)
    {
        setup_port(TWIN);
        enqueue(&msg_a);
        thunk_gfx_WaitTOF_m(&ctx, NULL);
        ULONG old_head = head();
        ULONG replacement_port = clear ? 0 : m68k_msgport_own(&ctx, &user_port);
        m68k_write32(&ctx, mw[0] + M68K_WIN_USERPORT, replacement_port);
        CHECK(change(0, IDCMP_MOUSEBUTTONS) && win[0].UserPort == (clear ? NULL : &user_port),
              "the window has left the original port");
        close_window(0);
        CHECK(empty() && !shadow_lookup(&ctx, old_head) && replies_of(&msg_a) == 1 && !deletes,
              "close retires the window's publication on its previous port");
    }

    for (int close = 0; close < 2; close++)
    {
        setup_port(COPIED);
        enqueue(&msg_a);
        thunk_gfx_WaitTOF_m(&ctx, NULL);
        ULONG mi = head();
        CHECK(change(0, IDCMP_MENUVERIFY) && head() == mi, "a nonzero mask preserves the head");
        busy = TRUE;
        if (close) close_window(0); else CHECK(!change(0, 0), "busy disable is refused");
        CHECK(!closes && !deletes && !num_replied && head() == mi && shadow_lookup(&ctx, mi) == &msg_a,
              "device refusal leaves the publication intact");
        busy = FALSE;
        if (close) close_window(0); else CHECK(change(0, 0), "disable succeeds after device release");
        CHECK(closes == close && deletes == 1 && replies_at_delete == 1 && replies_of(&msg_a) == 1 &&
              !shadow_lookup(&ctx, mi) && !shadow_lookup(&ctx, mp) && empty(),
              "close or disable unlinks and replies before the private port is deleted");
    }

    /* A store to the window copy alone has not replaced the native port. */
    setup_port(COPIED);
    enqueue(&msg_a);
    thunk_gfx_WaitTOF_m(&ctx, NULL);
    ULONG other = M68KEmu_HeapAlloc(&ctx, M68K_SIZEOF_MSGPORT, 0);
    BOOL own;
    CHECK(!m68k_port_twin(&ctx, ctx.mem_size - 2, &own) && !own && !ctx.num_port_twins &&
          !shadow_lookup(&ctx, ctx.mem_size - 2), "a truncated program port gets no twin");
    CHECK(m68k_port_twin(&ctx, other, &own) == &twin, "separate program port");
    m68k_write32(&ctx, mw[0] + M68K_WIN_USERPORT, other);
    close_window(0);
    CHECK(detaches == 1 && deletes == 1 && drains == 1 && !shadow_lookup(&ctx, mp) &&
          shadow_lookup(&ctx, other) == &twin, "close drains the actual private port and preserves the unrelated twin");

    setup_port(TWIN);
    enqueue(&msg_b); enqueue(&msg_a);
    thunk_gfx_WaitTOF_m(&ctx, NULL);
    ULONG mi = head();
    busy = TRUE;
    CHECK(change(0, 0) && !detaches && !deletes && head() == mi && !replies_of(&msg_b) && replies_of(&msg_a) == 1,
          "disabling one window strips its queued message and preserves the other window's head");
    close_window(1);
    CHECK(empty() && !detaches && !deletes && replies_of(&msg_b) == 1 && shadow_lookup(&ctx, mp) == &twin,
          "closing the second window retires its head and leaves the program port alive");

    setup_port(TWIN);
    enqueue(&msg_a); enqueue(&msg_b);
    thunk_gfx_WaitTOF_m(&ctx, NULL);
    ctx.forbid = TRUE;
    mi = head();
    regs_a[1] = mi;
    thunk_exec_Remove_m(&ctx, NULL);
    reply_msg(mi);
    m68k_write32(&ctx, mw[0] + M68K_WIN_USERPORT, 0);
    CHECK(change(0, 0) && empty() && !deletes, "strip, reply and clear UserPort under Forbid");
    ctx.forbid = FALSE;
    close_window(0);
    CHECK(replies_of(&msg_a) == 1 && !replies_of(&msg_b) && shadow_lookup(&ctx, mp) == &twin,
          "safe close leaves the other window attached without replying twice");
    thunk_gfx_WaitTOF_m(&ctx, NULL);
    mi = head();
    CHECK(shadow_lookup(&ctx, mi) == &msg_b, "the surviving window publishes again");
    regs_a[1] = mp;
    thunk_exec_FreeVec(&ctx, NULL);
    CHECK(empty() && !ctx.num_port_twins && !shadow_lookup(&ctx, mp) && !shadow_lookup(&ctx, mi) &&
          !win[1].UserPort && replies_of(&msg_b) == 1 && twin.mp_Flags == PA_IGNORE,
          "freeing the twin's storage unlinks and replies before reuse");

    setup_port(OWNED);
    enqueue(&msg_a);
    thunk_gfx_WaitTOF_m(&ctx, NULL);
    mi = head();
    busy = TRUE;
    m68k_msgport_destroy(&ctx, mp);
    CHECK(!num_replied && shadow_lookup(&ctx, mi) == &msg_a, "refused DeleteMsgPort keeps the head");
    busy = FALSE;
    m68k_msgport_destroy(&ctx, mp);
    CHECK(deletes == 1 && replies_at_delete == 1 && empty() && !win[0].UserPort &&
          !shadow_lookup(&ctx, mi) && !shadow_lookup(&ctx, mp), "owned port deletion retires its publication");
}

static void check_yields(void)
{
    setup_port(TWIN);
    enqueue(&msg_a);
    ctx.forbid = TRUE;
    thunk_gfx_WaitTOF_m(&ctx, NULL);
    regs_d[0] = regs_d[1] = 0;
    CHECK(thunk_exec_SetSignal(&ctx, NULL) == (1UL << 9) && empty(), "SetSignal under Forbid only reads signals");
    ctx.forbid = FALSE;
    current = ctx.gil.owner = &other_task;
    thunk_gfx_WaitTOF_m(&ctx, NULL);
    CHECK(empty(), "another task cannot publish");
    current = ctx.gil.owner = &owner;
    ctx.chipset.active = TRUE;
    thunk_gfx_WaitTOF_m(&ctx, NULL);
    ctx.chipset.active = FALSE;
    CHECK(empty(), "no publication from a chipset interrupt");
    msg_a.ExecMessage.mn_ReplyPort = &user_port;
    thunk_gfx_WaitTOF_m(&ctx, NULL);
    CHECK(empty() && twin.mp_MsgList.lh_Head == &msg_a.ExecMessage.mn_Node, "a foreign head stays native");
    msg_a.ExecMessage.mn_ReplyPort = &intui_port;
    CHECK(thunk_exec_SetSignal(&ctx, NULL) == (1UL << 9) && empty(),
          "SetSignal leaves the queued event native");
    thunk_gfx_WaitTOF_m(&ctx, NULL);
    ULONG mi = head();
    m68k_write32(&ctx, mp + 20, mp + 24);
    m68k_write32(&ctx, mp + 28, mp + 20);
    enqueue(&msg_b);
    ULONG next = get();
    CHECK(shadow_lookup(&ctx, next) == &msg_b, "inline removal transfers the first message to the program");
    reply_msg(mi); reply_msg(next);
    CHECK(replies_of(&msg_a) == 1 && replies_of(&msg_b) == 1, "inline removal and ordinary take each reply once");

    static IPTR (*const yield[])(struct M68KEmuContext *, void *) = {
        thunk_dos_Delay, thunk_dos_Delay_m, thunk_gfx_WaitTOF_m,
        thunk_exec_Wait_m, thunk_exec_WaitPort
    };
    for (unsigned i = 0; i < sizeof yield / sizeof yield[0]; i++)
    {
        setup_port(COPIED);
        armed = TRUE;
        on_frame = &msg_a;
        regs_a[0] = mp; regs_d[0] = 1UL << 9; regs_d[1] = 1;
        IPTR result = yield[i](&ctx, NULL);
        if (yield[i] == thunk_exec_Wait_m)
            CHECK(result == (1UL << 9) && !signals && empty(), "Wait returns its bits without publishing");
        else if (yield[i] == thunk_exec_WaitPort)
            CHECK(result == mp && waits == 1 && empty(), "WaitPort wakes without publishing");
        else
            CHECK(shadow_lookup(&ctx, head()) == &msg_a, "WaitTOF and Delay publish the arriving event");
        reply_msg(get());
    }
}

static void check_gadget_state(void)
{
    struct Gadget gadget = { .Flags = GFLG_SELECTED };
    setup_port(COPIED);
    ended[0] = M68KEmu_HeapAlloc(&ctx, 32, 0);
    shadow_register(&ctx, ended[0], &ended[0], SHADOW_CLASSIC_REQUESTER);
    ctx.num_requesters = 1;
    const ULONG mg = M68KEmu_HeapAlloc(&ctx, M68K_SIZEOF_GADGET, 0);
    m68k_write16(&ctx, mg + M68K_GAD_FLAGS, GFLG_DISABLED);
    ctx.gadmap[0].native = &gadget;
    ctx.gadmap[0].m68k = mg;
    ctx.num_gadmap = 1;
    string_syncs = 0;
    enqueue(&msg_a);
    thunk_gfx_WaitTOF_m(&ctx, NULL);
    ULONG mi = head();
    CHECK(shadow_lookup(&ctx, mi) == &msg_a && !string_syncs && ctx.num_requesters == 1 &&
          m68k_read16(&ctx, mg + M68K_GAD_FLAGS) == GFLG_DISABLED,
          "publication leaves the program's gadgets and requesters alone");
    CHECK(get() == mi && string_syncs == 1 && !ctx.num_requesters &&
          m68k_read16(&ctx, mg + M68K_GAD_FLAGS) == GFLG_SELECTED && shadow_lookup(&ctx, mi) == &msg_a,
          "GetMsg copies the gadget and string state back");
    ctx.num_gadmap = 0;
    reply_msg(mi);
    CHECK(string_syncs == 1 && replies_of(&msg_a) == 1, "the reply does not copy it again");
}

static void check_retry(void)
{
    setup_port(TWIN);
    enqueue(&msg_a); enqueue(&msg_b);
    UWORD used = ctx.num_shadows;
    ctx.num_shadows = M68KEMU_MAX_SHADOWS;
    thunk_gfx_WaitTOF_m(&ctx, NULL);
    CHECK(empty() && !num_replied && twin.mp_MsgList.lh_Head == &msg_a.ExecMessage.mn_Node &&
          msg_a.ExecMessage.mn_Node.ln_Succ == &msg_b.ExecMessage.mn_Node,
          "a full shadow table restores the same native head ahead of its successor");
    ctx.num_shadows = M68KEMU_MAX_SHADOWS - 1;
    thunk_gfx_WaitTOF_m(&ctx, NULL);
    CHECK(empty() && !num_replied && twin.mp_MsgList.lh_Head == &msg_a.ExecMessage.mn_Node,
          "a table with room for only one entry publishes nothing without a reply port");
    ctx.num_shadows = used;
    thunk_gfx_WaitTOF_m(&ctx, NULL);
    reply_msg(head());
    CHECK(empty() && replies_of(&msg_a) == 1, "direct reply unlinks the retried head");
    thunk_gfx_WaitTOF_m(&ctx, NULL);
    regs_a[1] = head();
    thunk_exec_FreeVec(&ctx, NULL);
    CHECK(empty() && replies_of(&msg_b) == 1 && !get(), "freeing a linked copy restores both sentinels");

    setup_port(TWIN);
    enqueue(&msg_a);
    ctx.num_shadows = M68KEMU_MAX_SHADOWS - 1;
    thunk_gfx_WaitTOF_m(&ctx, NULL);
    CHECK(empty() && ctx.num_shadows == M68KEMU_MAX_SHADOWS - 1,
          "a failed publication gives the entry of a new reply port back");
    ULONG mi = get();
    CHECK(mi && shadow_lookup(&ctx, mi) == &msg_a && !num_replied, "GetMsg still converts the message");
    reply_msg(mi);
    CHECK(replies_of(&msg_a) == 1, "the message is replied");
}

static void check_filter(void)
{
    setup_port(COPIED);
    enqueue(&msg_a);
    thunk_gfx_WaitTOF_m(&ctx, NULL);
    ULONG linked = head();
    regs_a[1] = linked;
    thunk_gadtools_GT_ReplyIMsg_t(&ctx, NULL);
    CHECK(empty() && replies_of(&msg_a) == 1 && !shadow_lookup(&ctx, linked),
          "a direct GadTools reply unlinks the raw head and replies through Exec");

    for (int published = 0; published < 2; published++)
    {
        setup_port(COPIED);
        enqueue(&msg_a);
        if (published) thunk_gfx_WaitTOF_m(&ctx, NULL);
        CHECK(empty() == !published, "conversion failure starts on the selected queue");
        fail_conversion = TRUE;
        regs_a[0] = mp;
        CHECK(!thunk_gadtools_GT_GetIMsg_t(&ctx, NULL) && empty() &&
              filtered == &msg_a && num_replied == 1 && replies_of(&msg_a) == 1,
              "a failed copy of the filtered message replies the original");
    }

    setup_port(COPIED);
    enqueue(&msg_a); enqueue(&msg_b);
    thunk_gfx_WaitTOF_m(&ctx, NULL);
    regs_a[0] = mp;
    ULONG mi = thunk_gadtools_GT_GetIMsg_t(&ctx, NULL);
    CHECK(filtered == &msg_a && shadow_lookup(&ctx, mi) == &replacement &&
          m68k_read16(&ctx, mi + 24) == 1 && empty() && native_gets == 1,
          "GadTools filters the published head and hands back its replacement first");
    regs_a[1] = mi;
    thunk_gadtools_GT_ReplyIMsg_t(&ctx, NULL);
    CHECK(replies_of(&msg_a) == 1 && !replies_of(&msg_b), "GadTools replies the replacement's original");
    reply_msg(get());

    setup_port(COPIED);
    consumed = &msg_a;
    enqueue(&msg_a); enqueue(&msg_b);
    thunk_gfx_WaitTOF_m(&ctx, NULL);
    regs_a[0] = mp;
    mi = thunk_gadtools_GT_GetIMsg_t(&ctx, NULL);
    CHECK(replies_of(&msg_a) == 1 && filtered == &msg_b && shadow_lookup(&ctx, mi) == &replacement,
          "GadTools replies a consumed head and continues with the next native message");
    regs_a[1] = mi;
    thunk_gadtools_GT_ReplyIMsg_t(&ctx, NULL);
    CHECK(num_replied == 2 && replies_of(&msg_b) == 1, "filter loop leaves neither original outstanding");
}

/* A class window whose port a program window uses too. */
static void check_class_detach(void)
{
    struct MsgPort *released, *kept;
    setup_port(COPIED);
    win[1].WindowPort = &intui_port;
    win[1].UserPort = &user_port;
    mw[1] = m68k_window_shadow(&ctx, &win[1]);
    msg_b.IDCMPWindow = &win[1];
    enqueue(&msg_a); enqueue(&msg_b);
    CHECK(m68k_window_detach(&ctx, &win[1], FALSE, &released, &kept) && !kept && !released &&
          win[1].UserPort == &user_port && !num_replied, "a program dispatcher is still to run");
    CHECK(m68k_window_detach(&ctx, &win[1], TRUE, &released, &kept) && kept == &user_port && !released &&
          !win[1].UserPort && !detaches && num_replied == 1 && replies_of(&msg_b) == 1 &&
          user_port.mp_MsgList.lh_Head == &msg_a.ExecMessage.mn_Node,
          "the class window leaves the port with only its own input");
    win[0].UserPort = NULL;
    win[1].UserPort = &user_port;
    CHECK(m68k_window_detach(&ctx, &win[1], TRUE, &released, &kept) && !kept && released == &user_port &&
          win[1].UserPort == &user_port && detaches == 1, "a port of its own goes with the window");
}

static void check_guards(void)
{
    setup_port(TWIN);
    thunk_gfx_WaitTOF_m(&ctx, NULL);
    CHECK(!disables, "empty queues take no port lock");
    enqueue(&msg_a);
    ctx.gil.owner = &other_task;
    thunk_gfx_WaitTOF_m(&ctx, NULL);
    ctx.gil.owner = current;
    unregistered = TRUE;
    thunk_gfx_WaitTOF_m(&ctx, NULL);
    unregistered = FALSE;
    ctx.disable = TRUE;
    thunk_gfx_WaitTOF_m(&ctx, NULL);
    ctx.disable = FALSE;
    ctx.state.cause_depth = 1;
    thunk_gfx_WaitTOF_m(&ctx, NULL);
    ctx.state.cause_depth = 0;
    ctx.removed = TRUE;
    thunk_gfx_WaitTOF_m(&ctx, NULL);
    ctx.removed = FALSE;
    ctx.faulted = TRUE;
    thunk_gfx_WaitTOF_m(&ctx, NULL);
    ctx.faulted = FALSE;
    CHECK(empty() && !num_replied, "disabled, interrupt, removed and faulted calls leave input native");
    ULONG node = M68KEmu_HeapAlloc(&ctx, 20, 0);
    ml_addtail(&ctx, mp + 20, node);
    thunk_gfx_WaitTOF_m(&ctx, NULL);
    CHECK(head() == node && m68k_read32(&ctx, mp + 28) == node &&
          twin.mp_MsgList.lh_Head == &msg_a.ExecMessage.mn_Node, "a program node prevents publication");
    ml_remove(&ctx, node);
    m68k_write32(&ctx, mp + 28, 0);
    thunk_gfx_WaitTOF_m(&ctx, NULL);
    CHECK(head() == mp + 24 && !m68k_read32(&ctx, mp + 28), "an invalid tail predecessor is left alone");
    m68k_write32(&ctx, mp + 28, mp + 20);
    thunk_gfx_WaitTOF_m(&ctx, NULL);
    m68k_write32(&ctx, mw[0] + M68K_WIN_USERPORT, 0);
    close_window(0);
    CHECK(empty() && replies_of(&msg_a) == 1 && !deletes, "a cleared UserPort still retires an unstripped head");

    setup_port(COPIED);
    enqueue(&msg_a); enqueue(&msg_b);
    thunk_gfx_WaitTOF_m(&ctx, NULL);
    ULONG published = head();
    node = M68KEmu_HeapAlloc(&ctx, 20, 0);
    ml_addhead(&ctx, mp + 20, node);
    regs_a[0] = mp;
    CHECK(thunk_exec_WaitPort(&ctx, NULL) == published && !waits && get() == published && head() == node &&
          m68k_read32(&ctx, node) == mp + 24, "a prepended program node survives collection of the published copy");
    reply_msg(published);
    ml_remove(&ctx, node);
    reply_msg(get());

    setup_port(OWNED);
    ULONG alias = M68KEmu_HeapAlloc(&ctx, M68K_SIZEOF_MSGPORT, 0);
    shadow_register(&ctx, alias, &user_port, L_PORT.shadow_type);
    enqueue(&msg_a); enqueue(&msg_b);
    thunk_gfx_WaitTOF_m(&ctx, NULL);
    ULONG mi = head();
    regs_a[0] = alias;
    CHECK(thunk_exec_GetMsg(&ctx, NULL) == mi && empty(), "an alias collects the same head first");
    reply_msg(mi);
    thunk_gfx_WaitTOF_m(&ctx, NULL);
    m68k_msgport_destroy(&ctx, alias);
    CHECK(empty() && !shadow_lookup(&ctx, mp) && !shadow_lookup(&ctx, alias) &&
          replies_of(&msg_a) == 1 && replies_of(&msg_b) == 1, "deleting via an alias clears the original list");
}

static void check_notify(void)
{
    struct NotifyMessage nm = { .nm_ExecMessage.mn_Length = sizeof nm, .nm_Class = NOTIFY_CLASS,
                                .nm_Code = NOTIFY_CODE, .nm_NReq = &nm };
    reset_ports();
    ctx.notify[0].nr = &nm;
    ctx.notify[0].m68k = 0x1234;
    ctx.num_notify = 1;
    ULONG mi = notifymsg_to_m68k(&ctx, &nm);
    CHECK(mi && m68k_read16(&ctx, mi + 18) == L_NMSG.m68k_size && m68k_read32(&ctx, mi + 20) == NOTIFY_CLASS &&
          m68k_read16(&ctx, mi + 24) == NOTIFY_CODE && m68k_read32(&ctx, mi + 26) == 0x1234,
          "a notification copy gives its own length");
    reply_msg(mi);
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
    check_port_release();
    check_replaced_port();
    check_shared_copy();
    check_cleared_userport();
    check_broken_queue();
    check_native_readers();
    check_verify();
    check_poll(OWNED);
    check_poll(TWIN);
    check_poll(COPIED);
    check_linked_copy();
    check_collected();
    check_order();
    check_twin_restart();
    check_teardown();
    check_yields();
    check_class_detach();
    check_guards();
    check_gadget_state();
    check_retry();
    check_notify();
    check_filter();
    CHECK(!bad_frees && !lock_depth, "balanced native locks and valid frees");
    printf("m68kemu IntuiMessage reply port: %u checks, %u failed\n", checks, failed);
    return failed ? 1 : 0;
}
