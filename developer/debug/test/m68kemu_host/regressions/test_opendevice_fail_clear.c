/*
 * Copyright (C) 2026-2027, The AROS Development Team. All rights reserved.
 *
 * Behavioural regression test: OpenDevice() clears io_Device and io_Unit to
 * NULL (matching rom/exec/opendevice.c) on every refused or failed open.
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
#define NT_FREEMSG  7
#define NT_REPLYMSG 6
#define MEMF_PUBLIC 1
#define MEMF_CLEAR  2
#define IOERR_OPENFAIL (-1)

struct M68KThunkEntry { UWORD lvo; IPTR (*fn)(void *, void *); };

#include "declarations.inc"
#include "console_window.h"

struct Node { struct Node *ln_Succ, *ln_Pred; UBYTE ln_Type; BYTE ln_Pri; char *ln_Name; };
struct Message { struct Node mn_Node; struct MsgPort *mn_ReplyPort; UWORD mn_Length; };
struct MsgPort { int unused; };
struct Task { int unused; };
struct Library {
    struct Node lib_Node;
    UBYTE lib_Flags, lib_pad;
    UWORD lib_NegSize, lib_PosSize, lib_Version, lib_Revision;
};
struct Device { struct Library dd_Library; };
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
    struct M68KIoMap ioreqs[M68KEMU_MAX_IOREQS];
    UWORD num_console_units;
    BOOL console_blocks[4];
    char   program_name[32];
};

struct FakeCpu { ULONG d[8]; ULONG a[8]; };

static const struct M68KThunkEntry dev_std_tab[2];
static const struct M68KThunkEntry dev_timer_tab[7];
static const struct M68KThunkEntry dev_console_tab[3];

static struct Device g_dev;
static int native_window;
#include "console_heap.h"
#define M68KEmu_HeapAlloc console_heap_alloc
#define M68KEmu_HeapFree console_heap_free
static struct ConUnit g_unit;
static struct MsgPort g_port;
static struct Task g_task;
static BOOL g_fail_slot = FALSE;
static BOOL g_fail_alloc = FALSE;
static BOOL g_fail_port = FALSE;
static BYTE g_native_err = 0;

static ULONG M68KEmu_GetD(void *cpu, int r) { return ((struct FakeCpu *)cpu)->d[r]; }
static ULONG M68KEmu_GetA(void *cpu, int r) { return ((struct FakeCpu *)cpu)->a[r]; }
static BOOL m68k_in_mem(struct M68KEmuContext *ctx, ULONG a, ULONG n)
{ return a && a < ctx->mem_size && n <= ctx->mem_size - a; }
static void *m68k_to_host(struct M68KEmuContext *ctx, ULONG a)
{ return (a && a < ctx->mem_size) ? ctx->mem + a : NULL; }
static APTR AllocVec(ULONG s, ULONG f)
{
    if (g_fail_alloc) return NULL;
    return (f & MEMF_CLEAR) ? calloc(1, s) : malloc(s);
}
static void FreeVec(APTR p) { free(p); }
static struct Task *FindTask(CONST_STRPTR n) { (void)n; return &g_task; }
static void CloseDevice(const struct IORequest *io) { (void)io; abort(); }
static void m68k_log(struct M68KEmuContext *ctx, const char *fmt, ...) { (void)ctx; (void)fmt; }
static ULONG m68k_bptr_out(struct M68KEmuContext *ctx, BPTR b) { (void)ctx; return b ? 0x10000004u : 0; }
static void m68k_paula_attach(struct M68KEmuContext *ctx, struct IORequest *io) { (void)ctx; (void)io; }
static void io_port_task(struct MsgPort *p, struct Task *t) { (void)p; (void)t; }
static void io_in(struct M68KEmuContext *ctx, struct M68KIoMap *slot) { (void)ctx; (void)slot; }
static ULONG M68KEmu_FindLibBase(struct M68KEmuContext *ctx, const char *n) { (void)ctx; (void)n; return 0; }
static ULONG M68KEmu_SetupDeviceOrResource(struct M68KEmuContext *ctx, const char *name,
                                           UWORD vectors, const struct M68KThunkEntry *tab,
                                           ULONG count)
{
    (void)ctx; (void)name;
    (void)vectors; (void)tab; (void)count;
    return 0x00002400u;
}

static void io_init_request(struct IORequest *io, ULONG size) { io->io_Message.mn_Length = size; }
static struct MsgPort *io_reply_port(struct M68KEmuContext *ctx, ULONG mp, BOOL *own)
{
    (void)ctx; (void)mp;
    *own = FALSE;
    return g_fail_port ? NULL : &g_port;
}

static struct M68KIoMap *io_find(struct M68KEmuContext *ctx, ULONG mio);

static struct M68KIoMap *io_open_slot(struct M68KEmuContext *ctx, ULONG mio)
{
    if (g_fail_slot || io_find(ctx, mio)) return NULL;
    for (ULONG i = 0; i < M68KEMU_MAX_IOREQS; i++)
        if (!ctx->ioreqs[i].native)
            return &ctx->ioreqs[i];
    return NULL;
}

static BYTE OpenDevice(CONST_STRPTR name, ULONG unit, struct IORequest *io, ULONG flags)
{
    if (unit || ((struct IOStdReq *)io)->io_Data != &native_window)
        return IOERR_OPENFAIL;
    if (g_native_err)
        return g_native_err;
    io->io_Device = &g_dev;
    io->io_Unit = (struct Unit *)&g_unit;
    return 0;
}

static void m68k_write16(struct M68KEmuContext *ctx, ULONG addr, UWORD v)
{ ctx->mem[addr] = (UBYTE)(v >> 8); ctx->mem[addr + 1] = (UBYTE)(v & 0xFF); }
static void m68k_write32(struct M68KEmuContext *ctx, ULONG addr, ULONG v)
{
    ctx->mem[addr] = (UBYTE)(v >> 24); ctx->mem[addr + 1] = (UBYTE)(v >> 16);
    ctx->mem[addr + 2] = (UBYTE)(v >> 8); ctx->mem[addr + 3] = (UBYTE)(v & 0xFF);
}
static ULONG m68k_read32(struct M68KEmuContext *ctx, ULONG addr)
{
    return ((ULONG)ctx->mem[addr] << 24) | ((ULONG)ctx->mem[addr + 1] << 16) |
           ((ULONG)ctx->mem[addr + 2] << 8) | (ULONG)ctx->mem[addr + 3];
}

/* A failed open can free its request, never this borrowed reply port. */
static void free_open_storage(APTR p)
{
    if (p == &g_port)
        abort();
    FreeVec(p);
}
#define FreeVec free_open_storage
#include "definitions.inc"
#undef FreeVec

