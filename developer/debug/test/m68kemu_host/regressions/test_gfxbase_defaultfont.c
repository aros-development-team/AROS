/*
 * Copyright (C) 2026, The AROS Development Team. All rights reserved.
 *
 * Behavioural regression test for GfxBase->DefaultFont:
 *   - Opening graphics.library populates GfxBase->DefaultFont (+154) with a
 *     68k TextFont shadow (name, metrics, glyph pointers) backed by an
 *     ordinary OpenFont() reference held until M68KEmu_DestroyContext().
 *   - Re-publishing on the same context keeps the same reference and 68k
 *     shadow address (no-op on OpenFont/CloseFont).
 *   - Replacing native DefaultFont after open or opening/closing the same font
 *     from 68k code leaves the held font and shadow valid until cleanup.
 *   - OpenFont() returning NULL, shadow allocation failure, and NULL
 *     DefaultFont leave the field 0 and hold no reference.
 */
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* POSIX, used by m68k_font_name() in m68kemu_shadow.c; glibc hides it in
   strict C99 mode */
size_t strnlen(const char *s, size_t maxlen);

typedef uint8_t   UBYTE;
typedef int8_t    BYTE;
typedef uint16_t  UWORD;
typedef int16_t   WORD;
typedef uint32_t  ULONG;
typedef int32_t   LONG;
typedef uintptr_t IPTR;
typedef uintptr_t BPTR;
typedef void     *APTR;
typedef UBYTE    *STRPTR;
typedef const char *CONST_STRPTR;
typedef int       BOOL;

#define TRUE  1
#define FALSE 0
#define NT_LIBRARY 9
#define NT_FONT    12
#define MEMF_CLEAR 1
#define GFXF_BIG_BLITS 0x01
#define FPF_ROMFONT      0x01
#define FPF_DESIGNED     0x40
#define FPF_PROPORTIONAL 0x20
#define D(x) do { } while (0)

#include "declarations.inc"

struct Node {
    struct Node *ln_Succ;
    struct Node *ln_Pred;
    UBYTE ln_Type;
    BYTE  ln_Pri;
    char *ln_Name;
};

struct Message {
    struct Node mn_Node;
    APTR  mn_ReplyPort;
    UWORD mn_Length;
};

struct Library {
    struct Node lib_Node;
    UBYTE lib_Flags;
    UBYTE lib_pad;
    UWORD lib_NegSize;
    UWORD lib_PosSize;
    UWORD lib_Version;
    UWORD lib_Revision;
};

struct TextAttr {
    STRPTR ta_Name;
    UWORD  ta_YSize;
    UBYTE  ta_Style;
    UBYTE  ta_Flags;
};

struct TextFont {
    struct Message tf_Message;
    UWORD tf_YSize;
    UBYTE tf_Style;
    UBYTE tf_Flags;
    UWORD tf_XSize;
    UWORD tf_Baseline;
    UWORD tf_BoldSmear;
    UWORD tf_Accessors;
    UBYTE tf_LoChar;
    UBYTE tf_HiChar;
    APTR  tf_CharData;
    UWORD tf_Modulo;
    APTR  tf_CharLoc;
    APTR  tf_CharSpace;
    APTR  tf_CharKern;
};

struct GfxBase {
    struct Library LibNode;
    struct TextFont *DefaultFont;
    UBYTE ChipRevBits0;
    UBYTE MemType;
};

struct Screen { ULONG pad; };
struct DrawInfo { ULONG pad; };

struct M68KShadowEntry {
    ULONG m68k_addr;
    void *native_ptr;
    UWORD type;
    UBYTE saved_addr_only;
};

struct M68KEmuContext {
    UBYTE *mem;
    ULONG  mem_size;
    ULONG  heap_next;
    UWORD  num_libs;
    struct M68KFakeLibBase libs[M68KEMU_MAX_LIBS];
    UWORD  num_shadows;
    struct M68KShadowEntry shadow_map[M68KEMU_MAX_SHADOWS];
    BPTR  *handles;
    ULONG  num_handles;
    ULONG  fontnames[16];
    BOOL   shadow_full_logged;
    char   program_name[32];
    struct TextFont *default_font;
};

