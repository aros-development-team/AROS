/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    Host regression for SHADOW_OWNRP eviction on M68KEmu_HeapFree() and
    production M68KEmu_DestroyContext() cleanup:
    - Evicts SHADOW_OWNRP entries inside freed heap ranges, decrements
      ctx->num_own_rps, frees owned RP_Extra driver data, and frees the twin.
    - Leaves foreign/cloned RP_Extra (whose back-pointer names another
      RastPort) untouched.
    - Skips shadow_map[] scanning in M68KEmu_HeapFree() when num_own_rps == 0.
    - Frees all remaining SHADOW_OWNRP twins (including >32 live at once) and
      their owned RP_Extra during production M68KEmu_DestroyContext().
*/
#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef uint8_t  UBYTE;
typedef int8_t   BYTE;
typedef uint16_t UWORD;
typedef int16_t  WORD;
typedef uint32_t ULONG;
typedef int32_t  LONG;
typedef uintptr_t IPTR;
typedef int BOOL;
typedef void *APTR;
typedef APTR BPTR;

#define TRUE 1
#define FALSE 0

#define MEMF_CLEAR    (1UL << 16)
#define MEMF_CHIP     (1UL << 1)
#define MEMF_FAST     (1UL << 2)
#define MEM_BLOCKSIZE 8u
#define MEM_BLOCKMASK (MEM_BLOCKSIZE - 1u)
#define DOS_FIB       2

struct Node {
    struct Node *ln_Succ;
    struct Node *ln_Pred;
    UBYTE ln_Type;
    BYTE  ln_Pri;
    char *ln_Name;
};

struct List {
    struct Node *lh_Head;
    struct Node *lh_Tail;
    struct Node *lh_TailPred;
};

struct MinNode {
    struct MinNode *mln_Succ;
    struct MinNode *mln_Pred;
};

struct MinList {
    struct MinNode *mlh_Head;
    struct MinNode *mlh_Tail;
    struct MinNode *mlh_TailPred;
};

static inline void init_list(struct List *l)
{
    l->lh_Head = (struct Node *)&l->lh_Tail;
    l->lh_Tail = NULL;
    l->lh_TailPred = (struct Node *)&l->lh_Head;
}

static inline void init_minlist(struct MinList *l)
{
    l->mlh_Head = (struct MinNode *)&l->mlh_Tail;
    l->mlh_Tail = NULL;
    l->mlh_TailPred = (struct MinNode *)&l->mlh_Head;
}

static inline BOOL IsListEmpty(struct List *l)
{
    return l->lh_TailPred == (struct Node *)l;
}

static inline BOOL IsMinListEmpty(struct MinList *l)
{
    return l->mlh_TailPred == (struct MinNode *)l;
}

static struct Node *RemHead(struct List *l)
{
    if (IsListEmpty(l)) return NULL;
    struct Node *n = l->lh_Head;
    l->lh_Head = n->ln_Succ;
    l->lh_Head->ln_Pred = (struct Node *)&l->lh_Head;
    return n;
}

struct TextFont { int dummy; };
struct Layer { int dummy; };
struct BitMap { int dummy; };
struct RastPort {
    struct Layer *Layer;
    struct BitMap *BitMap;
    UBYTE FgPen;
    UBYTE BgPen;
    UBYTE DrawMode;
    UBYTE Mask;
    BYTE AOlPen;
    BYTE linpatcnt;
    UWORD Flags;
    UWORD LinePtrn;
    WORD cp_x;
    WORD cp_y;
    WORD PenWidth;
    WORD PenHeight;
    struct TextFont *Font;
    UBYTE AlgoStyle;
    WORD TxSpacing;
    APTR RP_Extra;
};

struct FakeDriverData {
    struct RastPort *dd_RastPort;
    ULONG dd_FgColor;
};

struct NotifyRequest {
    char *nr_Name;
};

struct M68KTaskState {
    struct MinNode node;
    int dummy;
};

#include "constants.inc"

/* a tree from before the resolver copied RastPort fields in has none */
#ifndef M68KEMU_RP_SEEN_SIZE
#define M68KEMU_RP_SEEN_SIZE 42
#define M68KEMU_RP_SEEN_MAX 16
#endif

