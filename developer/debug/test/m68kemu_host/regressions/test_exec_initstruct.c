/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.
    Author: Michele Dipace (@kaffeine1)

    Exercise exec InitStruct through the manual and generated vector tables.
*/
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

typedef uint8_t UBYTE;
typedef uint16_t UWORD;
typedef uint32_t ULONG;
typedef intptr_t IPTR;
typedef bool BOOL;
#define FALSE false
#define TRUE true

struct M68KEmuContext
{
    UBYTE *mem;
    ULONG mem_size;
    BOOL low_guard;
    unsigned traps;
    ULONG trap_addr;
};

struct M68KThunkEntry
{
    ULONG lvo;
    IPTR (*thunk)(struct M68KEmuContext *ctx, void *cpu);
};

struct Registers { ULONG a[8], d[8]; };
#define THUNK_A(n) (((struct Registers *)cpu)->a[n])
#define THUNK_D(n) (((struct Registers *)cpu)->d[n])

static void m68k_low_write_trap(struct M68KEmuContext *ctx, ULONG addr, const char *who)
{
    (void)who;
    ctx->traps++;
    ctx->trap_addr = addr;
}

#include "exec_initstruct.inc"

enum { ARENA = 0x800, TABLE = 0x600, DEST = 0x400, PATTERN = 0xcc };
static UBYTE arena[ARENA + 8];  /* canary beyond program memory */
static struct M68KEmuContext ctx;
static unsigned checks, failures;

static void check(BOOL condition, const char *what)
{
    checks++;
    if (!condition)
    {
        fprintf(stderr, "FAIL: %s\n", what);
        failures++;
    }
}

static ULONG init_struct(ULONG table, ULONG dest, ULONG size)
{
    struct Registers regs = { .a = {[1] = table, [2] = dest}, .d = {[0] = size} };
    const struct M68KThunkEntry *tables[] = { m68kemu_thunks_exec, m68kemu_thunks_exec_gen };

    for (unsigned i = 0; i < sizeof(tables) / sizeof(tables[0]); i++)
        for (const struct M68KThunkEntry *entry = tables[i]; entry->lvo; entry++)
            if (entry->lvo == 78 && entry->thunk)
            {
                regs.d[0] = (ULONG)entry->thunk(&ctx, &regs);
                return regs.d[0];
            }
    regs.d[0] = 0;
    return regs.d[0];
}

static void reset(ULONG at, const UBYTE *table, size_t size)
{
    ctx = (struct M68KEmuContext){ .mem = arena, .mem_size = ARENA };
    memset(arena, PATTERN, sizeof(arena));
    memcpy(arena + at, table, size);
}

static BOOL filled(ULONG start, ULONG end, UBYTE value)
{
    for (ULONG i = start; i < end; i++)
        if (arena[i] != value)
            return FALSE;
    return TRUE;
}

int main(void)
{
    static const UBYTE mixed[] = {
        0x22, 0xa1, 0xa2, 0xa3,              /* copy three BYTEs */
        0x51, 0xff, 0x12, 0x34,              /* align data, repeat a WORD twice */
        0xa0, 11, 0x5b, 0xff,                /* BYTE at an 8-bit offset, then align command */
        0xc0, 0, 1, 0x21, 0x12, 0x34, 0x56, 0x78, /* LONG at odd offset 0x121 */
        0, 0xff, 0xa0, 16, 0x55, 0xff        /* terminator and a command that must stay unread */
    };
    static const UBYTE odd[] = { 0x40, 0xff, 1, 2, 3, 4, 0 };   /* one LONG, repeated once */
    static const UBYTE byte[] = { 0xa0, 0xc3, 0xab, 0xff, 0 };
    static const UBYTE cut[] = { 0x21, 0x91, 0x92, 0xff, 0x11, 0xff, 0xba, 0xdc };

    reset(TABLE, mixed, sizeof(mixed));
    check(init_struct(TABLE, DEST, 0xa5a5000f) == 0, "dispatch result in D0");
    check(memcmp(arena + DEST, mixed + 1, 3) == 0, "sequential byte copy");
    check(memcmp(arena + DEST + 4, "\x12\x34\x12\x34", 4) == 0, "aligned word repetition");
    check(arena[DEST + 11] == 0x5b, "byte offset and next command alignment");
    /* rom/exec/initstruct.c:150-164 writes at memory + offset beyond the clear size. */
    check(memcmp(arena + DEST + 0x121, mixed + 16, 4) == 0, "long at the exact 24-bit offset past size");
    check(arena[DEST + 3] == 0 && filled(DEST + 8, DEST + 11, 0) &&
          filled(DEST + 12, DEST + 15, 0), "unwritten bytes in the low WORD byte count are cleared");
    check(filled(DEST + 15, DEST + 0x121, PATTERN) && arena[DEST + 0x125] == PATTERN,
          "unwritten bytes past the clear count keep the pattern");
    check(arena[DEST + 16] == PATTERN, "zero command stops before the next encoded write");

    reset(TABLE, odd, sizeof(odd));
    init_struct(TABLE, DEST + 1, 0);
    check(memcmp(arena + DEST + 2, odd + 2, 4) == 0, "size zero still applies the table, a long word aligned");
    check(arena[DEST + 1] == PATTERN && arena[DEST + 6] == PATTERN, "size zero clears nothing");

    reset(TABLE, byte, sizeof(byte));
    init_struct(ARENA, DEST, 4);
    check(filled(DEST, TABLE, PATTERN), "table outside program memory leaves destination alone");
    init_struct(TABLE, ARENA, 4);
    check(filled(ARENA, sizeof(arena), PATTERN), "destination outside program memory leaves canary alone");
    init_struct(TABLE, ARENA - 2, 4);
    check(filled(ARENA - 2, sizeof(arena), PATTERN), "clear crossing the end is refused whole");
    arena[TABLE + 1] = 2;
    init_struct(TABLE, ARENA - 2, 1);
    check(arena[ARENA - 2] == 0 && filled(ARENA - 1, sizeof(arena), PATTERN),
          "an item outside program memory is refused after the clear");

    reset(ARENA - sizeof(cut), cut, sizeof(cut));
    init_struct(ARENA - sizeof(cut), DEST, 5);
    check(arena[DEST] == 0x91 && arena[DEST + 1] == 0x92, "complete command before truncated data is applied");
    check(filled(DEST + 2, DEST + 5, 0) && arena[DEST + 5] == PATTERN,
          "truncated command leaves only the preceding clear");

    reset(TABLE, byte, sizeof(byte));
    ctx.low_guard = TRUE;
    init_struct(TABLE, 0x3fd, 4);
    check(filled(0x3fd, 0x401, PATTERN), "a structure in low memory is refused whole");
    check(ctx.traps == 1 && ctx.trap_addr == 0x3fd, "the refusal traps once, at the structure");
    init_struct(TABLE, DEST, 4);
    check(filled(DEST, DEST + 4, 0) && arena[DEST + 0xc3] == 0xab && ctx.traps == 1,
          "the first address above low memory is served");

    printf("%u checks, %u failed\n", checks, failures);
    return failures != 0;
}