/* Native mock state: behaves like native graphics.library OpenFont/CloseFont */
static struct GfxBase g_native_gb;
static struct TextFont *g_font_list[4];
static int g_font_list_count = 0;
static int g_forbid_depth = 0;
static int g_forbid_ok = 1;
static int g_openfont_calls = 0;
static int g_openfont_under_forbid = 0;
static int g_closefont_calls = 0;
static struct TextFont *g_last_closed_font = NULL;
static BOOL g_fail_openfont = FALSE;
static BOOL g_fail_heap = FALSE;

static const struct { const char *name; } m68kemu_math_libs[] = { { NULL } };
static const ULONG m68kemu_math_libs_count = 0;

static struct Library *OpenLibrary(CONST_STRPTR name, ULONG ver)
{
    (void)ver;
    if (name && strcmp(name, "graphics.library") == 0)
        return &g_native_gb.LibNode;
    return NULL;
}
static void CloseLibrary(struct Library *lib) { (void)lib; }

static void Forbid(void) { g_forbid_depth++; }
static void Permit(void)
{
    if (g_forbid_depth <= 0)
        g_forbid_ok = 0;
    else
        g_forbid_depth--;
}

static struct TextFont *OpenFont(const struct TextAttr *ta)
{
    g_openfont_calls++;
    if (g_forbid_depth > 0)
        g_openfont_under_forbid++;
    if (g_fail_openfont || !ta || !ta->ta_Name)
        return NULL;
    for (int i = 0; i < g_font_list_count; i++)
    {
        struct TextFont *tf = g_font_list[i];
        if (tf && tf->tf_Message.mn_Node.ln_Name &&
            strcmp(tf->tf_Message.mn_Node.ln_Name, (const char *)ta->ta_Name) == 0 &&
            tf->tf_YSize == ta->ta_YSize &&
            tf->tf_Style == ta->ta_Style &&
            tf->tf_Flags == ta->ta_Flags)
        {
            tf->tf_Accessors++;
            return tf;
        }
    }
    return NULL;
}

static void CloseFont(struct TextFont *tf)
{
    g_closefont_calls++;
    g_last_closed_font = tf;
    if (tf && tf->tf_Accessors > 0)
        tf->tf_Accessors--;
}

static void m68k_log(struct M68KEmuContext *ctx, const char *fmt, ...)
{ (void)ctx; (void)fmt; }
static void m68k_engine_invalidate(struct M68KEmuContext *ctx) { (void)ctx; }
static void m68k_publish_base(struct M68KEmuContext *ctx, ULONG addr, const char *name)
{ (void)ctx; (void)addr; (void)name; }
static void m68k_publish_screens(struct M68KEmuContext *ctx, ULONG addr, struct Library *lib)
{ (void)ctx; (void)addr; (void)lib; }
static void m68k_screen_extras(struct M68KEmuContext *ctx, ULONG ms, struct Screen *s)
{ (void)ctx; (void)ms; (void)s; }
static void m68k_drawinfo_extras(struct M68KEmuContext *ctx, ULONG md, struct DrawInfo *d)
{ (void)ctx; (void)md; (void)d; }

static ULONG M68KEmu_HeapAlloc(struct M68KEmuContext *ctx, ULONG size, ULONG flags)
{
    if (g_fail_heap)
        return 0;
    ULONG a = (ctx->heap_next + 7u) & ~7u;
    if (a + size > ctx->mem_size)
        return 0;
    if (flags & MEMF_CLEAR)
        memset(ctx->mem + a, 0, size);
    ctx->heap_next = a + size;
    return a;
}

static void M68KEmu_HeapFree(struct M68KEmuContext *ctx, ULONG a, ULONG s)
{ (void)ctx; (void)a; (void)s; }

static void m68k_write16(struct M68KEmuContext *ctx, ULONG addr, UWORD v)
{
    ctx->mem[addr]     = (UBYTE)(v >> 8);
    ctx->mem[addr + 1] = (UBYTE)(v & 0xFF);
}

