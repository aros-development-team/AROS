/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.
*/
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef int8_t BYTE;
typedef uint8_t UBYTE;
typedef int16_t WORD;
typedef uint16_t UWORD;
typedef int32_t LONG;
typedef uint32_t ULONG;
typedef uintptr_t IPTR;
typedef void *APTR;
typedef UBYTE *STRPTR;
typedef int BOOL;

#define TRUE 1
#define FALSE 0
#define MEMF_ANY 0
#define MEMF_CLEAR 1
#define M68KEMU_MAX_SHADOWS 8

struct __attribute__((__may_alias__)) Node { struct Node *ln_Succ, *ln_Pred; };
struct __attribute__((__may_alias__)) List { struct Node *lh_Head, *lh_Tail, *lh_TailPred; };
#if defined(__AROSEXEC_SMP__)
/* An SMP build also locks the port's message list */
typedef const UBYTE *CONST_STRPTR;
#define SPINLOCK_MODE_READ 0
struct MsgPort { struct List mp_MsgList; ULONG mp_SpinLock; };
#else
struct MsgPort { struct List mp_MsgList; };
#endif
struct Message { struct Node mn_Node; struct MsgPort *mn_ReplyPort; UWORD mn_Length; };

#include "request_classic_layout.inc"

struct Window
{
    struct Requester *FirstRequest;
    struct Requester *DMRequest;
    struct MsgPort *UserPort, *WindowPort;
    WORD MouseX, MouseY;
};

struct M68KStructLayout { UWORD shadow_type; };

struct M68KEmuContext
{
    UBYTE *mem;
    ULONG mem_size;
    BOOL low_guard, trace_calls, trace_after_msg;
    ULONG num_handles;
    struct { ULONG cia_trace; } chipset;
    IPTR *handles;
    UWORD num_shadows;
    struct { ULONG m68k_addr; void *native_ptr; UWORD type; UBYTE idcmp_owed; ULONG idcmp_port; } shadow_map[M68KEMU_MAX_SHADOWS];
    ULONG num_gadmap;
    struct { ULONG m68k; APTR native; struct Gadget *first; UWORD children, gt; ULONG msi; UWORD msi_maxc; void *msi_buffer, *msi_undo; } gadmap[M68KEMU_MAX_GADGETS];
    ULONG num_menumap;
    struct IntuiMessage *publishing;
    UWORD num_requesters, num_ended_requesters;
};

enum {
    FX_RAM_SIZE = 4096,
    FX_WINDOW = 0x480, FX_OTHER_WINDOW = 0x520,
    FX_REQUESTER = 0x600, FX_DM = 0x680, FX_REPLACEMENT = 0x700,
    FX_GADGET = 0x800, FX_BORDER = 0x900, FX_XY = 0x940, FX_TEXT = 0xa00,
    FX_SECOND_TEXT = 0xa40, FX_STRING = 0xb00,
    FX_ENDREQ = 0x780, FX_SHARING = 0xd00,
    FX_OK = 0xc00, FX_PROP = 0xc40, FX_PROPINFO = 0xc80, FX_SHARED_END = 0xca0,
    FX_STRREQ = 0xd80, FX_STRGAD = 0xe00, FX_STRINFO = 0xe40, FX_STRBUF = 0xe80,
    FX_STRUNDO = 0xea0, FX_STR_END = 0xec0, FX_STRBUF2 = 0xee0, FX_IMSG = 0xf00,
    /* Independent guest ABI offsets. */
    FX_FLAGS = 28, FX_LAYER = 32, FX_RWINDOW = 72
};

static UBYTE fx_memory[FX_RAM_SIZE];
static struct M68KEmuContext fx_context = {
    .mem = fx_memory, .mem_size = sizeof(fx_memory), .low_guard = TRUE
};
/* Every window's WindowPort is Intuition's one reply port */
static struct MsgPort fx_userport, fx_intuition_port, fx_program_port;
static struct Window fx_window = { .UserPort = &fx_userport, .WindowPort = &fx_intuition_port };
static struct Window fx_other_window = { .UserPort = &fx_userport, .WindowPort = &fx_intuition_port };
static struct IntuiMessage fx_msgs[3];
static int fx_forbid_depth;
static struct Message *fx_rest_msg;
static struct StringInfo *fx_rest_si;
static WORD fx_rest_disppos;
static struct Requester *fx_rest_end;
static void *fx_allocations[32];
static unsigned fx_live_count, fx_failed;
static unsigned fx_request_calls, fx_end_calls, fx_set_calls, fx_clear_calls;
static uintptr_t fx_ended;
static BOOL fx_request_ok = TRUE;
static BOOL fx_geometry_seen, fx_contents_seen;