/* the mapping record of an Open() FileHandle (m68kemu_intern.h) */
struct M68KFileHandle
{
    struct M68KFileHandle *next;
    BPTR native;
    ULONG guest, token;
    ULONG port;
    BOOL busy;
};

struct M68KHeapRegion {
    ULONG start;
    ULONG end;
    ULONG free;
    ULONG avail;
    ULONG mh;
};

struct M68KEmuContext {
    UBYTE *mem;
    ULONG mem_size;
    struct M68KHeapRegion rgn[2];
    ULONG heap_start;
    ULONG heap_end;
    struct {
        ULONG m68k_addr;
        APTR native_ptr;
        UWORD type;
    } shadow_map[M68KEMU_MAX_SHADOWS];
    UWORD num_shadows;
    /* Keep own_rps[32] alongside num_own_rps so the same fixture compiles
       against both the unpatched base (RED) and the patched tree (GREEN). */
    APTR own_rps[32];
    UWORD num_own_rps;
    struct { ULONG mrp; APTR rp; UBYTE seen[M68KEMU_RP_SEEN_SIZE]; } rp_seen[M68KEMU_RP_SEEN_MAX];
    UBYTE rp_seen_next;
    UWORD num_port_twins;   /* port twins are not under test here */
    BPTR *handles;
    ULONG num_handles;
    struct M68KFileHandle *files;
    struct M68KFileHandle *files_closed;
    UWORD num_gobjs;
    BOOL low_guard;
    BOOL trace_calls;
    BOOL shadow_full_logged;
    BOOL eng_kept;
    struct M68KTaskState tasks[M68KEMU_MAX_TASKS];
    struct MinList more_tasks;
    struct M68KTaskState orphan;
    struct { struct NotifyRequest *nr; } notify[4];
    UWORD num_notify;
    struct { APTR native; } fibs[16];
    struct { APTR native; } anchors[16];
    struct List gfx_owned;
    char program_name[64];
};

static inline BOOL m68k_in_mem(struct M68KEmuContext *ctx, ULONG addr, ULONG len)
{
    return addr && addr < ctx->mem_size && len <= ctx->mem_size - addr;
}

static inline UWORD m68k_read16(struct M68KEmuContext *ctx, ULONG addr)
{
    if (addr >= ctx->mem_size || ctx->mem_size - addr < 2) return 0;
    return (UWORD)(((UWORD)ctx->mem[addr] << 8) | ctx->mem[addr + 1]);
}

static inline ULONG m68k_read32(struct M68KEmuContext *ctx, ULONG addr)
{
    if (addr >= ctx->mem_size || ctx->mem_size - addr < 4) return 0;
    UBYTE *p = ctx->mem + addr;
    return ((ULONG)p[0] << 24) | ((ULONG)p[1] << 16) |
           ((ULONG)p[2] << 8) | (ULONG)p[3];
}

static inline void m68k_write32(struct M68KEmuContext *ctx, ULONG addr, ULONG val)
{
    if (addr >= ctx->mem_size || ctx->mem_size - addr < 4) return;
    ctx->mem[addr]     = (UBYTE)(val >> 24);
    ctx->mem[addr + 1] = (UBYTE)(val >> 16);
    ctx->mem[addr + 2] = (UBYTE)(val >> 8);
    ctx->mem[addr + 3] = (UBYTE)val;
}

static int g_alloc_count;
static int g_free_count;
static int g_double_free_count;
static int g_live_count;
static APTR g_live_ptrs[256];

static APTR AllocVec(ULONG size, ULONG flags)
{
    APTR p = (flags & MEMF_CLEAR) ? calloc(1, size) : malloc(size);
    if (p)
    {
        g_alloc_count++;
        g_live_ptrs[g_live_count++] = p;
    }
    return p;
}

static BOOL is_live(const void *p)
{
    for (int i = 0; i < g_live_count; i++)
        if (g_live_ptrs[i] == p)
            return TRUE;
    return FALSE;
}