static void m68k_write32(struct M68KEmuContext *ctx, ULONG addr, ULONG v)
{
    ctx->mem[addr]     = (UBYTE)(v >> 24);
    ctx->mem[addr + 1] = (UBYTE)(v >> 16);
    ctx->mem[addr + 2] = (UBYTE)(v >> 8);
    ctx->mem[addr + 3] = (UBYTE)(v & 0xFF);
}

static UWORD m68k_read16(struct M68KEmuContext *ctx, ULONG addr)
{
    return (UWORD)(((UWORD)ctx->mem[addr] << 8) | ctx->mem[addr + 1]);
}

static ULONG m68k_read32(struct M68KEmuContext *ctx, ULONG addr)
{
    return ((ULONG)ctx->mem[addr] << 24) | ((ULONG)ctx->mem[addr + 1] << 16) |
           ((ULONG)ctx->mem[addr + 2] << 8) | (ULONG)ctx->mem[addr + 3];
}

#include "definitions.inc"

static int g_checks = 0;
static int g_failures = 0;

#define CHECK(cond, msg) do { \
    g_checks++; \
    if (!(cond)) { \
        fprintf(stderr, "FAIL line %d: %s\n", __LINE__, (msg)); \
        g_failures++; \
    } \
} while (0)

static UBYTE g_arena[0x40000];

static void init_ctx(struct M68KEmuContext *ctx)
{
    memset(ctx, 0, sizeof(*ctx));
    memset(g_arena, 0, sizeof(g_arena));
    ctx->mem = g_arena;
    ctx->mem_size = sizeof(g_arena);
    ctx->heap_next = M68KEMU_LIBBASE_REGION + M68KEMU_LIBBASE_SIZE + 0x1000;
    g_forbid_depth = 0;
    g_forbid_ok = 1;
    g_openfont_calls = 0;
    g_openfont_under_forbid = 0;
    g_closefont_calls = 0;
    g_last_closed_font = NULL;
    g_fail_openfont = FALSE;
    g_fail_heap = FALSE;
}