#define FX_CHECK(expr) do { \
    if (!(expr)) { fprintf(stderr, "line %d: %s\n", __LINE__, #expr); fx_failed++; } \
} while (0)

static BOOL fx_is_live(const void *p)
{
    for (unsigned i = 0; i < fx_live_count; i++)
        if (fx_allocations[i] == p)
            return TRUE;
    return FALSE;
}

static APTR fx_alloc(size_t bytes, ULONG flags)
{
    void *p = flags & MEMF_CLEAR ? calloc(1, bytes) : malloc(bytes);
    assert(p && fx_live_count < sizeof(fx_allocations) / sizeof(fx_allocations[0]));
    fx_allocations[fx_live_count++] = p;
    return p;
}

static void fx_free(APTR p, size_t bytes)
{
    (void)bytes;
    assert(fx_is_live(p));
    for (unsigned i = 0; i < fx_live_count; i++)
        if (fx_allocations[i] == p)
        {
            fx_allocations[i] = fx_allocations[--fx_live_count];
            free(p);
            return;
        }
}

static ULONG fx_shadow_register(struct M68KEmuContext *ctx, ULONG addr, void *p, UWORD type)
{
    if (ctx->num_shadows == M68KEMU_MAX_SHADOWS)
        return 0;
    UWORD i = ctx->num_shadows++;
    ctx->shadow_map[i].m68k_addr = addr;
    ctx->shadow_map[i].native_ptr = p;
    ctx->shadow_map[i].type = type;
    ctx->shadow_map[i].idcmp_port = 0;
    ctx->shadow_map[i].idcmp_owed = FALSE;
    return addr;
}

static void *fx_shadow_lookup(struct M68KEmuContext *ctx, ULONG addr)
{
    for (UWORD i = 0; i < ctx->num_shadows; i++)
        if (ctx->shadow_map[i].m68k_addr == addr)
            return ctx->shadow_map[i].native_ptr;
    return NULL;
}

static void fx_shadow_remove(struct M68KEmuContext *ctx, ULONG addr)
{
    for (UWORD i = 0; i < ctx->num_shadows; i++)
        if (ctx->shadow_map[i].m68k_addr == addr)
        {
            ctx->shadow_map[i] = ctx->shadow_map[--ctx->num_shadows];
            return;
        }
}

static void fx_low_write_trap(struct M68KEmuContext *ctx, ULONG addr, const char *why)
{
    (void)ctx;
    (void)addr;
    (void)why;
    FX_CHECK(FALSE);
}

static void fx_bug(const char *format, ...)
{
    (void)format;
}

static UWORD fx_word2be(UWORD word)
{
    UBYTE bytes[2] = {(UBYTE)(word >> 8), (UBYTE)word};
    memcpy(&word, bytes, sizeof(word));
    return word;
}

/* The generated thunks can pass containment pointers. Record that call,
   but only dereference pointers to native allocations in this fixture. */
static BOOL fx_request(struct Requester *r, struct Window *w)
{
    struct Gadget *g;
    struct IntuiText *t;
    struct Border *b;
    fx_request_calls++;
    if (w != &fx_window || !fx_is_live(r))
        return FALSE;
    fx_geometry_seen = r->LeftEdge == -7 && r->TopEdge == 9 &&
        r->Width == 170 && r->Height == 61 && r->RelLeft == -13 &&
        r->RelTop == 17 && r->Flags == (POINTREL | SIMPLEREQ) && r->BackFill == 3;
    g = r->ReqGadget;
    t = r->ReqText;
    b = r->ReqBorder;
    fx_contents_seen =
        fx_is_live(g) && g->LeftEdge == -3 && g->Width == 42 &&
        g->GadgetID == 0x1234 && g->GadgetType == (GTYP_BOOLGADGET | GTYP_REQGADGET) &&
        fx_is_live(t) && t->FrontPen == 4 && t->LeftEdge == -8 &&
        t->IText == fx_memory + FX_STRING && fx_is_live(t->NextText) &&
        t->NextText->TopEdge == 13 &&
        fx_is_live(b) && b->Count == 1 && fx_is_live(b->XY) &&
        b->XY[0] == -5 && b->XY[1] == 6;
    if (!fx_request_ok)
        return FALSE;
    r->Flags |= REQACTIVE;
    r->LeftEdge = 23;
    r->TopEdge = 34;
    r->RWindow = w;
    w->FirstRequest = r;
    return TRUE;
}

static void fx_put(struct Message *m)
{
    struct List *l = &fx_userport.mp_MsgList;
    m->mn_Node.ln_Succ = (struct Node *)&l->lh_Tail;
    m->mn_Node.ln_Pred = l->lh_TailPred;
    l->lh_TailPred->ln_Succ = &m->mn_Node;
    l->lh_TailPred = &m->mn_Node;
}

/* Intuition's EndRequest() runs as a synchronous action of the input
   handler: it returns only after the event in progress, whose rest is
   modelled here: a final string position, the end of the requester after
   a string gadget's GADGETUP, and a message the event still sends. */
static void fx_end(struct Requester *r, struct Window *w)
{
    fx_end_calls++;
    if (fx_rest_si)
    {
        fx_rest_si->DispPos = fx_rest_disppos;
        fx_rest_si = NULL;
    }
    if (fx_rest_end)
    {
        struct Requester *ended = fx_rest_end;
        fx_rest_end = NULL;
        fx_end(ended, &fx_window);
    }
    if (fx_rest_msg)
    {
        fx_put(fx_rest_msg);
        fx_rest_msg = NULL;
    }
    if (w != &fx_window || !fx_is_live(r) || w->FirstRequest != r)
        return;
    fx_ended = (uintptr_t)r;
    r->Flags &= ~REQACTIVE;
    r->TopEdge = 35;
    w->FirstRequest = NULL;
}

static BOOL fx_set(struct Window *w, struct Requester *r)
{
    fx_set_calls++;
    if (w != &fx_window || !fx_is_live(r) ||
        (w->DMRequest && (w->DMRequest->Flags & REQACTIVE)))
        return FALSE;
    w->DMRequest = r;
    return TRUE;
}

/* AROS ClearDMRequest() is SetDMRequest(window, NULL), whose sanity
   check refuses a NULL requester: it never clears anything. */
static BOOL fx_clear(struct Window *w)
{
    (void)w;
    fx_clear_calls++;
    return FALSE;
}

static void fx_forbid(void)
{
    fx_forbid_depth++;
}

static void fx_permit(void)
{
    FX_CHECK(fx_forbid_depth > 0);
    fx_forbid_depth--;
}

#if defined(__AROSEXEC_SMP__)
/* The UserPort walk holds the port's spinlock for reading, inside
   Forbid(), and lets it go before Permit() */
static int fx_execlock;
static int fx_lock_held;
static unsigned fx_lock_obtains;

static APTR fx_open_resource(CONST_STRPTR name)
{
    return strcmp((const char *)name, "execlock.resource") ? NULL : &fx_execlock;
}

static int fx_obtain_lock(APTR base, APTR lock, ULONG mode, ULONG flags)
{
    FX_CHECK(base == &fx_execlock && lock == &fx_userport.mp_SpinLock);
    FX_CHECK(mode == SPINLOCK_MODE_READ && flags == 0);
    FX_CHECK(fx_forbid_depth > 0 && !fx_lock_held);
    fx_lock_held = 1;
    fx_lock_obtains++;
    return 1;
}

static void fx_release_lock(APTR base, APTR lock, ULONG flags)
{
    FX_CHECK(base == &fx_execlock && lock == &fx_userport.mp_SpinLock && flags == 0);
    FX_CHECK(fx_forbid_depth > 0 && fx_lock_held);
    fx_lock_held = 0;
}

#define OpenResource fx_open_resource
#define ObtainLock(lock, mode, flags) fx_obtain_lock(ExecLockBase, lock, mode, flags)
#define ReleaseLock(lock, flags) fx_release_lock(ExecLockBase, lock, flags)
#endif

/* The program's IntuiMessage copy goes to one fixed place */
static ULONG fx_shadow_create(struct M68KEmuContext *ctx, const struct M68KStructLayout *l, void *p)
{
    (void)ctx;
    (void)l;
    (void)p;
    memset(fx_memory + FX_IMSG, 0, 56);
    return FX_IMSG;
}

static const struct M68KStructLayout fx_imsg_layout = { 99 };

static const struct M68KStructLayout *fx_shadow_find_layout(const char *name)
{
    (void)name;
    return &fx_imsg_layout;
}

static ULONG fx_imsg_reply_port(struct M68KEmuContext *ctx, struct MsgPort *port)
{
    (void)ctx;
    (void)port;
    return 0;
}

static void fx_menus_sync_back(struct M68KEmuContext *ctx)
{
    (void)ctx;
}

/* The gadget calls that take a requester: what Intuition was given */
static unsigned fx_gadget_calls;
static struct Gadget *fx_seen_gadget;
static struct Requester *fx_seen_requester;
static LONG fx_seen_count;

static void fx_gadget_call(struct Gadget *g, struct Requester *r, LONG n)
{
    fx_gadget_calls++;
    fx_seen_gadget = g;
    fx_seen_requester = r;
    fx_seen_count = n;
}

static void fx_refresh_glist(struct Gadget *g, struct Window *w, struct Requester *r, LONG n)
{
    (void)w;
    fx_gadget_call(g, r, n);
}

static void fx_modify_prop(struct Gadget *g, struct Window *w, struct Requester *r, ULONG flags,
                           ULONG hp, ULONG vp, ULONG hb, ULONG vb)
{
    (void)w; (void)flags; (void)hp; (void)vp; (void)hb; (void)vb;
    fx_gadget_call(g, r, 1);
}

static void fx_new_modify_prop(struct Gadget *g, struct Window *w, struct Requester *r, ULONG flags,
                               ULONG hp, ULONG vp, ULONG hb, ULONG vb, LONG n)
{
    (void)w; (void)flags; (void)hp; (void)vp; (void)hb; (void)vb;
    fx_gadget_call(g, r, n);
}

static void fx_on_gadget(struct Gadget *g, struct Window *w, struct Requester *r)
{
    (void)w;
    fx_gadget_call(g, r, 1);
}

static void fx_off_gadget(struct Gadget *g, struct Window *w, struct Requester *r)
{
    (void)w;
    fx_gadget_call(g, r, 1);
}

static BOOL fx_activate_gadget(struct Gadget *g, struct Window *w, struct Requester *r)
{
    (void)w;
    fx_gadget_call(g, r, 1);
    return TRUE;
}

#define THUNK_A(n) (((const ULONG *)cpu)[n])
#define THUNK_D(n) (((const ULONG *)cpu)[8 + (n)])
#define RefreshGList fx_refresh_glist
#define ModifyProp fx_modify_prop
#define NewModifyProp fx_new_modify_prop
#define OnGadget fx_on_gadget
#define OffGadget fx_off_gadget
#define ActivateGadget fx_activate_gadget
#define Forbid fx_forbid
#define Permit fx_permit
#define shadow_create fx_shadow_create
#define shadow_find_layout fx_shadow_find_layout
#define imsg_reply_port fx_imsg_reply_port
#define menus_sync_back fx_menus_sync_back
#define AllocMem fx_alloc
#define FreeMem fx_free
#define shadow_register fx_shadow_register
#define shadow_lookup fx_shadow_lookup
#define shadow_remove fx_shadow_remove
#define m68k_low_write_trap fx_low_write_trap
#define bug fx_bug
#define AROS_WORD2BE fx_word2be
#define Request fx_request
#define EndRequest fx_end
#define SetDMRequest fx_set
#define ClearDMRequest fx_clear
/* no GadTools gadgets here: their StringInfo copy is not under test */
static void gt_strinfo_sync_one(struct M68KEmuContext *ctx, ULONG i) { (void)ctx; (void)i; }
#include "request_classic_thunks.inc"

static IPTR fx_call_regs(ULONG lvo, ULONG *regs)
{
    const struct M68KThunkEntry *tables[] = {fx_manual, fx_generated};
    for (unsigned i = 0; i < sizeof(tables) / sizeof(tables[0]); i++)
        for (const struct M68KThunkEntry *row = tables[i]; row->thunk; row++)
            if (row->lvo == lvo)
                return row->thunk(&fx_context, regs);
    FX_CHECK(FALSE);
    return 0;
}

static IPTR fx_call(ULONG lvo, ULONG a0, ULONG a1)
{
    ULONG regs[16] = {a0, a1};
    return fx_call_regs(lvo, regs);
}

/* A gadget call: A0 gadget, A1 window, A2 requester, D0 */
static void fx_call_gadget(ULONG lvo, ULONG mg, ULONG mr, ULONG d0)
{
    ULONG regs[16] = {mg, FX_WINDOW, mr, [8] = d0};
    fx_gadget_calls = 0;
    fx_seen_gadget = NULL;
    fx_seen_requester = NULL;
    fx_seen_count = 0;
    fx_call_regs(lvo, regs);
}

static void fx_seed(ULONG m, BOOL contents);

/* What the message translation does with the gadgets of every message */
static ULONG fx_translate(APTR iaddress)
{
    ULONG mg = gadget_m68k(&fx_context, iaddress);
    if (fx_context.num_gadmap)
        gadgets_sync_back(&fx_context);
    return mg;
}

static void fx_message(struct IntuiMessage *im, struct Window *w, ULONG class, APTR iaddress)
{
    memset(im, 0, sizeof(*im));
    im->ExecMessage.mn_ReplyPort = w->WindowPort;
    im->ExecMessage.mn_Length = sizeof(*im);
    im->Class = class;
    im->IAddress = iaddress;
    im->IDCMPWindow = w;
}

static void fx_queue(struct IntuiMessage *im, struct Window *w, ULONG class, APTR iaddress)
{
    fx_message(im, w, class, iaddress);
    fx_put(&im->ExecMessage);
}

static struct Message *fx_get(void)
{
    struct Node *n = fx_userport.mp_MsgList.lh_Head;
    if (!n->ln_Succ)
        return NULL;
    fx_userport.mp_MsgList.lh_Head = n->ln_Succ;
    n->ln_Succ->ln_Pred = (struct Node *)&fx_userport.mp_MsgList.lh_Head;
    return (struct Message *)n;
}

/* GetMsg() and the production message copy: the IAddress the program sees */
static ULONG fx_deliver(struct IntuiMessage *expected)
{
    struct Message *m = fx_get();
    FX_CHECK(m == &expected->ExecMessage);
    if (m != &expected->ExecMessage)
        return 0;
    FX_CHECK(imsg_to_m68k(&fx_context, expected) == FX_IMSG);
    return m68k_read32(&fx_context, FX_IMSG + 28);
}

/* An ENDGADGET button and a prop gadget, the button shared by two requesters */
static void fx_seed_shared(void)
{
    memset(fx_memory + FX_OK, 0, FX_SHARED_END - FX_OK);
    fx_seed(FX_ENDREQ, FALSE);
    fx_seed(FX_SHARING, FALSE);
    m68k_write32(&fx_context, FX_ENDREQ + 16, FX_OK);
    m68k_write32(&fx_context, FX_SHARING + 16, FX_OK);
    m68k_write32(&fx_context, FX_OK + 0, FX_PROP);
    m68k_write16(&fx_context, FX_OK + 8, 40);
    m68k_write16(&fx_context, FX_OK + 14, GACT_ENDGADGET);
    m68k_write16(&fx_context, FX_OK + 16, GTYP_BOOLGADGET);
    m68k_write16(&fx_context, FX_PROP + 16, GTYP_PROPGADGET);
    m68k_write32(&fx_context, FX_PROP + 34, FX_PROPINFO);
    m68k_write16(&fx_context, FX_PROPINFO + 2, 0x1000);
}

/* Model native input ending the requester on its ENDGADGET */
static struct Gadget *fx_end_by_gadget(void)
{
    struct Requester *r = fx_window.FirstRequest;
    if (!r)
        return NULL;
    fx_end(r, &fx_window);
    return r->ReqGadget;
}

static void fx_seed(ULONG m, BOOL contents)
{
    memset(fx_memory + m, 0, 112);
    m68k_write16(&fx_context, m + 4, (UWORD)-7);
    m68k_write16(&fx_context, m + 6, 9);
    m68k_write16(&fx_context, m + 8, 170);
    m68k_write16(&fx_context, m + 10, 61);
    m68k_write16(&fx_context, m + 12, (UWORD)-13);
    m68k_write16(&fx_context, m + 14, 17);
    m68k_write16(&fx_context, m + FX_FLAGS, POINTREL | SIMPLEREQ);
    fx_memory[m + 30] = 3;
    m68k_write32(&fx_context, m + FX_LAYER, 0xdeadbeef);
    if (!contents)
        return;
    m68k_write32(&fx_context, m + 16, FX_GADGET);
    m68k_write32(&fx_context, m + 20, FX_BORDER);
    m68k_write32(&fx_context, m + 24, FX_TEXT);
    m68k_write16(&fx_context, FX_GADGET + 4, (UWORD)-3);
    m68k_write16(&fx_context, FX_GADGET + 8, 42);
    m68k_write16(&fx_context, FX_GADGET + 16, GTYP_BOOLGADGET);
    m68k_write16(&fx_context, FX_GADGET + 38, 0x1234);
    fx_memory[FX_BORDER + 7] = 1;
    m68k_write32(&fx_context, FX_BORDER + 8, FX_XY);
    m68k_write16(&fx_context, FX_XY, (UWORD)-5);
    m68k_write16(&fx_context, FX_XY + 2, 6);
    fx_memory[FX_TEXT] = 4;
    m68k_write16(&fx_context, FX_TEXT + 4, (UWORD)-8);
    m68k_write32(&fx_context, FX_TEXT + 12, FX_STRING);
    m68k_write32(&fx_context, FX_TEXT + 16, FX_SECOND_TEXT);
    m68k_write16(&fx_context, FX_SECOND_TEXT + 6, 13);
    memcpy(fx_memory + FX_STRING, "requester", sizeof("requester"));
}

/* A requester with one string ENDGADGET */
static void fx_seed_string(void)
{
    memset(fx_memory + FX_STRGAD, 0, FX_STR_END - FX_STRGAD);
    fx_seed(FX_STRREQ, FALSE);
    m68k_write32(&fx_context, FX_STRREQ + 16, FX_STRGAD);
    m68k_write16(&fx_context, FX_STRGAD + 8, 80);
    m68k_write16(&fx_context, FX_STRGAD + 14, GACT_ENDGADGET | GACT_RELVERIFY);
    m68k_write16(&fx_context, FX_STRGAD + 16, GTYP_STRGADGET);
    m68k_write32(&fx_context, FX_STRGAD + 34, FX_STRINFO);
    m68k_write32(&fx_context, FX_STRINFO + M68K_SI_BUFFER, FX_STRBUF);
    m68k_write32(&fx_context, FX_STRINFO + M68K_SI_UNDOBUFFER, FX_STRUNDO);
    m68k_write16(&fx_context, FX_STRINFO + M68K_SI_MAXCHARS, 16);
}

int main(void)
{
    uintptr_t twin;
    unsigned calls, live;
    struct List *fx_list = &fx_userport.mp_MsgList;
    fx_list->lh_Head = (struct Node *)&fx_list->lh_Tail;
    fx_list->lh_TailPred = (struct Node *)&fx_list->lh_Head;
    fx_shadow_register(&fx_context, FX_WINDOW, &fx_window, 1);
    fx_shadow_register(&fx_context, FX_OTHER_WINDOW, &fx_other_window, 1);

    fx_seed(FX_REQUESTER, TRUE);
    FX_CHECK(fx_call(240, FX_REQUESTER, FX_WINDOW) == TRUE);
    twin = (uintptr_t)fx_window.FirstRequest;
    FX_CHECK(twin && fx_geometry_seen && fx_contents_seen && fx_request_calls == 1);
    FX_CHECK(fx_shadow_lookup(&fx_context, FX_REQUESTER) == fx_window.FirstRequest);
    FX_CHECK(m68k_read16(&fx_context, FX_REQUESTER + FX_FLAGS) ==
              (POINTREL | SIMPLEREQ | REQACTIVE));
    FX_CHECK(m68k_read16(&fx_context, FX_REQUESTER + 4) == 23);
    FX_CHECK(m68k_read16(&fx_context, FX_REQUESTER + 6) == 34);
    FX_CHECK(m68k_read32(&fx_context, FX_REQUESTER + FX_RWINDOW) == FX_WINDOW);
    FX_CHECK(m68k_read32(&fx_context, FX_REQUESTER + FX_LAYER) == 0);

    FX_CHECK(fx_call(240, FX_REQUESTER, FX_WINDOW) == FALSE);
    FX_CHECK(fx_request_calls == 1);
    fx_call(120, FX_REQUESTER, FX_OTHER_WINDOW);
    FX_CHECK(fx_end_calls == 0);
    fx_call(120, FX_REQUESTER, FX_WINDOW);
    FX_CHECK(fx_end_calls == 1 && fx_ended == twin && twin);
    FX_CHECK(m68k_read16(&fx_context, FX_REQUESTER + FX_FLAGS) == (POINTREL | SIMPLEREQ));
    FX_CHECK(m68k_read16(&fx_context, FX_REQUESTER + 6) == 35);
    FX_CHECK(m68k_read32(&fx_context, FX_REQUESTER + FX_RWINDOW) == FX_WINDOW);
    FX_CHECK(fx_live_count == 0 && fx_context.num_gadmap == 0 &&
              !fx_shadow_lookup(&fx_context, FX_REQUESTER));

    /* An ENDGADGET ends the requester inside Intuition; the program shows
       it again without an EndRequest() in between. */
    calls = fx_request_calls;
    FX_CHECK(fx_call(240, FX_REQUESTER, FX_WINDOW) == TRUE);
    live = fx_live_count;
    if (fx_window.FirstRequest)
    {
        fx_window.FirstRequest->Flags &= ~REQACTIVE;
        fx_window.FirstRequest = NULL;
    }
    FX_CHECK(fx_call(240, FX_REQUESTER, FX_WINDOW) == TRUE);
    FX_CHECK(fx_request_calls == calls + 2 && fx_live_count == live && fx_window.FirstRequest);
    fx_call(120, FX_REQUESTER, FX_WINDOW);
    FX_CHECK(fx_live_count == 0 && fx_context.num_gadmap == 0 &&
              !fx_shadow_lookup(&fx_context, FX_REQUESTER));

    calls = fx_end_calls;
    fx_call(120, FX_REQUESTER, FX_WINDOW);
    fx_call(120, FX_RAM_SIZE - 4, FX_WINDOW);
    FX_CHECK(fx_end_calls == calls);
    calls = fx_request_calls;
    FX_CHECK(fx_call(240, FX_RAM_SIZE - 4, FX_WINDOW) == FALSE);
    FX_CHECK(fx_call(240, UINT32_MAX - 1, FX_WINDOW) == FALSE);
    FX_CHECK(fx_call(240, 0, FX_WINDOW) == FALSE);
    m68k_write16(&fx_context, FX_REQUESTER + FX_FLAGS, PREDRAWN);
    FX_CHECK(fx_call(240, FX_REQUESTER, FX_WINDOW) == FALSE);
    m68k_write16(&fx_context, FX_REQUESTER + FX_FLAGS, USEREQIMAGE);
    FX_CHECK(fx_call(240, FX_REQUESTER, FX_WINDOW) == FALSE);
    FX_CHECK(fx_request_calls == calls);
    fx_request_ok = FALSE;
    fx_seed(FX_REQUESTER, TRUE);
    FX_CHECK(fx_call(240, FX_REQUESTER, FX_WINDOW) == FALSE);
    FX_CHECK(fx_request_calls == calls + 1 && fx_live_count == 0 &&
              fx_context.num_gadmap == 0 && !fx_shadow_lookup(&fx_context, FX_REQUESTER));

    fx_seed(FX_DM, TRUE);
    fx_seed(FX_REPLACEMENT, FALSE);
    FX_CHECK(fx_call(258, FX_WINDOW, FX_RAM_SIZE - 4) == FALSE);
    FX_CHECK(fx_set_calls == 0);
    FX_CHECK(fx_call(258, FX_WINDOW, FX_DM) == TRUE);
    live = fx_live_count;
    FX_CHECK(fx_window.DMRequest && fx_window.DMRequest->Width == 170 &&
              fx_window.DMRequest->ReqGadget && fx_window.DMRequest->ReqText && live);
    /* installing the requester the window already has changes nothing */
    calls = fx_set_calls;
    FX_CHECK(fx_call(258, FX_WINDOW, FX_DM) == TRUE);
    FX_CHECK(fx_set_calls == calls && fx_live_count == live &&
              fx_shadow_lookup(&fx_context, FX_DM) == fx_window.DMRequest);
    FX_CHECK(fx_call(48, FX_WINDOW, 0) == FALSE);
    FX_CHECK(fx_clear_calls == 1 && fx_window.DMRequest &&
              fx_shadow_lookup(&fx_context, FX_DM) == fx_window.DMRequest &&
              fx_live_count == live);

    if (fx_window.DMRequest)
    {
        /* Model native input opening the installed requester. */
        fx_window.FirstRequest = fx_window.DMRequest;
        fx_window.DMRequest->Flags |= REQACTIVE;
        fx_window.DMRequest->RWindow = &fx_window;
    }
    FX_CHECK(fx_call(258, FX_WINDOW, FX_REPLACEMENT) == FALSE);
    FX_CHECK(fx_live_count == live && !fx_shadow_lookup(&fx_context, FX_REPLACEMENT));
    fx_call(120, FX_DM, FX_WINDOW);
    FX_CHECK(!fx_window.FirstRequest && fx_window.DMRequest && fx_live_count == live);
    FX_CHECK(fx_call(258, FX_WINDOW, FX_REPLACEMENT) == TRUE);
    /* the copy without gadgets and the record of what it was built from */
    FX_CHECK(!fx_shadow_lookup(&fx_context, FX_DM) && fx_live_count == 2 &&
              fx_context.num_gadmap == 0 && fx_window.DMRequest &&
              fx_shadow_lookup(&fx_context, FX_REPLACEMENT) == fx_window.DMRequest);
    FX_CHECK(fx_call(48, FX_WINDOW, 0) == FALSE);
    FX_CHECK(fx_clear_calls == 2 && fx_window.DMRequest && fx_live_count == 2 &&
              fx_shadow_lookup(&fx_context, FX_REPLACEMENT) == fx_window.DMRequest);
    /* CloseWindow() releases what the window keeps */
    requesters_close_window(&fx_context, FX_WINDOW);
    fx_window.DMRequest = NULL;
    FX_CHECK(fx_live_count == 0 && !fx_shadow_lookup(&fx_context, FX_REPLACEMENT) &&
              fx_context.num_shadows == 2);

    /* After native Intuition ends a requester on its ENDGADGET, the
       GADGETUP still names the program's gadget and gets the last state;
       later messages leave the gadgets alone, the program may free them. */
    fx_request_ok = TRUE;
    fx_seed_shared();
    FX_CHECK(fx_call(240, FX_ENDREQ, FX_WINDOW) == TRUE);
    {
        struct Gadget *ok = fx_end_by_gadget();
        struct Gadget *prop = ok ? ok->NextGadget : NULL;
        UBYTE marker[FX_SHARED_END - FX_OK];

        FX_CHECK(ok && prop && prop->SpecialInfo);
        if (prop && prop->SpecialInfo)
            ((struct PropInfo *)prop->SpecialInfo)->HorizPot = 0x4000;
        calls = fx_end_calls;
        FX_CHECK(fx_translate(ok) == FX_OK);
        /* the drop waits for the input handler with a native EndRequest() */
        FX_CHECK(fx_end_calls == calls + 1);
        FX_CHECK(m68k_read16(&fx_context, FX_PROPINFO + 2) == 0x4000);
        FX_CHECK(m68k_read16(&fx_context, FX_ENDREQ + FX_FLAGS) == (POINTREL | SIMPLEREQ));
        FX_CHECK(fx_live_count == 0 && fx_context.num_gadmap == 0 &&
                  !fx_shadow_lookup(&fx_context, FX_ENDREQ));
        memset(marker, 0xa5, sizeof(marker));
        memcpy(fx_memory + FX_OK, marker, sizeof(marker));
        fx_translate(NULL);
        FX_CHECK(memcmp(fx_memory + FX_OK, marker, sizeof(marker)) == 0);
    }

    /* A second requester sharing the button opens even before any
       message was read after the end. */
    fx_seed_shared();
    FX_CHECK(fx_call(240, FX_ENDREQ, FX_WINDOW) == TRUE);
    FX_CHECK(fx_end_by_gadget() != NULL);
    FX_CHECK(fx_call(240, FX_SHARING, FX_WINDOW) == TRUE);
    FX_CHECK(!fx_shadow_lookup(&fx_context, FX_ENDREQ) &&
              fx_shadow_lookup(&fx_context, FX_SHARING) == fx_window.FirstRequest &&
              m68k_read16(&fx_context, FX_ENDREQ + FX_FLAGS) == (POINTREL | SIMPLEREQ) &&
              gadget_native(&fx_context, FX_OK) && fx_context.num_gadmap == 2);
    fx_call(120, FX_SHARING, FX_WINDOW);
    FX_CHECK(fx_live_count == 0 && fx_context.num_gadmap == 0 && fx_context.num_shadows == 2);

    /* Messages queued before the GADGETUP of the ENDGADGET see the
       requester ended; its copy stays until that GADGETUP is read, which
       still names the program's button. Messages of another window and
       the program's own on the shared port do not keep it. */
    fx_seed_shared();
    FX_CHECK(fx_call(240, FX_ENDREQ, FX_WINDOW) == TRUE);
    if (fx_window.FirstRequest && fx_window.FirstRequest->ReqGadget)
    {
        struct Gadget *ok = fx_window.FirstRequest->ReqGadget;
        struct Message *own = malloc(sizeof(*own));
        UBYTE marker[FX_SHARED_END - FX_OK];

        assert(own);
        memset(own, 0, sizeof(*own));
        own->mn_ReplyPort = &fx_program_port;
        fx_queue(&fx_msgs[0], &fx_window, IDCMP_MOUSEMOVE, ok->NextGadget);
        fx_end_by_gadget();
        fx_queue(&fx_msgs[1], &fx_window, IDCMP_GADGETUP, ok);
        fx_put(own);
        fx_queue(&fx_msgs[2], &fx_other_window, IDCMP_GADGETUP, ok);

        fx_deliver(&fx_msgs[0]);
        FX_CHECK(fx_shadow_lookup(&fx_context, FX_ENDREQ) && fx_context.num_gadmap == 2);
#if defined(__AROSEXEC_SMP__)
        /* that walk of the UserPort held its spinlock and let it go */
        FX_CHECK(fx_lock_obtains > 0 && !fx_lock_held);
#endif
        /* the button is still the ended requester's */
        FX_CHECK(fx_call(240, FX_SHARING, FX_WINDOW) == FALSE);
        FX_CHECK(fx_deliver(&fx_msgs[1]) == FX_OK);
        FX_CHECK(!fx_shadow_lookup(&fx_context, FX_ENDREQ) && fx_context.num_gadmap == 0 &&
                  fx_live_count == 0 &&
                  m68k_read16(&fx_context, FX_ENDREQ + FX_FLAGS) == (POINTREL | SIMPLEREQ));
        FX_CHECK(fx_get() == own);
        free(own);
        memset(marker, 0xa5, sizeof(marker));
        memcpy(fx_memory + FX_OK, marker, sizeof(marker));
        FX_CHECK(fx_deliver(&fx_msgs[2]) == 0);
        FX_CHECK(memcmp(fx_memory + FX_OK, marker, sizeof(marker)) == 0);
    }
    FX_CHECK(fx_live_count == 0 && fx_context.num_shadows == 2 && !fx_get());

    /* Publication removes the last native message before converting it.
       The gadget must survive both conversion and later retirement passes. */
    fx_seed_shared();
    FX_CHECK(fx_call(240, FX_ENDREQ, FX_WINDOW) == TRUE);
    if (fx_window.FirstRequest && fx_window.FirstRequest->ReqGadget)
    {
        struct Gadget *ok = fx_window.FirstRequest->ReqGadget;
        fx_end_by_gadget();
        fx_queue(&fx_msgs[0], &fx_window, IDCMP_GADGETUP, ok);
        calls = fx_end_calls;
        fx_context.publishing = &fx_msgs[0];
        FX_CHECK(fx_deliver(&fx_msgs[0]) == FX_OK && gadget_native(&fx_context, FX_OK) == ok);
        FX_CHECK(fx_end_calls == calls && !fx_context.num_ended_requesters);
        fx_context.publishing = NULL;
        FX_CHECK(fx_shadow_register(&fx_context, FX_IMSG, &fx_msgs[0], fx_imsg_layout.shadow_type));
        fx_context.shadow_map[fx_context.num_shadows - 1].idcmp_owed = TRUE;

        /* The program has taken the published copy off its port. From here
           on it may free the requester and its gadgets. */
        idcmp_collected(&fx_context, FX_IMSG);
        FX_CHECK(fx_end_calls == calls + 1 &&
                 m68k_read16(&fx_context, FX_ENDREQ + FX_FLAGS) == (POINTREL | SIMPLEREQ));
        fx_shadow_remove(&fx_context, FX_IMSG);
        UBYTE marker[FX_SHARED_END - FX_OK];
        memset(marker, 0xa5, sizeof(marker));
        memcpy(fx_memory + FX_OK, marker, sizeof(marker));
        fx_translate(NULL);
        FX_CHECK(!memcmp(fx_memory + FX_OK, marker, sizeof(marker)));
        FX_CHECK(!fx_live_count && !fx_context.num_gadmap && fx_context.num_shadows == 2);
    }

    /* A window without a UserPort has no queued message to wait for */
    fx_window.UserPort = NULL;
    fx_seed_shared();
    FX_CHECK(fx_call(240, FX_ENDREQ, FX_WINDOW) == TRUE);
    FX_CHECK(fx_end_by_gadget() != NULL);
    fx_translate(NULL);
    FX_CHECK(!fx_shadow_lookup(&fx_context, FX_ENDREQ) && fx_live_count == 0);
    fx_window.UserPort = &fx_userport;

    /* A string ENDGADGET sends its GADGETUP before Intuition ends the
       requester, so the message can be read while it is still active. Its
       translation waits for the event first: the copy back after it is the
       last one, and the copy goes with that message. */
    fx_seed_string();
    FX_CHECK(fx_call(240, FX_STRREQ, FX_WINDOW) == TRUE);
    if (fx_window.FirstRequest && fx_window.FirstRequest->ReqGadget &&
        fx_window.FirstRequest->ReqGadget->SpecialInfo)
    {
        struct Gadget *str = fx_window.FirstRequest->ReqGadget;
        struct StringInfo *si = str->SpecialInfo;
        UBYTE marker[FX_STR_END - FX_STRGAD];

        si->BufferPos = si->NumChars = 3;
        si->DispPos = 1;
        fx_rest_si = si;
        fx_rest_disppos = 2;
        fx_rest_end = fx_window.FirstRequest;
        fx_queue(&fx_msgs[0], &fx_window, IDCMP_GADGETUP, str);
        calls = fx_end_calls;
        FX_CHECK(fx_deliver(&fx_msgs[0]) == FX_STRGAD);
        FX_CHECK(fx_end_calls > calls && !fx_rest_si && !fx_rest_end);
        fx_rest_si = NULL;
        fx_rest_end = NULL;
        FX_CHECK(m68k_read16(&fx_context, FX_STRINFO + M68K_SI_NUMCHARS) == 3 &&
                  m68k_read16(&fx_context, FX_STRINFO + M68K_SI_DISPPOS) == 2);
        FX_CHECK(!fx_shadow_lookup(&fx_context, FX_STRREQ) && fx_context.num_gadmap == 0 &&
                  fx_live_count == 0 && !fx_window.FirstRequest &&
                  m68k_read16(&fx_context, FX_STRREQ + FX_FLAGS) == (POINTREL | SIMPLEREQ));
        memset(marker, 0x5a, sizeof(marker));
        memcpy(fx_memory + FX_STRGAD, marker, sizeof(marker));
        fx_queue(&fx_msgs[1], &fx_window, IDCMP_INTUITICKS, NULL);
        FX_CHECK(fx_deliver(&fx_msgs[1]) == 0);
        FX_CHECK(memcmp(fx_memory + FX_STRGAD, marker, sizeof(marker)) == 0);
    }
    FX_CHECK(fx_live_count == 0 && fx_context.num_shadows == 2 && fx_forbid_depth == 0);

    /* The input handler clears REQACTIVE before it sends the GADGETUP of
       the button, and may send it only after an earlier message was read:
       the end is waited for before the port is looked at. */
    fx_seed_shared();
    FX_CHECK(fx_call(240, FX_ENDREQ, FX_WINDOW) == TRUE);
    if (fx_window.FirstRequest && fx_window.FirstRequest->ReqGadget)
    {
        struct Gadget *ok = fx_window.FirstRequest->ReqGadget;
        fx_queue(&fx_msgs[0], &fx_window, IDCMP_MOUSEMOVE, ok->NextGadget);
        fx_end_by_gadget();
        fx_message(&fx_msgs[1], &fx_window, IDCMP_GADGETUP, ok);
        fx_rest_msg = &fx_msgs[1].ExecMessage;
        fx_deliver(&fx_msgs[0]);
        FX_CHECK(!fx_rest_msg && fx_shadow_lookup(&fx_context, FX_ENDREQ) &&
                  fx_context.num_gadmap == 2);
        FX_CHECK(fx_deliver(&fx_msgs[1]) == FX_OK);
        FX_CHECK(!fx_shadow_lookup(&fx_context, FX_ENDREQ) && fx_live_count == 0);
    }
    fx_rest_msg = NULL;
    FX_CHECK(fx_live_count == 0 && fx_context.num_shadows == 2 && !fx_get());

    /* A button clicked twice queues two GADGETUPs, and the program ends
       the requester itself after the first: the second still names the
       button, and nothing is copied into the program's gadget after its
       EndRequest(), as it may free it. */
    fx_seed(FX_REQUESTER, TRUE);
    FX_CHECK(fx_call(240, FX_REQUESTER, FX_WINDOW) == TRUE);
    if (fx_window.FirstRequest && fx_window.FirstRequest->ReqGadget)
    {
        struct Requester *r = fx_window.FirstRequest;
        struct Gadget *button = r->ReqGadget;
        UBYTE marker[44];

        fx_queue(&fx_msgs[0], &fx_window, IDCMP_GADGETUP, button);
        fx_queue(&fx_msgs[1], &fx_window, IDCMP_GADGETUP, button);
        FX_CHECK(fx_deliver(&fx_msgs[0]) == FX_GADGET);
        fx_call(120, FX_REQUESTER, FX_WINDOW);
        FX_CHECK(fx_shadow_lookup(&fx_context, FX_REQUESTER) == r && fx_context.num_gadmap == 1);
        button->Flags |= GFLG_SELECTED | GFLG_DISABLED;
        memset(marker, 0xa5, sizeof(marker));
        memcpy(fx_memory + FX_GADGET, marker, sizeof(marker));
        FX_CHECK(fx_deliver(&fx_msgs[1]) == FX_GADGET);
        FX_CHECK(memcmp(fx_memory + FX_GADGET, marker, sizeof(marker)) == 0);
        FX_CHECK(!fx_shadow_lookup(&fx_context, FX_REQUESTER) && fx_live_count == 0);
    }
    FX_CHECK(fx_live_count == 0 && fx_context.num_shadows == 2 && !fx_get());
    memset(fx_memory + FX_GADGET, 0, 44);

    /* Shown again while the second GADGETUP is still queued: the kept
       copy is shown, with what the program changed in between, and the
       queued message still names the button. */
    fx_seed(FX_REQUESTER, TRUE);
    FX_CHECK(fx_call(240, FX_REQUESTER, FX_WINDOW) == TRUE);
    if (fx_window.FirstRequest && fx_window.FirstRequest->ReqGadget)
    {
        struct Requester *r = fx_window.FirstRequest;
        struct Gadget *button = r->ReqGadget;

        fx_queue(&fx_msgs[0], &fx_window, IDCMP_GADGETUP, button);
        fx_queue(&fx_msgs[1], &fx_window, IDCMP_GADGETUP, button);
        FX_CHECK(fx_deliver(&fx_msgs[0]) == FX_GADGET);
        fx_call(120, FX_REQUESTER, FX_WINDOW);
        FX_CHECK(fx_shadow_lookup(&fx_context, FX_REQUESTER) == r);
        live = fx_live_count;
        m68k_write16(&fx_context, FX_GADGET + 4, (UWORD)-1);
        m68k_write16(&fx_context, FX_GADGET + 12, GFLG_DISABLED);
        m68k_write16(&fx_context, FX_REQUESTER + 4, 5);
        FX_CHECK(fx_call(240, FX_REQUESTER, FX_WINDOW) == TRUE);
        FX_CHECK(fx_window.FirstRequest == r && fx_live_count == live &&
                  fx_shadow_lookup(&fx_context, FX_REQUESTER) == r && r->ReqGadget == button &&
                  button->LeftEdge == -1 && (button->Flags & GFLG_DISABLED));
        FX_CHECK(fx_deliver(&fx_msgs[1]) == FX_GADGET);
        FX_CHECK(fx_shadow_lookup(&fx_context, FX_REQUESTER) == r && fx_window.FirstRequest == r);
        fx_call(120, FX_REQUESTER, FX_WINDOW);
    }
    FX_CHECK(fx_live_count == 0 && fx_context.num_shadows == 2 && !fx_get());
    memset(fx_memory + FX_GADGET, 0, 44);

    /* The program gives its string gadget a new Buffer before it shows the
       requester again while a GADGETUP is still queued: the kept copy
       edits the old Buffer in place, so it is not shown again; once the
       message is read a new copy uses the new Buffer. */
    fx_seed_string();
    m68k_write16(&fx_context, FX_STRGAD + 14, GACT_RELVERIFY);
    FX_CHECK(fx_call(240, FX_STRREQ, FX_WINDOW) == TRUE);
    if (fx_window.FirstRequest && fx_window.FirstRequest->ReqGadget)
    {
        struct Gadget *str = fx_window.FirstRequest->ReqGadget;
        struct Gadget *again;

        fx_queue(&fx_msgs[0], &fx_window, IDCMP_GADGETUP, str);
        fx_queue(&fx_msgs[1], &fx_window, IDCMP_GADGETUP, str);
        FX_CHECK(fx_deliver(&fx_msgs[0]) == FX_STRGAD);
        fx_call(120, FX_STRREQ, FX_WINDOW);
        m68k_write32(&fx_context, FX_STRINFO + M68K_SI_BUFFER, FX_STRBUF2);
        calls = fx_request_calls;
        FX_CHECK(fx_call(240, FX_STRREQ, FX_WINDOW) == FALSE && fx_request_calls == calls);
        FX_CHECK(fx_deliver(&fx_msgs[1]) == FX_STRGAD);
        FX_CHECK(!fx_shadow_lookup(&fx_context, FX_STRREQ) && fx_live_count == 0);
        FX_CHECK(fx_call(240, FX_STRREQ, FX_WINDOW) == TRUE);
        again = fx_window.FirstRequest ? fx_window.FirstRequest->ReqGadget : NULL;
        FX_CHECK(again && again->SpecialInfo &&
                  ((struct StringInfo *)again->SpecialInfo)->Buffer == fx_memory + FX_STRBUF2);
        fx_call(120, FX_STRREQ, FX_WINDOW);
    }
    FX_CHECK(fx_live_count == 0 && fx_context.num_shadows == 2 && !fx_get() &&
              !fx_context.num_requesters && !fx_context.num_ended_requesters);

    /* The user ends the double-menu requester with its ENDGADGET and opens
       it again before the program reads the GADGETUP: it stays open. */
    fx_seed_shared();
    FX_CHECK(fx_call(258, FX_WINDOW, FX_ENDREQ) == TRUE);
    if (fx_window.DMRequest && fx_window.DMRequest->ReqGadget)
    {
        struct Requester *dm = fx_window.DMRequest;
        fx_window.FirstRequest = dm;
        dm->Flags |= REQACTIVE;
        fx_end(dm, &fx_window);
        fx_queue(&fx_msgs[0], &fx_window, IDCMP_GADGETUP, dm->ReqGadget);
        fx_window.FirstRequest = dm;
        dm->Flags |= REQACTIVE;
        FX_CHECK(fx_deliver(&fx_msgs[0]) == FX_OK);
        FX_CHECK(fx_window.FirstRequest == dm && (dm->Flags & REQACTIVE) &&
                  fx_shadow_lookup(&fx_context, FX_ENDREQ) == dm);
        fx_window.FirstRequest = NULL;
    }
    requesters_close_window(&fx_context, FX_WINDOW);
    fx_window.DMRequest = NULL;
    FX_CHECK(fx_live_count == 0 && fx_context.num_shadows == 2 && fx_forbid_depth == 0);

    /* Gadget calls on a requester's gadget pass the requester's twin to
       Intuition, and no requester for A2 0 */
    fx_seed(FX_REQUESTER, TRUE);
    FX_CHECK(fx_call(240, FX_REQUESTER, FX_WINDOW) == TRUE);
    if (fx_window.FirstRequest && fx_window.FirstRequest->ReqGadget)
    {
        static const ULONG lvos[] = {432, 222, 156, 468, 186, 174, 462};
        struct Requester *r = fx_window.FirstRequest;

        for (unsigned i = 0; i < sizeof(lvos) / sizeof(lvos[0]); i++)
        {
            fx_call_gadget(lvos[i], FX_GADGET, FX_REQUESTER, 1);
            FX_CHECK(fx_gadget_calls == 1 && fx_seen_gadget == r->ReqGadget &&
                      fx_seen_requester == r);
            fx_call_gadget(lvos[i], FX_GADGET, 0, 1);
            FX_CHECK(fx_gadget_calls == 1 && fx_seen_gadget == r->ReqGadget &&
                      !fx_seen_requester);
        }
        /* numGad -2 refreshes the requester's own list */
        fx_call_gadget(432, FX_GADGET, FX_REQUESTER, (ULONG)-2);
        FX_CHECK(fx_gadget_calls == 1 && fx_seen_requester == r && fx_seen_count == -2);
        fx_call_gadget(432, FX_GADGET, 0, (ULONG)-2);
        FX_CHECK(fx_gadget_calls == 0);
        fx_call_gadget(432, FX_GADGET, FX_DM, (ULONG)-2);
        FX_CHECK(fx_gadget_calls == 0);
    }
    fx_call(120, FX_REQUESTER, FX_WINDOW);
    FX_CHECK(fx_live_count == 0 && fx_context.num_gadmap == 0 && fx_context.num_shadows == 2);

    printf("Classic requester fixture: %u failures\n", fx_failed);
    return fx_failed ? EXIT_FAILURE : EXIT_SUCCESS;
}
