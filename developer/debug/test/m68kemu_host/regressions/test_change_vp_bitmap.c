/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    ChangeVPBitMap resolves native ViewPort, HIDD/screen BitMap and DBufInfo,
    and refuses program-memory BitMaps, ViewPorts or DBufInfos.
*/
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef uint8_t UBYTE;
typedef uint16_t UWORD;
typedef uint32_t ULONG;
typedef int32_t LONG;
typedef uintptr_t IPTR;
typedef int BOOL;
typedef void *APTR;
typedef UBYTE *PLANEPTR;

#define TRUE 1
#define FALSE 0

#include "constants.inc"

struct BitMap {
    UWORD BytesPerRow;
    UWORD Rows;
    UBYTE Flags;
    UBYTE Depth;
    UWORD pad;
    PLANEPTR Planes[8];
};
struct ViewPort { ULONG marker; };
struct DBufInfo { ULONG marker; };
struct RastPort { struct BitMap *BitMap; };
struct Screen { struct RastPort RastPort; };
struct M68KStructLayout { UBYTE shadow_type; };

struct M68KEmuContext {
    UBYTE *mem;
    ULONG mem_size;
    IPTR *handles;
    ULONG num_handles;
    struct {
        ULONG m68k_addr;
        void *native_ptr;
        UBYTE type;
    } shadow_map[M68KEMU_MAX_SHADOWS];
    UWORD num_shadows;
};

struct Regs { ULONG a[8]; };
#define THUNK_A(n) (((const struct Regs *)cpu)->a[n])
#define THUNK_PTR(n) m68k_to_host_or_shadow(ctx, THUNK_A(n))

static const struct M68KStructLayout screen_layout = { 5 };
static const struct M68KStructLayout *shadow_find_layout(const char *name)
{
    return strcmp(name, "Screen") == 0 ? &screen_layout : NULL;
}

static inline void *m68k_to_host_or_shadow(struct M68KEmuContext *ctx, ULONG addr);

static void *m68k_bptr_in(struct M68KEmuContext *ctx, ULONG addr)
{
    return m68k_to_host_or_shadow(ctx, addr);
}

static unsigned calls;
static const void *seen_vp, *seen_bm, *seen_db;

static void ChangeVPBitMap(struct ViewPort *vp, struct BitMap *bm, struct DBufInfo *db)
{
    ++calls;
    seen_vp = vp;
    seen_bm = bm;
    seen_db = db;
}

#include "thunk.inc"

static unsigned checks, failures;
static void check(BOOL ok, const char *msg)
{
    ++checks;
    if (!ok) {
        ++failures;
        fprintf(stderr, "FAIL: %s\n", msg);
    }
}

