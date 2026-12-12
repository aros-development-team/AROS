/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    LockPubScreenList gives the program a copy of the list it can walk.
*/
#include <stdint.h>
#include <stdio.h>
#include <string.h>

/* POSIX; glibc hides it in strict C99 mode */
size_t strnlen(const char *s, size_t maxlen);

typedef uint8_t UBYTE;
typedef uint16_t UWORD;
typedef uint32_t ULONG;
typedef uintptr_t IPTR;
typedef int BOOL;
typedef void *APTR;
typedef const char *CONST_STRPTR;
#define MEMF_CLEAR (1UL << 16)
#define PSNF_PRIVATE (1 << 0)
#define M68K_SHADOW_SCREEN 5
#define COPY_ADDR 0x400
#define SCREEN_ADDR 0x500
#define OWN_ADDR 0x580
#define NEW_SHADOWS 0x2000
#define NUM_SCREENS 40
#define MANY_FIRST 20

struct Node { struct Node *ln_Succ, *ln_Pred; UBYTE ln_Type; int8_t ln_Pri; const char *ln_Name; };
struct List { struct Node *lh_Head, *lh_Tail, *lh_TailPred; UBYTE lh_Type, l_pad; };
struct Screen { int unused; };
struct PubScreenNode {
    struct Node psn_Node;
    struct Screen *psn_Screen;
    UWORD psn_Flags;
    int16_t psn_Size, psn_VisitorCount;
    void *psn_SigTask;
    UBYTE psn_SigBit;
};
struct M68KEmuContext {
    UBYTE *mem;
    ULONG mem_size, pubscreen_list;
    BOOL low_guard;
    UWORD num_shadows, pubscreen_locks;
    struct { ULONG m68k_addr; void *native_ptr; UWORD type; } shadow_map[32];
    APTR pubscreen_locked[16];
    UWORD num_pubscreen_locked;
};
struct M68KThunkEntry { ULONG lvo; IPTR (*thunk)(struct M68KEmuContext *, void *); };
struct FixtureLib {
    const struct M68KThunkEntry *thunks, *gen_thunks;
    ULONG num_thunks, num_gen_thunks;
};

static struct List native_list;
static struct Screen screens[NUM_SCREENS];
static struct PubScreenNode *native_nodes;
static unsigned num_native_nodes;
static int visitors[NUM_SCREENS];
static unsigned locks, unlocks, frees, allocs, bad_free;
static unsigned screen_locks, screen_unlocks, locked_inside_list, creates;
static struct Screen *replacement;
static BOOL alloc_fails;
static const struct FixtureLib intuition;

static struct List *LockPubScreenList(void) { locks++; return &native_list; }
static void UnlockPubScreenList(void) { unlocks++; }
static struct Screen *LockPubScreen(CONST_STRPTR name)
{
    screen_locks++;
    locked_inside_list += locks != unlocks;
    for (unsigned i = 0; i < num_native_nodes; i++)
    {
        struct PubScreenNode *psn = &native_nodes[i];
        struct Screen *scr;

        if (strcmp(psn->psn_Node.ln_Name, name) || (psn->psn_Flags & PSNF_PRIVATE))
            continue;
        scr = replacement ? replacement : psn->psn_Screen;
        visitors[scr - screens]++;
        psn->psn_VisitorCount++;
        return scr;
    }
    return NULL;
}
static void UnlockPubScreen(CONST_STRPTR name, struct Screen *scr)
{
    screen_unlocks++;
    if (!name && scr)
        visitors[scr - screens]--;
}
struct M68KStructLayout { UWORD shadow_type; };
static const struct M68KStructLayout *shadow_find_layout(const char *name)
{
    static const struct M68KStructLayout screen = { 60 };
    return strcmp(name, "Screen") ? NULL : &screen;
}
/* as the real one: an existing Screen shadow is reused, else one is made */
static ULONG shadow_create_by_name(struct M68KEmuContext *ctx, const char *name, void *native)
{
    UWORD n = ctx->num_shadows;

    if (strcmp(name, "Screen"))
        return 0;
    for (UWORD i = 0; i < n; i++)
        if (ctx->shadow_map[i].native_ptr == native && ctx->shadow_map[i].type == 60)
            return ctx->shadow_map[i].m68k_addr;
    if (n >= sizeof(ctx->shadow_map) / sizeof(ctx->shadow_map[0]))
        return 0;
    creates++;
    ctx->shadow_map[n].m68k_addr = NEW_SHADOWS + n * 0x100;
    ctx->shadow_map[n].native_ptr = native;
    ctx->shadow_map[n].type = 60;
    ctx->num_shadows = n + 1;
    return ctx->shadow_map[n].m68k_addr;
}
static void *native_of(const struct M68KEmuContext *ctx, ULONG addr)
{
    for (UWORD i = 0; i < ctx->num_shadows; i++)
        if (ctx->shadow_map[i].m68k_addr == addr)
            return ctx->shadow_map[i].native_ptr;
    return NULL;
}
#define ForeachNode(l, n) \
    for (n = (void *)(l)->lh_Head; ((struct Node *)(n))->ln_Succ; n = (void *)((struct Node *)(n))->ln_Succ)