static void FreeVec(APTR p)
{
    if (!p) return;
    g_free_count++;
    for (int i = 0; i < g_live_count; i++)
    {
        if (g_live_ptrs[i] == p)
        {
            g_live_ptrs[i] = g_live_ptrs[--g_live_count];
            free(p);
            return;
        }
    }
    g_double_free_count++;
}

static void free_leaked_for_red_exit(void)
{
    while (g_live_count > 0)
        free(g_live_ptrs[--g_live_count]);
}

static void FreeMem(APTR p, ULONG s) { (void)p; (void)s; }
static void InitRastPort(struct RastPort *rp) { memset(rp, 0, sizeof(*rp)); }
static void SetABPenDrMd(struct RastPort *rp, ULONG fg, ULONG bg, ULONG mode)
{
    rp->FgPen = (UBYTE)fg;
    rp->BgPen = (UBYTE)bg;
    rp->DrawMode = (UBYTE)mode;
}
static void SetFont(struct RastPort *rp, struct TextFont *tf) { rp->Font = tf; }
static struct BitMap *m68k_bitmap_in(struct M68KEmuContext *ctx, ULONG mb, struct BitMap *out)
{ (void)ctx; (void)mb; return out; }
static void m68k_log(struct M68KEmuContext *ctx, const char *fmt, ...) { (void)ctx; (void)fmt; }
static void bug(const char *fmt, ...) { (void)fmt; }
static void M68KEmu_GuestObjectsFreed(struct M68KEmuContext *ctx, ULONG s, ULONG e)
{ (void)ctx; (void)s; (void)e; }
static void heap_publish(struct M68KEmuContext *ctx, struct M68KHeapRegion *r)
{ (void)ctx; (void)r; }
static BOOL m68k_devices_busy(const struct M68KEmuContext *ctx) { (void)ctx; return FALSE; }
static void m68k_devices_cleanup(struct M68KEmuContext *ctx) { (void)ctx; }
static void imsg_copy_freed(struct M68KEmuContext *ctx, ULONG addr) { (void)ctx; (void)addr; }
static void m68k_input_cleanup(struct M68KEmuContext *ctx) { (void)ctx; }
static void m68k_audio_cleanup(struct M68KEmuContext *ctx) { (void)ctx; }
static void m68k_asl_cleanup(struct M68KEmuContext *ctx) { (void)ctx; }
static void m68k_chipset_close(struct M68KEmuContext *ctx) { (void)ctx; }
static void M68KEmu_FreeNestCpus(struct M68KEmuContext *ctx, struct M68KTaskState *ts)
{ (void)ctx; (void)ts; }
static void m68k_engine_close(struct M68KEmuContext *ctx) { (void)ctx; }
static void EndNotify(struct NotifyRequest *nr) { (void)nr; }
static void FreeDosObject(ULONG type, APTR p) { (void)type; (void)p; }
static void MatchEnd(APTR ap) { (void)ap; }
static void m68k_boopsi_cleanup(struct M68KEmuContext *ctx) { (void)ctx; }
static void m68k_bitmap_cleanup(struct M68KEmuContext *ctx) { (void)ctx; }
static void m68k_gfxbase_cleanup(struct M68KEmuContext *ctx) { (void)ctx; }
static void m68k_sysrequest_cleanup(struct M68KEmuContext *ctx) { (void)ctx; }
static void m68k_pens_cleanup(struct M68KEmuContext *ctx) { (void)ctx; }
static void m68k_pubscreen_list_release(struct M68KEmuContext *ctx) { (void)ctx; }
static void m68k_iffparse_cleanup(struct M68KEmuContext *ctx) { (void)ctx; }
static void M68KEmu_SegListsDone(struct M68KEmuContext *ctx) { (void)ctx; }
static void m68k_library_table_done(struct M68KEmuContext *ctx) { (void)ctx; }
/* Port twins are not under test here. */
static inline void m68k_port_twins_freed(struct M68KEmuContext *ctx, ULONG s, ULONG e)
{ (void)ctx; (void)s; (void)e; }
static inline void m68k_port_twins_cleanup(struct M68KEmuContext *ctx) { (void)ctx; }
static void m68k_heap_track_add(struct M68KEmuContext *ctx, ULONG blk, ULONG addr, ULONG size)
{ (void)ctx; (void)blk; (void)addr; (void)size; }
static void m68k_heap_track_del(struct M68KEmuContext *ctx, ULONG blk) { (void)ctx; (void)blk; }
static void m68k_heap_track_done(struct M68KEmuContext *ctx) { (void)ctx; }