int main(void)
{
    static UBYTE mem[0x8000];
    IPTR handles[4] = { 0 };
    struct M68KEmuContext ctx;
    struct ViewPort native_vp = { 0x5650 };
    struct DBufInfo native_db = { 0x4442 };
    struct BitMap hidd_bm, planar_native_bm, screen_bm;
    struct Screen native_scr;
    struct Regs regs;

    memset(mem, 0, sizeof(mem));
    memset(&ctx, 0, sizeof(ctx));
    ctx.mem = mem;
    ctx.mem_size = sizeof(mem);
    ctx.handles = handles;
    ctx.num_handles = 4;

    memset(&hidd_bm, 0, sizeof(hidd_bm));
    hidd_bm.pad = HIDD_BM_PAD_MAGIC;
    memset(&planar_native_bm, 0, sizeof(planar_native_bm));
    planar_native_bm.pad = 0;
    memset(&screen_bm, 0, sizeof(screen_bm));
    screen_bm.pad = HIDD_BM_PAD_MAGIC;
    native_scr.RastPort.BitMap = &screen_bm;

    handles[0] = (IPTR)&native_db;
    handles[1] = (IPTR)&native_vp;

    ctx.shadow_map[0].m68k_addr = 0x1000;
    ctx.shadow_map[0].native_ptr = &native_vp;
    ctx.shadow_map[0].type = 6;
    ctx.shadow_map[1].m68k_addr = 0x1200;
    ctx.shadow_map[1].native_ptr = &hidd_bm;
    ctx.shadow_map[1].type = 2;
    ctx.shadow_map[2].m68k_addr = 0x1400;
    ctx.shadow_map[2].native_ptr = &planar_native_bm;
    ctx.shadow_map[2].type = 2;
    ctx.shadow_map[3].m68k_addr = 0x2000;
    ctx.shadow_map[3].native_ptr = &native_scr;
    ctx.shadow_map[3].type = 5;
    ctx.num_shadows = 4;

    const ULONG vp_addr = 0x1000;
    const ULONG vp_handle = M68KEMU_HANDLE_BASE + 4;
    const ULONG hidd_addr = 0x1200;
    const ULONG planar_native_addr = 0x1400;
    const ULONG scr_addr = 0x2000;
    const ULONG scr_bm_addr = 0x2000 + M68K_SCR_BITMAP;
    const ULONG db_handle = M68KEMU_HANDLE_BASE;

    /* 1. Type-6 ViewPort shadow + HIDD BitMap + native DBufInfo handle. */
    memset(&regs, 0, sizeof(regs));
    regs.a[0] = vp_addr; regs.a[1] = hidd_addr; regs.a[2] = db_handle;
    calls = 0;
    CALL_CHANGE_VP_BITMAP(&ctx, &regs);
    check(calls == 1 && seen_vp == &native_vp && seen_bm == &hidd_bm && seen_db == &native_db,
          "type-6 ViewPort shadow, HIDD BitMap and native DBufInfo call native ChangeVPBitMap");

    /* 1b. Native ViewPort handle is accepted as well. */
    regs.a[0] = vp_handle; regs.a[1] = hidd_addr; regs.a[2] = db_handle;
    calls = 0;
    CALL_CHANGE_VP_BITMAP(&ctx, &regs);
    check(calls == 1 && seen_vp == &native_vp && seen_bm == &hidd_bm && seen_db == &native_db,
          "ViewPort handle, HIDD BitMap and native DBufInfo call native ChangeVPBitMap");

    /* 2. Screen embedded sc_BitMap resolves to scr->RastPort.BitMap. */
    regs.a[0] = vp_addr; regs.a[1] = scr_bm_addr; regs.a[2] = db_handle;
    calls = 0;
    CALL_CHANGE_VP_BITMAP(&ctx, &regs);
    check(calls == 1 && seen_vp == &native_vp && seen_bm == &screen_bm && seen_db == &native_db,
          "screen sc_BitMap resolves to scr->RastPort.BitMap");

    /* 3. Program-memory 68k BitMap is refused (cannot persist stack/68k BitMap in vp->RasInfo). */
    regs.a[0] = vp_addr; regs.a[1] = 0x3000; regs.a[2] = db_handle;
    calls = 0;
    CALL_CHANGE_VP_BITMAP(&ctx, &regs);
    check(calls == 0, "program-memory 68k BitMap never reaches native ChangeVPBitMap");

    /* 4. Non-HIDD classic planar native BitMap is refused. */
    regs.a[0] = vp_addr; regs.a[1] = planar_native_addr; regs.a[2] = db_handle;
    calls = 0;
    CALL_CHANGE_VP_BITMAP(&ctx, &regs);
    check(calls == 0, "non-HIDD classic planar BitMap never reaches native ChangeVPBitMap");

    /* 5. Program-memory ViewPort is refused. */
    regs.a[0] = 0x3400; regs.a[1] = hidd_addr; regs.a[2] = db_handle;
    calls = 0;
    CALL_CHANGE_VP_BITMAP(&ctx, &regs);
    check(calls == 0, "program-memory ViewPort never reaches native ChangeVPBitMap");

    /* 5b. Shadow of another type (Screen type 5, BitMap type 2) given as ViewPort is refused. */
    regs.a[0] = scr_addr; regs.a[1] = hidd_addr; regs.a[2] = db_handle;
    calls = 0;
    CALL_CHANGE_VP_BITMAP(&ctx, &regs);
    check(calls == 0, "non-ViewPort shadow (Screen) given as ViewPort makes no native call");

    regs.a[0] = hidd_addr; regs.a[1] = hidd_addr; regs.a[2] = db_handle;
    calls = 0;
    CALL_CHANGE_VP_BITMAP(&ctx, &regs);
    check(calls == 0, "non-ViewPort shadow (BitMap) given as ViewPort makes no native call");

    /* 6. Program-memory DBufInfo is refused. */
    regs.a[0] = vp_addr; regs.a[1] = hidd_addr; regs.a[2] = 0x3800;
    calls = 0;
    CALL_CHANGE_VP_BITMAP(&ctx, &regs);
    check(calls == 0, "program-memory DBufInfo never reaches native ChangeVPBitMap");

    /* 6b. Any shadow (no DBufInfo shadow exists) given as DBufInfo is refused. */
    regs.a[0] = vp_addr; regs.a[1] = hidd_addr; regs.a[2] = vp_addr;
    calls = 0;
    CALL_CHANGE_VP_BITMAP(&ctx, &regs);
    check(calls == 0, "ViewPort shadow given as DBufInfo makes no native call");

    regs.a[0] = vp_addr; regs.a[1] = hidd_addr; regs.a[2] = scr_addr;
    calls = 0;
    CALL_CHANGE_VP_BITMAP(&ctx, &regs);
    check(calls == 0, "Screen shadow given as DBufInfo makes no native call");

    /* 6c. Misaligned or out-of-range handles are refused. */
    regs.a[0] = M68KEMU_HANDLE_BASE + 1; regs.a[1] = hidd_addr; regs.a[2] = db_handle;
    calls = 0;
    CALL_CHANGE_VP_BITMAP(&ctx, &regs);
    check(calls == 0, "misaligned ViewPort handle makes no native call");

    regs.a[0] = vp_addr; regs.a[1] = hidd_addr; regs.a[2] = M68KEMU_HANDLE_BASE + 16;
    calls = 0;
    CALL_CHANGE_VP_BITMAP(&ctx, &regs);
    check(calls == 0, "out-of-range DBufInfo handle makes no native call");

    /* 7. Any NULL argument is refused. */
    regs.a[0] = 0; regs.a[1] = hidd_addr; regs.a[2] = db_handle;
    calls = 0;
    CALL_CHANGE_VP_BITMAP(&ctx, &regs);
    check(calls == 0, "NULL ViewPort makes no native call");

    regs.a[0] = vp_addr; regs.a[1] = 0; regs.a[2] = db_handle;
    calls = 0;
    CALL_CHANGE_VP_BITMAP(&ctx, &regs);
    check(calls == 0, "NULL BitMap makes no native call");

    regs.a[0] = vp_addr; regs.a[1] = hidd_addr; regs.a[2] = 0;
    calls = 0;
    CALL_CHANGE_VP_BITMAP(&ctx, &regs);
    check(calls == 0, "NULL DBufInfo makes no native call");

    printf("ChangeVPBitMap: %u checks, %u failed\n", checks, failures);
    return failures ? EXIT_FAILURE : EXIT_SUCCESS;
}
