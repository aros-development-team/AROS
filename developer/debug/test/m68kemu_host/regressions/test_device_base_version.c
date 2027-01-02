/*
 * Copyright (C) 2026-2027, The AROS Development Team. All rights reserved.
 *
 * Only library bases call OpenLibrary(). Device versions come from io_Device.
 */
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef uint8_t   UBYTE;
typedef int8_t    BYTE;
typedef uint16_t  UWORD;
typedef int16_t   WORD;
typedef uint32_t  ULONG;
typedef int32_t   LONG;
typedef uintptr_t IPTR;
typedef uintptr_t BPTR;
typedef void     *APTR;
typedef char *STRPTR;
typedef const char *CONST_STRPTR;
typedef int       BOOL;

#define TRUE  1
#define FALSE 0
#define NT_LIBRARY  9
#define NT_FREEMSG  7
#define NT_REPLYMSG 6
#define MEMF_PUBLIC 1
#define MEMF_CLEAR  2
#define IOERR_OPENFAIL (-1)
#define D(x) do { } while (0)

struct M68KEmuContext;
struct M68KStructLayout { const char *name; ULONG m68k_size; UWORD shadow_type; const void *fields; };

#include "declarations.inc"

struct Node { struct Node *ln_Succ, *ln_Pred; UBYTE ln_Type; BYTE ln_Pri; char *ln_Name; };
struct Message { struct Node mn_Node; struct MsgPort *mn_ReplyPort; UWORD mn_Length; };
struct MsgPort { int unused; };
struct Task { int unused; };
struct Library {
    struct Node lib_Node;
    UBYTE lib_Flags, lib_pad;
    UWORD lib_NegSize, lib_PosSize, lib_Version, lib_Revision;
};
struct Device {
    struct Library dd_Library;
};
struct Unit { int unused; };
struct IORequest {
    struct Message io_Message;
    struct Device *io_Device;
    struct Unit   *io_Unit;
    UWORD io_Command;
    UBYTE io_Flags;
    BYTE  io_Error;
};
struct IOStdReq {
    struct Message io_Message;
    struct Device *io_Device;
    struct Unit   *io_Unit;
    UWORD io_Command;
    UBYTE io_Flags;
    BYTE  io_Error;
    ULONG io_Actual, io_Length;
    APTR  io_Data;
    ULONG io_Offset;
};
struct timerequest { struct IORequest tr_node; ULONG tv_secs, tv_micro; };
struct IOAudio { struct IORequest ioa_Request; WORD ioa_AllocKey; };

struct M68KIoMap {
    ULONG m68k;
    struct IORequest *native;
    struct MsgPort *ownport;
    ULONG kind;
    BOOL refused, pending, queued, result_pending, waiting, draining, close_deferred, lost_process_port;
    BOOL retry_reply_port;
    struct Task *submitter;
    struct Task *departed;
    struct M68KIoMap *audio_owner;
    struct M68KIoMap *copy_owner;
    ULONG open_device, open_unit;
    APTR console_window;
    ULONG console_window_addr;
};

struct M68KEmuContext {
    UBYTE *mem;
    ULONG  mem_size;
    UWORD  num_libs;
    UWORD num_shadows;
    struct { ULONG m68k_addr; UWORD type; APTR native_ptr; } shadow_map[1];
    struct M68KFakeLibBase libs[M68KEMU_MAX_LIBS];
    struct M68KIoMap ioreqs[M68KEMU_MAX_IOREQS];
    UWORD num_console_units;
    BOOL console_blocks[4];
    char   program_name[32];
};

struct FakeCpu { ULONG d[8]; ULONG a[8]; };

static const struct { const char *name; } m68kemu_math_libs[] = { { NULL } };
static const ULONG m68kemu_math_libs_count = 0;
static const struct M68KThunkEntry dev_std_tab[2];
static const struct M68KThunkEntry dev_timer_tab[7];
static const struct M68KThunkEntry dev_console_tab[3];

typedef intptr_t SIPTR;
#include "console_heap.h"
#define M68KEmu_HeapAlloc console_heap_alloc
#define M68KEmu_HeapFree console_heap_free
static struct ConUnit console_unit;
static struct Device g_console_dev;
static int native_window;
static struct Device g_timer_dev;
static struct Unit   g_unit;
/* Heap storage: the open path may free a port it owns, never this one. */
static struct MsgPort *g_port;
static struct Task g_task;
static BYTE g_next_open_err = 0;
static BOOL g_next_null_device = FALSE;