#include "production.inc"

static int g_checks = 0;
static int g_fails = 0;

#define CHECK(cond, msg) do { \
    g_checks++; \
    if (!(cond)) { \
        fprintf(stderr, "FAIL line %d: %s\n", __LINE__, (msg)); \
        g_fails++; \
    } \
} while (0)

static UBYTE g_arena[0x400000];

static void init_ctx(struct M68KEmuContext *ctx)
{
    free_leaked_for_red_exit();
    memset(ctx, 0, sizeof(*ctx));
    memset(g_arena, 0, sizeof(g_arena));
    ctx->mem = g_arena;
    ctx->mem_size = sizeof(g_arena);
    ctx->eng_kept = TRUE;
    init_minlist(&ctx->more_tasks);
    init_list(&ctx->gfx_owned);

    ctx->rgn[RGN_CHIP].start = M68KEMU_HEAP_BASE;
    ctx->rgn[RGN_CHIP].end = M68KEMU_CHIP_END;
    ctx->rgn[RGN_CHIP].free = M68KEMU_HEAP_BASE;
    ctx->rgn[RGN_CHIP].avail = ctx->rgn[RGN_CHIP].end - ctx->rgn[RGN_CHIP].start;
    m68k_write32(ctx, ctx->rgn[RGN_CHIP].free + FB_NEXT, 0);
    m68k_write32(ctx, ctx->rgn[RGN_CHIP].free + FB_SIZE, ctx->rgn[RGN_CHIP].avail);

    ctx->rgn[RGN_FAST].start = M68KEMU_CHIP_END;
    ctx->rgn[RGN_FAST].end = sizeof(g_arena);
    ctx->rgn[RGN_FAST].free = ctx->rgn[RGN_FAST].start;
    ctx->rgn[RGN_FAST].avail = ctx->rgn[RGN_FAST].end - ctx->rgn[RGN_FAST].start;
    m68k_write32(ctx, ctx->rgn[RGN_FAST].free + FB_NEXT, 0);
    m68k_write32(ctx, ctx->rgn[RGN_FAST].free + FB_SIZE, ctx->rgn[RGN_FAST].avail);

    ctx->heap_start = M68KEMU_HEAP_BASE;
    ctx->heap_end = sizeof(g_arena);

    g_alloc_count = 0;
    g_free_count = 0;
    g_double_free_count = 0;
    g_live_count = 0;
}

static struct FakeDriverData *attach_rp_extra(struct RastPort *rp, struct RastPort *owner)
{
    struct FakeDriverData *dd = AllocVec(sizeof(*dd), MEMF_CLEAR);
    dd->dd_RastPort = owner;
    dd->dd_FgColor = 0x00112233u;
    rp->RP_Extra = dd;
    return dd;
}

static UWORD count_ownrp_shadows(const struct M68KEmuContext *ctx)
{
    UWORD n = 0;
    for (UWORD i = 0; i < ctx->num_shadows; i++)
        if (ctx->shadow_map[i].type == SHADOW_OWNRP)
            n++;
    return n;
}

