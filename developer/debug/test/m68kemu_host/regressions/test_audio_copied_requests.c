/*
 * Copyright (C) 2026, The AROS Development Team. All rights reserved.
 */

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
#define IOERR_UNITBUSY (-6)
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
#define PF_ACTION 3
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
struct __attribute__((__may_alias__)) Node {
    struct Node *ln_Succ, *ln_Pred;
    UBYTE ln_Type;
    BYTE ln_Pri;
    char *ln_Name;
};
struct __attribute__((__may_alias__)) List {
    struct Node *lh_Head, *lh_Tail, *lh_TailPred;
    UBYTE lh_Type, l_pad;
};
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
struct M68KChild;
struct M68KHoldWaiter {
    struct M68KHoldWaiter *next;
    struct Task *task;
};
struct M68KEmuContext {
    UBYTE *mem;
    struct { ULONG depth; } gil;
    APTR emu_task;
    ULONG mem_size, num_libs, num_shadows;
    BOOL trace_calls, trace_end, eng_kept;
    char program_name[32];
    struct M68KIoMap ioreqs[M68KEMU_MAX_IOREQS];
    struct M68KChild *held_children;
    struct M68KHoldWaiter *hold_exiting;
    struct MsgPort *retired_twins;
    UWORD num_port_twins;
    struct M68KPaula *paula;
    struct IORequest *paula_holder;
    struct Message *wb_startup;
    struct { ULONG m68k_addr; UWORD type; APTR native_ptr; } shadow_map[32];
};
struct M68KStructLayout { UWORD shadow_type; };
struct M68KThunkEntry {
    int vector;
    IPTR (*handler)(struct M68KEmuContext *, void *);
};
struct Cpu { ULONG a[2], d[2]; };

static void bug(const char *format, ...) {}
static void m68k_log(struct M68KEmuContext *ctx, const char *format, ...) {}
static void m68k_child_hold_clear(struct M68KEmuContext *ctx, ULONG slot) {}
static void m68k_child_holds_cleanup(struct M68KEmuContext *ctx, BOOL free_mem) {}

static struct Task task;
static struct Device audio;
static struct IOAudio *playing;
static struct IORequest *last_begin;
static ULONG opens, starts, replies, aborts, bad_unlinks;
static ULONG last_period, last_volume, last_cycles, last_length;
static UBYTE last_flags;
static BYTE last_priority;
static bool force_async_allocate;

static void NEWLIST(struct List *list)
{
    list->lh_Head = (struct Node *)&list->lh_Tail;
    list->lh_Tail = NULL;
    list->lh_TailPred = (struct Node *)&list->lh_Head;
}
static BOOL IsListEmpty(const struct List *list)
{
    return list->lh_TailPred == (const struct Node *)list;
}
static void AddTail(struct List *list, struct Node *node)
{
    node->ln_Pred = list->lh_TailPred;
    node->ln_Succ = (struct Node *)&list->lh_Tail;
    if (IsListEmpty(list))
        list->lh_Head = node;
    else
        list->lh_TailPred->ln_Succ = node;
    list->lh_TailPred = node;
}
static void Remove(struct Node *node)
{
    struct Node *succ = node->ln_Succ, *pred = node->ln_Pred;

    if (!succ || !pred)
    {
        bad_unlinks++;
        return;
    }
    /* A sentinel lives in the list header. Touch only its link slot. */
    memcpy((UBYTE *)succ + offsetof(struct Node, ln_Pred), &pred, sizeof(pred));
    memcpy((UBYTE *)pred + offsetof(struct Node, ln_Succ), &succ, sizeof(succ));
    node->ln_Succ = node->ln_Pred = NULL;
}
static struct Node *RemHead(struct List *list)
{
    struct Node *node = list->lh_Head;
    if (IsListEmpty(list)) return NULL;
    Remove(node);
    return node;
}
static struct Message *GetMsg(struct MsgPort *port)
{
    return (struct Message *)RemHead(&port->mp_MsgList);
}
static void ReplyMsg(struct Message *msg)
{
    if (msg->mn_ReplyPort)
    {
        msg->mn_Node.ln_Type = NT_REPLYMSG;
        AddTail(&msg->mn_ReplyPort->mp_MsgList, &msg->mn_Node);
    }
    else
        msg->mn_Node.ln_Type = NT_FREEMSG;
    replies++;
}