static ULONG M68KEmu_GetD(void *cpu, int r) { return ((struct FakeCpu *)cpu)->d[r]; }
static ULONG M68KEmu_GetA(void *cpu, int r) { return ((struct FakeCpu *)cpu)->a[r]; }
static BOOL m68k_in_mem(struct M68KEmuContext *ctx, ULONG a, ULONG n)
{ return a && a < ctx->mem_size && n <= ctx->mem_size - a; }
static void *m68k_to_host(struct M68KEmuContext *ctx, ULONG a)
{ return (a && a < ctx->mem_size) ? ctx->mem + a : NULL; }
#define m68k_to_host_or_shadow m68k_to_host
static APTR AllocVec(ULONG s, ULONG f) { return (f & MEMF_CLEAR) ? calloc(1, s) : malloc(s); }
static void FreeVec(APTR p) { free(p); }
static struct Task *FindTask(CONST_STRPTR n) { (void)n; return &g_task; }
static void CloseDevice(const struct IORequest *io) { (void)io; abort(); }
static unsigned library_opens;
static struct Library native_lib = { .lib_Version = 47, .lib_Revision = 5 };

static struct Library *OpenLibrary(CONST_STRPTR name, ULONG ver)
{
    ++library_opens;
    return (ver == 0 && !strcmp(name, "fixture.library")) ? &native_lib : NULL;
}
static void CloseLibrary(struct Library *lib) { (void)lib; }
static const struct M68KStructLayout *shadow_find_layout(const char *n)
{
    static const struct M68KStructLayout window = { "Window", 136, 101, NULL };
    return !strcmp(n, "Window") ? &window : NULL;
}
static ULONG shadow_register(struct M68KEmuContext *ctx, ULONG a, void *p, UWORD t)
{
    if (t == 1)
    {
        ctx->num_shadows = 1;
        ctx->shadow_map[0].m68k_addr = a;
        ctx->shadow_map[0].native_ptr = p;
        ctx->shadow_map[0].type = t;
    }
    return a;
}
static void shadow_sync(struct M68KEmuContext *ctx, const struct M68KStructLayout *l, ULONG a, void *p)
{ (void)ctx; (void)l; (void)a; (void)p; }
static void m68k_engine_invalidate(struct M68KEmuContext *ctx) { (void)ctx; }
static void m68k_publish_base(struct M68KEmuContext *ctx, ULONG a, const char *n)
{ (void)ctx; (void)a; (void)n; }
static void m68k_publish_screens(struct M68KEmuContext *ctx, ULONG a, struct Library *l)
{ (void)ctx; (void)a; (void)l; }
static void m68k_publish_gfxbase(struct M68KEmuContext *ctx, ULONG a, struct Library *l)
{ (void)ctx; (void)a; (void)l; }
static void m68k_log(struct M68KEmuContext *ctx, const char *fmt, ...)
{ (void)ctx; (void)fmt; }
static ULONG m68k_bptr_out(struct M68KEmuContext *ctx, BPTR b)
{ (void)ctx; return b ? 0x10000004u : 0; }
static void m68k_paula_attach(struct M68KEmuContext *ctx, struct IORequest *io)
{ (void)ctx; (void)io; }
static void io_port_task(struct MsgPort *p, struct Task *t) { (void)p; (void)t; }
static void io_in(struct M68KEmuContext *ctx, struct M68KIoMap *slot)
{ (void)ctx; (void)slot; }
static void io_init_request(struct IORequest *io, ULONG size) { io->io_Message.mn_Length = size; }
static struct MsgPort *io_reply_port(struct M68KEmuContext *ctx, ULONG mp, BOOL *own)
{
    (void)ctx; (void)mp;
    *own = FALSE;
    if (!g_port)
        g_port = calloc(1, sizeof(*g_port));
    return g_port;
}
static struct M68KIoMap *io_open_slot(struct M68KEmuContext *ctx, ULONG mio)
{
    for (ULONG i = 0; i < M68KEMU_MAX_IOREQS; i++)
        if (!ctx->ioreqs[i].native)
            return &ctx->ioreqs[i];
    (void)mio;
    return NULL;
}