static void test_recycled_address_and_rp_extra(void)
{
    struct M68KEmuContext ctx;
    ULONG a, b;
    struct RastPort *rp;
    struct FakeDriverData *dd;

    init_ctx(&ctx);
    a = M68KEmu_HeapAlloc(&ctx, 100, 0);
    CHECK(a != 0, "allocate temporary RastPort block");

    rp = resolve_rp(&ctx, a);
    CHECK(rp != NULL && shadow_lookup(&ctx, a) == rp, "resolve_rp registers SHADOW_OWNRP");
    CHECK(ctx.num_own_rps == 1, "num_own_rps incremented on creation");
    CHECK(m68k_to_host_or_shadow(&ctx, a) == rp, "m68k_to_host_or_shadow returns own_rp while live");

    dd = attach_rp_extra(rp, rp);
    CHECK(g_live_count == 2 && is_live(dd), "twin and owned RP_Extra both live");

    M68KEmu_HeapFree(&ctx, a, 100);
    CHECK(shadow_lookup(&ctx, a) == NULL, "M68KEmu_HeapFree evicts SHADOW_OWNRP from shadow_map");
    CHECK(ctx.num_own_rps == 0, "num_own_rps decremented to 0 on eviction");
    CHECK(g_live_count == 0 && !is_live(dd) && g_free_count == 2 && g_double_free_count == 0,
          "M68KEmu_HeapFree frees owned RP_Extra and M68KOwnRP once each");

    /* Reallocate at the same address for a different guest object */
    b = M68KEmu_HeapAlloc(&ctx, 100, 0);
    CHECK(b == a, "heap reuses freed address");
    CHECK(shadow_lookup(&ctx, b) == NULL, "recycled address has no stale shadow");
    CHECK(m68k_to_host_or_shadow(&ctx, b) == ctx.mem + b,
          "m68k_to_host_or_shadow resolves recycled address to guest RAM, not stale twin");

    /* Production M68KEmu_DestroyContext() must not double-free */
    M68KEmu_DestroyContext(&ctx);
    CHECK(g_double_free_count == 0 && g_live_count == 0,
          "production DestroyContext does not double-free evicted twin");
}

static void test_foreign_rp_extra_preserved(void)
{
    struct M68KEmuContext ctx;
    struct RastPort other_rp;
    ULONG a;
    struct RastPort *rp;
    struct FakeDriverData *foreign_dd;

    init_ctx(&ctx);
    memset(&other_rp, 0, sizeof(other_rp));
    a = M68KEmu_HeapAlloc(&ctx, 100, 0);
    rp = resolve_rp(&ctx, a);
    foreign_dd = attach_rp_extra(rp, &other_rp);

    M68KEmu_HeapFree(&ctx, a, 100);
    CHECK(shadow_lookup(&ctx, a) == NULL, "twin evicted even with foreign RP_Extra");
    CHECK(is_live(foreign_dd) && g_live_count == 1 && g_double_free_count == 0,
          "foreign RP_Extra naming another RastPort is NOT freed");
    FreeVec(foreign_dd);
    CHECK(g_live_count == 0 && g_double_free_count == 0, "caller frees foreign RP_Extra cleanly");
}

static void test_embedded_isolation_and_zero_gate(void)
{
    struct M68KEmuContext ctx;
    ULONG blk_emb, blk_adj, blk_other, blk_gate;
    struct RastPort *rp1, *rp2, *rp_adj;
    static struct RastPort fake_win_rp;

    init_ctx(&ctx);
    blk_emb = M68KEmu_HeapAlloc(&ctx, 256, 0);
    blk_adj = M68KEmu_HeapAlloc(&ctx, 128, 0);
    blk_other = M68KEmu_HeapAlloc(&ctx, 128, 0);

    rp1 = resolve_rp(&ctx, blk_emb);
    rp2 = resolve_rp(&ctx, blk_emb + 128);
    rp_adj = resolve_rp(&ctx, blk_adj);
    shadow_register(&ctx, blk_other, &fake_win_rp, 3); /* non-SHADOW_OWNRP window RastPort */

    CHECK(rp1 && rp2 && rp_adj && g_live_count == 3 && ctx.num_own_rps == 3,
          "three SHADOW_OWNRP twins live");

    /* Free block containing two embedded RastPorts */
    M68KEmu_HeapFree(&ctx, blk_emb, 256);
    CHECK(shadow_lookup(&ctx, blk_emb) == NULL && shadow_lookup(&ctx, blk_emb + 128) == NULL,
          "both embedded SHADOW_OWNRP entries evicted");
    CHECK(g_live_count == 1 && ctx.num_own_rps == 1 && g_double_free_count == 0,
          "both embedded twins freed once, adjacent twin kept");
    CHECK(shadow_lookup(&ctx, blk_adj) == rp_adj,
          "adjacent block SHADOW_OWNRP untouched");

    /* Free block containing non-SHADOW_OWNRP shadow */
    M68KEmu_HeapFree(&ctx, blk_other, 128);
    CHECK(shadow_lookup(&ctx, blk_other) == &fake_win_rp,
          "non-SHADOW_OWNRP shadow untouched by own_rps eviction");

    /* Remaining live twin freed cleanly by production DestroyContext */
    M68KEmu_DestroyContext(&ctx);
    CHECK(g_live_count == 0 && ctx.num_own_rps == 0 && count_ownrp_shadows(&ctx) == 0 &&
          g_double_free_count == 0,
          "surviving twin freed once at production DestroyContext");

    /* Verify fast-path gate: when num_own_rps == 0, HeapFree does not scan shadow_map */
    blk_gate = M68KEmu_HeapAlloc(&ctx, 128, 0);
    shadow_register(&ctx, blk_gate, &fake_win_rp, SHADOW_OWNRP);
    CHECK(ctx.num_own_rps == 0, "num_own_rps is 0 before gate check");
    M68KEmu_HeapFree(&ctx, blk_gate, 128);
    CHECK(shadow_lookup(&ctx, blk_gate) == &fake_win_rp,
          "HeapFree skips shadow_map scan when num_own_rps == 0");
    /* Clean out the synthetic sentinel entry so it is not freed */
    ctx.num_shadows--;
}