static APTR AllocVec(size_t size, ULONG flags) { return calloc(1, size); }
static void FreeVec(APTR ptr) { free(ptr); }
static APTR AllocMem(size_t size, ULONG flags) { return AllocVec(size, flags); }
static void FreeMem(APTR ptr, size_t size) { FreeVec(ptr); }
static struct Task *FindTask(CONST_STRPTR name) { return &task; }
static struct MsgPort *CreateMsgPort(void)
{
    struct MsgPort *port = AllocVec(sizeof(*port), MEMF_CLEAR);
    NEWLIST(&port->mp_MsgList);
    port->mp_SigTask = &task;
    return port;
}
static void DeleteMsgPort(struct MsgPort *port) { free(port); }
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
static ULONG M68KEmu_FindLibBase(struct M68KEmuContext *ctx, CONST_STRPTR name) { return opens ? 0x200 : 0; }
static ULONG M68KEmu_SetupDeviceOrResource(struct M68KEmuContext *ctx, const char *name,
                                           UWORD vectors, const struct M68KThunkEntry *tab,
                                           ULONG count)
{
    (void)ctx; (void)name;
    (void)vectors; (void)tab; (void)count;
    return 0x200;
}
static ULONG m68k_bptr_out(struct M68KEmuContext *ctx, BPTR b) { return b; }
static void m68k_gil_release(struct M68KEmuContext *ctx) {}
static void m68k_gil_release_wait(struct M68KEmuContext *ctx) { m68k_gil_release(ctx); }
static void m68k_gil_obtain(struct M68KEmuContext *ctx) {}
static BOOL m68k_guest_write_guarded(struct M68KEmuContext *ctx, ULONG addr, ULONG size) { return FALSE; }
static void AddTime(struct timeval *d, const struct timeval *s) {}
static void SubTime(struct timeval *d, const struct timeval *s) {}
static LONG CmpTime(const struct timeval *d, const struct timeval *s) { return 0; }
static void GetSysTime(struct timeval *t) { memset(t, 0, sizeof(*t)); }
static ULONG ReadEClock(struct EClockVal *e) { memset(e, 0, sizeof(*e)); return 0; }
static LONG RawKeyConvert(struct InputEvent *event, STRPTR str, LONG len, APTR map) { return 0; }
static void CopyMem(const void *src, void *dest, ULONG n) { memcpy(dest, src, n); }
static void Disable(void) {}
static void Enable(void) {}

static LONG OpenDevice(CONST_STRPTR name, ULONG unit, struct IORequest *io, ULONG flags)
{
    struct IOAudio *ia = (struct IOAudio *)io;
    opens++;
    last_priority = io->io_Message.mn_Node.ln_Pri;
    io->io_Device = &audio;
    if (ia->ioa_Length && ia->ioa_Data)
    {
        io->io_Unit = (struct Unit *)(IPTR)ia->ioa_Data[0];
        ia->ioa_AllocKey = 0x7151 + opens;
    }
    return 0;
}
static void CloseDevice(struct IORequest *io) { opens--; }
static struct IORequest *CheckIO(struct IORequest *io)
{
    return (io->io_Flags & IOF_QUICK) || io->io_Message.mn_Node.ln_Type != NT_MESSAGE ? io : NULL;
}
static ULONG Wait(ULONG mask) { (void)mask; abort(); }
static BYTE WaitIO(struct IORequest *io)
{
    if (io->io_Message.mn_Node.ln_Type == NT_REPLYMSG)
        Remove(&io->io_Message.mn_Node);
    return io->io_Error;
}
static LONG AbortIO(struct IORequest *io)
{
    aborts++;
    io->io_Error = IOERR_ABORTED;
    ReplyMsg(&io->io_Message);
    return 0;
}
static void BeginIO(struct IORequest *io)
{
    struct IOAudio *ia = (struct IOAudio *)io;
    last_flags = io->io_Flags;
    last_priority = io->io_Message.mn_Node.ln_Pri;
    last_begin = io;
    io->io_Error = 0;
    io->io_Message.mn_Node.ln_Type = NT_MESSAGE;
    if (io->io_Command == CMD_WRITE)
    {
        io->io_Flags &= ~IOF_QUICK;
        last_period = ia->ioa_Period;
        last_volume = ia->ioa_Volume;
        last_cycles = ia->ioa_Cycles;
        last_length = ia->ioa_Length;
        starts++;
        if (io->io_Flags & ADIOF_WRITEMESSAGE)
            ReplyMsg(&ia->ioa_WriteMsg);
        return;
    }
    if (io->io_Command == ADCMD_ALLOCATE && force_async_allocate)
    {
        io->io_Unit = NULL;
        io->io_Flags &= ~IOF_QUICK;
        return;
    }
    if (io->io_Command == CMD_READ)
        ia->ioa_Data = (UBYTE *)playing;
    if (!(io->io_Flags & IOF_QUICK))
        ReplyMsg(&io->io_Message);
}
static void SendIO(struct IORequest *io) { io->io_Flags = 0; BeginIO(io); }
static BYTE DoIO(struct IORequest *io) { io->io_Flags = IOF_QUICK; BeginIO(io); return io->io_Error; }


