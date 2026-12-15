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
struct DrawInfo { int dummy; };
struct TextFont { int dummy; };
struct ViewPort { int dummy; };
struct ViewPortExtra { int dummy; };
struct PaletteExtra { int dummy; };
struct TagItem { int dummy; };

#include "declarations.inc"

#define MEM_SIZE    0x2000
#define HEAP_START  0x1000
#define FILL        0xA5
#define CM_SIZE     52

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
static ULONG heap_next = HEAP_START;
static unsigned allocs, bad_writes, colormaps;
static UWORD color_table[4], low_bits[4];
static struct ViewPortExtra native_vpe;
static struct ViewPort native_vp;
static struct PaletteExtra native_pe;
static struct ColorMap native_cm;

static ULONG M68KEmu_HeapAlloc(struct M68KEmuContext *ctx, ULONG size, ULONG flags)
{
    ULONG addr = heap_next;

    if (addr + size > MEM_SIZE)
        return 0;
    allocs++;
    heap_next = (addr + size + 7) & ~7u;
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
static const struct M68KStructLayout colormap_layout;
#define shadow_find_layout(label) (strcmp(label, colormap_layout.name) == 0 ? &colormap_layout : NULL)
#define D(x)
static void m68k_screen_extras(struct M68KEmuContext *ctx, ULONG ms, struct Screen *scr) {}
static void m68k_drawinfo_extras(struct M68KEmuContext *ctx, ULONG md, struct DrawInfo *dri) {}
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
ULONG M68KEmu_GetD(void *cpu, int n) { return ((ULONG *)cpu)[n]; }
static struct ColorMap *GetColorMap(ULONG entries)
{
    if (entries != 32)
        return NULL;
    colormaps++;
    return &native_cm;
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
    ULONG regs[8] = { 32 };
    unsigned failed = 0;

    memset(memory, FILL, sizeof(memory));
    /* CMF_CMTRANS, CMF_CPTRANS and CMF_BRDNTRAN */
    native_cm.Flags = 0x0B;
    native_cm.Type = 2;
    native_cm.Count = 0x0123;
    native_cm.ColorTable = color_table;
    native_cm.cm_vpe = &native_vpe;
    native_cm.LowColorBits = low_bits;
    native_cm.TransparencyPlane = 0x31;
    native_cm.SpriteResolution = 0x42;
    native_cm.SpriteResDefault = 0x53;
    native_cm.AuxFlags = 0x64;
    native_cm.cm_vp = &native_vp;
    native_cm.VPModeID = 0x00091004;
    native_cm.PalExtra = &native_pe;
    native_cm.SpriteBase_Even = 0x0710;
    native_cm.SpriteBase_Odd = 0x0720;
    native_cm.Bp_0_base = 0x0730;
    native_cm.Bp_1_base = 0x0740;

    CHECK(colormap_layout.m68k_size == CM_SIZE, "the 68k ColorMap is 52 bytes");
    ULONG m = CALL_GETCOLORMAP(&ctx, regs);
    CHECK(m == HEAP_START && allocs == 1, "GetColorMap() returns the shadow");
    if (m != HEAP_START)
    {
        printf("ColorMap shadow: %u checks failed\n", failed);
        return 1;
    }
    CHECK(memory[m + 0] == 0x0B, "Flags");
    CHECK(memory[m + 1] == 2, "Type");
    CHECK(be16(m + 2) == 0x0123, "Count");
    CHECK(memory[m + 16] == 0x31, "TransparencyPlane");
    CHECK(memory[m + 17] == 0x42, "SpriteResolution");
    CHECK(memory[m + 18] == 0x53, "SpriteResDefault");
    CHECK(memory[m + 19] == 0x64, "AuxFlags");
    CHECK(be32(m + 36) == 0x00091004, "VPModeID");
    CHECK(be16(m + 44) == 0x0710, "SpriteBase_Even");
    CHECK(be16(m + 46) == 0x0720, "SpriteBase_Odd");
    CHECK(be16(m + 48) == 0x0730, "Bp_0_base");
    CHECK(be16(m + 50) == 0x0740, "Bp_1_base");
    /* native pointers without a 68k twin are not 68k addresses */
    CHECK(be32(m + 4) == 0, "ColorTable holds no native pointer");
    CHECK(be32(m + 8) == 0, "cm_vpe holds no native pointer");
    CHECK(be32(m + 12) == 0, "LowColorBits holds no native pointer");
    CHECK(be32(m + 20) == 0, "cm_vp holds no native pointer");
    CHECK(be32(m + 40) == 0, "PalExtra holds no native pointer");
    CHECK(untouched(0, m) == 0, "nothing written below the shadow");
    CHECK(untouched(m + CM_SIZE, MEM_SIZE) == 0, "nothing written past the 52 bytes");
    CHECK(bad_writes == 0, "every write lands in program memory");

    /* asked again, the program gets the same shadow with the flags of now */
    native_cm.Flags = 0x44;     /* CMF_BRDRBLNK and BORDERSPRITES */
    CHECK(CALL_GETCOLORMAP(&ctx, regs) == m, "the second call returns the same shadow");
    CHECK(allocs == 1 && ctx.num_shadows == 1 && colormaps == 2, "the second call allocates nothing");
    CHECK(memory[m + 0] == 0x44, "Flags follow the native ColorMap");
    CHECK(memory[m + 1] == 2, "Type stays");
    CHECK(untouched(m + CM_SIZE, MEM_SIZE) == 0, "still nothing past the 52 bytes");

    printf("ColorMap shadow: %u checks failed\n", failed);
    return failed != 0;
}
