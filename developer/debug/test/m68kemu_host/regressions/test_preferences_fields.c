/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.
    Author: Michele Dipace (@kaffeine1)
*/
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

typedef int8_t BYTE;
typedef uint8_t UBYTE;
typedef int16_t WORD;
typedef uint16_t UWORD;
typedef int16_t BOOL;
typedef int32_t LONG;
typedef uint32_t ULONG;
typedef uintptr_t IPTR;
typedef uintptr_t BPTR;
typedef void *APTR;
#define TRUE 1
#define FALSE 0

#define AROS_32BIT_TYPE int
#include "preferences_types.inc"
#undef AROS_32BIT_TYPE

enum { PREFS_SIZE = 232, GUEST_ADDR = 0x400, GUEST_SIZE = 0x600, UNTOUCHED = 0xa5 };
typedef char NativePreferencesSize[(sizeof(struct Preferences) == PREFS_SIZE) ? 1 : -1];

struct M68KEmuContext
{
    UBYTE *mem;
    ULONG mem_size;
    BOOL low_guard;
    ULONG num_handles;
    BPTR *handles;
    UWORD num_shadows;
    struct { ULONG m68k_addr; APTR native_ptr; } shadow_map[1];
};

struct Registers
{
    ULONG a[1];
    ULONG d[2];
};

/* Back the invalid tail with real memory so the base can expose a bad copy. */
static union
{
    struct Preferences align;
    UBYTE bytes[GUEST_SIZE + PREFS_SIZE];
} backing;
static struct M68KEmuContext ctx = { .mem = backing.bytes, .mem_size = GUEST_SIZE, .low_guard = 1 };
static struct Preferences current, defaults;
static LONG set_size;
static BOOL set_inform;
static unsigned set_colors;

static ULONG M68KEmu_GetA(void *cpu, int n) { return ((struct Registers *)cpu)->a[n]; }
static ULONG M68KEmu_GetD(void *cpu, int n) { return ((struct Registers *)cpu)->d[n]; }

static ULONG m68k_bptr_out(struct M68KEmuContext *context, BPTR value)
{
    (void)context;
    (void)value;
    return 0;
}

#if __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__
#define AROS_WORD2BE(value) __builtin_bswap16(value)
#define AROS_LONG2BE(value) __builtin_bswap32(value)
#else
#define AROS_WORD2BE(value) (value)
#define AROS_LONG2BE(value) (value)
#endif
#define AROS_BE2WORD(value) AROS_WORD2BE(value)
#define AROS_BE2LONG(value) AROS_LONG2BE(value)

static struct Preferences *copy_preferences(struct Preferences *buffer, WORD size,
                                            const struct Preferences *source)
{
    size_t count = (size_t)size;
    if (buffer && count)
        memcpy(buffer, source, count < sizeof(*source) ? count : sizeof(*source));
    return buffer;
}

static struct Preferences *GetDefPrefs(struct Preferences *buffer, WORD size)
{
    return copy_preferences(buffer, size, &defaults);
}

static struct Preferences *GetPrefs(struct Preferences *buffer, WORD size)
{
    return copy_preferences(buffer, size, &current);
}

static struct Preferences *SetPrefs(struct Preferences *buffer, LONG size, BOOL inform)
{
    if (buffer && size > 0)
    {
        size_t count = (size_t)size;
        set_size = size;
        set_inform = inform;
        /* Native rewrites the screen colours only when the size reaches them. */
        if (count > offsetof(struct Preferences, color3))
            set_colors++;
        memcpy(&current, buffer, count < sizeof(current) ? count : sizeof(current));
    }
    return buffer;
}

#include "preferences_thunks.inc"

static ULONG call(ULONG lvo, ULONG addr, ULONG size, ULONG inform)
{
    struct Registers regs = { .a = {addr}, .d = {size, inform} };
    const struct M68KThunkEntry *const tables[] = {manual_thunks, gen_thunks};

    for (unsigned i = 0; i < sizeof(tables) / sizeof(tables[0]); i++)
        for (const struct M68KThunkEntry *entry = tables[i]; entry->thunk; entry++)
            if (entry->lvo == lvo)
            {
                regs.d[0] = (ULONG)entry->thunk(&ctx, &regs);
                return regs.d[0];
            }
    fprintf(stderr, "missing LVO -%u\n", (unsigned)lvo);
    return UINT32_MAX;
}

static unsigned checks, failures;

#define CHECK(expr) do { \
    checks++; \
    if (!(expr)) { \
        failures++; \
        fprintf(stderr, "LVO -%u, line %d: %s\n", (unsigned)lvo, __LINE__, #expr); \
    } \
} while (0)

static UWORD read_be16(const UBYTE *p)
{
    return (UWORD)((p[0] << 8) | p[1]);
}

static ULONG read_be32(const UBYTE *p)
{
    return ((ULONG)read_be16(p) << 16) | read_be16(p + 2);
}