static int g_checks = 0;
static int g_failures = 0;

#define CHECK(cond, msg) do { \
    g_checks++; \
    if (!(cond)) { \
        fprintf(stderr, "FAIL line %d: %s\n", __LINE__, (msg)); \
        g_failures++; \
    } \
} while (0)

static UBYTE g_arena[0x4000];

static void seed_io(struct M68KEmuContext *ctx, ULONG mio)
{
    ctx->num_shadows = 1;
    ctx->shadow_map[0].m68k_addr = 0x1800;
    ctx->shadow_map[0].type = 1;
    ctx->shadow_map[0].native_ptr = &native_window;
    m68k_write32(ctx, mio + IO_DATA, 0x1800);
    m68k_write32(ctx, mio + IO_DEVICE, 0x11223344u);
    m68k_write32(ctx, mio + IO_UNIT,   0x55667788u);
    ctx->mem[mio + IO_ERROR] = 0;
}

static void reset_env(struct M68KEmuContext *ctx)
{
    for (ULONG i = 0; i < M68KEMU_MAX_IOREQS; i++)
    {
        free(ctx->ioreqs[i].native);
        ctx->ioreqs[i].native = NULL;
    }
    memset(ctx, 0, sizeof(*ctx));
    memset(g_arena, 0, sizeof(g_arena));
    ctx->mem = g_arena;
    ctx->mem_size = sizeof(g_arena);
    g_fail_slot = FALSE;
    g_fail_alloc = FALSE;
    g_fail_port = FALSE;
    g_native_err = 0;
}