static void m68k_low_write_trap(struct M68KEmuContext *ctx, ULONG addr, const char *source)
{
    fprintf(stderr, "Unexpected low write at %u (%s)\n", (unsigned)addr, source);
}
static ULONG M68KEmu_HeapAlloc(struct M68KEmuContext *ctx, ULONG size, ULONG flags)
{
    allocs++;
    if (alloc_fails || size > ctx->mem_size - COPY_ADDR)
        return 0;
    if (flags & MEMF_CLEAR) memset(ctx->mem + COPY_ADDR, 0, size);
    return COPY_ADDR;
}
static void M68KEmu_HeapFree(struct M68KEmuContext *ctx, ULONG addr, ULONG size)
{
    frees++;
    bad_free += addr != COPY_ADDR || size != 0;
}

#include "pubscreenlist.inc"

static const struct FixtureLib intuition = {
    fixture_manual, fixture_gen,
    sizeof(fixture_manual) / sizeof(fixture_manual[0]) - 1,
    sizeof(fixture_gen) / sizeof(fixture_gen[0]) - 1
};

#define CHECK(expr) do { if (!(expr)) { fprintf(stderr, "Failed: %s\n", #expr); return 1; } } while (0)

/* link nodes[0..n-1] into the native list */
static void set_list(struct PubScreenNode *nodes, unsigned n)
{
    for (unsigned i = 0; i < n; i++)
    {
        nodes[i].psn_Node.ln_Succ = i + 1 < n ? &nodes[i + 1].psn_Node : (struct Node *)&native_list.lh_Tail;
        nodes[i].psn_Node.ln_Pred = i ? &nodes[i - 1].psn_Node : (struct Node *)&native_list;
    }
    native_list = (struct List){ n ? &nodes[0].psn_Node : (struct Node *)&native_list.lh_Tail,
                                 NULL, n ? &nodes[n - 1].psn_Node : (struct Node *)&native_list, 0xff, 0xff };
    native_nodes = nodes;
    num_native_nodes = n;
}

static ULONG copy_node(struct M68KEmuContext *ctx, unsigned i)
{
    return ctx->pubscreen_list + 14 + i * 30;
}

static BOOL no_visitors(void)
{
    for (unsigned i = 0; i < NUM_SCREENS; i++)
        if (visitors[i])
            return 0;
    return 1;
}