static int untouched(const UBYTE *p, size_t count)
{
    for (size_t i = 0; i < count; i++)
        if (p[i] != UNTOUCHED)
            return 0;
    return 1;
}

static struct Preferences sample(UBYTE seed)
{
    struct Preferences prefs = {
        .FontHeight = seed,
        .PrinterPort = seed + 1,
        .BaudRate = 0x1200 | seed,
        .KeyRptSpeed = {.tv_secs = 0x12345600 | seed, .tv_micro = 0x89abcd00 | seed},
        .KeyRptDelay = {.tv_secs = 0x10203040, .tv_micro = 0x50607080},
        .PointerMatrix = {[0] = 0x3100 | seed, [35] = 0x5600 | seed},
        .color17 = 0x0600 | seed,
        .PointerTicks = 0x2100 | seed,
        .PrinterFilename = {seed, 0, 0x83, [29] = 0xf1},
        .wb_Height = 0x1600 | seed,
        .ext_size = 0xc3,
    };
    return prefs;
}

static void check_getter(ULONG lvo, const struct Preferences *expected)
{
    UBYTE *image = ctx.mem + GUEST_ADDR;
    ULONG near_end = GUEST_SIZE - 4;
    ULONG exact_end = GUEST_SIZE - PREFS_SIZE;

    memset(ctx.mem, UNTOUCHED, sizeof(backing.bytes));
    CHECK(call(lvo, GUEST_ADDR, PREFS_SIZE, 0) == GUEST_ADDR);
    CHECK(image[0] == (UBYTE)expected->FontHeight);
    CHECK(image[1] == expected->PrinterPort);
    CHECK(read_be16(image + 2) == expected->BaudRate);
    CHECK(read_be32(image + 4) == expected->KeyRptSpeed.tv_secs);
    CHECK(read_be32(image + 8) == expected->KeyRptSpeed.tv_micro);
    CHECK(read_be16(image + 28) == expected->PointerMatrix[0]);
    CHECK(read_be16(image + 98) == expected->PointerMatrix[35]);
    CHECK(read_be16(image + 102) == expected->color17);
    CHECK(read_be16(image + 108) == expected->PointerTicks);
    CHECK(read_be16(image + 228) == expected->wb_Height);
    CHECK(memcmp(image + 128, expected->PrinterFilename, 30) == 0);
    CHECK(image[PREFS_SIZE] == UNTOUCHED);

    memset(image, UNTOUCHED, PREFS_SIZE + 1);
    CHECK(call(lvo, GUEST_ADDR, 12, 0) == GUEST_ADDR);
    CHECK(read_be32(image + 8) == expected->KeyRptSpeed.tv_micro);
    CHECK(untouched(image + 12, PREFS_SIZE + 1 - 12));

    memset(image, UNTOUCHED, PREFS_SIZE + 1);
    CHECK(call(lvo, GUEST_ADDR, 0x10000, 0) == GUEST_ADDR); /* D0.w is zero */
    CHECK(untouched(image, PREFS_SIZE + 1));

    CHECK(call(lvo, GUEST_ADDR, UINT32_MAX, 0) == GUEST_ADDR);
    CHECK(read_be16(image + 228) == expected->wb_Height);
    CHECK(image[PREFS_SIZE] == UNTOUCHED);

    memset(ctx.mem + exact_end, UNTOUCHED, PREFS_SIZE + 1);
    CHECK(call(lvo, exact_end, PREFS_SIZE + 40, 0) == exact_end);
    CHECK(read_be16(ctx.mem + exact_end + 228) == expected->wb_Height);
    CHECK(ctx.mem[exact_end + PREFS_SIZE - 1] == expected->ext_size);
    CHECK(ctx.mem[GUEST_SIZE] == UNTOUCHED);

    CHECK(call(lvo, 0, PREFS_SIZE, 0) == 0);
    CHECK(untouched(ctx.mem, PREFS_SIZE));

    memset(ctx.mem + near_end, UNTOUCHED, 8);
    CHECK(call(lvo, near_end, 8, 0) == 0);
    CHECK(untouched(ctx.mem + near_end, 8));
    CHECK(call(lvo, GUEST_SIZE, PREFS_SIZE, 0) == 0);

    CHECK(call(lvo, 0x100, 8, 0) == 0);
    CHECK(untouched(ctx.mem + 0x100, 8));
}