int main(void)
{
    struct M68KEmuContext ctx;
    struct FakeCpu cpu;
    ULONG name_addr = 0x1000;
    ULONG mio = 0x1200;

    memset(&ctx, 0, sizeof(ctx));

    /* 1. Refused (unsupported) device clears io_Device and io_Unit to NULL */
    reset_env(&ctx);
    snprintf((char *)(ctx.mem + name_addr), 32, "%s", "serial.device");
    seed_io(&ctx, mio);
    memset(&cpu, 0, sizeof(cpu));
    cpu.a[0] = name_addr; cpu.a[1] = mio;
    CHECK((LONG)m68k_OpenDevice(&ctx, &cpu) == IOERR_OPENFAIL,
          "unsupported device returns IOERR_OPENFAIL");
    CHECK(m68k_read32(&ctx, mio + IO_DEVICE) == 0 &&
          m68k_read32(&ctx, mio + IO_UNIT) == 0 &&
          (BYTE)ctx.mem[mio + IO_ERROR] == IOERR_OPENFAIL,
          "unsupported device sets io_Device=NULL, io_Unit=NULL, io_Error=IOERR_OPENFAIL");

    /* 2. Native OpenDevice() returning an error clears io_Device and io_Unit */
    reset_env(&ctx);
    snprintf((char *)(ctx.mem + name_addr), 32, "%s", "console.device");
    seed_io(&ctx, mio);
    g_native_err = -2;
    cpu.a[0] = name_addr; cpu.a[1] = mio;
    CHECK((LONG)m68k_OpenDevice(&ctx, &cpu) == -2, "native error returned");
    CHECK(m68k_read32(&ctx, mio + IO_DEVICE) == 0 &&
          m68k_read32(&ctx, mio + IO_UNIT) == 0 &&
          (BYTE)ctx.mem[mio + IO_ERROR] == -2,
          "native OpenDevice error sets io_Device=NULL, io_Unit=NULL, io_Error=-2");

    /* 3. Slot exhaustion clears io_Device, io_Unit, io_Error */
    reset_env(&ctx);
    snprintf((char *)(ctx.mem + name_addr), 32, "%s", "console.device");
    seed_io(&ctx, mio);
    g_fail_slot = TRUE;
    cpu.a[0] = name_addr; cpu.a[1] = mio;
    CHECK((LONG)m68k_OpenDevice(&ctx, &cpu) == IOERR_OPENFAIL &&
          m68k_read32(&ctx, mio + IO_DEVICE) == 0 &&
          m68k_read32(&ctx, mio + IO_UNIT) == 0 &&
          (BYTE)ctx.mem[mio + IO_ERROR] == IOERR_OPENFAIL,
          "full ioreqs table clears io_Device, io_Unit, io_Error");

    /* 4. Native IORequest OOM clears io_Device, io_Unit, io_Error */
    reset_env(&ctx);
    snprintf((char *)(ctx.mem + name_addr), 32, "%s", "console.device");
    seed_io(&ctx, mio);
    g_fail_alloc = TRUE;
    cpu.a[0] = name_addr; cpu.a[1] = mio;
    CHECK((LONG)m68k_OpenDevice(&ctx, &cpu) == IOERR_OPENFAIL &&
          m68k_read32(&ctx, mio + IO_DEVICE) == 0 &&
          m68k_read32(&ctx, mio + IO_UNIT) == 0 &&
          (BYTE)ctx.mem[mio + IO_ERROR] == IOERR_OPENFAIL,
          "AllocVec OOM clears io_Device, io_Unit, io_Error");

    /* 5. Reply port allocation failure clears io_Device, io_Unit, io_Error */
    reset_env(&ctx);
    snprintf((char *)(ctx.mem + name_addr), 32, "%s", "console.device");
    seed_io(&ctx, mio);
    g_fail_port = TRUE;
    cpu.a[0] = name_addr; cpu.a[1] = mio;
    CHECK((LONG)m68k_OpenDevice(&ctx, &cpu) == IOERR_OPENFAIL &&
          m68k_read32(&ctx, mio + IO_DEVICE) == 0 &&
          m68k_read32(&ctx, mio + IO_UNIT) == 0 &&
          (BYTE)ctx.mem[mio + IO_ERROR] == IOERR_OPENFAIL,
          "reply port failure clears io_Device, io_Unit, io_Error");

    /* 6. NULL device name with valid IORequest clears io_Device, io_Unit, io_Error */
    reset_env(&ctx);
    seed_io(&ctx, mio);
    cpu.a[0] = 0; cpu.a[1] = mio;
    CHECK((LONG)m68k_OpenDevice(&ctx, &cpu) == IOERR_OPENFAIL &&
          m68k_read32(&ctx, mio + IO_DEVICE) == 0 &&
          m68k_read32(&ctx, mio + IO_UNIT) == 0 &&
          (BYTE)ctx.mem[mio + IO_ERROR] == IOERR_OPENFAIL,
          "NULL device name clears io_Device, io_Unit, io_Error");

    /* 7. Out-of-bounds or NULL IORequest returns IOERR_OPENFAIL without OOB write */
    reset_env(&ctx);
    snprintf((char *)(ctx.mem + name_addr), 32, "%s", "serial.device");
    cpu.a[0] = name_addr; cpu.a[1] = ctx.mem_size - 8;
    CHECK((LONG)m68k_OpenDevice(&ctx, &cpu) == IOERR_OPENFAIL,
          "out-of-bounds IORequest refused safely");
    cpu.a[1] = 0;
    CHECK((LONG)m68k_OpenDevice(&ctx, &cpu) == IOERR_OPENFAIL,
          "NULL IORequest refused safely");

    /* 8. Successful OpenDevice still populates io_Device, io_Unit, io_Error=0 */
    reset_env(&ctx);
    struct M68KIoMap *slot = &ctx.ioreqs[0];
    slot->refused = slot->pending = slot->queued = slot->result_pending = TRUE;
    slot->copy_owner = &ctx.ioreqs[1];
    snprintf((char *)(ctx.mem + name_addr), 32, "%s", "console.device");
    seed_io(&ctx, mio);
    cpu.a[0] = name_addr; cpu.a[1] = mio;
    CHECK((LONG)m68k_OpenDevice(&ctx, &cpu) == 0 &&
          m68k_read32(&ctx, mio + IO_DEVICE) == 0x00002400u &&
          m68k_read32(&ctx, mio + IO_UNIT) != 0 &&
          ctx.mem[mio + IO_ERROR] == 0,
          "successful OpenDevice populates io_Device, io_Unit, and io_Error=0");
    CHECK(!slot->refused && !slot->pending && !slot->queued && !slot->result_pending &&
          !slot->copy_owner && slot->open_device == m68k_read32(&ctx, mio + IO_DEVICE) &&
          slot->open_unit == m68k_read32(&ctx, mio + IO_UNIT),
          "open records the published pair without carrying old work or results");

    /* 9. A refused reopen leaves the open request and its mapping intact. */
    slot->pending = TRUE;
    const struct M68KIoMap opened = *slot;
    const ULONG device = m68k_read32(&ctx, mio + IO_DEVICE);
    const ULONG unit = m68k_read32(&ctx, mio + IO_UNIT);
    ctx.mem[mio + IO_ERROR] = 0x35;
    CHECK((LONG)m68k_OpenDevice(&ctx, &cpu) == IOERR_OPENFAIL,
          "reopening the same request returns IOERR_OPENFAIL");
    CHECK(m68k_read32(&ctx, mio + IO_DEVICE) == device &&
          m68k_read32(&ctx, mio + IO_UNIT) == unit &&
          ctx.mem[mio + IO_ERROR] == 0x35,
          "reopening the same request preserves io_Device, io_Unit, and io_Error");
    CHECK(io_find(&ctx, mio) == slot && slot->native == opened.native &&
          slot->ownport == opened.ownport && slot->kind == opened.kind &&
          slot->pending == opened.pending && !ctx.ioreqs[1].native,
          "reopening the same request preserves the mapping without adding another");
    reset_env(&ctx);

    printf("test_opendevice_fail_clear: %d checks, %d failures\n", g_checks, g_failures);
    return g_failures ? 1 : 0;
}
