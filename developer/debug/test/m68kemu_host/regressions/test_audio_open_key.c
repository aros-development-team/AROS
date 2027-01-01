/*
 * Copyright (C) 2026, The AROS Development Team. All rights reserved.
 */

/* The native open double returns a channel and a different allocation key. */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef void *APTR;
typedef char *STRPTR;
typedef const char *CONST_STRPTR;
typedef uint32_t ULONG;
typedef uintptr_t IPTR, BPTR;
typedef int32_t LONG;
typedef uint16_t UWORD;
typedef int16_t WORD;
typedef uint8_t UBYTE;
typedef int8_t BYTE;
typedef bool BOOL;

#define TRUE true
#define FALSE false
#define VOID void
#define M68KEMU_MAX_IOREQS 16
#define M68KEMU_CHIP_END 0x200000
#define MEMF_PUBLIC 1
#define MEMF_CLEAR 2
#define IOF_QUICK 1
#define IOERR_OPENFAIL (-1)
#define IOERR_ABORTED (-2)
#define IOERR_NOCMD (-3)
#define IOERR_BADLENGTH (-4)
#define IOERR_BADADDRESS (-5)
#define ADIOERR_NOALLOCATION (-10)
#define ADIOERR_ALLOCFAILED (-11)
#define CMD_READ 2
#define CMD_WRITE 3
#define CMD_FLUSH 8
#define ADCMD_FREE 9
#define ADCMD_SETPREC 10
#define ADCMD_PERVOL 12
#define ADCMD_WAITCYCLE 14
#define ADCMD_ALLOCATE 32
#define ADIOF_PERVOL 16
#define ADIOF_NOWAIT 64
#define ADIOF_WRITEMESSAGE 128
#define NT_MSGPORT 4
#define NT_MESSAGE 5
#define NT_FREEMSG 6
#define NT_REPLYMSG 7
#define PA_SIGNAL 0
#define PA_IGNORE 2
#define IND_ADDHANDLER 9
#define IND_REMHANDLER 10
#define IND_WRITEEVENT 11
#define STOLEN_SIG 128
#define IONOERROR 0
#define UNIT_STOP 1
#define D(log)
#define timeval FixtureTimeVal

#define M68K_LIB_VERSION 20
#define M68K_LIB_REVISION 22
struct Device { struct { UWORD lib_Version, lib_Revision; } dd_Library; };
struct Unit;
struct Task { ULONG tc_SigAlloc; };
struct Node { struct Node *next, *prev; UBYTE ln_Type; BYTE ln_Pri; };
struct List { struct Node root; };
struct MsgPort {
    struct Node mp_Node;
    UBYTE mp_Flags, mp_SigBit;
    struct Task *mp_SigTask;
    struct List mp_MsgList;
};
struct Message { struct Node mn_Node; struct MsgPort *mn_ReplyPort; UWORD mn_Length; };
struct IORequest {
    struct Message io_Message;
    struct Device *io_Device;
    struct Unit *io_Unit;
    UWORD io_Command;
    UBYTE io_Flags;
    BYTE io_Error;
};
struct IOStdReq { ULONG io_Actual, io_Length, io_Offset; APTR io_Data; };
struct IOAudio {
    struct IORequest ioa_Request;
    WORD ioa_AllocKey;
    UBYTE *ioa_Data;
    ULONG ioa_Length;
    UWORD ioa_Period, ioa_Volume, ioa_Cycles;
    struct Message ioa_WriteMsg;
};
struct timeval { ULONG tv_secs, tv_micro; };
struct timerequest { struct timeval tr_time; };
struct EClockVal { ULONG ev_hi, ev_lo; };
struct InputEvent {
    struct InputEvent *ie_NextEvent;
    BYTE ie_Class, ie_SubClass;
    UWORD ie_Code, ie_Qualifier;
    union { ULONG xy; } ie_position;
    WORD ie_X, ie_Y;
    struct timeval ie_TimeStamp;
};