int main(void)
{
    struct M68KEmuContext ctx;
    static ULONG topaz_loc[4] = { 0x00000008u, 0x00080008u, 0x00100008u, 0x00180008u };
    static UBYTE topaz_data[4 * 8] = { 0xAA, 0x55, 0xF0, 0x0F };
    struct TextFont topaz8;
    struct TextFont other13;
    struct TextFont nameless;

    memset(&topaz8, 0, sizeof(topaz8));
    topaz8.tf_Message.mn_Node.ln_Type = NT_FONT;
    topaz8.tf_Message.mn_Node.ln_Name = "topaz.font";
    topaz8.tf_YSize = 8;
    topaz8.tf_Style = 0;
    topaz8.tf_Flags = FPF_ROMFONT | FPF_DESIGNED;
    topaz8.tf_XSize = 8;
    topaz8.tf_Baseline = 6;
    topaz8.tf_Accessors = 1;
    topaz8.tf_LoChar = 65;
    topaz8.tf_HiChar = 66;
    topaz8.tf_CharData = topaz_data;
    topaz8.tf_Modulo = 4;
    topaz8.tf_CharLoc = topaz_loc;

    memset(&other13, 0, sizeof(other13));
    other13.tf_Message.mn_Node.ln_Type = NT_FONT;
    other13.tf_Message.mn_Node.ln_Name = "arial.font";
    other13.tf_YSize = 13;
    other13.tf_Flags = FPF_PROPORTIONAL;
    other13.tf_Accessors = 1;

    memset(&nameless, 0, sizeof(nameless));
    nameless.tf_YSize = 8;

    g_font_list[0] = &topaz8;
    g_font_list[1] = &other13;
    g_font_list_count = 2;

    memset(&g_native_gb, 0, sizeof(g_native_gb));
    g_native_gb.LibNode.lib_Version = 41;
    g_native_gb.LibNode.lib_Revision = 2;
    g_native_gb.DefaultFont = &topaz8;

    CHECK(HAS_PUBLISH_GFXBASE == 1, "m68k_publish_gfxbase() exists");
    CHECK(HAS_GFXBASE_CLEANUP == 1, "m68k_gfxbase_cleanup() exists");
    CHECK(HAS_DESTROY_CLEANUP_CALL == 1, "M68KEmu_DestroyContext() calls m68k_gfxbase_cleanup(ctx)");

    /* 1. Opening graphics.library populates GfxBase->DefaultFont with a 68k
       TextFont shadow and holds an OpenFont() reference taken under Forbid(). */
    init_ctx(&ctx);
    topaz8.tf_Accessors = 1;
    ULONG gb = M68KEmu_SetupLibBase(&ctx, 1, "graphics.library", 16, NULL, 0, NULL, 0);
    CHECK(gb != 0, "M68KEmu_SetupLibBase(graphics.library) succeeded");

    ULONG mdf = m68k_read32(&ctx, gb + M68K_GB_DEFAULTFONT);
    CHECK(mdf > 0 && mdf + 52 <= ctx.mem_size && mdf < M68KEMU_HANDLE_BASE,
          "GfxBase->DefaultFont (+154) is a valid 68k TextFont shadow address");
    CHECK(m68k_to_host_or_shadow(&ctx, mdf) == &topaz8,
          "GfxBase->DefaultFont shadow resolves back to the opened native font");
    if (mdf > 0 && mdf + 52 <= ctx.mem_size) {
        ULONG mname = m68k_read32(&ctx, mdf + 10);
        CHECK(mname > 0 && mname + 11 <= ctx.mem_size &&
              strcmp((const char *)(ctx.mem + mname), "topaz.font") == 0,
              "DefaultFont shadow ln_Name (+10) holds \"topaz.font\"");
        CHECK(m68k_read16(&ctx, mdf + 20) == 8, "DefaultFont shadow tf_YSize == 8");
        CHECK(ctx.mem[mdf + 22] == 0, "DefaultFont shadow tf_Style == 0");
        CHECK(ctx.mem[mdf + 23] == (FPF_ROMFONT | FPF_DESIGNED),
              "DefaultFont shadow tf_Flags fixed-width ROM font");
        CHECK(m68k_read16(&ctx, mdf + 24) == 8, "DefaultFont shadow tf_XSize == 8");
        CHECK(m68k_read16(&ctx, mdf + 26) == 6, "DefaultFont shadow tf_Baseline == 6");
        CHECK(m68k_read32(&ctx, mdf + 34) != 0, "DefaultFont shadow tf_CharData populated");
        CHECK(m68k_read32(&ctx, mdf + 40) != 0, "DefaultFont shadow tf_CharLoc populated");
    }
    CHECK(g_openfont_calls == 1 && g_openfont_under_forbid == 1 &&
          g_forbid_ok && g_forbid_depth == 0 && topaz8.tf_Accessors == 2,
          "OpenFont() called once under Forbid(), Permit() balanced, refcount incremented");
    CHECK(ctx.default_font == &topaz8, "ctx.default_font records the OpenFont() reference");

    /* 2. Swapping native DefaultFont after open and opening/closing the same
       font from the program leaves the held font and 68k shadow valid. */
    g_native_gb.DefaultFont = &other13;
    {
        struct TextAttr ta = { (STRPTR)"topaz.font", 8, 0, FPF_ROMFONT | FPF_DESIGNED };
        struct TextFont *prog_tf = OpenFont(&ta);
        ULONG mdf2 = prog_tf ? shadow_create_by_name(&ctx, "TextFont", prog_tf) : 0;
        CHECK(prog_tf == &topaz8 && mdf2 == mdf && mdf != 0,
              "program OpenFont() on the same font reuses the TextFont shadow");
        if (prog_tf) CloseFont(prog_tf);
    }
    CHECK(topaz8.tf_Accessors == 2 &&
          m68k_read32(&ctx, gb + M68K_GB_DEFAULTFONT) == mdf &&
          m68k_to_host_or_shadow(&ctx, mdf) == &topaz8,
          "DefaultFont shadow and reference stay valid after DefaultFont swap and CloseFont");

    /* 3. A second SetupLibBase/publish call on the same context is a no-op on
       OpenFont/CloseFont references and writes the exact same 68k shadow address. */
    int opens_before = g_openfont_calls;
    int closes_before = g_closefont_calls;
    ULONG gb2 = M68KEmu_SetupLibBase(&ctx, 2, "graphics.library", 16, NULL, 0, NULL, 0);
    CHECK(gb2 != 0 && g_openfont_calls == opens_before && g_closefont_calls == closes_before &&
          ctx.default_font == &topaz8 && topaz8.tf_Accessors == 2 &&
          other13.tf_Accessors == 1 && m68k_read32(&ctx, gb2 + M68K_GB_DEFAULTFONT) == mdf,
          "second SetupLibBase publish is a reference no-op and keeps the exact same 68k shadow address");

    /* 4. Context teardown releases the held OpenFont() reference exactly once. */
    g_closefont_calls = 0;
#if HAS_GFXBASE_CLEANUP
    m68k_gfxbase_cleanup(&ctx);
    m68k_gfxbase_cleanup(&ctx);
#endif
    CHECK(g_closefont_calls == 1 && g_last_closed_font == &topaz8 &&
          topaz8.tf_Accessors == 1 && ctx.default_font == NULL,
          "m68k_gfxbase_cleanup() calls CloseFont() once and clears ctx.default_font");

    /* 5. OpenFont() returning NULL leaves GfxBase->DefaultFont 0 and holds nothing. */
    init_ctx(&ctx);
    g_native_gb.DefaultFont = &topaz8;
    topaz8.tf_Accessors = 1;
    g_fail_openfont = TRUE;
    gb = M68KEmu_SetupLibBase(&ctx, 1, "graphics.library", 16, NULL, 0, NULL, 0);
    CHECK(gb != 0 && m68k_read32(&ctx, gb + M68K_GB_DEFAULTFONT) == 0 &&
          ctx.default_font == NULL && g_openfont_calls == 1 &&
          g_closefont_calls == 0 && topaz8.tf_Accessors == 1 && g_forbid_depth == 0,
          "OpenFont() returning NULL leaves field 0 and holds no reference");

    /* 6. Shadow creation failure (OOM) releases the OpenFont() reference immediately. */
    init_ctx(&ctx);
    g_native_gb.DefaultFont = &topaz8;
    topaz8.tf_Accessors = 1;
    g_fail_heap = TRUE;
    gb = M68KEmu_SetupLibBase(&ctx, 1, "graphics.library", 16, NULL, 0, NULL, 0);
    CHECK(gb != 0 && m68k_read32(&ctx, gb + M68K_GB_DEFAULTFONT) == 0 &&
          ctx.default_font == NULL && g_openfont_calls == 1 &&
          g_closefont_calls == 1 && g_last_closed_font == &topaz8 &&
          topaz8.tf_Accessors == 1,
          "OOM during shadow creation releases OpenFont() reference immediately");

    /* 7. NULL native DefaultFont or NULL ln_Name: no OpenFont(), no CloseFont(), field 0. */
    init_ctx(&ctx);
    g_native_gb.DefaultFont = NULL;
    gb = M68KEmu_SetupLibBase(&ctx, 1, "graphics.library", 16, NULL, 0, NULL, 0);
    CHECK(gb != 0 && m68k_read32(&ctx, gb + M68K_GB_DEFAULTFONT) == 0 &&
          ctx.default_font == NULL && g_openfont_calls == 0 && g_closefont_calls == 0,
          "NULL native DefaultFont leaves field 0 without calling OpenFont/CloseFont");

    init_ctx(&ctx);
    g_native_gb.DefaultFont = &nameless;
    gb = M68KEmu_SetupLibBase(&ctx, 1, "graphics.library", 16, NULL, 0, NULL, 0);
    CHECK(gb != 0 && m68k_read32(&ctx, gb + M68K_GB_DEFAULTFONT) == 0 &&
          ctx.default_font == NULL && g_openfont_calls == 0 && g_closefont_calls == 0,
          "DefaultFont with NULL ln_Name leaves field 0 without calling OpenFont/CloseFont");

    printf("test_gfxbase_defaultfont: %d checks, %d failures\n", g_checks, g_failures);
    return g_failures ? 1 : 0;
}