static BYTE OpenDevice(CONST_STRPTR name, ULONG unit, struct IORequest *io, ULONG flags)
{
    if (!strcmp(name, "console.device") &&
        ((struct IOStdReq *)io)->io_Data != (unit == (ULONG)-1 ? NULL : &native_window))
        return IOERR_OPENFAIL;
    if (g_next_open_err)
    {
        BYTE e = g_next_open_err;
        g_next_open_err = 0;
        return e;
    }
    if (g_next_null_device)
    {
        g_next_null_device = FALSE;
        io->io_Device = NULL;
    }
    else if (strcmp(name, "console.device") == 0)
        io->io_Device = &g_console_dev;
    else if (strcmp(name, "timer.device") == 0)
        io->io_Device = &g_timer_dev;
    else
        return IOERR_OPENFAIL;
    io->io_Unit = !strcmp(name, "console.device") ? (struct Unit *)&console_unit : &g_unit;
    return 0;
}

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

static UBYTE g_arena[0x20000];

static void init_ctx(struct M68KEmuContext *ctx)
{
    memset(ctx, 0, sizeof(*ctx));
    memset(g_arena, 0, sizeof(g_arena));
    ctx->mem = g_arena;
    ctx->mem_size = sizeof(g_arena);
    shadow_register(ctx, 0x1800, &native_window, 1);
}

static void cleanup_ioreqs(struct M68KEmuContext *ctx)
{
    for (ULONG i = 0; i < M68KEMU_MAX_IOREQS; i++)
    {
        free(ctx->ioreqs[i].native);
        ctx->ioreqs[i].native = NULL;
    }
}

static void check_library_after_devices(struct M68KEmuContext *ctx)
{
    ULONG base = M68KEmu_SetupLibBase(ctx, ctx->num_libs, "fixture.library", 1, NULL, 0,
                                      NULL, 0);
    CHECK(library_opens == 1 && base &&
          m68k_read16(ctx, base + M68K_LIB_VERSION) == native_lib.lib_Version &&
          m68k_read16(ctx, base + M68K_LIB_REVISION) == native_lib.lib_Revision,
          "only fixture.library called OpenLibrary and copied its native version");
}

static void check_resource(struct M68KEmuContext *ctx, ULONG addr, const char *name)
{
    struct FakeCpu cpu = { 0 };
    unsigned before = library_opens;

    snprintf((char *)(ctx->mem + addr), 32, "%s", name);
    cpu.a[1] = addr;
    ULONG base = (ULONG)thunk_exec_OpenResource(ctx, &cpu);
    CHECK(library_opens == before && base && M68KEmu_FindLibBase(ctx, name) == base &&
          m68k_read16(ctx, base + M68K_LIB_VERSION) == 0 &&
          m68k_read16(ctx, base + M68K_LIB_REVISION) == 0,
          "OpenResource returns a named CIA base at version 0.0 without OpenLibrary");
}

