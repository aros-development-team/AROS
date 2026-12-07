/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.
    Author: Michele Dipace (@kaffeine1)
*/

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

typedef bool BOOL;
typedef uint8_t UBYTE;
typedef uint16_t UWORD;
typedef uint32_t ULONG;
typedef uintptr_t IPTR;

struct M68KEmuContext {
    UBYTE *mem;
    ULONG mem_size;
    ULONG num_handles;
    IPTR *handles;
    UWORD num_shadows;
    struct {
        ULONG m68k_addr;
        void *native_ptr;
    } shadow_map[1];
};

struct M68KStructLayout {
    const char *name;
    UWORD m68k_size;
};

struct M68KThunkEntry {
    ULONG lvo;
    IPTR (*thunk)(struct M68KEmuContext *ctx, void *cpu);
};

#define THUNK_A(n) (((const ULONG *)cpu)[n])

/* Model the 64-bit native size even on hosts with a different pointer size. */
struct Requester {
    uint64_t words[19];
};

static unsigned native_calls;

static void InitRequester(struct Requester *requester)
{
    ++native_calls;
    if (requester)
        memset(requester, 0, sizeof(struct Requester));
}

#include "initrequester.inc"

static const struct M68KThunkEntry *find_thunk(ULONG lvo)
{
    const struct M68KThunkEntry *tables[] = { manual_thunks, generated_thunks };

    for (size_t i = 0; i < sizeof(tables) / sizeof(tables[0]); ++i)
        for (const struct M68KThunkEntry *entry = tables[i]; entry->lvo; ++entry)
            if (entry->lvo == lvo && entry->thunk)
                return entry;
    return NULL;
}

static unsigned checks, failures;

static void check(BOOL condition, const char *description)
{
    ++checks;
    if (!condition) {
        ++failures;
        printf("FAIL: %s\n", description);
    }
}

static BOOL all_bytes(const UBYTE *memory, size_t size, UBYTE value)
{
    for (size_t i = 0; i < size; ++i)
        if (memory[i] != value)
            return false;
    return true;
}

int main(void)
{
    enum { REQUESTER_SIZE = 112, GUARD_SIZE = 48, PATTERN = 0xa5,
           REQUESTER_ADDR = 0x800, GUEST_SIZE = 0x9ff };
    /* A full native write fits in the array even at the rejected guest span. */
    _Alignas(struct Requester) UBYTE memory[GUEST_SIZE + sizeof(struct Requester)];
    struct M68KEmuContext ctx = { .mem = memory, .mem_size = GUEST_SIZE };
    ULONG regs[] = { REQUESTER_ADDR };
    const struct M68KThunkEntry *entry = find_thunk(138);

    if (!entry) {
        puts("FAIL: no InitRequester thunk at LVO -138");
        return 1;
    }

    memset(memory, PATTERN, sizeof(memory));
    entry->thunk(&ctx, regs);
    check(all_bytes(memory + REQUESTER_ADDR, REQUESTER_SIZE, 0), "68k Requester cleared");
    check(all_bytes(memory + REQUESTER_ADDR - GUARD_SIZE, GUARD_SIZE, PATTERN), "leading guard intact");
    check(all_bytes(memory + REQUESTER_ADDR + REQUESTER_SIZE, GUARD_SIZE, PATTERN), "trailing guard intact");

    memset(memory, PATTERN, sizeof(memory));
    regs[0] = 0;
    entry->thunk(&ctx, regs);
    check(all_bytes(memory, sizeof(memory), PATTERN), "NULL leaves memory intact");

    regs[0] = GUEST_SIZE - REQUESTER_SIZE + 1;
    entry->thunk(&ctx, regs);
    check(all_bytes(memory, sizeof(memory), PATTERN), "Requester ending outside guest memory ignored");
    check(native_calls == 0, "native InitRequester never called");

    printf("InitRequester: %u checks, %u failed\n", checks, failures);
    return failures != 0;
}
