/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    The production exec list thunks on small ordinary lists in the program's memory. Insert, AddHead and AddTail link
    nodes there and Remove unlinks them again: head, middle, tail and a single node, plain nodes and a node with a native twin
    (an I/O request from CreateIORequest, linked into the program's own list), which keeps its twin. A node with a native twin
    and no links of its own is removed natively when the twin is on a native list, and left as it is when the twin has no
    links (as CreateIORequest leaves it); a node only in the program's memory whose links do not lead back to it is left as
    it is, with no write. Exec, the shadow table and the CPU registers are doubles; no CPU runs. This is not an AROS
    image test.
*/
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

typedef uint8_t UBYTE; typedef uint16_t UWORD; typedef uint32_t ULONG; typedef intptr_t IPTR; typedef int BOOL;
#define TRUE 1
#define FALSE 0

struct Node { struct Node *ln_Succ, *ln_Pred; };
struct List { int dummy; };
struct ShadowEntry { ULONG m68k_addr; void *native_ptr; UWORD type; };
struct M68KEmuContext {
    UBYTE *mem; ULONG mem_size; BOOL low_guard, trace_calls, trace_end;
    struct ShadowEntry shadow_map[8]; UWORD num_shadows;
};

#define MEM_SIZE 0x2000
static UBYTE memory[MEM_SIZE];
static struct M68KEmuContext ctx;
static ULONG regs_a[8];
static int low_traps, traced, native_removes, native_inserts, native_addheads, native_addtails;
static void *native_removed;

static void m68k_low_write_trap(struct M68KEmuContext *c, ULONG a, const char *w) { (void)c; (void)a; (void)w; low_traps++; }
static void bug(const char *f, ...) { (void)f; traced++; }
static void *shadow_lookup(struct M68KEmuContext *c, ULONG a)
{
    for (UWORD i = 0; i < c->num_shadows; i++) if (c->shadow_map[i].m68k_addr == a) return c->shadow_map[i].native_ptr;
    return NULL;
}
static void *m68k_to_host_or_shadow(struct M68KEmuContext *c, ULONG a)
{
    void *s = shadow_lookup(c, a);
    return s ? s : a && a < c->mem_size ? c->mem + a : NULL;
}
static void Remove(struct Node *n) { native_removes++; native_removed = n; }
static void Insert(struct List *l, struct Node *n, struct Node *p) { (void)l; (void)n; (void)p; native_inserts++; }
static void AddHead(struct List *l, struct Node *n) { (void)l; (void)n; native_addheads++; }
static void AddTail(struct List *l, struct Node *n) { (void)l; (void)n; native_addtails++; }

#define THUNK_A(n) (regs_a[n])
#define THUNK_PTR(n) m68k_to_host_or_shadow(ctx, regs_a[n])

#include "remove_guest_links.inc"

static unsigned checks, failed;
#define CHECK(c, l) do { checks++; if (!(c)) { failed++; printf("FAIL %s\n", l); } } while (0)

static struct Node native_twin, native_other, native_head, native_tail;
static void reset(void)
{
    memset(&native_twin, 0, sizeof native_twin); memset(&native_other, 0, sizeof native_other);
    memset(memory, 0, sizeof memory); memset(&ctx, 0, sizeof ctx); memset(regs_a, 0, sizeof regs_a);
    ctx.mem = memory; ctx.mem_size = MEM_SIZE; ctx.low_guard = TRUE;
    low_traps = traced = native_removes = native_inserts = native_addheads = native_addtails = 0; native_removed = NULL;
}
static ULONG rd(ULONG a) { return m68k_read32(&ctx, a); }
static void wr(ULONG a, ULONG v) { m68k_write32(&ctx, a, v); }
static void newlist(ULONG l) { wr(l, l + 4); wr(l + 4, 0); wr(l + 8, l); }
static void twin(ULONG a, void *n) { ctx.shadow_map[ctx.num_shadows].m68k_addr = a; ctx.shadow_map[ctx.num_shadows].native_ptr = n; ctx.shadow_map[ctx.num_shadows++].type = 31; }

static void insert(ULONG l, ULONG n, ULONG pred) { regs_a[0] = l; regs_a[1] = n; regs_a[2] = pred; thunk_exec_Insert_m(&ctx, NULL); }
static void addhead(ULONG l, ULONG n) { regs_a[0] = l; regs_a[1] = n; thunk_exec_AddHead_m(&ctx, NULL); }
static void addtail(ULONG l, ULONG n) { regs_a[0] = l; regs_a[1] = n; thunk_exec_AddTail_m(&ctx, NULL); }
static void removen(ULONG n) { regs_a[1] = n; thunk_exec_Remove_m(&ctx, NULL); }

/* The list read forwards and backwards, at most 16 nodes: TRUE when both ways give exactly want[0..count-1]. */
static BOOL list_is(ULONG l, const ULONG *want, int count)
{
    ULONG n = rd(l);
    int i = 0;
    for (; rd(n) && i < 16; n = rd(n), i++)
        if (i >= count || !want || n != want[i] || rd(rd(n + 4)) != n)
            return FALSE;
    if (i != count || n != l + 4)
        return FALSE;
    n = rd(l + 8);
    for (i = count - 1; rd(n + 4) && i >= 0; n = rd(n + 4), i--)
        if (!want || n != want[i])
            return FALSE;
    return i == -1 && n == l;
}

int main(void)
{
    const ULONG L = 0x1000, A = 0x1100, B = 0x1120, C = 0x1140, S = 0x1160, Q = 0x1180;
    UBYTE before[MEM_SIZE];

    reset(); newlist(L);
    addtail(L, A); addtail(L, B); addtail(L, C);
    { const ULONG w[] = {A, B, C}; CHECK(list_is(L, w, 3), "three nodes linked with AddTail"); }
    removen(B);
    { const ULONG w[] = {A, C}; CHECK(list_is(L, w, 2), "the middle node is unlinked"); }
    removen(A);
    { const ULONG w[] = {C}; CHECK(list_is(L, w, 1), "the head node is unlinked"); }
    removen(C);
    CHECK(list_is(L, NULL, 0), "the last node is unlinked and the list is empty");
    CHECK(native_removes == 0 && low_traps == 0 && traced == 0, "plain nodes never reach the native functions");

    reset(); newlist(L);
    addhead(L, A); insert(L, C, A); insert(L, B, A); insert(L, Q, 0);
    { const ULONG w[] = {Q, A, B, C}; CHECK(list_is(L, w, 4), "Insert after a node and at the head, AddHead"); }
    removen(C); removen(Q);
    { const ULONG w[] = {A, B}; CHECK(list_is(L, w, 2), "the tail and the head again"); }

    reset(); newlist(L); twin(S, &native_twin);
    addtail(L, A); insert(L, S, A); addtail(L, C);
    { const ULONG w[] = {A, S, C}; CHECK(list_is(L, w, 3), "a node with a native twin is linked into the program's list"); }
    removen(S);
    { const ULONG w[] = {A, C}; CHECK(list_is(L, w, 2), "Remove unlinks it from the program's list"); }
    CHECK(native_removes == 0, "its native twin is not removed");
    CHECK(shadow_lookup(&ctx, S) == &native_twin, "it keeps its native twin");
    insert(L, S, A);
    { const ULONG w[] = {A, S, C}; CHECK(list_is(L, w, 3), "linked again, it is in the list once and the list ends"); }
    removen(S); insert(L, S, C); removen(S); addhead(L, S);
    { const ULONG w[] = {S, A, C}; CHECK(list_is(L, w, 3), "removed and linked again and again, the list stays whole"); }

    reset(); newlist(L); twin(S, &native_twin); addtail(L, S);
    removen(S);
    CHECK(list_is(L, NULL, 0) && native_removes == 0, "a single node with a native twin leaves the list empty");

    reset(); twin(S, &native_twin); memcpy(before, memory, sizeof memory);
    native_twin.ln_Succ = &native_tail; native_twin.ln_Pred = &native_head;
    removen(S);
    CHECK(native_removes == 1 && native_removed == &native_twin, "a node with a native twin on a native list is removed natively");
    CHECK(!memcmp(before, memory, sizeof memory), "with no write to the program's memory");

    reset(); twin(S, &native_twin); memcpy(before, memory, sizeof memory); ctx.trace_end = TRUE;
    removen(S);
    CHECK(native_removes == 0 && traced == 1, "a native twin with no links, as CreateIORequest leaves it, is left as it is");
    native_twin.ln_Succ = &native_tail;
    removen(S);
    CHECK(native_removes == 0 && !memcmp(before, memory, sizeof memory), "and so is one with a single link, with no write");

    reset(); removen(0);
    CHECK(native_removes == 0, "Remove(NULL) does nothing");

    reset(); regs_a[1] = MEM_SIZE + 0x100; thunk_exec_Remove_m(&ctx, NULL);
    CHECK(native_removes == 0, "an address outside the program's memory that names no native node: no native call");

    reset(); newlist(L); addtail(L, A); addtail(L, B); twin(Q, &native_other);
    memcpy(before, memory, sizeof memory);
    removen(C);
    CHECK(!memcmp(before, memory, sizeof memory) && native_removes == 0, "an unlinked node is left as it is, with no write");
    wr(C, B); wr(C + 4, A); memcpy(before, memory, sizeof memory);
    removen(C);
    CHECK(!memcmp(before, memory, sizeof memory) && native_removes == 0, "links that do not lead back to the node: no write");
    wr(C, C); wr(C + 4, C); memcpy(before, memory, sizeof memory);
    removen(C);
    CHECK(!memcmp(before, memory, sizeof memory), "a node that names itself: no write");
    wr(C, B + 1); wr(C + 4, A); memcpy(before, memory, sizeof memory);
    removen(C);
    CHECK(!memcmp(before, memory, sizeof memory), "an odd successor: no write");
    wr(C, MEM_SIZE - 4); wr(C + 4, A); memcpy(before, memory, sizeof memory);
    removen(C);
    CHECK(!memcmp(before, memory, sizeof memory), "a successor whose ln_Pred slot is past the end: no write");
    wr(C, B); wr(C + 4, 0x40); memcpy(before, memory, sizeof memory);
    removen(C);
    CHECK(!memcmp(before, memory, sizeof memory) && low_traps == 0, "a predecessor in guarded low memory: no write");
    removen(MEM_SIZE - 4);
    removen(C + 1);
    CHECK(!memcmp(before, memory, sizeof memory) && native_removes == 0, "a node at the end of memory or at an odd address: no write");
    { const ULONG w[] = {A, B}; CHECK(list_is(L, w, 2), "the list itself is unchanged"); }

    printf("m68kemu Remove on the program's lists: %u checks, %u failed\n", checks, failed);
    return failed ? 1 : 0;
}