/* Waveform DMA is outside this fixture. Preserve the allocation owner
   when the device bridge and the register decoder are separate. */
static void m68k_paula_attach(struct M68KEmuContext *ctx, struct IORequest *io)
{
    ctx->paula_holder = io;
}

static BOOL m68k_paula_holder(struct M68KEmuContext *ctx, struct IORequest *io)
{
    return ctx->paula_holder == io;
}

static void m68k_paula_free(struct M68KEmuContext *ctx)
{
    ctx->paula_holder = NULL;
}
BOOL m68k_release_copy(struct M68KEmuContext *ctx, struct M68KIoMap *m);
IPTR m68k_AbortIO(struct M68KEmuContext *ctx, void *cpu);
static void Delay(ULONG ticks)
{
    /* The fixture only waits for replies it has already completed. */
    abort();
}

static BOOL m68k_wait_timer(struct M68KEmuContext *ctx, const struct M68KIoMap *m)
{
    (void)ctx;
    (void)m;
    return FALSE;  /* No running CPU in this fixture. */
}

static BOOL m68k_task_removed(struct M68KEmuContext *ctx)
{
    (void)ctx;
    return FALSE;
}

static const BOOL *m68k_task_stop_flag(struct M68KEmuContext *ctx)
{
    (void)ctx;
    return NULL;
}

static void m68k_exec_detach(struct M68KEmuContext *ctx, struct Task *task)
{
    (void)ctx;
    (void)task;
    abort();
}

static BOOL m68k_idcmp_delete(struct M68KEmuContext *ctx, struct MsgPort *port)
{ (void)ctx; (void)port; return FALSE; }
static ULONG idcmp_head(struct M68KEmuContext *ctx, struct MsgPort *port, BOOL take)
{ (void)ctx; (void)port; (void)take; return 0; }
static void idcmp_collected(struct M68KEmuContext *ctx, ULONG mi) { (void)ctx; (void)mi; }

#include "no_console_window.h"
#include "audio_bridge.inc"