int main(void)
{
    struct M68KEmuContext ctx;
    struct FakeCpu cpu;
    ULONG name_addr = 0x12000;
    ULONG io1 = 0x13000;
    ULONG io2 = 0x13100;

    memset(&g_console_dev, 0, sizeof(g_console_dev));
    g_console_dev.dd_Library.lib_Version = 41;
    g_console_dev.dd_Library.lib_Revision = 3;

    memset(&g_timer_dev, 0, sizeof(g_timer_dev));
    g_timer_dev.dd_Library.lib_Version = 41;
    g_timer_dev.dd_Library.lib_Revision = 12;

    /* 1. Opening console.device copies native io_Device lib_Version/lib_Revision */
    init_ctx(&ctx);
    snprintf((char *)(ctx.mem + name_addr), 32, "%s", "console.device");
    memset(&cpu, 0, sizeof(cpu));
    cpu.a[0] = name_addr;
    cpu.d[0] = (ULONG)-1;
    cpu.a[1] = io1;
    CHECK(m68k_OpenDevice(&ctx, &cpu) == 0, "OpenDevice(console.device) succeeds");
    CHECK(library_opens == 0, "console.device does not call OpenLibrary");
    ULONG dev1 = m68k_read32(&ctx, io1 + IO_DEVICE);
    CHECK(dev1 != 0, "io_Device populated with 68k device base");
    CHECK(m68k_read16(&ctx, dev1 + M68K_LIB_VERSION) == 41,
          "console.device 68k base lib_Version == 41");
    CHECK(m68k_read16(&ctx, dev1 + M68K_LIB_REVISION) == 3,
          "console.device 68k base lib_Revision == 3");

    /* 2. Opening a second device (timer.device) copies its own version/revision */
    snprintf((char *)(ctx.mem + name_addr + 32), 32, "%s", "timer.device");
    cpu.a[0] = name_addr + 32;
    cpu.d[0] = 0;
    cpu.a[1] = io2;
    CHECK(m68k_OpenDevice(&ctx, &cpu) == 0, "OpenDevice(timer.device) succeeds");
    ULONG dev2 = m68k_read32(&ctx, io2 + IO_DEVICE);
    CHECK(dev2 != 0 && dev2 != dev1, "timer.device gets its own 68k device base");
    CHECK(m68k_read16(&ctx, dev2 + M68K_LIB_VERSION) == 41 &&
          m68k_read16(&ctx, dev2 + M68K_LIB_REVISION) == 12,
          "timer.device 68k base lib_Version/lib_Revision == 41.12");

    /* 3. Re-opening console.device reuses the base and keeps version/revision */
    m68k_write32(&ctx, io2 + 0x100 + IO_DATA, 0x1800);
    cpu.a[0] = name_addr;
    cpu.d[0] = 0;
    cpu.a[1] = io2 + 0x100;
    CHECK(m68k_OpenDevice(&ctx, &cpu) == 0, "second OpenDevice(console.device) succeeds");
    CHECK(m68k_read32(&ctx, io2 + 0x100 + IO_DEVICE) == dev1 &&
          m68k_read16(&ctx, dev1 + M68K_LIB_VERSION) == 41 &&
          m68k_read16(&ctx, dev1 + M68K_LIB_REVISION) == 3,
          "re-opening console.device reuses base and preserves lib_Version/lib_Revision");
    check_library_after_devices(&ctx);
    check_resource(&ctx, name_addr, "ciaa.resource");
    check_resource(&ctx, name_addr, "ciab.resource");
    cleanup_ioreqs(&ctx);

    /* 4. Full library table (devbase == 0): must not write to low memory */
    init_ctx(&ctx);
    ctx.num_libs = M68KEMU_MAX_LIBS;
    m68k_write32(&ctx, io1 + IO_DATA, 0x1800);
    snprintf((char *)(ctx.mem + name_addr), 32, "%s", "console.device");
    cpu.a[0] = name_addr;
    cpu.d[0] = 0;
    cpu.a[1] = io1;
    CHECK(m68k_OpenDevice(&ctx, &cpu) == 0, "OpenDevice with full lib table does not crash");
    CHECK(m68k_read32(&ctx, io1 + IO_DEVICE) == 0 &&
          m68k_read16(&ctx, M68K_LIB_VERSION) == 0 &&
          m68k_read16(&ctx, M68K_LIB_REVISION) == 0,
          "devbase == 0 does not write version/revision to address 0");
    cleanup_ioreqs(&ctx);

    /* 5. NULL native io_Device: leaves version/revision at 0 without crashing */
    init_ctx(&ctx);
    snprintf((char *)(ctx.mem + name_addr), 32, "%s", "console.device");
    g_next_null_device = TRUE;
    m68k_write32(&ctx, io1 + IO_DATA, 0x1800);
    cpu.a[0] = name_addr;
    cpu.d[0] = 0;
    cpu.a[1] = io1;
    CHECK(m68k_OpenDevice(&ctx, &cpu) == 0, "OpenDevice with NULL native io_Device does not crash");
    ULONG dev3 = m68k_read32(&ctx, io1 + IO_DEVICE);
    CHECK(dev3 != 0 &&
          m68k_read16(&ctx, dev3 + M68K_LIB_VERSION) == 0 &&
          m68k_read16(&ctx, dev3 + M68K_LIB_REVISION) == 0,
          "NULL native io_Device leaves version/revision 0 cleanly");
    cleanup_ioreqs(&ctx);

    printf("test_device_base_version: %d checks, %d failures\n", g_checks, g_failures);
    return g_failures ? 1 : 0;
}
