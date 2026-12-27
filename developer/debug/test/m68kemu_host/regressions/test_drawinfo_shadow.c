/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.
*/
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

typedef uint8_t UBYTE;
typedef uint16_t UWORD;
typedef uint32_t ULONG;
typedef uintptr_t IPTR;
typedef void *APTR;
typedef int BOOL;
#define TRUE 1
#define FALSE 0

struct Screen { int dummy; };
struct TextFont { int dummy; };
struct Image { int dummy; };

#include "declarations.inc"

#define MEM_SIZE    0x4000
#define HEAP_START  0x1000
#define HEAP_GAP    64
#define FILL        0xA5
#define SCREEN_ADDR 0x0400
#define FONT_ADDR   0x0800

struct M68KEmuContext {
    UBYTE *mem;
    UWORD num_libs, num_shadows;
    struct { ULONG m68k_addr; } libs[1];
    struct {
        void *native_ptr; UWORD type;
        UBYTE saved_addr_only; ULONG m68k_addr;
    } shadow_map[8];
};

static UBYTE memory[MEM_SIZE];
static ULONG heap_next = HEAP_START, alloc_addr[4], alloc_size[4];
static unsigned allocs, bad_writes, drawinfo_refs, font_shadows;
static struct Screen native_screen;
static struct TextFont native_font;
static struct Image native_images[2];
static UWORD native_pens[] = { 0, 1, 1, 2, 1, 3, 1, 0, 2, 1, 2, 1 };
static struct DrawInfo native_dri;

static ULONG M68KEmu_HeapAlloc(struct M68KEmuContext *ctx, ULONG size, ULONG flags)
{
    ULONG addr = heap_next;

    if (allocs == 4 || addr + size + HEAP_GAP > MEM_SIZE)
        return 0;
    alloc_addr[allocs] = addr;
    alloc_size[allocs++] = size;
    heap_next = (addr + size + HEAP_GAP + 7) & ~7u;
    return addr;
}
static void M68KEmu_HeapFree(struct M68KEmuContext *ctx, ULONG addr, ULONG size) {}
static ULONG shadow_register(struct M68KEmuContext *ctx, ULONG addr, void *native, UWORD type)
{
    if (ctx->num_shadows == 8)
        return 0;
    ctx->shadow_map[ctx->num_shadows].native_ptr = native;
    ctx->shadow_map[ctx->num_shadows].type = type;
    ctx->shadow_map[ctx->num_shadows++].m68k_addr = addr;
    return addr;
}
static void *shadow_lookup(struct M68KEmuContext *ctx, ULONG addr)
{
    return addr == SCREEN_ADDR ? &native_screen : NULL;
}
static const struct M68KStructLayout drawinfo_layout;
#define shadow_find_layout(label) (strcmp(label, drawinfo_layout.name) == 0 ? &drawinfo_layout : NULL)
static ULONG shadow_create_by_name(struct M68KEmuContext *ctx, const char *name, void *native)
{
    if (strcmp(name, "TextFont") || native != &native_font)
        return 0;
    font_shadows++;
    return FONT_ADDR;
}
static void m68k_screen_extras(struct M68KEmuContext *ctx, ULONG ms, struct Screen *scr) {}
static void m68k_textfont_extras(struct M68KEmuContext *ctx, ULONG mf, struct TextFont *tf) {}
static void m68k_write16(struct M68KEmuContext *ctx, ULONG addr, UWORD value)
{
    if (addr > MEM_SIZE - 2) { bad_writes++; return; }
    ctx->mem[addr] = value >> 8;
    ctx->mem[addr + 1] = value;
}
static void m68k_write32(struct M68KEmuContext *ctx, ULONG addr, ULONG value)
{
    if (addr > MEM_SIZE - 4) { bad_writes++; return; }
    m68k_write16(ctx, addr, value >> 16);
    m68k_write16(ctx, addr + 2, value);
}
ULONG M68KEmu_GetA(void *cpu, int n) { return ((ULONG *)cpu)[n]; }
static struct DrawInfo *GetScreenDrawInfo(struct Screen *scr)
{
    if (scr != &native_screen)
        return NULL;
    drawinfo_refs++;
    return &native_dri;
}
static void FreeScreenDrawInfo(struct Screen *scr, struct DrawInfo *dri)
{
    if (scr == &native_screen && dri == &native_dri && drawinfo_refs)
        drawinfo_refs--;
}