static void check_setter(void)
{
    const ULONG lvo = 324;
    static const UBYTE full_image[PREFS_SIZE] = {
        [0] = 0x19, 0x02, 0x89, 0x67,
        [4] = 0x12, 0x34, 0x56, 0x78, 0x9a, 0xbc, 0xde, 0xf0,
        [12] = 0x01, 0x23, 0x45, 0x67, 0x10, 0x32, 0x54, 0x76,
        [20] = 0x13, 0x57, 0x9b, 0xdf, 0x24, 0x68, 0xac, 0xe0,
        [28] = 0x71, 0x82, [98] = 0x93, 0xa4,
        [102] = 0x0b, 0x4c, [108] = 0xd5, 0xe6,
        [120] = 0xff, 0xfb, [124] = 0x00, 0x01,
        [128] = 'p', 'r', [157] = 0x83, [174] = 0xff, 0xec,
        [182] = 0x94, [197] = 0x9a, [198] = 'd', [213] = 0x92,
        [218] = 0xb7, 0xc8, [224] = 0x7d, [226] = 0x02, 0x80,
        [228] = 0x01, 0xe0, [230] = 0x08, 0x01,
    };
    static const struct Preferences full_expected = {
        .FontHeight = 0x19, .PrinterPort = 2, .BaudRate = 0x8967,
        .KeyRptSpeed = {.tv_secs = 0x12345678, .tv_micro = 0x9abcdef0},
        .KeyRptDelay = {.tv_secs = 0x01234567, .tv_micro = 0x10325476},
        .DoubleClick = {.tv_secs = 0x13579bdf, .tv_micro = 0x2468ace0},
        .PointerMatrix = {[0] = 0x7182, [35] = 0x93a4},
        .color17 = 0x0b4c, .PointerTicks = 0xd5e6, .ViewInitX = -5, .EnableCLI = 1,
        .PrinterFilename = {'p', 'r', [29] = 0x83}, .PrintThreshold = -20,
        .SerRWBits = 0x94, .Pad = {[11] = 0x9a}, .PrtDevName = {'d', [15] = 0x92},
        .PrintFlags = 0xb7c8, .PrintDensity = 0x7d, .wb_Width = 640, .wb_Height = 480,
        .wb_Depth = 8, .ext_size = 1,
    };
    UBYTE *image = ctx.mem + GUEST_ADDR;
    const ULONG exact_end = GUEST_SIZE - PREFS_SIZE;
    const ULONG near_end = GUEST_SIZE - 4;

    memcpy(image, full_image, sizeof(full_image));
    CHECK(call(lvo, GUEST_ADDR, PREFS_SIZE, 1) == GUEST_ADDR);
    CHECK(set_size == PREFS_SIZE);
    CHECK(set_inform == 1);
    CHECK(memcmp(&current, &full_expected, sizeof(current)) == 0);

    current = sample(0x22);
    struct Preferences short_expected = current;
    short_expected.FontHeight = 0x18;
    short_expected.PrinterPort = 3;
    short_expected.BaudRate = 0xab22; /* Only the high byte is present in the input. */
    image[0] = 0x18;
    image[1] = 3;
    image[2] = 0xab;
    set_colors = 0;
    CHECK(call(lvo, GUEST_ADDR, 3, 0) == GUEST_ADDR);
    /* The size native sees is the program's, rounded up to the long that
       holds the cut word; a short call must not reach the colours. */
    CHECK(set_size == 4);
    CHECK(set_colors == 0);
    CHECK(set_inform == 0);
    CHECK(current.FontHeight == 0x18 && current.PrinterPort == 3);
    CHECK(current.BaudRate == 0xab22);
    CHECK(memcmp(&current, &short_expected, sizeof(current)) == 0);

    /* The colour side effect follows the program's size: color3 ends at 118. */
    current = sample(0x22);
    memcpy(image, full_image, sizeof(full_image));
    CHECK(call(lvo, GUEST_ADDR, 116, 0) == GUEST_ADDR);
    CHECK(set_size == 116);
    CHECK(set_colors == 0);
    CHECK(current.color2 == full_expected.color2 && current.color3 == sample(0x22).color3);
    CHECK(call(lvo, GUEST_ADDR, 117, 0) == GUEST_ADDR);
    CHECK(set_size == 120);
    CHECK(set_colors == 1);
    CHECK(call(lvo, GUEST_ADDR, 5, 0) == GUEST_ADDR);
    CHECK(set_size == 8);
    CHECK(set_colors == 1);

    memcpy(ctx.mem + exact_end, full_image, sizeof(full_image));
    CHECK(call(lvo, exact_end, PREFS_SIZE + 40, 0) == exact_end);
    CHECK(set_size == PREFS_SIZE);
    CHECK(memcmp(&current, &full_expected, sizeof(current)) == 0);

    set_size = -1;
    CHECK(call(lvo, GUEST_ADDR, 0, 1) == GUEST_ADDR);
    CHECK(set_size == -1);
    CHECK(call(lvo, GUEST_ADDR, UINT32_MAX, 1) == GUEST_ADDR);
    CHECK(set_size == -1);

    CHECK(call(lvo, 0, PREFS_SIZE, 1) == 0);
    CHECK(set_size == -1);

    memset(ctx.mem + near_end, UNTOUCHED, 8);
    CHECK(call(lvo, near_end, 8, 1) == 0);
    CHECK(set_size == -1);
}

int main(void)
{
    current = sample(0x22);
    defaults = sample(0x43);
    check_getter(132, &current);
    check_getter(126, &defaults);
    check_setter();
    printf("Preferences fields: %u/%u checks passed\n", checks - failures, checks);
    return failures != 0;
}