static void test_churn_and_teardown_past_32(void)
{
    struct M68KEmuContext ctx;
    ULONG addrs[36];

    init_ctx(&ctx);
    /* 40 sequential allocate -> resolve_rp (+ RP_Extra) -> free cycles */
    for (int i = 0; i < 40; i++)
    {
        ULONG p = M68KEmu_HeapAlloc(&ctx, 100, 0);
        struct RastPort *rp = resolve_rp(&ctx, p);
        CHECK(rp != NULL, "churn resolve_rp succeeds");
        if (rp)
            attach_rp_extra(rp, rp);
        M68KEmu_HeapFree(&ctx, p, 100);
    }
    CHECK(g_live_count == 0 && ctx.num_own_rps == 0 && g_alloc_count == 80 &&
          g_free_count == 80 && g_double_free_count == 0,
          "40 churn cycles with RP_Extra leave 0 live allocations and 0 double-frees");

    /* 36 simultaneously live twins (4 past the old 32-slot array): free 2 via
       HeapFree, leave 34 (including indices 32 and 35 with RP_Extra) for
       production M68KEmu_DestroyContext(). */
    init_ctx(&ctx);
    for (int i = 0; i < 36; i++)
    {
        struct RastPort *rp;
        addrs[i] = M68KEmu_HeapAlloc(&ctx, 100, 0);
        rp = resolve_rp(&ctx, addrs[i]);
        CHECK(rp != NULL, "past-32 resolve_rp succeeds");
        if (rp && (i == 0 || i == 31 || i == 32 || i == 35))
            attach_rp_extra(rp, rp);
    }
    CHECK(g_live_count == 40 && ctx.num_own_rps == 36, "36 twins + 4 RP_Extra live");

    M68KEmu_HeapFree(&ctx, addrs[33], 100);
    M68KEmu_HeapFree(&ctx, addrs[34], 100);
    CHECK(g_live_count == 38 && ctx.num_own_rps == 34 &&
          shadow_lookup(&ctx, addrs[33]) == NULL && shadow_lookup(&ctx, addrs[34]) == NULL,
          "HeapFree evicts and frees twins past 32");

    M68KEmu_DestroyContext(&ctx);
    CHECK(g_live_count == 0 && ctx.num_own_rps == 0 && count_ownrp_shadows(&ctx) == 0 &&
          g_free_count == 40 && g_double_free_count == 0,
          "production DestroyContext frees all 34 surviving twins (including >32) and their RP_Extra");
}

int main(void)
{
    test_recycled_address_and_rp_extra();
    test_foreign_rp_extra_preserved();
    test_embedded_isolation_and_zero_gate();
    test_churn_and_teardown_past_32();
    if (g_fails)
        free_leaked_for_red_exit();
    printf("ownrp_freed: %d checks, %d failures\n", g_checks, g_fails);
    return g_fails ? 1 : 0;
}