#include "audio_map.inc"
struct M68KEmuContext {
    UBYTE *mem;
    ULONG mem_size, num_libs, num_shadows, num_port_twins;
    BOOL trace_calls, trace_end;
    char program_name[32];
    struct M68KIoMap ioreqs[M68KEMU_MAX_IOREQS];
    struct M68KPaula *paula;
    struct { ULONG m68k_addr; UWORD type; APTR native_ptr; } shadow_map[32];
};
struct M68KStructLayout { UWORD shadow_type; };
struct M68KThunkEntry {
    int vector;
    IPTR (*handler)(struct M68KEmuContext *, void *);
};
struct Cpu { ULONG a[2], d[2]; };


static struct Device audio;
static struct Task task;
static struct IORequest *attached;
static BYTE open_error;
static unsigned gil_transitions;

static void m68k_gil_release(struct M68KEmuContext *ctx) { gil_transitions++; }
static void m68k_gil_obtain(struct M68KEmuContext *ctx) { gil_transitions++; }
static void m68k_log(struct M68KEmuContext *ctx, const char *format, ...) {}
static APTR AllocVec(size_t size, ULONG flags) { return calloc(1, size); }
static void FreeVec(APTR ptr) { free(ptr); }
static void NEWLIST(struct List *list) { list->root.next = list->root.prev = &list->root; }
static struct Task *FindTask(CONST_STRPTR name) { return &task; }
static void CloseDevice(const struct IORequest *io) { abort(); }
static struct MsgPort *CreateMsgPort(void) { return AllocVec(sizeof(struct MsgPort), MEMF_CLEAR); }
static void DeleteMsgPort(struct MsgPort *port) { free(port); }
void m68k_paula_attach(struct M68KEmuContext *ctx, struct IORequest *io) { attached = io; }

static LONG OpenDevice(CONST_STRPTR name, ULONG unit, struct IORequest *io, ULONG flags)
{
    struct IOAudio *ia = (struct IOAudio *)io;
    if (open_error)
        return open_error;
    io->io_Device = &audio;
    if (ia->ioa_Length && ia->ioa_Data)
    {
        io->io_Unit = (struct Unit *)(IPTR)ia->ioa_Data[0];
        ia->ioa_AllocKey = 0x7152;
    }
    return 0;
}

static const struct M68KThunkEntry dev_std_tab[1], dev_console_tab[1], dev_timer_tab[1];

static BOOL m68k_in_mem(struct M68KEmuContext *ctx, ULONG addr, ULONG len)
{
    return addr && addr < ctx->mem_size && len <= ctx->mem_size - addr;
}
static void *m68k_to_host(struct M68KEmuContext *ctx, ULONG addr)
{
    return m68k_in_mem(ctx, addr, 1) ? ctx->mem + addr : NULL;
}
static ULONG m68k_read32(struct M68KEmuContext *ctx, ULONG addr)
{
    const UBYTE *p = ctx->mem + addr;
    return ((ULONG)p[0] << 24) | ((ULONG)p[1] << 16) | ((ULONG)p[2] << 8) | p[3];
}
static UWORD m68k_read16(struct M68KEmuContext *ctx, ULONG addr)
{
    return ((UWORD)ctx->mem[addr] << 8) | ctx->mem[addr + 1];
}
static void m68k_write32(struct M68KEmuContext *ctx, ULONG addr, ULONG val)
{
    for (int i = 3; i >= 0; i--)
    {
        ctx->mem[addr + i] = val;
        val >>= 8;
    }
}
static void m68k_write16(struct M68KEmuContext *ctx, ULONG addr, UWORD val)
{
    ctx->mem[addr] = val >> 8;
    ctx->mem[addr + 1] = val;
}

void *shadow_lookup(struct M68KEmuContext *ctx, ULONG addr)
{
    for (ULONG i = 0; i < ctx->num_shadows; i++)
        if (ctx->shadow_map[i].m68k_addr == addr)
            return ctx->shadow_map[i].native_ptr;
    return NULL;
}
ULONG shadow_register(struct M68KEmuContext *ctx, ULONG addr, void *native, UWORD type)
{
    ULONG i = ctx->num_shadows++;
    ctx->shadow_map[i].m68k_addr = addr;
    ctx->shadow_map[i].native_ptr = native;
    ctx->shadow_map[i].type = type;
    return addr;
}
static ULONG M68KEmu_GetA(void *cpu, int reg) { return ((struct Cpu *)cpu)->a[reg]; }
static ULONG M68KEmu_GetD(void *cpu, int reg) { return ((struct Cpu *)cpu)->d[reg]; }
static ULONG M68KEmu_FindLibBase(struct M68KEmuContext *ctx, CONST_STRPTR name) { return 0; }
static ULONG M68KEmu_SetupDeviceOrResource(struct M68KEmuContext *ctx, const char *name,
                                           UWORD vectors, const struct M68KThunkEntry *tab,
                                           ULONG count)
{
    (void)ctx; (void)name;
    (void)vectors; (void)tab; (void)count;
    return 0x200;
}
static ULONG m68k_bptr_out(struct M68KEmuContext *ctx, BPTR b) { return b; }

