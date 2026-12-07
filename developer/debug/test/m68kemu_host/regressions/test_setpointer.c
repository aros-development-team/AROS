/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.
    Author: Michele Dipace (@kaffeine1)
*/

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef bool BOOL;
typedef uint8_t UBYTE;
typedef uint16_t UWORD;
typedef int16_t WORD;
typedef uint32_t ULONG;
typedef uintptr_t IPTR;
typedef void *APTR;

struct Window { int unused; };
struct M68KEmuContext {
    UBYTE *mem;
    ULONG mem_size;
    UWORD num_shadows;
    struct {
        ULONG m68k_addr;
        void *native_ptr;
    } shadow_map[1];
    ULONG num_handles;
    void **handles;
};

struct Registers { ULONG a[2], d[4]; };
#define THUNK_A(n) (((struct Registers *)cpu)->a[n])
#define THUNK_D(n) (((struct Registers *)cpu)->d[n])
#define THUNK_PTR(n) m68k_to_host_or_shadow(ctx, THUNK_A(n))
#define MEMF_ANY 0

void *AllocVec(ULONG bytes, ULONG flags)
{
    (void)flags;
    return malloc(bytes);
}

void FreeVec(void *ptr)
{
    free(ptr);
}

static struct {
    unsigned calls;
    struct Window *window;
    WORD height, width, x, y;
    BOOL has_data;
    size_t words;
    UWORD rows[32];
} received;

static void SetPointer(struct Window *window, const UWORD *sprite,
                       WORD height, WORD width, WORD x, WORD y)
{
    received.calls++;
    received.window = window;
    received.height = height;
    received.width = width;
    received.x = x;
    received.y = y;
    received.has_data = sprite != NULL;
    if (window && sprite && height > 0 && height <= 16)
    {
        received.words = 2 * (size_t)height;
        /* Read the row bytes as host-order words, as native does. Copying
           bytes also lets the base hand us storage declared as guest bytes. */
        memcpy(received.rows, (const UBYTE *)sprite + 2 * sizeof(UWORD),
               received.words * sizeof(UWORD));
    }
}

#include "setpointer.inc"

static void call(struct M68KEmuContext *ctx, ULONG window, ULONG sprite, ULONG height)
{
    struct Registers regs = {
        .a = { window, sprite },
        .d = { height, 0x12340010, 0x5678ffff, 0xabcdfff9 },
    };

    memset(&received, 0, sizeof(received));
    call_setpointer(ctx, &regs);
}

static unsigned checks, failures;

static void check(BOOL condition, const char *description)
{
    checks++;
    if (!condition)
    {
        failures++;
        fprintf(stderr, "FAIL: %s\n", description);
    }
}

int main(void)
{
    enum { MEM_SIZE = 128, WINDOW = 8, OTHER_WINDOW = 16, SPRITE = 24 };
    enum { EDGE = MEM_SIZE - 8, TRUNCATED = MEM_SIZE - 6 };
    struct Window window;
    /* Pad the backing array so even the base's truncated call can be
       recorded under the sanitizer. The padding is outside guest memory. */
    UWORD storage[(MEM_SIZE + 8) / sizeof(UWORD)] = { 0 };
    UBYTE *memory = (UBYTE *)storage;
    UBYTE before[sizeof(storage)];
    struct M68KEmuContext ctx = {
        .mem = memory, .mem_size = MEM_SIZE,
        .num_shadows = 1, .shadow_map = { { WINDOW, &window } },
    };
    UWORD rows[32];
    const UWORD edge_rows[2] = { 0xcafe, 0x1357 };

    memory[SPRITE] = 0x19;
    memory[SPRITE + 3] = 0x28;
    for (unsigned i = 0; i < 32; ++i)
    {
        rows[i] = 0x1234 + i * 0x0102;
        memory[SPRITE + 4 + 2 * i] = rows[i] >> 8;
        memory[SPRITE + 5 + 2 * i] = rows[i] & 0xff;
    }
    for (unsigned i = 0; i < 2; ++i)
    {
        memory[EDGE + 4 + 2 * i] = edge_rows[i] >> 8;
        memory[EDGE + 5 + 2 * i] = edge_rows[i] & 0xff;
    }
    memcpy(before, memory, sizeof(before));

    call(&ctx, WINDOW, SPRITE, 0xabcd0010);
    check(received.calls == 1 && received.window == &window, "resolved native window");
    check(received.height == 16 && received.width == 16, "height and width from low words");
    check(received.x == -1 && received.y == -7, "signed offsets");
    check(received.words == 32 && !memcmp(received.rows, rows, sizeof(rows)),
          "16 rows in host word order starting with 0x1234");

    call(&ctx, WINDOW, EDGE, 1);
    check(received.calls == 1 && received.height == 1 && received.has_data,
          "one row ending at the guest limit needs no terminator");
    check(received.words == 2 && !memcmp(received.rows, edge_rows, sizeof(edge_rows)),
          "one row in host word order");

    call(&ctx, WINDOW, SPRITE, 0xabcd0000);
    check(received.calls == 1 && received.window == &window, "zero height reaches native");
    check(received.height == 0 && received.has_data && received.words == 0,
          "zero height supplies a blank sprite without rows");

    call(&ctx, WINDOW, 0, 1);
    check(received.calls == 1 && !received.has_data, "NULL source stays NULL");

    call(&ctx, WINDOW, TRUNCATED, 1);
    check(received.calls == 1 && !received.has_data, "truncated source becomes NULL");

    call(&ctx, WINDOW, SPRITE, 0xabcdffff);
    check(received.calls == 1 && received.height == -1 && !received.has_data,
          "negative height is sent with NULL data");

    call(&ctx, OTHER_WINDOW, SPRITE, 16);
    check(received.calls == 0, "an in-range address without a window shadow is refused");
    check(!memcmp(memory, before, sizeof(before)), "guest data is unchanged");

    printf("SetPointer: %u/%u checks passed\n", checks - failures, checks);
    return failures ? EXIT_FAILURE : EXIT_SUCCESS;
}