#define REQ 0x300
#define COPY 0x380
#define DONE_PORT 0x400
#define START_PORT 0x440
#define REUSED_PORT 0x480
#define COPY_POOL 0x600
#define MASKS 0x500
#define SAMPLE 0x520
#define WRITE_MSG 48
#define MSG_TYPE 8
static unsigned checks, failures;
#define CHECK(test) do { \
    checks++; \
    if (!(test)) { fprintf(stderr, "%d: %s\n", __LINE__, #test); failures++; } \
} while (0)

static void guest_cmd(struct M68KEmuContext *ctx, ULONG req, UWORD cmd, UBYTE flags)
{
    m68k_write16(ctx, req + IO_COMMAND, cmd);
    ctx->mem[req + IO_FLAGS] = flags;
}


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

struct IntuiMessage { struct Message ExecMessage; };
struct NotifyMessage { struct Message nm_ExecMessage; ULONG nm_Class, nm_Code; };
#define NOTIFY_CLASS 0x40000000
#define NOTIFY_CODE 0x1234
#define THUNK_A(n) M68KEmu_GetA(cpu, n)
#define THUNK_D(n) M68KEmu_GetD(cpu, n)

#include "window_flags_fixture.h"

static void fixture_window_flags_in(struct M68KEmuContext *ctx) {}
static ULONG m68k_port_is_68k(struct M68KEmuContext *ctx, ULONG addr) { return 0; }
static ULONG m68k_port_wait(struct M68KEmuContext *ctx, ULONG addr) { return 0; }
static ULONG m68k_port_getmsg(struct M68KEmuContext *ctx, ULONG addr) { return 0; }
static ULONG m68k_wait_sigs(struct M68KEmuContext *ctx, ULONG mask) { return 0; }
static struct Message *WaitPort(struct MsgPort *port)
{
    struct List *list = &port->mp_MsgList;
    return IsListEmpty(list) ? NULL : (struct Message *)list->lh_Head;
}
static ULONG m68k_msg_from_native(struct M68KEmuContext *ctx, struct Message *msg)
{
    return 0;
}
static ULONG m68k_wbstartup_in(struct M68KEmuContext *ctx, struct Message *msg) { return 0; }
static ULONG notifymsg_to_m68k(struct M68KEmuContext *ctx, struct NotifyMessage *msg)
{
    return 0;
}
static ULONG imsg_to_m68k(struct M68KEmuContext *ctx, struct IntuiMessage *msg)
{
    return 0;
}

static const struct M68KStructLayout *shadow_find_layout(CONST_STRPTR name) { return NULL; }
static void shadow_destroy(struct M68KEmuContext *ctx, const struct M68KStructLayout *layout,
                           ULONG addr) {}
static void DeleteIORequest(struct IORequest *io) { FreeVec(io); }
static unsigned heap_frees;
static BOOL copy_storage_in_use;

/* A single guest heap block makes reuse of the freed address deterministic. */
static ULONG M68KEmu_HeapAlloc(struct M68KEmuContext *ctx, ULONG size, ULONG flags)
{
    if (size != IOA_SIZE || copy_storage_in_use)
        return 0;
    copy_storage_in_use = TRUE;
    return COPY;
}

static void M68KEmu_HeapFree(struct M68KEmuContext *ctx, ULONG addr, ULONG size)
{
    heap_frees++;
    if (addr == COPY && size == IOA_SIZE)
        copy_storage_in_use = FALSE;
}
static void imsg_copy_freed(struct M68KEmuContext *ctx, ULONG addr) {}
#include "audio_thunks.inc"

static void send_copy(struct M68KEmuContext *ctx, struct Cpu *cpu)
{
    memcpy(ctx->mem + COPY, ctx->mem + REQ, 68);
    m68k_write16(ctx, COPY + 18, 68);
    m68k_write32(ctx, COPY + IO_REPLYPORT, START_PORT);
    m68k_write32(ctx, COPY + IOA_DATA, SAMPLE);
    m68k_write32(ctx, COPY + IOA_LENGTH, 12);
    ctx->mem[COPY + 9] = (UBYTE)-8;
    guest_cmd(ctx, COPY, CMD_WRITE, IOF_QUICK | ADIOF_PERVOL);
    cpu->a[1] = COPY;
    m68k_SendIO(ctx, cpu);
}

static void copy_control(struct M68KEmuContext *ctx, struct Cpu *cpu, ULONG addr, ULONG port)
{
    memcpy(ctx->mem + addr, ctx->mem + REQ, 68);
    m68k_write32(ctx, addr + IO_REPLYPORT, port);
    guest_cmd(ctx, addr, ADCMD_PERVOL, ADIOF_NOWAIT);
    cpu->a[1] = addr;
    m68k_SendIO(ctx, cpu);
}

static void test_copy_lifecycle(struct M68KEmuContext *ctx, struct Cpu *cpu)
{
    ULONG unread = COPY_POOL;

    copy_control(ctx, cpu, COPY, START_PORT);
    cpu->a[0] = START_PORT;
    CHECK(thunk_exec_GetMsg(ctx, cpu) == COPY);
    copy_control(ctx, cpu, COPY, REUSED_PORT);
    CHECK(thunk_exec_GetMsg(ctx, cpu) == 0);
    cpu->a[0] = REUSED_PORT;
    CHECK(thunk_exec_GetMsg(ctx, cpu) == COPY);

    /* A real new open at a recycled guest address must own its CloseDevice. */
    memset(ctx->mem + COPY, 0, 68);
    m68k_write32(ctx, COPY + IO_REPLYPORT, START_PORT);
    cpu->a[0] = 0x100;
    CHECK(m68k_OpenDevice(ctx, cpu) == 0 && opens == 2);
    m68k_CloseDevice(ctx, cpu);
    CHECK(opens == 1 && io_find(ctx, COPY) == NULL);

    /* Fill the map with collected copies while preserving one unread reply. */
    copy_control(ctx, cpu, unread, START_PORT);
    CHECK(m68k_CheckIO(ctx, cpu) == unread);
    for (ULONG i = 1; i < M68KEMU_MAX_IOREQS + 2; i++)
    {
        ULONG addr = COPY_POOL + 80 * i;

        copy_control(ctx, cpu, addr, REUSED_PORT);
        cpu->a[0] = REUSED_PORT;
        CHECK(thunk_exec_GetMsg(ctx, cpu) == addr);
    }
    cpu->a[0] = START_PORT;
    CHECK(thunk_exec_GetMsg(ctx, cpu) == unread);
}

static void test_owner_reuse(struct M68KEmuContext *ctx, struct Cpu *cpu)
{
    const ULONG other = 0x560;
    struct M68KIoMap *first, *second, *map;
    struct IORequest *native;
    unsigned previous_aborts, previous_starts;

    open_audio(ctx, cpu);
    first = io_find(ctx, REQ);
    cpu->a[1] = other;
    m68k_write32(ctx, other + IO_REPLYPORT, DONE_PORT);
    m68k_write32(ctx, other + IOA_DATA, MASKS + 1);
    m68k_write32(ctx, other + IOA_LENGTH, 1);
    ctx->mem[MASKS + 1] = 2;
    CHECK(m68k_OpenDevice(ctx, cpu) == 0);
    second = io_find(ctx, other);
    CHECK(first && second && m68k_read16(ctx, other + IOA_ALLOCKEY) !=
                             m68k_read16(ctx, REQ + IOA_ALLOCKEY));

    cpu->d[0] = IOA_SIZE;
    CHECK(thunk_exec_AllocMem(ctx, cpu) == COPY);
    copy_control(ctx, cpu, COPY, START_PORT);
    map = io_find(ctx, COPY);
    if (!map)
    {
        CHECK(map != NULL);
        goto close_opens;
    }
    native = map->native;
    CHECK(map->audio_owner == first);

    /* Reusing an address cannot take a request away from its queued reply. */
    memcpy(ctx->mem + COPY, ctx->mem + other, IOA_SIZE);
    m68k_write32(ctx, COPY + IO_REPLYPORT, REUSED_PORT);
    guest_cmd(ctx, COPY, CMD_WRITE, 0);
    CHECK(m68k_DoIO(ctx, cpu) == (IPTR)(LONG)IOERR_NOCMD);
    CHECK(map->audio_owner == first && map->native == native);
    cpu->a[0] = START_PORT;
    CHECK(thunk_exec_GetMsg(ctx, cpu) == COPY);
    CHECK(((struct IOAudio *)native)->ioa_AllocKey == m68k_read16(ctx, REQ + IOA_ALLOCKEY));

    /* A program can free raw IOAudio storage after collecting its reply. */
    cpu->a[1] = COPY;
    thunk_exec_FreeMem(ctx, cpu);
    CHECK(thunk_exec_AllocMem(ctx, cpu) == COPY);
    memcpy(ctx->mem + COPY, ctx->mem + other, IOA_SIZE);
    m68k_write32(ctx, COPY + IO_REPLYPORT, REUSED_PORT);
    m68k_write32(ctx, COPY + IOA_DATA, SAMPLE);
    m68k_write32(ctx, COPY + IOA_LENGTH, 12);
    guest_cmd(ctx, COPY, CMD_WRITE, 0);
    previous_starts = starts;
    m68k_SendIO(ctx, cpu);
    CHECK(starts == previous_starts + 1 && last_begin == native);
    CHECK(((struct IOAudio *)native)->ioa_AllocKey == m68k_read16(ctx, other + IOA_ALLOCKEY));
    CHECK(!CheckIO(native));

close_opens:
    previous_aborts = aborts;
    cpu->a[1] = REQ;
    m68k_CloseDevice(ctx, cpu);
    CHECK(opens == 1 && aborts == previous_aborts);
    CHECK(io_find(ctx, REQ) == NULL && io_find(ctx, other) == second);
    map = io_find(ctx, COPY);
    CHECK(map && !CheckIO(map->native));
    cpu->a[1] = COPY;
    cpu->a[0] = START_PORT;
    CHECK(thunk_exec_GetMsg(ctx, cpu) == 0);
    cpu->a[0] = REUSED_PORT;
    CHECK(thunk_exec_GetMsg(ctx, cpu) == 0);
    if (map && !CheckIO(map->native))
        ReplyMsg(&map->native->io_Message);
    CHECK(m68k_CheckIO(ctx, cpu) == COPY);
    CHECK(thunk_exec_GetMsg(ctx, cpu) == COPY);
    CHECK(ctx->mem[COPY + IO_ERROR] == 0);
    CHECK(thunk_exec_GetMsg(ctx, cpu) == 0);
    cpu->a[1] = other;
    m68k_CloseDevice(ctx, cpu);
    CHECK(opens == 0 && io_find(ctx, COPY) == NULL);
    CHECK(bad_unlinks == 0);
    cpu->a[1] = COPY;
    thunk_exec_FreeMem(ctx, cpu);
    FreeVec(shadow_lookup(ctx, DONE_PORT));
    FreeVec(shadow_lookup(ctx, START_PORT));
    FreeVec(shadow_lookup(ctx, REUSED_PORT));
}

static void test_copied_requests(void)
{
    UBYTE mem[4096] = { 0 };
    struct M68KEmuContext ctx = { .mem = mem, .mem_size = sizeof(mem) };
    struct Cpu cpu = { 0 };
    struct IORequest *copy;

    open_audio(&ctx, &cpu);
    m68k_write16(&ctx, REQ + IOA_ALLOCKEY, 0x7152);
    send_copy(&ctx, &cpu);
    CHECK(starts == 1);
    CHECK(last_flags == 0);
    CHECK(last_priority == -8);
    CHECK(mem[COPY + IO_FLAGS] == 0);
    copy = last_begin;
    if (copy)
    {
        CHECK(copy != ctx.ioreqs[0].native);
        CHECK(copy->io_Device == ctx.ioreqs[0].native->io_Device);
        CHECK(copy->io_Message.mn_ReplyPort == shadow_lookup(&ctx, START_PORT));
        CHECK(((struct IOAudio *)copy)->ioa_AllocKey == 0x7152);
        cpu.a[0] = COPY;
        thunk_exec_DeleteIORequest_m(&ctx, &cpu);
        CHECK(heap_frees == 0);

        AbortIO(copy);
        CHECK(m68k_CheckIO(&ctx, &cpu) == COPY);
        cpu.a[0] = START_PORT;
        CHECK(thunk_exec_GetMsg(&ctx, &cpu) == COPY);
        CHECK((LONG)m68k_WaitIO(&ctx, &cpu) == IOERR_ABORTED);
        CHECK(bad_unlinks == 0);

        cpu.a[0] = COPY;
        thunk_exec_DeleteIORequest_m(&ctx, &cpu);
        CHECK(heap_frees == 1 && io_find(&ctx, COPY) == NULL);
    }

    guest_cmd(&ctx, REQ, ADCMD_PERVOL, ADIOF_PERVOL);
    cpu.a[1] = REQ;
    CHECK(m68k_DoIO(&ctx, &cpu) == 0);
    CHECK(last_flags == IOF_QUICK);

    test_copy_lifecycle(&ctx, &cpu);

    starts = 0;
    send_copy(&ctx, &cpu);
    CHECK(starts == 1);
    cpu.a[1] = REQ;
    m68k_CloseDevice(&ctx, &cpu);
    CHECK(opens == 0 && io_find(&ctx, COPY) == NULL);
    CHECK(bad_unlinks == 0);
    FreeVec(shadow_lookup(&ctx, DONE_PORT));
    FreeVec(shadow_lookup(&ctx, START_PORT));
    FreeVec(shadow_lookup(&ctx, REUSED_PORT));
}

int main(void)
{
    UBYTE mem[4096] = { 0 };
    struct M68KEmuContext ctx = { .mem = mem, .mem_size = sizeof(mem) };
    struct Cpu cpu = { 0 };

#ifndef FIXTURE_TEST_AUDIO_OWNER_REUSE
    test_copied_requests();
#endif
    test_owner_reuse(&ctx, &cpu);
    printf("%u checks, %u failures\n", checks, failures);
    return failures ? EXIT_FAILURE : EXIT_SUCCESS;
}