#include "definitions.inc"

static UWORD be16(ULONG addr) { return memory[addr] << 8 | memory[addr + 1]; }
static ULONG be32(ULONG addr) { return (ULONG)be16(addr) << 16 | be16(addr + 2); }

static unsigned untouched(ULONG from, ULONG to)
{
    unsigned failed = 0;
    for (ULONG a = from; a < to; a++)
        failed += memory[a] != FILL;
    return failed;
}

#define CHECK(cond, what) \
    do { if (!(cond)) { printf("FAIL: %s\n", what); failed++; } } while (0)

int main(void)
{
    struct M68KEmuContext ctx = { .mem = memory };
    ULONG regs[8] = { SCREEN_ADDR };
    unsigned failed = 0;
    UWORD npens = sizeof(native_pens) / sizeof(native_pens[0]);

    memset(memory, FILL, sizeof(memory));
    native_dri.dri_Version = 3;
    native_dri.dri_NumPens = npens;
    native_dri.dri_Pens = native_pens;
    native_dri.dri_Font = &native_font;
    native_dri.dri_Depth = 4;
    native_dri.dri_Resolution.X = 44;
    native_dri.dri_Resolution.Y = 88;
    native_dri.dri_Flags = DRIF_NEWLOOK;
    native_dri.dri_CheckMark = &native_images[0];
    native_dri.dri_AmigaKey = &native_images[1];
    native_dri.dri_Screen = &native_screen;

    CHECK(drawinfo_layout.m68k_size == 50, "the 68k DrawInfo is 50 bytes");
    ULONG m = CALL_GETSCREENDRAWINFO(&ctx, regs);
    CHECK(m == HEAP_START, "GetScreenDrawInfo() returns the shadow");
    CHECK(allocs >= 1 && alloc_size[0] == 50, "the shadow block holds the 68k DrawInfo");
    if (m != HEAP_START || allocs < 1)
    {
        printf("DrawInfo shadow: %u checks failed\n", failed);
        return 1;
    }
    CHECK(be16(m + 0) == 3, "dri_Version");
    CHECK(be16(m + 2) == npens, "dri_NumPens");
    CHECK(allocs == 2 && be32(m + 4) == alloc_addr[1], "dri_Pens points at the 68k pen table");
    CHECK(be32(m + 8) == FONT_ADDR && font_shadows == 1, "dri_Font is the TextFont shadow");
    CHECK(be16(m + 12) == 4, "dri_Depth");
    CHECK(be16(m + 14) == 44, "dri_Resolution.X");
    CHECK(be16(m + 16) == 88, "dri_Resolution.Y");
    CHECK(be32(m + 18) == DRIF_NEWLOOK, "dri_Flags");
    /* the native Image pointers are not 68k addresses: no half of one */
    CHECK(be32(m + 22) == 0, "dri_CheckMark holds no native pointer");
    CHECK(be32(m + 26) == 0, "dri_AmigaKey holds no native pointer");
    for (ULONG a = m + 30; a < m + 50; a++)
        CHECK(memory[a] == 0, "the rest of the 68k DrawInfo is clear");
    CHECK(untouched(0, m) == 0, "nothing written below the shadow");
    CHECK(untouched(m + 50, alloc_addr[1]) == 0, "nothing written past the 50 bytes");
    if (allocs == 2)
    {
        CHECK(alloc_size[1] == (npens + 1u) * 2, "the pen table holds the pens and the end mark");
        for (UWORD i = 0; i < npens; i++)
            CHECK(be16(alloc_addr[1] + i * 2) == native_pens[i], "pen value");
        CHECK(be16(alloc_addr[1] + npens * 2) == 0xFFFF, "pen table end mark");
        CHECK(untouched(alloc_addr[1] + alloc_size[1], MEM_SIZE) == 0, "nothing written past the pen table");
    }
    CHECK(bad_writes == 0, "every write lands in program memory");
    CHECK(drawinfo_refs == 1, "the program holds one DrawInfo reference");

    /* asked again, the program gets the same shadow and no new reference */
    CHECK(CALL_GETSCREENDRAWINFO(&ctx, regs) == m, "the second call returns the same shadow");
    CHECK(drawinfo_refs == 1 && allocs == 2, "the second call takes nothing more");

    printf("DrawInfo shadow: %u checks failed\n", failed);
    return failed != 0;
}
