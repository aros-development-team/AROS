/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.
    Author: Michele Dipace (@kaffeine1)

    ActivateGadget takes the native gadget and window, never program memory.
*/
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

typedef uint8_t UBYTE;
typedef uint16_t UWORD;
typedef uint32_t ULONG;
typedef uintptr_t IPTR;
typedef int BOOL;
enum { FALSE, TRUE };
#define M68KEMU_HANDLE_BASE 0x7F000000UL
#define GFLG_SELECTED   0x0080
#define GFLG_DISABLED   0x0100
#define GTYP_GTYPEMASK  0x0007
#define GTYP_PROPGADGET 0x0003

struct Gadget { UWORD Flags, GadgetType; void *SpecialInfo; };
struct PropInfo { UWORD Flags, HorizPot, VertPot, HorizBody, VertBody; };
struct Window { int unused; };
struct Requester { int unused; };
struct M68KEmuContext {
    unsigned char *mem;
    ULONG mem_size, num_handles, num_gadmap;
    IPTR *handles;
    BOOL low_guard;
    UWORD num_shadows, num_requesters;
    struct { ULONG m68k; void *native; } gadmap[1];
    struct { ULONG m68k_addr; void *native_ptr; UWORD type; } shadow_map[3];
};
struct M68KThunkEntry {
    ULONG lvo;
    IPTR (*thunk)(struct M68KEmuContext *, void *);
};
struct CPU { ULONG a[3], d0; };
#define THUNK_A(n) (((struct CPU *)cpu)->a[n])

static unsigned low_writes;

static void m68k_low_write_trap(struct M68KEmuContext *ctx, ULONG addr, const char *who)
{
    (void)ctx; (void)addr; (void)who;
    ++low_writes;
}

static BOOL native_result;
static unsigned calls;
static struct Gadget *seen_gadget;
static struct Window *seen_window;
static struct Requester *seen_requester;

/* Record the pointers and leave the gadget selected when activation works,
   as Intuition does, so the copy back to the program can be checked. */
static BOOL ActivateGadget(struct Gadget *g, struct Window *w, struct Requester *r)
{
    ++calls;
    seen_gadget = g;
    seen_window = w;
    seen_requester = r;
    g->Flags = (UWORD)((g->Flags & ~GFLG_SELECTED) | (native_result ? GFLG_SELECTED : 0));
    return native_result;
}

#include "activate_gadget.inc"

static void dispatch(struct M68KEmuContext *ctx, struct CPU *cpu, ULONG lvo)
{
    const struct M68KThunkEntry *tables[] = { fixture_manual, fixture_gen };
    for (unsigned i = 0; i < sizeof(tables) / sizeof(tables[0]); ++i)
        for (const struct M68KThunkEntry *entry = tables[i]; entry->lvo; ++entry)
            if (entry->lvo == lvo && entry->thunk) {
                cpu->d0 = (ULONG)entry->thunk(ctx, cpu);
                return;
            }
}

static UWORD flags_at(const unsigned char *memory, ULONG mg)
{
    return (UWORD)((memory[mg + M68K_GAD_FLAGS] << 8) | memory[mg + M68K_GAD_FLAGS + 1]);
}

int main(void)
{
    enum { MAPPED = 16, UNMAPPED = 64, BOOPSI = 112, OTHER = 160, WINDOW = 208, REQUESTER = 256 };
    enum { WINDOW_SHADOW = 1, OTHER_SHADOW = 5, HIGHLIGHT = 0x0003 };
    static const struct {
        ULONG gadget;
        BOOL native_result;
    } cases[] = {
        { MAPPED, TRUE }, { MAPPED, FALSE }, { UNMAPPED, TRUE },
        { WINDOW, TRUE }, { BOOPSI, TRUE }, { OTHER, TRUE },
    };
    _Alignas(max_align_t) unsigned char memory[512] = { 0 };
    struct Gadget gadget = { 0 }, object = { 0 }, foreign = { 0 };
    struct Window window = { 0 };
    struct M68KEmuContext ctx = {
        .mem = memory, .mem_size = sizeof(memory), .num_gadmap = 1, .num_shadows = 3,
        .gadmap = {{ MAPPED, &gadget }},
        .shadow_map = {{ WINDOW, &window, WINDOW_SHADOW }, { BOOPSI, &object, SHADOW_BOBJ },
                       { OTHER, &foreign, OTHER_SHADOW }},
    };
    unsigned failures = 0;
    const unsigned count = sizeof(cases) / sizeof(cases[0]);
    for (unsigned i = 0; i < count; ++i) {
        struct CPU cpu = { { cases[i].gadget, WINDOW, REQUESTER }, UINT32_MAX };
        struct Gadget *expected = cases[i].gadget == MAPPED ? &gadget :
                                  cases[i].gadget == BOOPSI ? &object : NULL;
        BOOL ok;
        memory[MAPPED + M68K_GAD_FLAGS + 1] = HIGHLIGHT | (cases[i].native_result ? 0 : GFLG_SELECTED);
        memory[BOOPSI + M68K_GAD_FLAGS + 1] = HIGHLIGHT;
        native_result = cases[i].native_result;
        calls = 0;
        seen_gadget = NULL;
        seen_window = NULL;
        seen_requester = (struct Requester *)&cpu;
        dispatch(&ctx, &cpu, 462);
        ok = cpu.d0 == (ULONG)(expected && native_result) && calls == (expected ? 1u : 0u);
        if (expected)
            ok = ok && seen_gadget == expected && seen_window == &window && !seen_requester;
        /* the program's gadget follows the native selected state; a BOOPSI
           stand-in's memory is the object's, not a gadget to write into */
        if (cases[i].gadget == MAPPED)
            ok = ok && flags_at(memory, MAPPED) == (HIGHLIGHT | (native_result ? GFLG_SELECTED : 0));
        ok = ok && flags_at(memory, BOOPSI) == HIGHLIGHT && !low_writes;
        if (!ok) {
            fprintf(stderr, "ActivateGadget case %u failed\n", i + 1);
            ++failures;
        }
    }
    printf("ActivateGadget: %u cases, %u failed\n", count, failures);
    return failures != 0;
}
