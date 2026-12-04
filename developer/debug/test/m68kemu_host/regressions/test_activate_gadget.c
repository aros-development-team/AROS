/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.
    Author: Michele Dipace (@kaffeine1)

    ActivateGadget takes the native gadget and window, never program memory.
*/
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

typedef uint16_t UWORD;
typedef uint32_t ULONG;
typedef uintptr_t IPTR;
typedef int BOOL;
enum { FALSE, TRUE };
#define M68KEMU_HANDLE_BASE 0x7F000000UL

struct Gadget { int unused; };
struct Window { int unused; };
struct Requester { int unused; };
struct M68KEmuContext {
    unsigned char *mem;
    ULONG mem_size, num_handles, num_gadmap;
    IPTR *handles;
    UWORD num_shadows;
    struct { ULONG m68k; void *native; } gadmap[1];
    struct { ULONG m68k_addr; void *native_ptr; } shadow_map[1];
};
struct M68KThunkEntry {
    ULONG lvo;
    IPTR (*thunk)(struct M68KEmuContext *, void *);
};
struct CPU { ULONG a[3], d0; };
#define THUNK_A(n) (((struct CPU *)cpu)->a[n])
#define gadgets_sync_back(ctx) ((void)(ctx))

static BOOL native_result;
static unsigned calls;
static struct Gadget *seen_gadget;
static struct Window *seen_window;
static struct Requester *seen_requester;

/* Record pointers without dereferencing any of them, including on the base. */
static BOOL ActivateGadget(struct Gadget *g, struct Window *w, struct Requester *r)
{
    ++calls;
    seen_gadget = g;
    seen_window = w;
    seen_requester = r;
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

int main(void)
{
    enum { MAPPED = 16, UNMAPPED = 64, WINDOW = 112, REQUESTER = 128 };
    _Alignas(max_align_t) unsigned char memory[256] = { 0 };
    struct Gadget gadget = { 0 };
    struct Window window = { 0 };
    struct M68KEmuContext ctx = {
        .mem = memory, .mem_size = sizeof(memory), .num_gadmap = 1, .num_shadows = 1,
        .gadmap = {{ MAPPED, &gadget }}, .shadow_map = {{ WINDOW, &window }},
    };
    const ULONG addresses[] = { MAPPED, MAPPED, UNMAPPED, WINDOW };
    unsigned failures = 0;
    for (unsigned i = 0; i < sizeof(addresses) / sizeof(addresses[0]); ++i) {
        struct CPU cpu = { { addresses[i], WINDOW, REQUESTER }, UINT32_MAX };
        BOOL mapped = i < 2;
        native_result = i != 1;
        calls = 0;
        dispatch(&ctx, &cpu, 462);
        if (cpu.d0 != (ULONG)(mapped && native_result) || calls != (unsigned)mapped ||
            (mapped && (seen_gadget != &gadget || seen_window != &window || seen_requester))) {
            fprintf(stderr, "ActivateGadget case %u failed\n", i + 1);
            ++failures;
        }
    }
    printf("ActivateGadget: 4 cases, %u failed\n", failures);
    return failures != 0;
}