static struct M68KIoMap *io_open_slot(struct M68KEmuContext *ctx, ULONG addr)
{
    for (ULONG i = 0; i < M68KEMU_MAX_IOREQS; i++)
        if (!ctx->ioreqs[i].native)
            return &ctx->ioreqs[i];
    return NULL;
}

#include "no_console_window.h"
#include "audio_bridge.inc"


#define REQ 0x300
#define COPY 0x380
#define DONE_PORT 0x400
#define START_PORT 0x440
#define MASKS 0x500
#define SAMPLE 0x520
#define WRITE_MSG 48
#define MSG_TYPE 8
static unsigned checks, failures;
#define CHECK(test) do { \
    checks++; \
    if (!(test)) { fprintf(stderr, "%d: %s\n", __LINE__, #test); failures++; } \
} while (0)


static void open_audio(struct M68KEmuContext *ctx, struct Cpu *cpu)
{
    cpu->a[0] = 0x100;
    cpu->a[1] = REQ;
    memcpy(ctx->mem + cpu->a[0], "audio.device", sizeof("audio.device"));
    m68k_write32(ctx, REQ + IO_REPLYPORT, DONE_PORT);
    m68k_write32(ctx, REQ + IOA_DATA, MASKS);
    m68k_write32(ctx, REQ + IOA_LENGTH, 1);
    ctx->mem[MASKS] = 1;
    CHECK(m68k_OpenDevice(ctx, cpu) == 0);
}

int main(void)
{
    UBYTE mem[4096] = { 0 };
    struct M68KEmuContext ctx = { .mem = mem, .mem_size = sizeof(mem) };
    struct Cpu cpu = { 0 };

    m68k_write16(&ctx, REQ + IOA_ALLOCKEY, 0x1234);
    open_audio(&ctx, &cpu);
    CHECK(gil_transitions == 0);
    CHECK(attached == ctx.ioreqs[0].native);
    CHECK(m68k_read32(&ctx, REQ + IO_UNIT) == 1);
    CHECK(m68k_read16(&ctx, REQ + IOA_ALLOCKEY) == 0x7152);

    cpu.a[1] = COPY;
    m68k_write16(&ctx, COPY + IOA_ALLOCKEY, 0x4321);
    open_error = IOERR_OPENFAIL;
    CHECK((LONG)m68k_OpenDevice(&ctx, &cpu) == IOERR_OPENFAIL);
    CHECK((BYTE)mem[COPY + IO_ERROR] == IOERR_OPENFAIL);
    CHECK(m68k_read16(&ctx, COPY + IOA_ALLOCKEY) == 0x4321);

    m68k_write32(&ctx, COPY + IOA_DATA, MASKS);
    m68k_write32(&ctx, COPY + IOA_LENGTH, 1);
    open_error = ADIOERR_ALLOCFAILED;
    CHECK((LONG)m68k_OpenDevice(&ctx, &cpu) == ADIOERR_ALLOCFAILED);
    CHECK((BYTE)mem[COPY + IO_ERROR] == ADIOERR_ALLOCFAILED);
    CHECK(m68k_read16(&ctx, COPY + IOA_ALLOCKEY) == 0x4321);
    CHECK(gil_transitions == 0);

    FreeVec(ctx.ioreqs[0].native);
    FreeVec(shadow_lookup(&ctx, DONE_PORT));

    printf("%u checks, %u failures\n", checks, failures);
    return failures ? EXIT_FAILURE : EXIT_SUCCESS;
}
