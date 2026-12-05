/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.
    Author: Michele Dipace (@kaffeine1)

    Exercise the Intuition Remember vectors using the extracted thunks,
    table rows and memory accessors with a checked heap double.
*/
#include <stdint.h>
#include <stdio.h>
#include <string.h>

typedef uint32_t ULONG;
typedef uint8_t UBYTE;
typedef uint16_t UWORD;
typedef uintptr_t IPTR;
typedef int BOOL;

enum { MEM_SIZE = 0x2000, KEY = 0x800, NODE_SIZE = 12 };
#define MEMF_ANY   0UL
#define MEMF_CHIP  (1UL << 1)
#define MEMF_CLEAR (1UL << 16)

struct M68KEmuContext
{
    UBYTE *mem;
    ULONG mem_size;
    BOOL low_guard;
};

struct Registers
{
    ULONG a0, d0, d1;
};

#define THUNK_A(n) (((struct Registers *)cpu)->a##n)
#define THUNK_D(n) (((struct Registers *)cpu)->d##n)

struct M68KThunkEntry
{
    unsigned lvo;
    IPTR (*thunk)(struct M68KEmuContext *, void *);
};

static UBYTE memory[MEM_SIZE];
static struct M68KEmuContext context = { memory, sizeof(memory), 1 };
static struct Allocation
{
    ULONG address, size, flags;
    BOOL live;
} allocations[16];
static unsigned num_allocations, num_frees, bad_frees, low_writes;
static ULONG next_address, fail_size;
static unsigned checks, failures;

#define CHECK(condition) do { \
    checks++; \
    if (!(condition)) { \
        fprintf(stderr, "line %d: %s\n", __LINE__, #condition); \
        failures++; \
    } \
} while (0)

static void m68k_low_write_trap(struct M68KEmuContext *ctx, ULONG addr, const char *why)
{
    (void)ctx;
    (void)addr;
    (void)why;
    low_writes++;
}

static ULONG M68KEmu_HeapAlloc(struct M68KEmuContext *ctx, ULONG size, ULONG flags)
{
    struct Allocation *rec;

    if (num_allocations == sizeof(allocations) / sizeof(allocations[0]))
        return 0;
    rec = &allocations[num_allocations++];
    rec->size = size;
    rec->flags = flags;
    if ((fail_size && size == fail_size) || next_address >= ctx->mem_size ||
        size > ctx->mem_size - next_address)
        return 0;

    rec->address = next_address;
    rec->live = 1;
    next_address = (next_address + size + 15) & ~7UL;
    memset(ctx->mem + rec->address, (flags & MEMF_CLEAR) ? 0 : 0xa5, size);
    return rec->address;
}

static void M68KEmu_HeapFree(struct M68KEmuContext *ctx, ULONG addr, ULONG size)
{
    (void)ctx;
    for (unsigned i = 0; i < num_allocations; i++)
    {
        struct Allocation *rec = &allocations[i];
        if (rec->address == addr && rec->live && rec->size == size)
        {
            rec->live = 0;
            num_frees++;
            return;
        }
    }
    bad_frees++;
}

#include "remember_guest.inc"

static ULONG call(unsigned lvo, ULONG key, ULONG d0, ULONG d1)
{
    const struct M68KThunkEntry *tables[] = { fixture_manual, fixture_gen };
    struct Registers regs = { key, d0, d1 };

    /* As in the dispatcher, the first non-null manual match wins. */
    for (unsigned i = 0; i < sizeof(tables) / sizeof(tables[0]); i++)
        for (const struct M68KThunkEntry *row = tables[i]; row->lvo; row++)
            if (row->lvo == lvo && row->thunk)
                return (ULONG)row->thunk(&context, &regs);
    return 0;
}

static void reset(void)
{
    memset(memory, 0xa5, sizeof(memory));
    memset(allocations, 0, sizeof(allocations));
    num_allocations = num_frees = bad_frees = low_writes = 0;
    next_address = 0x1000;
    fail_size = 0;
    m68k_write32(&context, KEY, 0);
}

static unsigned requested(ULONG size, ULONG flags)
{
    unsigned count = 0;
    for (unsigned i = 0; i < num_allocations; i++)
        if (allocations[i].size == size && allocations[i].flags == flags)
            count++;
    return count;
}

static BOOL freed(ULONG addr)
{
    for (unsigned i = 0; addr && i < num_allocations; i++)
        if (allocations[i].address == addr)
            return !allocations[i].live;
    return 0;
}

static BOOL clear_block(ULONG addr, ULONG size)
{
    if (!m68k_in_mem(&context, addr, size))
        return 0;
    for (ULONG i = 0; i < size; i++)
        if (memory[addr + i])
            return 0;
    return 1;
}

/* Seed lists independently, so FreeRemember is tested even if AllocRemember is missing. */
static ULONG seed_node(ULONG next, ULONG size, ULONG *block)
{
    ULONG node;
    *block = M68KEmu_HeapAlloc(&context, size, MEMF_ANY);
    node = M68KEmu_HeapAlloc(&context, NODE_SIZE, MEMF_ANY);
    m68k_write32(&context, node, next);
    m68k_write32(&context, node + 4, size);
    m68k_write32(&context, node + 8, *block);
    return node;
}