int main(void)
{
    static UBYTE memory[0x1000];
    struct M68KEmuContext ctx = {
        .mem = memory, .mem_size = sizeof(memory), .low_guard = 1,
        /* the first screen is known from an earlier LockPubScreen(), the
           second only as a shadow of another kind */
        .num_shadows = 2, .shadow_map = {{ SCREEN_ADDR, &screens[0], 60 }, { 0x540, &screens[1], 7 }}
    };
    struct PubScreenNode nodes[] = {
        { { NULL, NULL, 3, -2, "Alpha" }, &screens[0], 0x1234, 99, 0x135, &ctx, 7 },
        { { NULL, NULL, 4, 2, "Beta" }, &screens[1], 0x4320, 99, 0x246, &ctx, 9 }
    };
    set_list(nodes, 2);
    memset(memory, 0xa5, sizeof(memory));

    IPTR result = dispatch(&ctx, 522);
    if (!result && locks > unlocks) dispatch(&ctx, 528);    /* balance the baseline call */
    CHECK(result >= COPY_ADDR && result <= sizeof(memory) - 74 && !(result & 1));
    ULONG list = result, pred = list, node = m68k_read32(&ctx, list);
    /* the native lock is released as soon as the copy is taken */
    CHECK(locks == 1 && unlocks == 1 && allocs == 1 && frees == 0);
    CHECK(m68k_read32(&ctx, list + 4) == 0 && m68k_read16(&ctx, list + 12) == 0);
    for (unsigned i = 0; i < 2; i++)
    {
        CHECK(node == list + 14 + i * 30 && m68k_read32(&ctx, node + 4) == pred);
        CHECK(memory[node + 8] == nodes[i].psn_Node.ln_Type);
        CHECK(memory[node + 9] == (UBYTE)nodes[i].psn_Node.ln_Pri);
        ULONG name = m68k_read32(&ctx, node + 10);
        const char *expected = nodes[i].psn_Node.ln_Name;
        size_t len = strnlen(expected, sizeof(memory)) + 1;
        CHECK(name >= list + 74 && name <= sizeof(memory) - len);
        CHECK(memcmp(memory + name, expected, len) == 0);
        /* every screen has an address the program can use, of the right screen */
        ULONG screen = m68k_read32(&ctx, node + 14);
        CHECK(screen && native_of(&ctx, screen) == &screens[i]);
        CHECK(m68k_read16(&ctx, node + 18) == nodes[i].psn_Flags);
        CHECK(m68k_read16(&ctx, node + 20) == 30);
        /* the count from before the bridge's own visitor lock */
        CHECK(m68k_read16(&ctx, node + 22) == (i ? 0x246 : 0x135));
        CHECK(m68k_read32(&ctx, node + 24) == 0 && m68k_read16(&ctx, node + 28) == nodes[i].psn_SigBit << 8);
        pred = node;
        node = m68k_read32(&ctx, node);
    }
    CHECK(node == list + 4 && m68k_read32(&ctx, node) == 0);
    CHECK(m68k_read32(&ctx, list + 8) == pred);
    /* the known screen keeps its shadow, the other one gets a Screen shadow */
    CHECK(m68k_read32(&ctx, list + 14 + 14) == SCREEN_ADDR && creates == 1);
    /* one visitor lock per screen, taken outside the native list lock */
    CHECK(screen_locks == 2 && visitors[0] == 1 && visitors[1] == 1 && !locked_inside_list);
    /* a second lock sees the same copy and takes no more visitor locks;
       the last unlock frees it and releases them */
    CHECK(dispatch(&ctx, 522) == list && locks == 1 && unlocks == 1 && allocs == 1 && screen_locks == 2);
    dispatch(&ctx, 528);
    CHECK(frees == 0 && ctx.pubscreen_list == list && screen_unlocks == 0 && visitors[0] == 1);
    dispatch(&ctx, 528);
    CHECK(unlocks == 1 && frees == 1 && !bad_free && !ctx.pubscreen_list);
    CHECK(screen_unlocks == 2 && no_visitors() && !ctx.num_pubscreen_locked);
    dispatch(&ctx, 528);
    CHECK(unlocks == 1 && frees == 1 && screen_unlocks == 2);

    alloc_fails = 1;
    CHECK(dispatch(&ctx, 522) == 0);
    CHECK(locks == 2 && unlocks == 2 && allocs == 2 && frees == 1 && !ctx.pubscreen_list);
    CHECK(screen_locks == 2);
    dispatch(&ctx, 528);
    CHECK(unlocks == 2 && frees == 1);
    alloc_fails = 0;

    /* a screen in private state, the program's own screen, and a screen
       replaced under the same name between the two phases */
    {
        struct PubScreenNode more[] = {
            { { NULL, NULL, 0, 0, "Priv" }, &screens[2], PSNF_PRIVATE, 1, 0, NULL, 0 },
            { { NULL, NULL, 0, 0, "Own" }, &screens[3], 0, 0, 0, NULL, 0 },
            { { NULL, NULL, 0, 0, "Gamma" }, &screens[4], 0, 0, 0, NULL, 0 },
            { { NULL, NULL, 0, 0, "Delta" }, &screens[5], 0, 0, 0, NULL, 0 }
        };
        unsigned before = screen_locks;

        ctx.shadow_map[ctx.num_shadows].m68k_addr = OWN_ADDR;
        ctx.shadow_map[ctx.num_shadows].native_ptr = &screens[3];
        ctx.shadow_map[ctx.num_shadows].type = M68K_SHADOW_SCREEN;
        ctx.num_shadows++;
        set_list(more, 4);
        CHECK(dispatch(&ctx, 522) == COPY_ADDR);
        CHECK(m68k_read32(&ctx, copy_node(&ctx, 0) + 14) == 0 && visitors[2] == 0);
        CHECK(m68k_read32(&ctx, copy_node(&ctx, 1) + 14) == OWN_ADDR && visitors[3] == 0);
        CHECK(m68k_read32(&ctx, copy_node(&ctx, 2) + 14) != 0 && visitors[4] == 1);
        CHECK(screen_locks == before + 2 && ctx.num_pubscreen_locked == 2);
        dispatch(&ctx, 528);
        CHECK(no_visitors());

        replacement = &screens[9];
        before = screen_unlocks;
        CHECK(dispatch(&ctx, 522) == COPY_ADDR);
        CHECK(m68k_read32(&ctx, copy_node(&ctx, 2) + 14) == 0);
        CHECK(m68k_read32(&ctx, copy_node(&ctx, 3) + 14) == 0);
        CHECK(screen_unlocks == before + 2 && no_visitors() && !ctx.num_pubscreen_locked);
        dispatch(&ctx, 528);
        replacement = NULL;

        /* the program ends while it holds the list */
        CHECK(dispatch(&ctx, 522) == COPY_ADDR && visitors[4] == 1 && visitors[5] == 1);
        CHECK(TEARDOWN_RELEASES);
        m68k_pubscreen_list_release(&ctx);
        CHECK(no_visitors() && !ctx.num_pubscreen_locked);
        ctx.pubscreen_list = 0;
        ctx.pubscreen_locks = 0;
    }

    /* past the bound no screen is locked and psn_Screen stays 0 */
    {
        struct PubScreenNode many[M68KEMU_MAX_PUBSCREEN_LOCKS + 2];
        static char names[M68KEMU_MAX_PUBSCREEN_LOCKS + 2][3];
        unsigned before = screen_locks;

        for (unsigned i = 0; i < M68KEMU_MAX_PUBSCREEN_LOCKS + 2; i++)
        {
            names[i][0] = 'S';
            names[i][1] = (char)('a' + i);
            memset(&many[i], 0, sizeof(many[i]));
            many[i].psn_Node.ln_Name = names[i];
            many[i].psn_Screen = &screens[MANY_FIRST + i];
        }
        set_list(many, M68KEMU_MAX_PUBSCREEN_LOCKS + 2);
        CHECK(dispatch(&ctx, 522) == COPY_ADDR);
        CHECK(screen_locks == before + M68KEMU_MAX_PUBSCREEN_LOCKS);
        for (unsigned i = 0; i < M68KEMU_MAX_PUBSCREEN_LOCKS + 2; i++)
        {
            ULONG screen = m68k_read32(&ctx, copy_node(&ctx, i) + 14);

            if (i < M68KEMU_MAX_PUBSCREEN_LOCKS)
                CHECK(screen && native_of(&ctx, screen) == &screens[MANY_FIRST + i] &&
                      visitors[MANY_FIRST + i] == 1);
            else
                CHECK(screen == 0 && visitors[MANY_FIRST + i] == 0);
        }
        dispatch(&ctx, 528);
        CHECK(no_visitors() && !ctx.num_pubscreen_locked);
    }
    printf("LockPubScreenList: all checks passed\n");
    return 0;
}