static void test_allocations(void)
{
    ULONG first, second, oldest, newest;
    const ULONG flags = MEMF_CHIP | MEMF_CLEAR;

    reset();
    first = call(396, KEY, 19, MEMF_ANY);
    oldest = m68k_read32(&context, KEY);
    CHECK(m68k_in_mem(&context, first, 19) && first != oldest);
    CHECK(m68k_in_mem(&context, oldest, NODE_SIZE) &&
          m68k_read32(&context, oldest) == 0 &&
          m68k_read32(&context, oldest + 4) == 19 &&
          m68k_read32(&context, oldest + 8) == first);
    CHECK(requested(NODE_SIZE, MEMF_ANY) == 1 && requested(19, MEMF_ANY) == 1);

    second = call(396, KEY, 27, flags);
    newest = m68k_read32(&context, KEY);
    CHECK(m68k_in_mem(&context, second, 27) && second != first && second != newest);
    CHECK(m68k_in_mem(&context, newest, NODE_SIZE) && newest != oldest &&
          m68k_read32(&context, newest) == oldest &&
          m68k_read32(&context, newest + 4) == 27 &&
          m68k_read32(&context, newest + 8) == second &&
          m68k_read32(&context, oldest) == 0);
    CHECK(requested(NODE_SIZE, MEMF_ANY) == 2 && requested(27, flags) == 1);
    CHECK(clear_block(second, 27));
}

static void test_failed_allocations(void)
{
    const ULONG old_key = 0x900, size = 23;

    reset();
    m68k_write32(&context, KEY, old_key);
    fail_size = size;
    CHECK(call(396, KEY, size, MEMF_CHIP) == 0 && m68k_read32(&context, KEY) == old_key);
    CHECK(requested(NODE_SIZE, MEMF_ANY) == 1 && requested(size, MEMF_CHIP) == 1);
    CHECK(num_frees == 1 && bad_frees == 0);

    reset();
    m68k_write32(&context, KEY, old_key);
    fail_size = NODE_SIZE;
    CHECK(call(396, KEY, size, MEMF_ANY) == 0 && m68k_read32(&context, KEY) == old_key);
    CHECK(num_allocations == 1 && requested(NODE_SIZE, MEMF_ANY) == 1 &&
          num_frees == 0 && bad_frees == 0);
}

static void test_free(ULONG d0)
{
    ULONG first, second, oldest, newest;
    /* reallyForget is a BOOL: the high word of D0 is not part of it */
    ULONG really_forget = d0 & 0xffff;

    reset();
    oldest = seed_node(0, 19, &first);
    newest = seed_node(oldest, 27, &second);
    m68k_write32(&context, KEY, newest);
    call(408, KEY, d0, 0);
    CHECK(m68k_read32(&context, KEY) == 0);
    CHECK(freed(oldest) && freed(newest));
    CHECK(freed(first) == (really_forget != 0) && freed(second) == (really_forget != 0));
    CHECK(num_frees == (really_forget ? 4u : 2u) && bad_frees == 0);
    if (!really_forget)
    {
        unsigned previous_frees = num_frees;
        M68KEmu_HeapFree(&context, first, 19);
        M68KEmu_HeapFree(&context, second, 27);
        CHECK(num_frees == previous_frees + 2 && bad_frees == 0);
    }
}

static void test_keys(void)
{
    const ULONG invalid_keys[] = { 0, MEM_SIZE, MEM_SIZE - 2, UINT32_MAX, 0x40 };
    UBYTE before[MEM_SIZE];

    reset();
    memcpy(before, memory, sizeof(before));
    call(408, KEY, 1, 0);
    CHECK(!memcmp(memory, before, sizeof(before)) && !num_allocations && !num_frees && !bad_frees);

    for (unsigned i = 0; i < sizeof(invalid_keys) / sizeof(invalid_keys[0]); i++)
    {
        CHECK(call(396, invalid_keys[i], 19, MEMF_CLEAR) == 0 &&
              !memcmp(memory, before, sizeof(before)) && !num_allocations && !num_frees &&
              !bad_frees && !low_writes);
        call(408, invalid_keys[i], 1, 0);
        CHECK(!memcmp(memory, before, sizeof(before)) && !num_allocations && !num_frees &&
              !bad_frees && !low_writes);
    }
}

static void test_invalid_link(ULONG next)
{
    ULONG block, node;

    reset();
    node = seed_node(next, 19, &block);
    m68k_write32(&context, KEY, node);
    call(408, KEY, 1, 0);
    CHECK(m68k_read32(&context, KEY) == 0);
    CHECK(freed(block) && freed(node) && num_frees == 2 && bad_frees == 0);
}

static void test_cycle(void)
{
    ULONG first, second, third, tail, entry, head;

    reset();
    tail = seed_node(0, 19, &first);
    entry = seed_node(tail, 27, &second);
    head = seed_node(entry, 31, &third);
    m68k_write32(&context, tail, entry);
    m68k_write32(&context, KEY, head);
    call(408, KEY, 0x10001, 0);
    CHECK(m68k_read32(&context, KEY) == 0);
    CHECK(freed(head) && freed(entry) && freed(tail) && freed(first) && freed(second) && freed(third));
    /* The walk meets the entry a second time and hands it to the heap once
       more, which ignores a block that is already free. */
    CHECK(num_frees == 6 && bad_frees == 2);
}

int main(void)
{
    test_allocations();
    test_failed_allocations();
    test_free(1);
    test_free(0);
    test_free(0x10000);
    test_free(0x18000);
    test_keys();
    test_invalid_link(MEM_SIZE);
    test_invalid_link(MEM_SIZE - 8);
    test_cycle();
    printf("%u checks, %u failed\n", checks, failures);
    return failures != 0;
}
