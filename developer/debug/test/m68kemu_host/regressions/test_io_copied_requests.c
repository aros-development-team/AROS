/*
 * Copyright (C) 2026, The AROS Development Team. All rights reserved.
 */

/* A program opens a device with one request, copies it byte for byte into
   another and submits the copy. The production device bridge runs against
   native Exec calls and devices modelled here: Exec DoIO and SendIO set the
   flags and message type and call the device's BeginIO, a device completes
   quickly or keeps the request until the test completes or aborts it, and
   WaitIO removes the reply from its port. Every native allocation is
   recorded, so a double free or a leak is seen. */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* POSIX, and glibc hides it in strict C99 mode. */
size_t strnlen(const char *s, size_t maxlen);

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
#define M68KEMU_MAX_OWNED_PORTS 4
#define MEMF_PUBLIC 1
#define MEMF_CLEAR 2
#define IOF_QUICK 1
#define IOERR_OPENFAIL (-1)
#define IOERR_ABORTED (-2)
#define IOERR_NOCMD (-3)
#define IOERR_BADLENGTH (-4)
#define IOERR_BADADDRESS (-5)
#define IOERR_UNITBUSY (-6)
#define TR_ADDREQUEST (CMD_NONSTD + 0)
#define TR_GETSYSTIME (CMD_NONSTD + 1)
#define IND_ADDHANDLER (CMD_NONSTD + 0)
#define IND_REMHANDLER (CMD_NONSTD + 1)
#define IND_WRITEEVENT (CMD_NONSTD + 2)
#define UNIT_MICROHZ 0
#define UNIT_VBLANK 1
#define ADCMD_FREE 9
#define ADCMD_ALLOCATE 32
#define ADIOF_WRITEMESSAGE 128
#define NT_MSGPORT 4
#define NT_MESSAGE 5
#define NT_FREEMSG 6
#define NT_REPLYMSG 7
#define PF_ACTION 3
#define PA_SIGNAL 0
#define PA_IGNORE 2
#define D(log)
#define timeval FixtureTimeVal

#define M68K_LIB_VERSION 20
#define M68K_LIB_REVISION 22
struct Device { struct { UWORD lib_Version, lib_Revision; } dd_Library; };
struct Unit { int unused; };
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
struct IOStdReq {
    struct Message io_Message;
    struct Device *io_Device;
    struct Unit *io_Unit;
    UWORD io_Command;
    UBYTE io_Flags;
    BYTE io_Error;
    ULONG io_Actual, io_Length;
    APTR io_Data;
    ULONG io_Offset;
};
struct IOAudio {
    struct IORequest ioa_Request;
    WORD ioa_AllocKey;
    UBYTE *ioa_Data;
    ULONG ioa_Length;
    UWORD ioa_Period, ioa_Volume, ioa_Cycles;
    struct Message ioa_WriteMsg;
};
struct timeval { ULONG tv_secs, tv_micro; };
struct timerequest { struct IORequest tr_node; struct timeval tr_time; };
struct EClockVal { ULONG ev_hi, ev_lo; };
struct InputEvent {
    struct InputEvent *ie_NextEvent;
    BYTE ie_Class, ie_SubClass;
    UWORD ie_Code, ie_Qualifier;
    union { ULONG xy; } ie_position;
    WORD ie_X, ie_Y;
    struct timeval ie_TimeStamp;
};

#include "io_copy_map.inc"
struct M68KChild;
struct M68KHoldWaiter {
    struct M68KHoldWaiter *next;
    struct Task *task;
};
struct M68KEmuContext {
    UBYTE *mem;
    ULONG mem_size;
    struct { ULONG depth; } gil;
    BOOL eng_kept, trace_calls, trace_end;
    char program_name[32];
    struct M68KIoMap ioreqs[M68KEMU_MAX_IOREQS];
    struct M68KChild *held_children;
    struct M68KHoldWaiter *hold_exiting;
    struct MsgPort *retired_twins;
    UWORD num_port_twins;
    struct IORequest *paula_holder;
    struct MsgPort *owned_ports[M68KEMU_MAX_OWNED_PORTS];
    UWORD num_owned_ports;
    ULONG pubports[4];
    ULONG num_shadows;
    struct { ULONG m68k_addr; UWORD type; APTR native_ptr; } shadow_map[32];
};
struct M68KThunkEntry {
    int vector;
    IPTR (*handler)(struct M68KEmuContext *, void *);
};
struct Cpu { ULONG a[2], d[2]; };

static unsigned checks, failures;
#define CHECK(test, what) do { \
    checks++; \
    if (!(test)) { printf("FAIL line %d: %s\n", __LINE__, what); failures++; } \
} while (0)

/* ---- native allocations ---- */

enum { LEDGER = 128 };
static void *live[LEDGER];
static unsigned live_count, bad_frees, fail_allocation;

static APTR AllocVec(size_t size, ULONG flags)
{
    if (fail_allocation && !--fail_allocation)
        return NULL;
    void *p = calloc(1, size);

    if (!p || live_count == LEDGER)
        abort();
    live[live_count++] = p;
    return p;
}

static void FreeVec(APTR p)
{
    if (!p)
        return;
    for (unsigned i = 0; i < live_count; i++)
        if (live[i] == p)
        {
            live[i] = live[--live_count];
            free(p);
            return;
        }
    bad_frees++;
}

static BOOL is_live(const void *p)
{
    for (unsigned i = 0; i < live_count; i++)
        if (live[i] == p)
            return TRUE;
    return FALSE;
}

/* ---- Exec lists, messages and the program's memory ---- */

static struct Task task;
static struct Task *current_task = &task;
static unsigned bad_unlinks, delays;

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
static struct Message *GetMsg(struct MsgPort *port)
{
    struct Node *node = port->mp_MsgList.lh_Head;

    if (IsListEmpty(&port->mp_MsgList))
        return NULL;
    Remove(node);
    return (struct Message *)node;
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
}
static struct Task *FindTask(CONST_STRPTR name) { return current_task; }
static struct MsgPort *CreateMsgPort(void)
{
    struct MsgPort *port = AllocVec(sizeof(*port), MEMF_CLEAR);
    NEWLIST(&port->mp_MsgList);
    port->mp_SigTask = &task;
    return port;
}
static void Disable(void) {}
static void Enable(void) {}
/* A peer task can run while the bridge sleeps without the program lock. */
static void (*delay_hook)(void);
static void Delay(ULONG ticks)
{
    delays += ticks;
    if (delay_hook)
        delay_hook();
}
static void CopyMem(const void *src, void *dest, ULONG n) { memcpy(dest, src, n); }

static BOOL m68k_in_mem(const struct M68KEmuContext *ctx, ULONG addr, ULONG len)
{
    return addr && addr < ctx->mem_size && len <= ctx->mem_size - addr;
}
static void *m68k_to_host(const struct M68KEmuContext *ctx, ULONG addr)
{
    return m68k_in_mem(ctx, addr, 1) ? ctx->mem + addr : NULL;
}
static ULONG m68k_read32(const struct M68KEmuContext *ctx, ULONG addr)
{
    const UBYTE *p = ctx->mem + addr;
    return ((ULONG)p[0] << 24) | ((ULONG)p[1] << 16) | ((ULONG)p[2] << 8) | p[3];
}
static UWORD m68k_read16(const struct M68KEmuContext *ctx, ULONG addr)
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
static BOOL m68k_guest_write_guarded(const struct M68KEmuContext *ctx, ULONG addr, ULONG size) { return FALSE; }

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

/* ---- the rest of the library, as far as the device paths reach it ---- */

static void bug(const char *format, ...) {}
static unsigned busy_delete_logs;
static void m68k_log(const struct M68KEmuContext *ctx, const char *format, ...)
{
    if (strstr(format, "DeleteIORequest") && strstr(format, "request is in use"))
        busy_delete_logs++;
}
static void m68k_child_hold_clear(const struct M68KEmuContext *ctx, ULONG slot) {}
static void m68k_child_holds_cleanup(const struct M68KEmuContext *ctx, BOOL free_mem) {}
static ULONG M68KEmu_GetA(void *cpu, int reg) { return ((struct Cpu *)cpu)->a[reg]; }
static ULONG M68KEmu_GetD(void *cpu, int reg) { return ((struct Cpu *)cpu)->d[reg]; }
static BOOL lock_held;    /* the program lock, whichever task has it */
static void m68k_gil_release(const struct M68KEmuContext *ctx) { lock_held = FALSE; }
static void m68k_gil_release_wait(const struct M68KEmuContext *ctx) { lock_held = FALSE; }
static void (*obtain_hook)(void);
static void m68k_gil_obtain(const struct M68KEmuContext *ctx)
{
    void (*hook)(void) = obtain_hook;

    obtain_hook = NULL;
    if (hook)
        hook();
    lock_held = TRUE;
}
/* The caller sleeps on its reply port while a peer runs. */
static void (*wait_hook)(void);
static ULONG Wait(ULONG mask)
{
    void (*hook)(void) = wait_hook;

    if (!hook || lock_held)
        abort();
    wait_hook = NULL;
    hook();
    return mask;
}
static BOOL task_stopped;
static BOOL m68k_task_removed(const struct M68KEmuContext *ctx) { return task_stopped; }
static const BOOL *m68k_task_stop_flag(const struct M68KEmuContext *ctx)
{
    return task_stopped ? &task_stopped : NULL;
}
static void m68k_exec_detach(const struct M68KEmuContext *ctx, const struct Task *t) { abort(); }
/* No running CPU: a timer wait takes the native path. */
static BOOL m68k_wait_timer(const struct M68KEmuContext *ctx, const struct M68KIoMap *m) { return FALSE; }
static void m68k_paula_attach(const struct M68KEmuContext *ctx, const struct IORequest *io) { abort(); }
static BOOL m68k_paula_holder(const struct M68KEmuContext *ctx, const struct IORequest *io) { return FALSE; }
static void m68k_paula_free(const struct M68KEmuContext *ctx) {}
static void AddTime(const struct timeval *d, const struct timeval *s) {}
static void SubTime(const struct timeval *d, const struct timeval *s) {}
static LONG CmpTime(const struct timeval *d, const struct timeval *s) { return 0; }
static void GetSysTime(struct timeval *t) { memset(t, 0, sizeof(*t)); }
static ULONG ReadEClock(struct EClockVal *e) { memset(e, 0, sizeof(*e)); return 0; }
static LONG RawKeyConvert(const struct InputEvent *event, STRPTR str, LONG len, APTR map) { return 0; }

/* Handler installation is outside this fixture: count removals by open. */
static unsigned handler_removals;
static void input_remove_handlers(struct M68KEmuContext *ctx, struct M68KIoMap *m, struct Task *t)
{
    handler_removals++;
}
static void input_handler_complete(struct M68KEmuContext *ctx, struct M68KIoMap *m, UBYTE flags)
{
    abort();
}

/* ---- the native devices ---- */

enum { TIMER, KEYBOARD, CONSOLE, INPUT, TRACKDISK, CLIPBOARD, AUDIO, DEVICES };
static const char *const device_names[DEVICES] = {
    "timer.device", "keyboard.device", "console.device", "input.device",
    "trackdisk.device", "clipboard.device", "audio.device"
};
static const ULONG device_bases[DEVICES] = { 0x200, 0x240, 0x280, 0x2c0, 0x300, 0x340, 0x380 };
static const ULONG device_actual[DEVICES] = { 0, 7, 9, 0, 13, 0 };
static struct Device devices[DEVICES];
static struct Unit units[DEVICES];
static BOOL set_up[DEVICES];
static unsigned opens[DEVICES], closes[DEVICES], begins, aborts;
static unsigned closed_in_flight, freed_io_calls, bad_waits;
static struct IORequest *last_begin;
static BOOL ignore_abort, reads_wait;
static struct IORequest *in_flight[8];

#define SYS_SECS 0x5f3759dfu
#define SYS_MICRO 271828u

static int device_of(const struct IORequest *io)
{
    for (int i = 0; i < DEVICES; i++)
        if (io->io_Device == &devices[i])
            return i;
    return -1;
}

static int device_named(CONST_STRPTR name)
{
    for (int i = 0; i < DEVICES; i++)
        if (!strcmp(name, device_names[i]))
            return i;
    return -1;
}

static ULONG M68KEmu_FindLibBase(const struct M68KEmuContext *ctx, CONST_STRPTR name)
{
    int i = device_named(name);
    return i >= 0 && set_up[i] ? device_bases[i] : 0;
}
static ULONG M68KEmu_SetupDeviceOrResource(struct M68KEmuContext *ctx, const char *name,
                                           UWORD vectors, const struct M68KThunkEntry *tab,
                                           ULONG count)
{
    int i = device_named(name);

    if (i < 0)
        return 0;
    set_up[i] = TRUE;
    return device_bases[i];
}
/* A unit is a native pointer. The program sees a 32-bit value for it,
   or zero when the handle table is full. */
static BOOL no_handles;
static ULONG m68k_bptr_out(const struct M68KEmuContext *ctx, BPTR b)
{
    for (int i = 0; i < DEVICES; i++)
        if (!no_handles && b == (BPTR)&units[i])
            return 0x7000 + 0x10 * i;
    return no_handles ? 0 : (ULONG)b;
}

static LONG OpenDevice(CONST_STRPTR name, ULONG unit, struct IORequest *io, ULONG flags)
{
    int i = device_named(name);

    if (i < 0 || (i != TIMER && unit && !(i == CONSOLE && unit == (ULONG)-1)) ||
        (i == CLIPBOARD && io->io_Message.mn_Length < sizeof(struct IOClipReq)))
        return IOERR_OPENFAIL;
    io->io_Device = &devices[i];
    /* timer.device keeps the unit number; UNIT_MICROHZ is NULL. */
    io->io_Unit = i == TIMER || i == AUDIO ? (struct Unit *)(IPTR)unit : &units[i];
    if (i == CONSOLE && unit == (ULONG)-1)
        io->io_Unit = (struct Unit *)(intptr_t)-1;
    opens[i]++;
    return 0;
}

static struct IORequest *CheckIO(struct IORequest *io)
{
    return (io->io_Flags & IOF_QUICK) || io->io_Message.mn_Node.ln_Type != NT_MESSAGE ? io : NULL;
}

static BOOL take_in_flight(const struct IORequest *io)
{
    for (unsigned i = 0; i < sizeof(in_flight) / sizeof(in_flight[0]); i++)
        if (in_flight[i] == io)
        {
            in_flight[i] = NULL;
            return TRUE;
        }
    return FALSE;
}

static void CloseDevice(struct IORequest *io)
{
    if (!is_live(io))
        freed_io_calls++;
    if (!CheckIO(io) || take_in_flight(io))
        closed_in_flight++;
    closes[device_of(io)]++;
}

/* The device finishes a request it kept. */
static void complete(struct IORequest *io, BYTE error)
{
    if (!take_in_flight(io))
        abort();
    io->io_Error = error;
    ReplyMsg(&io->io_Message);
}

/* One clipboard unit. Separate counters expose a stale write ID on read. */
static struct {
    char bytes[32];
    ULONG size;
    LONG write_id, read_id, input_id;
    struct Task *owner;
    int unit_locks;
    BOOL writing, updated;
} clipboard;

static BOOL clipboard_obtain(void)
{
    struct Task *caller = FindTask(NULL);

    /* Give the owner a turn to finish while another task waits. */
    if (clipboard.owner && clipboard.owner != caller)
    {
        CHECK(!lock_held, "the device waits for the unit without the program lock");
        Delay(1);
        CHECK(!clipboard.owner, "the owner released the unit before the waiter ran");
        if (clipboard.owner)
            return FALSE;
    }
    clipboard.owner = caller;
    clipboard.unit_locks++;
    return TRUE;
}

static void clipboard_release(void)
{
    CHECK(clipboard.owner == FindTask(NULL), "only the owning task releases the unit");
    clipboard.unit_locks--;
    CHECK(clipboard.unit_locks >= 0, "clipboard release without an obtain");
    if (!clipboard.unit_locks)
        clipboard.owner = NULL;
}

static void clipboard_command(struct IOClipReq *clip)
{
    ULONG offset = clip->io_Offset;

    if (clip->io_Command == CMD_WRITE || (clip->io_Command == CMD_READ && !clip->io_ClipID))
        if (!clipboard_obtain())
            return;
    clipboard.input_id = clip->io_ClipID;
    switch (clip->io_Command)
    {
    case CMD_WRITE:
        if (!clip->io_ClipID)
        {
            clip->io_ClipID = ++clipboard.write_id;
            clipboard.size = 0;
            clipboard.updated = FALSE;
            /* RAM: refuses MODE_NEWFILE while the file is still open. */
            clipboard.writing = clipboard.unit_locks == 1;
        }
        else
        {
            clipboard_release();
            if (clip->io_ClipID != clipboard.write_id)
            {
                clip->io_Error = IOERR_ABORTED;
                clip->io_Actual = 0;
                break;
            }
        }
        if (!clipboard.writing || !clip->io_Data || offset > sizeof(clipboard.bytes) ||
            clip->io_Length > sizeof(clipboard.bytes) - offset)
        {
            clipboard.writing = FALSE;
            clipboard_release();
            clip->io_ClipID = -1;
            clip->io_Error = IOERR_ABORTED;
            clip->io_Actual = 0;
            break;
        }
        memcpy(clipboard.bytes + offset, clip->io_Data, clip->io_Length);
        clip->io_Actual = clip->io_Length;
        clip->io_Offset += clip->io_Actual;
        if (clip->io_Offset > clipboard.size)
            clipboard.size = clip->io_Offset;
        break;
    case CMD_UPDATE:
        if (clipboard.write_id && clip->io_ClipID == clipboard.write_id)
        {
            clipboard.writing = FALSE;
            clipboard_release();
            clipboard.updated = TRUE;
        }
        else
        {
            clip->io_Error = IOERR_ABORTED;
            clip->io_Actual = 0;
        }
        clip->io_ClipID = -1;
        break;
    case CMD_READ:
        clip->io_Actual = 0;
        if (!clip->io_ClipID)
            clip->io_ClipID = ++clipboard.read_id;
        else if (clip->io_ClipID != clipboard.read_id)
            break;
        if (clipboard.updated && offset < clipboard.size)
        {
            clip->io_Actual = clipboard.size - offset;
            if (clip->io_Actual > clip->io_Length)
                clip->io_Actual = clip->io_Length;
            if (clip->io_Data)
                memcpy(clip->io_Data, clipboard.bytes + offset, clip->io_Actual);
            clip->io_Offset += clip->io_Actual;
        }
        if (!clip->io_Actual)
        {
            clipboard_release();
            clip->io_ClipID = -1;
        }
        break;
    case CBD_CURRENTREADID:
    case CBD_CURRENTWRITEID:
        clip->io_ClipID = clipboard.write_id;
        break;
    default:
        clip->io_Error = IOERR_NOCMD;
    }
}

/* keyboard.device rejects CMD_READ. */
static UWORD read_command(int dev)
{
    return dev == KEYBOARD ? KBD_READEVENT : CMD_READ;
}

static struct timeval key_threshold, key_period;

static void BeginIO(struct IORequest *io)
{
    int dev = device_of(io);

    if (!is_live(io))
        freed_io_calls++;
    begins++;
    last_begin = io;
    /* The input.device commands used here leave the error alone. */
    if (dev != INPUT)
        io->io_Error = 0;
    /* The type is set before the request is linked. An abort in between
       would remove a node that is on no list. */
    if (dev == CONSOLE && io->io_Command == CMD_READ)
        CHECK(lock_held, "no peer can abort a console read before it is queued");
    if ((dev == TIMER && io->io_Command == TR_ADDREQUEST) ||
        (dev != TIMER && io->io_Command == read_command(dev) && reads_wait))
    {
        for (unsigned i = 0; i < sizeof(in_flight) / sizeof(in_flight[0]); i++)
            if (!in_flight[i])
            {
                in_flight[i] = io;
                io->io_Flags &= ~IOF_QUICK;
                io->io_Message.mn_Node.ln_Type = NT_MESSAGE;
                return;
            }
        abort();
    }
    if (dev == TIMER && io->io_Command == TR_GETSYSTIME)
    {
        ((struct timerequest *)io)->tr_time.tv_secs = SYS_SECS;
        ((struct timerequest *)io)->tr_time.tv_micro = SYS_MICRO;
    }
    else if (dev == TIMER)
        io->io_Error = IOERR_NOCMD;
    else if (dev == CLIPBOARD)
        clipboard_command((struct IOClipReq *)io);
    else if (dev == INPUT)
    {
        /* These replies change neither the error nor the count. */
        if (io->io_Command == IND_SETTHRESH)
            key_threshold = ((struct timerequest *)io)->tr_time;
        else if (io->io_Command == IND_SETPERIOD)
            key_period = ((struct timerequest *)io)->tr_time;
    }
    else if (dev == KEYBOARD && io->io_Command != KBD_READEVENT)
        io->io_Error = IOERR_NOCMD;
    else
        ((struct IOStdReq *)io)->io_Actual = io->io_Command == read_command(dev) ? device_actual[dev] : 0;
    if (!(io->io_Flags & IOF_QUICK))
        ReplyMsg(&io->io_Message);
}

static LONG AbortIO(struct IORequest *io)
{
    aborts++;
    if (!is_live(io))
        freed_io_calls++;
    if (!ignore_abort && CheckIO(io) == NULL)
        complete(io, IOERR_ABORTED);
    return 0;
}

/* Exec WaitIO: a request still with the device would block here. */
static BYTE WaitIO(struct IORequest *io)
{
    if (!CheckIO(io))
    {
        bad_waits++;
        return io->io_Error;
    }
    if (io->io_Message.mn_Node.ln_Type == NT_REPLYMSG)
        Remove(&io->io_Message.mn_Node);
    return io->io_Error;
}

static void SendIO(struct IORequest *io)
{
    io->io_Flags = 0;
    io->io_Message.mn_Node.ln_Type = 0;
    BeginIO(io);
}

static BYTE DoIO(struct IORequest *io)
{
    io->io_Flags = IOF_QUICK;
    io->io_Message.mn_Node.ln_Type = 0;
    BeginIO(io);
    if (!(io->io_Flags & IOF_QUICK))
        WaitIO(io);
    return io->io_Error;
}

/* Declared in m68kemu_intern.h. */
BOOL m68k_release_copy(struct M68KEmuContext *ctx, struct M68KIoMap *m);

static BOOL m68k_idcmp_delete(struct M68KEmuContext *ctx, struct MsgPort *port)
{ (void)ctx; (void)port; return FALSE; }

#include "io_copy_bridge.inc"

/* ---- the program ---- */

#define NAMES 0x100
#define PORT 0x400
#define PORT2 0x440
#define REQ 0x500
#define REQ2 0x560
#define REQ3 0x5c0
#define COPY 0x620
#define COPY2 0x680
#define BUFFER 0xc00
#define POOL 0x1000
#define TR_SIZE 40
#define STD_SIZE 48
#define CLIP_ID 48
#define CLIP_SIZE 52
#define MSG_TYPE 8
#define MSG_LENGTH 18

static UBYTE memory[0x2000];

/* Program heap and layout doubles. Recycle the same port handle. */
#define THUNK_A(n) M68KEmu_GetA(cpu, n)
#define THUNK_D(n) M68KEmu_GetD(cpu, n)
#define THUNK_PTR(n) shadow_lookup(ctx, THUNK_A(n))
static BOOL m68k_write_allowed(const struct M68KEmuContext *ctx, ULONG addr)
{
    return m68k_in_mem(ctx, addr, 4);
}
struct M68KStructLayout { UWORD shadow_type, m68k_size; };
static unsigned request_frees;
/* The fixture frees adjacent program blocks in reverse allocation order.
   As in the bridge heap, each size word includes the eight-byte header. */
#define HEAP_HEADER 8
static ULONG heap_next;
static ULONG M68KEmu_HeapAlloc(struct M68KEmuContext *ctx, ULONG size, ULONG flags)
{
    ULONG block = HEAP_HEADER + ((size + 7) & ~7U);
    ULONG addr = heap_next + HEAP_HEADER;
    if (!m68k_in_mem(ctx, heap_next, block))
        return 0;
    m68k_write32(ctx, heap_next, block);
    heap_next += block;
    if (flags & MEMF_CLEAR)
        memset(ctx->mem + addr, 0, size);
    return addr;
}
static void M68KEmu_HeapFree(const struct M68KEmuContext *ctx, ULONG addr, ULONG size)
{
    if (addr == PORT)
    {
        CHECK(size == 34, "free the owned port shadow");
        return;
    }
    ULONG header = addr - HEAP_HEADER;
    CHECK(addr >= COPY && addr + ((size + 7) & ~7U) == heap_next &&
          m68k_read32(ctx, header) == heap_next - header, "free a block with its size intact");
    heap_next = header;
    if (addr == COPY && (size == TR_SIZE || size == STD_SIZE))
        request_frees++;
}
static const struct M68KStructLayout *shadow_find_layout(const char *name)
{
    static const struct M68KStructLayout port = {193, 34};
    return !strcmp(name, "MsgPort") ? &port : NULL;
}
static ULONG shadow_create(struct M68KEmuContext *ctx, const struct M68KStructLayout *layout, APTR p)
{
    return shadow_register(ctx, PORT, p, layout->shadow_type);
}
static void shadow_destroy(const struct M68KEmuContext *ctx, const struct M68KStructLayout *layout, ULONG addr)
{
    abort();
}
static BOOL msgport_is_embedded_proc_port(const struct M68KEmuContext *ctx, ULONG addr)
{
    return FALSE;
}
static void DeleteMsgPort(struct MsgPort *port)
{
    CHECK(IsListEmpty(&port->mp_MsgList), "delete only after removing device replies");
    FreeVec(port);
}
static void DeleteIORequest(APTR p) { abort(); }
#include "io_copy_lifecycle.inc"

static void reset(struct M68KEmuContext *ctx, struct Cpu *cpu)
{
    memset(memory, 0, sizeof(memory));
    memset(ctx, 0, sizeof(*ctx));
    memset(cpu, 0, sizeof(*cpu));
    ctx->mem = memory;
    ctx->mem_size = sizeof(memory);
    heap_next = COPY - HEAP_HEADER;
    ctx->gil.depth = 1;
    memset(set_up, 0, sizeof(set_up));
    memset(opens, 0, sizeof(opens));
    memset(closes, 0, sizeof(closes));
    memset(in_flight, 0, sizeof(in_flight));
    memset(&clipboard, 0, sizeof(clipboard));
    clipboard.read_id = 0x12340000;
    current_task = &task;
    task_stopped = FALSE;
    lock_held = TRUE;
    begins = aborts = delays = handler_removals = 0;
    delay_hook = NULL;
    fail_allocation = request_frees = 0;
    ignore_abort = reads_wait = FALSE;
    last_begin = NULL;
    for (int i = 0; i < DEVICES; i++)
        memcpy(memory + NAMES + 0x20 * i, device_names[i], strnlen(device_names[i], 0x1f) + 1);
    /* Two ports in program memory, each with a signal bit. */
    memory[PORT + 15] = 16;
    memory[PORT2 + 15] = 17;
}

/* Everything native is freed except the twins of the program's ports. */
static void finish_with_owner(struct M68KEmuContext *ctx, const char *what, const struct Task *owner)
{
    unsigned twins = 0;

    for (ULONG i = 0; i < ctx->num_shadows; i++)
        if (is_live(ctx->shadow_map[i].native_ptr))
            twins++;
    CHECK(live_count == twins, what);
    CHECK(clipboard.owner == owner && clipboard.unit_locks == (owner ? 1 : 0),
          "clipboard lock owner and depth at close");
    CHECK(bad_frees == 0 && freed_io_calls == 0 && closed_in_flight == 0 &&
          bad_waits == 0 && bad_unlinks == 0, "nothing is freed twice or used after free");
    for (ULONG i = 0; i < ctx->num_shadows; i++)
        FreeVec(ctx->shadow_map[i].native_ptr);
    ctx->num_shadows = 0;
}

static void finish(struct M68KEmuContext *ctx, const char *what)
{
    finish_with_owner(ctx, what, NULL);
}

static LONG open_device(struct M68KEmuContext *ctx, struct Cpu *cpu, int dev, ULONG addr,
                        ULONG unit, ULONG port)
{
    m68k_write32(ctx, addr + IO_REPLYPORT, port);
    cpu->a[0] = NAMES + 0x20 * dev;
    cpu->a[1] = addr;
    cpu->d[0] = unit;
    cpu->d[1] = 0;
    return (LONG)m68k_OpenDevice(ctx, cpu);
}

static void command(struct M68KEmuContext *ctx, ULONG addr, UWORD cmd)
{
    m68k_write16(ctx, addr + IO_COMMAND, cmd);
    ctx->mem[addr + IO_FLAGS] = 0;
}

static LONG do_io(struct M68KEmuContext *ctx, struct Cpu *cpu, ULONG addr)
{
    cpu->a[1] = addr;
    return (LONG)m68k_DoIO(ctx, cpu);
}

static void send_io(struct M68KEmuContext *ctx, struct Cpu *cpu, ULONG addr)
{
    cpu->a[1] = addr;
    m68k_SendIO(ctx, cpu);
}

static LONG wait_io(struct M68KEmuContext *ctx, struct Cpu *cpu, ULONG addr)
{
    cpu->a[1] = addr;
    return (LONG)m68k_WaitIO(ctx, cpu);
}

static IPTR check_io(struct M68KEmuContext *ctx, struct Cpu *cpu, ULONG addr)
{
    cpu->a[1] = addr;
    return m68k_CheckIO(ctx, cpu);
}

static void close_device(struct M68KEmuContext *ctx, struct Cpu *cpu, ULONG addr)
{
    cpu->a[1] = addr;
    m68k_CloseDevice(ctx, cpu);
}

static void copy_request(struct M68KEmuContext *ctx, ULONG to, ULONG from, ULONG size)
{
    memcpy(ctx->mem + to, ctx->mem + from, size);
}

static void test_delete_copy(void)
{
    struct M68KEmuContext ctx;
    struct Cpu cpu;
    reset(&ctx, &cpu);
    cpu.a[0] = PORT;
    cpu.d[0] = TR_SIZE;
    CHECK(thunk_exec_CreateIORequest_m(&ctx, &cpu) == COPY, "allocate a program request");
    m68k_write16(&ctx, REQ + 18, TR_SIZE);
    CHECK(!open_device(&ctx, &cpu, TIMER, REQ, UNIT_VBLANK, PORT), "open for copy deletion");
    copy_request(&ctx, COPY, REQ, TR_SIZE);
    command(&ctx, COPY, TR_ADDREQUEST);
    send_io(&ctx, &cpu, COPY);
    struct IORequest *io = last_begin;
    struct MsgPort *port = shadow_lookup(&ctx, PORT);
    cpu.a[0] = COPY;
    thunk_exec_DeleteIORequest_m(&ctx, &cpu);
    CHECK(busy_delete_logs == 1 && !request_frees && io_find(&ctx, COPY) && is_live(io) && !aborts,
          "deletion leaves in-flight work alone");
    complete(io, 0);
    thunk_exec_DeleteIORequest_m(&ctx, &cpu);
    CHECK(request_frees == 1 && !io_find(&ctx, COPY) && IsListEmpty(&port->mp_MsgList) &&
          live_count == 2 && !closes[TIMER], "delete removes the unread reply, twin and program block");
    cpu.d[0] = TR_SIZE;
    cpu.a[0] = PORT;
    CHECK(thunk_exec_CreateIORequest_m(&ctx, &cpu) == COPY, "reuse the block");
    copy_request(&ctx, COPY, REQ, TR_SIZE);
    m68k_write32(&ctx, COPY + IO_REPLYPORT, 0);
    command(&ctx, COPY, TR_GETSYSTIME);
    CHECK(!do_io(&ctx, &cpu, COPY), "idle private copy");
    cpu.a[0] = COPY;
    thunk_exec_DeleteIORequest_m(&ctx, &cpu);
    CHECK(request_frees == 2 && !io_find(&ctx, COPY) && live_count == 2,
          "idle deletion also frees the private port");
    close_device(&ctx, &cpu, REQ);
    finish(&ctx, "copy deletion leaves the open closable");
}

static void test_equal_opens(void)
{
    struct M68KEmuContext ctx;
    struct Cpu cpu;
    reset(&ctx, &cpu);
    CHECK(!open_device(&ctx, &cpu, TIMER, REQ, UNIT_VBLANK, PORT) &&
          !open_device(&ctx, &cpu, TIMER, REQ2, UNIT_VBLANK, PORT2), "equal timer opens");
    copy_request(&ctx, COPY, REQ2, TR_SIZE);
    copy_request(&ctx, COPY2, REQ2, TR_SIZE);
    memset(memory + REQ, 0xa5, TR_SIZE);
    memset(memory + REQ2, 0x5a, TR_SIZE);
    command(&ctx, COPY, TR_ADDREQUEST);
    send_io(&ctx, &cpu, COPY);
    struct IORequest *pending = last_begin;
    command(&ctx, COPY2, TR_GETSYSTIME);
    send_io(&ctx, &cpu, COPY2);
    struct MsgPort *port = shadow_lookup(&ctx, PORT2);
    CHECK(pending && io_find(&ctx, COPY)->copy_owner == io_find(&ctx, REQ) &&
          check_io(&ctx, &cpu, COPY2) == COPY2, "match from saved fields after both opens are overwritten");
    close_device(&ctx, &cpu, REQ);
    CHECK(!aborts && closes[TIMER] == 1 && is_live(pending) && !CheckIO(pending) &&
          io_find(&ctx, COPY)->copy_owner == io_find(&ctx, REQ2) &&
          io_find(&ctx, COPY2)->copy_owner == io_find(&ctx, REQ2),
          "an equal open inherits both bindings without cancellation");
    struct Message *reply = GetMsg(port);
    CHECK(reply && m68k_ioreq_getmsg(&ctx, reply) == COPY2 && !GetMsg(port),
          "the unread reply stays on the copy's port");
    complete(pending, 0);
    CHECK(!wait_io(&ctx, &cpu, COPY) && !do_io(&ctx, &cpu, COPY2),
          "the surviving copies still work");
    send_io(&ctx, &cpu, COPY2);
    CHECK(check_io(&ctx, &cpu, COPY2) == COPY2, "publish before the frame goes away");
    UBYTE frame[TR_SIZE];
    memset(frame, 0x77, sizeof(frame));
    memcpy(memory + COPY2, frame, sizeof(frame));
    close_device(&ctx, &cpu, REQ2);
    CHECK(closes[TIMER] == 2 && !memcmp(frame, memory + COPY2, TR_SIZE) && !GetMsg(port),
          "last close removes the reply without rewriting the old frame");
    finish(&ctx, "equal opens release all bindings");
}

static void test_copy_reuse(void)
{
    struct M68KEmuContext ctx;
    struct Cpu cpu;
    reset(&ctx, &cpu);
    CHECK(!open_device(&ctx, &cpu, TIMER, REQ, UNIT_MICROHZ, PORT) &&
          !open_device(&ctx, &cpu, CONSOLE, REQ2, 0, PORT2), "open different devices");
    copy_request(&ctx, COPY, REQ, TR_SIZE);
    command(&ctx, COPY, TR_GETSYSTIME);
    m68k_write32(&ctx, COPY + IO_REPLYPORT, 0);
    send_io(&ctx, &cpu, COPY);
    struct M68KIoMap *copy = io_find(&ctx, COPY);
    CHECK(copy && copy->ownport && check_io(&ctx, &cpu, COPY) == COPY, "poll a private reply");
    m68k_write32(&ctx, COPY + IO_REPLYPORT, PORT);
    struct MsgPort *port = shadow_lookup(&ctx, PORT);
    send_io(&ctx, &cpu, COPY);
    CHECK(copy && !copy->ownport && port->mp_MsgList.lh_Head == &copy->native->io_Message.mn_Node &&
          check_io(&ctx, &cpu, COPY) == COPY, "repost on a public port");
    m68k_write32(&ctx, COPY + IO_REPLYPORT, 0);
    fail_allocation = 1;
    send_io(&ctx, &cpu, COPY);
    CHECK(copy && copy->queued && !copy->ownport && begins == 2 && !IsListEmpty(&port->mp_MsgList),
          "private port allocation failure preserves the public reply");
    send_io(&ctx, &cpu, COPY);
    CHECK(copy && copy->ownport && IsListEmpty(&port->mp_MsgList) && !wait_io(&ctx, &cpu, COPY),
          "the copy returns to a private port");
    m68k_write32(&ctx, COPY + IO_REPLYPORT, PORT);
    send_io(&ctx, &cpu, COPY);
    CHECK(check_io(&ctx, &cpu, COPY) == COPY, "poll before replacing the copy");
    thunk_exec_Remove_m(&ctx, &cpu);
    CHECK(copy && copy->queued && !IsListEmpty(&port->mp_MsgList),
          "Remove on the program address leaves the native twin for collection");
    copy_request(&ctx, COPY, REQ2, STD_SIZE);
    command(&ctx, COPY, CMD_READ);
    fail_allocation = 1;
    CHECK(do_io(&ctx, &cpu, COPY) == IOERR_NOCMD && copy && copy->queued &&
          copy->copy_owner == io_find(&ctx, REQ) && !IsListEmpty(&port->mp_MsgList),
          "failed replacement leaves the first reply available");
    send_io(&ctx, &cpu, COPY);
    CHECK(device_of(last_begin) == CONSOLE && IsListEmpty(&port->mp_MsgList) &&
          check_io(&ctx, &cpu, COPY) == COPY, "the replacement runs on the new device");
    CHECK(!open_device(&ctx, &cpu, TIMER, COPY, UNIT_VBLANK, PORT) &&
          IsListEmpty(&((struct MsgPort *)shadow_lookup(&ctx, PORT2))->mp_MsgList) &&
          !io_find(&ctx, COPY)->copy_owner, "open replaces a polled copy and removes its reply");
    CHECK(!open_device(&ctx, &cpu, AUDIO, REQ3, 0, PORT2), "open audio without channels");
    copy_request(&ctx, COPY2, REQ, TR_SIZE);
    command(&ctx, COPY2, TR_GETSYSTIME);
    send_io(&ctx, &cpu, COPY2);
    copy_request(&ctx, COPY2, REQ3, IOA_SIZE);
    fail_allocation = 1;
    CHECK(!io_submit_map(&ctx, COPY2) && io_find(&ctx, COPY2)->queued &&
          !IsListEmpty(&port->mp_MsgList), "failed audio replacement keeps the timer reply");
    copy = io_submit_map(&ctx, COPY2);
    CHECK(copy && copy->audio_owner == io_find(&ctx, REQ3) && !copy->copy_owner &&
          IsListEmpty(&port->mp_MsgList), "audio replacement retires the timer binding");
    copy_request(&ctx, COPY2, REQ, TR_SIZE);
    command(&ctx, COPY2, TR_GETSYSTIME);
    CHECK(!do_io(&ctx, &cpu, COPY2) && device_of(last_begin) == TIMER &&
          io_find(&ctx, COPY2)->copy_owner == io_find(&ctx, REQ),
          "a timer copy replaces the idle audio copy");
    close_device(&ctx, &cpu, REQ3);
    m68k_devices_cleanup(&ctx);
    finish(&ctx, "port and device changes release old allocations");
}

static void test_owned_port(void)
{
    struct M68KEmuContext ctx;
    struct Cpu cpu;
    reset(&ctx, &cpu);
    CHECK(m68k_msgport_own(&ctx, CreateMsgPort()) == PORT, "create a tracked port");
    CHECK(!open_device(&ctx, &cpu, TRACKDISK, REQ, 0, PORT), "open with a tracked port");
    command(&ctx, REQ, TD_ADDCHANGEINT);
    copy_request(&ctx, COPY, REQ, STD_SIZE);
    send_io(&ctx, &cpu, REQ);
    send_io(&ctx, &cpu, COPY);
    struct M68KIoMap *open = io_find(&ctx, REQ), *copy = io_find(&ctx, COPY);
    m68k_msgport_destroy(&ctx, PORT);
    CHECK(!ctx.num_owned_ports && !shadow_lookup(&ctx, PORT) && !open->queued && !copy->queued &&
          !open->native->io_Message.mn_ReplyPort && !copy->native->io_Message.mn_ReplyPort,
          "DeleteMsgPort detaches unread refusals on the open and copy");
    struct MsgPort *fresh = CreateMsgPort();
    CHECK(m68k_msgport_own(&ctx, fresh) == PORT, "recycle the program address");
    send_io(&ctx, &cpu, COPY);
    CHECK(copy->native->io_Message.mn_ReplyPort == fresh && wait_io(&ctx, &cpu, COPY) == IOERR_NOCMD,
          "the next refusal reaches the recreated port");
    command(&ctx, REQ, CMD_READ);
    send_io(&ctx, &cpu, REQ);
    CHECK(open->native->io_Message.mn_ReplyPort == fresh && !open->refused &&
          check_io(&ctx, &cpu, REQ) == REQ, "the open also refreshes its ordinary reply destination");
    struct Message other = { .mn_ReplyPort = fresh };
    NEWLIST(&fresh->mp_MsgList);
    ReplyMsg(&other);
    command(&ctx, REQ, TD_ADDCHANGEINT);
    send_io(&ctx, &cpu, REQ);
    CHECK(GetMsg(fresh) == &other && wait_io(&ctx, &cpu, REQ) == IOERR_NOCMD && !GetMsg(fresh),
          "reuse leaves a rebuilt queue's unrelated message in place");
    send_io(&ctx, &cpu, REQ);
    NEWLIST(&fresh->mp_MsgList);
    ReplyMsg(&other);
    send_io(&ctx, &cpu, REQ);
    CHECK(GetMsg(fresh) == &other && fresh->mp_MsgList.lh_Head == &open->native->io_Message.mn_Node,
          "an orphaned refusal cannot unlink the replacement queue");
    m68k_msgport_destroy(&ctx, PORT);
    close_device(&ctx, &cpu, REQ);
    CHECK(closes[TRACKDISK] == 1 && !aborts, "close after deletion uses no old port");
    finish(&ctx, "owned ports and refusals leave no allocation");
}

static void test_timer_copy(void)
{
    struct M68KEmuContext ctx;
    struct Cpu cpu;
    struct M68KIoMap *open, *copy;

    reset(&ctx, &cpu);
    CHECK(open_device(&ctx, &cpu, TIMER, REQ, UNIT_MICROHZ, PORT) == 0, "open timer.device");
    open = io_find(&ctx, REQ);
    copy_request(&ctx, COPY, REQ, TR_SIZE);

    /* The idiom: read the time through a copy of the open request. */
    command(&ctx, COPY, TR_GETSYSTIME);
    CHECK(do_io(&ctx, &cpu, COPY) == 0, "copied TR_GETSYSTIME through DoIO returns 0");
    copy = io_find(&ctx, COPY);
    CHECK(copy && copy != open && copy->native != open->native,
          "the copy has its own map and native request");
    CHECK(copy && last_begin == copy->native && copy->native->io_Device == open->native->io_Device &&
          copy->native->io_Unit == open->native->io_Unit,
          "the copy's native request goes to the open's device and unit");
    CHECK(m68k_read32(&ctx, COPY + IO_ACTUAL) == SYS_SECS &&
          m68k_read32(&ctx, COPY + IO_LENGTH) == SYS_MICRO && SYS_MICRO < 1000000 &&
          (BYTE)ctx.mem[COPY + IO_ERROR] == 0,
          "the copy receives a plausible system time");
    CHECK(m68k_read32(&ctx, REQ + IO_ACTUAL) == 0, "the open request is left alone");

    /* SendIO, then CheckIO and WaitIO on the copy. */
    command(&ctx, COPY, TR_ADDREQUEST);
    m68k_write32(&ctx, COPY + IO_ACTUAL, 0);
    m68k_write32(&ctx, COPY + IO_LENGTH, 20000);
    send_io(&ctx, &cpu, COPY);
    CHECK(io_find(&ctx, COPY) == copy && copy && !CheckIO(copy->native),
          "SendIO hands the same copy to the device");
    CHECK(check_io(&ctx, &cpu, COPY) == 0, "CheckIO finds the copy still in flight");
    if (copy && !CheckIO(copy->native))
        complete(copy->native, 0);
    CHECK(check_io(&ctx, &cpu, COPY) == COPY, "CheckIO finds the completed copy");
    CHECK(wait_io(&ctx, &cpu, COPY) == 0, "WaitIO collects the copy's reply");
    CHECK(IsListEmpty(&((struct MsgPort *)shadow_lookup(&ctx, PORT))->mp_MsgList),
          "the reply is taken off the program's port");

    /* AbortIO on a pending copy. */
    send_io(&ctx, &cpu, COPY);
    cpu.a[1] = COPY;
    m68k_AbortIO(&ctx, &cpu);
    CHECK(aborts == 1 && copy && CheckIO(copy->native), "AbortIO reaches the pending copy");
    CHECK(wait_io(&ctx, &cpu, COPY) == IOERR_ABORTED &&
          (BYTE)ctx.mem[COPY + IO_ERROR] == IOERR_ABORTED,
          "WaitIO returns the abort to the copy");

    /* CloseDevice on a copy leaves the device open. */
    close_device(&ctx, &cpu, COPY);
    CHECK(closes[TIMER] == 0 && io_find(&ctx, REQ) == open, "CloseDevice on a copy closes nothing");
    command(&ctx, REQ, TR_GETSYSTIME);
    CHECK(do_io(&ctx, &cpu, REQ) == 0, "the open request still works");

    /* The owner's close frees the idle copy; the copy is refused after. */
    close_device(&ctx, &cpu, REQ);
    CHECK(closes[TIMER] == 1 && !io_find(&ctx, REQ) && !io_find(&ctx, COPY),
          "the owner's close frees the copy and closes the device once");
    unsigned before = begins;
    command(&ctx, COPY, TR_GETSYSTIME);
    CHECK(do_io(&ctx, &cpu, COPY) == IOERR_NOCMD && begins == before && !io_find(&ctx, COPY),
          "a copy submitted after the owner closed is refused");
    send_io(&ctx, &cpu, COPY);
    CHECK(begins == before && !io_find(&ctx, COPY) && closes[TIMER] == 1,
          "SendIO on that copy is refused too");
    finish(&ctx, "no native request is left after the close");
}

static void test_refused_copies(void)
{
    struct M68KEmuContext ctx;
    struct Cpu cpu;

    reset(&ctx, &cpu);
    CHECK(open_device(&ctx, &cpu, TIMER, REQ, UNIT_VBLANK, PORT) == 0, "open timer.device VBLANK");

    /* A unit the program never opened. */
    copy_request(&ctx, COPY, REQ, TR_SIZE);
    m68k_write32(&ctx, COPY + IO_UNIT, UNIT_MICROHZ);
    command(&ctx, COPY, TR_GETSYSTIME);
    CHECK(do_io(&ctx, &cpu, COPY) == IOERR_NOCMD && begins == 0 && !io_find(&ctx, COPY),
          "a copy on an unopened unit is refused");

    /* A device base that is not one the program opened. */
    copy_request(&ctx, COPY, REQ, TR_SIZE);
    m68k_write32(&ctx, COPY + IO_DEVICE, device_bases[KEYBOARD]);
    CHECK(do_io(&ctx, &cpu, COPY) == IOERR_NOCMD && begins == 0 && !io_find(&ctx, COPY),
          "a copy naming another device is refused");

    /* A request with no device. */
    memset(ctx.mem + COPY, 0, TR_SIZE);
    command(&ctx, COPY, TR_GETSYSTIME);
    CHECK(do_io(&ctx, &cpu, COPY) == IOERR_NOCMD && begins == 0, "a request with no device is refused");

    close_device(&ctx, &cpu, REQ);
    CHECK(closes[TIMER] == 1, "close timer.device");
    finish(&ctx, "refusals allocate nothing");
}

static BOOL clip_result(const struct M68KEmuContext *ctx, ULONG addr, ULONG count, ULONG offset, LONG id)
{
    return !ctx->mem[addr + IO_ERROR] && m68k_read32(ctx, addr + IO_ACTUAL) == count &&
           m68k_read32(ctx, addr + IO_OFFSET) == offset && m68k_read32(ctx, addr + CLIP_ID) == (ULONG)id;
}

static void test_clipboard(void)
{
    struct M68KEmuContext ctx;
    struct Cpu cpu;
    const LONG write_id = 1, read_id = 0x12340001;

    reset(&ctx, &cpu);
    /* Build a full request by hand. */
    memset(memory + REQ, 0, CLIP_SIZE);
    m68k_write16(&ctx, REQ + MSG_LENGTH, CLIP_SIZE);
    CHECK(!open_device(&ctx, &cpu, CLIPBOARD, REQ, 0, PORT), "open clipboard for direct writes");
    struct MsgPort *port = shadow_lookup(&ctx, PORT);
    memcpy(memory + POOL, "one two", 7);
    command(&ctx, REQ, CMD_WRITE);
    m68k_write32(&ctx, REQ + IO_DATA, POOL);
    m68k_write32(&ctx, REQ + IO_LENGTH, 3);
    CHECK(!do_io(&ctx, &cpu, REQ) && clip_result(&ctx, REQ, 3, 3, write_id),
          "the first write returns a new ID and the next offset");
    m68k_write32(&ctx, REQ + IO_DATA, POOL + 3);
    m68k_write32(&ctx, REQ + IO_LENGTH, 4);
    CHECK(!do_io(&ctx, &cpu, REQ) && clip_result(&ctx, REQ, 4, 7, write_id) &&
          clipboard.size == 7 && !memcmp(clipboard.bytes, "one two", 7),
          "the second write appends under the same ID");
    command(&ctx, REQ, CMD_UPDATE);
    CHECK(!do_io(&ctx, &cpu, REQ) && clipboard.updated && clip_result(&ctx, REQ, 4, 7, -1),
          "update consumes the write ID and leaves count and offset alone");

    /* Reuse the twin that now holds -1. Only the program resets the ID. */
    memset(memory + POOL, 0, 7);
    command(&ctx, REQ, CMD_READ);
    m68k_write32(&ctx, REQ + CLIP_ID, 0);
    m68k_write32(&ctx, REQ + IO_OFFSET, 0);
    m68k_write32(&ctx, REQ + IO_DATA, POOL);
    CHECK(!do_io(&ctx, &cpu, REQ) && clip_result(&ctx, REQ, 4, 4, read_id) &&
          !memcmp(memory + POOL, "one ", 4), "zero starts a new read after update");
    m68k_write32(&ctx, REQ + IO_DATA, POOL + 4);
    send_io(&ctx, &cpu, REQ);
    CHECK(clip_result(&ctx, REQ, 4, 4, read_id) && check_io(&ctx, &cpu, REQ) == REQ &&
          clip_result(&ctx, REQ, 3, 7, read_id) && !memcmp(memory + POOL, "one two", 7) &&
          port && !IsListEmpty(&port->mp_MsgList), "CheckIO publishes the short read but leaves its reply");
    m68k_write32(&ctx, REQ + CLIP_ID, 0);
    m68k_write32(&ctx, REQ + IO_OFFSET, 0);
    CHECK(check_io(&ctx, &cpu, REQ) == REQ && !wait_io(&ctx, &cpu, REQ) &&
          clip_result(&ctx, REQ, 3, 0, 0) && port && IsListEmpty(&port->mp_MsgList),
          "polling again and collecting with WaitIO preserve the reset fields");
    m68k_write32(&ctx, REQ + CLIP_ID, read_id);
    m68k_write32(&ctx, REQ + IO_OFFSET, 7);
    CHECK(!do_io(&ctx, &cpu, REQ) && clip_result(&ctx, REQ, 0, 7, -1),
          "the final read returns zero and ends the read at the same offset");

    command(&ctx, REQ, CBD_CURRENTREADID);
    CHECK(!do_io(&ctx, &cpu, REQ) && clip_result(&ctx, REQ, 0, 7, write_id),
          "CURRENTREADID returns the unit's write ID");
    command(&ctx, REQ, CBD_CURRENTWRITEID);
    m68k_write32(&ctx, REQ + CLIP_ID, 0);
    memory[REQ + IO_FLAGS] = IOF_QUICK;
    dev_BeginIO(&ctx, &cpu);
    CHECK(clip_result(&ctx, REQ, 0, 7, write_id) && port && IsListEmpty(&port->mp_MsgList),
          "quick CURRENTWRITEID returns the ID without posting");

    command(&ctx, REQ, CMD_WRITE);
    m68k_write32(&ctx, REQ + CLIP_ID, 0);
    m68k_write32(&ctx, REQ + IO_OFFSET, 0);
    m68k_write32(&ctx, REQ + IO_DATA, POOL);
    m68k_write32(&ctx, REQ + IO_LENGTH, 7);
    dev_BeginIO(&ctx, &cpu);
    CHECK(!wait_io(&ctx, &cpu, REQ) && !clipboard.input_id &&
          clip_result(&ctx, REQ, 7, 7, write_id + 1) && clipboard.unit_locks == 1,
          "a reset after both queries starts a new write through non-quick BeginIO");
    command(&ctx, REQ, CMD_UPDATE);
    CHECK(!do_io(&ctx, &cpu, REQ) && clip_result(&ctx, REQ, 7, 7, -1) &&
          !clipboard.unit_locks && !memcmp(clipboard.bytes, "one two", 7),
          "the second transaction commits the complete clip and releases the unit");
    m68k_write32(&ctx, REQ + IO_LENGTH, 4);

    /* Continue a second read on a fresh native copy with a different port. */
    command(&ctx, REQ, CMD_READ);
    m68k_write32(&ctx, REQ + CLIP_ID, 0);
    m68k_write32(&ctx, REQ + IO_OFFSET, 0);
    m68k_write32(&ctx, REQ + IO_DATA, POOL);
    send_io(&ctx, &cpu, REQ);
    m68k_AbortIO(&ctx, &cpu);
    dev_AbortIO(&ctx, &cpu);
    CHECK(!aborts && !wait_io(&ctx, &cpu, REQ) && clip_result(&ctx, REQ, 4, 4, read_id + 1),
          "abort leaves a completed clipboard reply for WaitIO");
    copy_request(&ctx, COPY, REQ, CLIP_SIZE);
    m68k_write32(&ctx, COPY + IO_REPLYPORT, PORT2);
    m68k_write32(&ctx, COPY + IO_DATA, POOL + 4);
    memset(memory + POOL + 4, 0, 3);
    send_io(&ctx, &cpu, COPY);
    struct MsgPort *second = shadow_lookup(&ctx, PORT2);
    struct Message *reply = second ? GetMsg(second) : NULL;
    CHECK(reply && reply->mn_Length == sizeof(struct IOClipReq) &&
          m68k_ioreq_getmsg(&ctx, reply) == COPY && clip_result(&ctx, COPY, 3, 7, read_id + 1) &&
          !memcmp(memory + POOL, "one two", 7) && clip_result(&ctx, REQ, 4, 4, read_id + 1),
          "GetMsg returns the continuation to the copy and leaves the open alone");
    memory[COPY + IO_FLAGS] = IOF_QUICK;
    dev_BeginIO(&ctx, &cpu);
    CHECK(clip_result(&ctx, COPY, 0, 7, -1) && second && IsListEmpty(&second->mp_MsgList),
          "quick BeginIO ends the copied read without a reply");

    /* Skip the prefix, then read the suffix using the returned offset. */
    m68k_write32(&ctx, COPY + CLIP_ID, 0);
    m68k_write32(&ctx, COPY + IO_OFFSET, 0);
    m68k_write32(&ctx, COPY + IO_DATA, 0);
    send_io(&ctx, &cpu, COPY);
    CHECK(check_io(&ctx, &cpu, COPY) == COPY && clip_result(&ctx, COPY, 4, 4, read_id + 2),
          "a null data pointer skips bytes and advances the read");
    m68k_write32(&ctx, COPY + CLIP_ID, 0);
    m68k_write32(&ctx, COPY + IO_OFFSET, 0);
    reply = second ? GetMsg(second) : NULL;
    CHECK(reply && m68k_ioreq_getmsg(&ctx, reply) == COPY && clip_result(&ctx, COPY, 4, 0, 0),
          "GetMsg leaves the reset ID and offset alone after CheckIO");
    m68k_write32(&ctx, COPY + CLIP_ID, read_id + 2);
    m68k_write32(&ctx, COPY + IO_OFFSET, 4);
    m68k_write32(&ctx, COPY + IO_DATA, POOL);
    send_io(&ctx, &cpu, COPY);
    m68k_devices_task_end(&ctx, &task, NULL);
    struct M68KIoMap *saved = io_find(&ctx, COPY);
    CHECK(saved && saved->result_pending && !saved->queued &&
          clip_result(&ctx, COPY, 4, 4, read_id + 2) && !wait_io(&ctx, &cpu, COPY) &&
          clip_result(&ctx, COPY, 3, 7, read_id + 2) && !memcmp(memory + POOL, "two", 3),
          "a surviving waiter receives the suffix after the task-exit drain");
    send_io(&ctx, &cpu, COPY);
    CHECK(saved && saved->pending && saved->queued && clip_result(&ctx, COPY, 3, 7, read_id + 2),
          "the final read still has an unpublished reply");
    close_device(&ctx, &cpu, REQ);
    CHECK(!io_find(&ctx, COPY) && closes[CLIPBOARD] == 1 && clip_result(&ctx, COPY, 0, 7, -1) &&
          memory[COPY + MSG_TYPE] == NT_FREEMSG && second && IsListEmpty(&second->mp_MsgList),
          "owner close publishes and removes the copy's final read");
    m68k_devices_cleanup(&ctx);
    finish(&ctx, "clipboard open and copy released");
}

static void test_clipboard_errors(void)
{
    struct M68KEmuContext ctx;
    struct Cpu cpu;
    reset(&ctx, &cpu);
    m68k_write16(&ctx, REQ + MSG_LENGTH, CLIP_SIZE);
    CHECK(!open_device(&ctx, &cpu, CLIPBOARD, REQ, 0, PORT), "open clipboard for errors");
    clipboard.write_id = 9;
    command(&ctx, REQ, CMD_WRITE);
    m68k_write32(&ctx, REQ + IO_DATA, POOL);
    m68k_write32(&ctx, REQ + IO_LENGTH, 2);
    m68k_write32(&ctx, REQ + IO_OFFSET, 5);
    m68k_write32(&ctx, REQ + IO_ACTUAL, 42);
    m68k_write32(&ctx, REQ + CLIP_ID, 8);
    CHECK(do_io(&ctx, &cpu, REQ) == IOERR_ABORTED && (BYTE)memory[REQ + IO_ERROR] == IOERR_ABORTED &&
          !m68k_read32(&ctx, REQ + IO_ACTUAL) && m68k_read32(&ctx, REQ + IO_OFFSET) == 5 &&
          m68k_read32(&ctx, REQ + CLIP_ID) == 8 && clipboard.input_id == 8,
          "a stale write clears the count but keeps the stale ID and offset");
    command(&ctx, REQ, CMD_UPDATE);
    memory[REQ + IO_ERROR] = 0;
    m68k_write32(&ctx, REQ + IO_ACTUAL, 43);
    m68k_write32(&ctx, REQ + IO_OFFSET, 11);
    CHECK(do_io(&ctx, &cpu, REQ) == IOERR_ABORTED && (BYTE)memory[REQ + IO_ERROR] == IOERR_ABORTED &&
          !m68k_read32(&ctx, REQ + IO_ACTUAL) && m68k_read32(&ctx, REQ + IO_OFFSET) == 11 &&
          m68k_read32(&ctx, REQ + CLIP_ID) == (ULONG)-1 && !clipboard.updated,
          "a wrong update clears the count and invalidates the ID at the same offset");
    command(&ctx, REQ, CMD_WRITE);
    memory[REQ + IO_ERROR] = 0;
    m68k_write32(&ctx, REQ + IO_ACTUAL, 44);
    CHECK(do_io(&ctx, &cpu, REQ) == IOERR_ABORTED && (BYTE)memory[REQ + IO_ERROR] == IOERR_ABORTED &&
          !m68k_read32(&ctx, REQ + IO_ACTUAL) && m68k_read32(&ctx, REQ + IO_OFFSET) == 11 &&
          m68k_read32(&ctx, REQ + CLIP_ID) == (ULONG)-1 && clipboard.input_id == -1,
          "a write with the invalidated ID keeps -1");
    command(&ctx, REQ, CMD_READ);
    m68k_write32(&ctx, REQ + CLIP_ID, 8);
    m68k_write32(&ctx, REQ + IO_ACTUAL, 42);
    CHECK(!do_io(&ctx, &cpu, REQ) && clip_result(&ctx, REQ, 0, 11, 8),
          "a stale read returns zero without an error or ID change");
    command(&ctx, REQ, CMD_WRITE);
    m68k_write32(&ctx, REQ + CLIP_ID, 0);
    m68k_write32(&ctx, REQ + IO_LENGTH, sizeof(clipboard.bytes));
    CHECK(do_io(&ctx, &cpu, REQ) == IOERR_ABORTED && !clipboard.unit_locks &&
          m68k_read32(&ctx, REQ + CLIP_ID) == (ULONG)-1 && !m68k_read32(&ctx, REQ + IO_ACTUAL),
          "a write past the model's capacity releases the lock and returns the invalidated ID");
    close_device(&ctx, &cpu, REQ);
    finish(&ctx, "clipboard errors leave no pending reply");
}

static void test_clipboard_stopped(void)
{
    struct M68KEmuContext ctx;
    struct Cpu cpu;
    reset(&ctx, &cpu);
    m68k_write16(&ctx, REQ + MSG_LENGTH, CLIP_SIZE);
    CHECK(!open_device(&ctx, &cpu, CLIPBOARD, REQ, 0, PORT), "open for stopped clipboard calls");
    struct M68KIoMap *m = io_find(&ctx, REQ);
    clipboard.write_id = 7;
    command(&ctx, REQ, CBD_CURRENTWRITEID);
    task_stopped = TRUE;
    CHECK(!do_io(&ctx, &cpu, REQ) && m && m->result_pending && !m->pending &&
          clip_result(&ctx, REQ, 0, 0, 0), "stopped DoIO saves the unpublished ID");
    task_stopped = FALSE;
    CHECK(!wait_io(&ctx, &cpu, REQ) && m && !m->result_pending && clip_result(&ctx, REQ, 0, 0, 7),
          "a surviving waiter collects the DoIO result");

    m68k_write32(&ctx, REQ + CLIP_ID, 0);
    send_io(&ctx, &cpu, REQ);
    task_stopped = TRUE;
    CHECK(!wait_io(&ctx, &cpu, REQ) && m && m->result_pending && !m->pending && !m->queued &&
          clip_result(&ctx, REQ, 0, 0, 0), "stopped WaitIO collects the reply and saves the ID");
    task_stopped = FALSE;
    CHECK(!wait_io(&ctx, &cpu, REQ) && m && !m->result_pending && clip_result(&ctx, REQ, 0, 0, 7),
          "a surviving waiter collects the WaitIO result");

    m68k_write32(&ctx, REQ + CLIP_ID, 0);
    send_io(&ctx, &cpu, REQ);
    CHECK(check_io(&ctx, &cpu, REQ) == REQ && clip_result(&ctx, REQ, 0, 0, 7),
          "CheckIO publishes the ID before the stop");
    m68k_write32(&ctx, REQ + CLIP_ID, 0);
    task_stopped = TRUE;
    CHECK(!wait_io(&ctx, &cpu, REQ) && m && !m->result_pending && !m->queued,
          "stopped WaitIO cannot save an already published result");
    task_stopped = FALSE;
    CHECK(!wait_io(&ctx, &cpu, REQ) && clip_result(&ctx, REQ, 0, 0, 0),
          "the program's reset survives collection");
    close_device(&ctx, &cpu, REQ);
    finish(&ctx, "stopped clipboard calls leave no reply");
}

static void test_short_clipboard(UWORD length)
{
    struct M68KEmuContext ctx;
    struct Cpu cpu;
    UBYTE saved[HEAP_HEADER + 16];
    reset(&ctx, &cpu);
    cpu.a[0] = PORT;
    cpu.d[0] = STD_SIZE;
    ULONG req = thunk_exec_CreateIORequest_m(&ctx, &cpu);
    ULONG next = M68KEmu_HeapAlloc(&ctx, 16, MEMF_PUBLIC);
    CHECK(req == COPY && next == req + STD_SIZE + HEAP_HEADER &&
          m68k_read16(&ctx, req + MSG_LENGTH) == STD_SIZE, "adjacent program heap blocks");
    m68k_write16(&ctx, req + MSG_LENGTH, length);
    memset(memory + next, 0xa5, 16);
    memcpy(saved, memory + req + STD_SIZE, sizeof(saved));
    CHECK(!open_device(&ctx, &cpu, CLIPBOARD, req, 0, PORT), "open with a plain IOStdReq");
    command(&ctx, req, CMD_WRITE);
    memcpy(memory + POOL, "abcdef", 6);
    m68k_write32(&ctx, req + IO_DATA, POOL);
    m68k_write32(&ctx, req + IO_LENGTH, 3);
    CHECK(!do_io(&ctx, &cpu, req) && !clipboard.input_id && clipboard.write_id == 1 &&
          m68k_read32(&ctx, req + IO_OFFSET) == 3 && m68k_read32(&ctx, req + IO_ACTUAL) == 3 &&
          !memcmp(saved, memory + req + STD_SIZE, sizeof(saved)),
          "short write starts with ID zero and leaves the next block intact");
    command(&ctx, req, CMD_UPDATE);
    CHECK(!do_io(&ctx, &cpu, req) && clipboard.input_id == 1 && clipboard.updated &&
          !clipboard.unit_locks && clipboard.size == 3 && !memcmp(clipboard.bytes, "abc", 3) &&
          !memcmp(saved, memory + req + STD_SIZE, sizeof(saved)),
          "short update uses the private ID and releases the unit");

    unsigned before = begins;
    command(&ctx, req, CBD_CURRENTREADID);
    CHECK(do_io(&ctx, &cpu, req) == IOERR_BADLENGTH &&
          (BYTE)memory[req + IO_ERROR] == IOERR_BADLENGTH && begins == before,
          "DoIO refuses a read ID query without a result field");
    command(&ctx, req, CBD_CURRENTWRITEID);
    send_io(&ctx, &cpu, req);
    CHECK((BYTE)memory[req + IO_ERROR] == IOERR_BADLENGTH && memory[req + MSG_TYPE] == NT_REPLYMSG &&
          wait_io(&ctx, &cpu, req) == IOERR_BADLENGTH && begins == before &&
          m68k_read32(&ctx, req + IO_ACTUAL) == 3 && m68k_read32(&ctx, req + IO_OFFSET) == 3 &&
          !memcmp(saved, memory + req + STD_SIZE, sizeof(saved)),
          "SendIO replies locally without changing count, offset or neighbour");

    command(&ctx, req, CMD_WRITE);
    m68k_write32(&ctx, req + IO_OFFSET, 0);
    CHECK(!do_io(&ctx, &cpu, req) && !clipboard.input_id && clipboard.write_id == 2 &&
          clipboard.unit_locks == 1, "the next write starts afresh after the refused queries");
    m68k_write32(&ctx, req + IO_DATA, POOL + 3);
    CHECK(!do_io(&ctx, &cpu, req) && clipboard.input_id == 2 && clipboard.unit_locks == 1 &&
          m68k_read32(&ctx, req + IO_OFFSET) == 6, "a second chunk keeps the private ID");
    command(&ctx, req, CMD_UPDATE);
    CHECK(!do_io(&ctx, &cpu, req) && clipboard.updated && !clipboard.unit_locks &&
          clipboard.size == 6 && !memcmp(clipboard.bytes, "abcdef", 6),
          "the second update commits both chunks and releases the unit");

    command(&ctx, req, CMD_READ);
    m68k_write32(&ctx, req + IO_OFFSET, 0);
    m68k_write32(&ctx, req + IO_DATA, POOL);
    memset(memory + POOL, 0, 6);
    send_io(&ctx, &cpu, req);
    CHECK(!wait_io(&ctx, &cpu, req) && !clipboard.input_id && clipboard.unit_locks == 1 &&
          m68k_read32(&ctx, req + IO_ACTUAL) == 3 && m68k_read32(&ctx, req + IO_OFFSET) == 3,
          "a short read starts afresh after update");
    LONG id = clipboard.read_id;
    before = begins;
    command(&ctx, req, CBD_CURRENTREADID);
    dev_BeginIO(&ctx, &cpu);
    CHECK(wait_io(&ctx, &cpu, req) == IOERR_BADLENGTH && begins == before,
          "a refused query during a read leaves the private read ID in place");
    command(&ctx, req, CMD_READ);
    m68k_write32(&ctx, req + IO_DATA, POOL + 3);
    CHECK(!do_io(&ctx, &cpu, req) && clipboard.input_id == id && clipboard.unit_locks == 1 &&
          m68k_read32(&ctx, req + IO_OFFSET) == 6 && !memcmp(memory + POOL, "abcdef", 6),
          "the next read continues without taking another lock");
    CHECK(!do_io(&ctx, &cpu, req) && clipboard.input_id == id && !clipboard.unit_locks &&
          !m68k_read32(&ctx, req + IO_ACTUAL) && m68k_read32(&ctx, req + IO_OFFSET) == 6 &&
          !memcmp(saved, memory + req + STD_SIZE, sizeof(saved)),
          "the zero-byte read releases the unit and preserves the neighbour");
    close_device(&ctx, &cpu, req);
    M68KEmu_HeapFree(&ctx, next, 16);
    M68KEmu_HeapFree(&ctx, req, STD_SIZE);
    finish(&ctx, "short request released");
}

/* Without a length nothing tells a full request from a short one that
   ends where the next allocation starts. */
static void test_unset_clipboard(BOOL full)
{
    struct M68KEmuContext ctx;
    struct Cpu cpu;
    reset(&ctx, &cpu);
    const ULONG req = M68KEmu_HeapAlloc(&ctx, full ? CLIP_SIZE : STD_SIZE, MEMF_PUBLIC);
    M68KEmu_HeapAlloc(&ctx, 16, MEMF_PUBLIC);
    m68k_write32(&ctx, req + CLIP_ID, 0xa5a5a5a5);
    CHECK(!open_device(&ctx, &cpu, CLIPBOARD, req, 0, PORT), "open without a declared length");
    command(&ctx, req, CMD_WRITE);
    m68k_write32(&ctx, req + IO_DATA, POOL);
    m68k_write32(&ctx, req + IO_LENGTH, 1);
    CHECK(!do_io(&ctx, &cpu, req) && !clipboard.input_id && m68k_read32(&ctx, req + CLIP_ID) == 0xa5a5a5a5,
          "the bytes after the standard fields are neither read nor written");
    command(&ctx, req, CMD_UPDATE);
    CHECK(!do_io(&ctx, &cpu, req) && clipboard.input_id == 1 && !clipboard.unit_locks &&
          m68k_read32(&ctx, req + CLIP_ID) == 0xa5a5a5a5, "the write still ends");
    const unsigned before = begins;
    command(&ctx, req, CBD_CURRENTREADID);
    CHECK(do_io(&ctx, &cpu, req) == IOERR_BADLENGTH && begins == before &&
          m68k_read32(&ctx, req + CLIP_ID) == 0xa5a5a5a5, "a query has no declared place for its result");
    if (full)
    {
        m68k_write16(&ctx, req + MSG_LENGTH, CLIP_SIZE);
        CHECK(!do_io(&ctx, &cpu, req) && m68k_read32(&ctx, req + CLIP_ID) == 1,
              "the same request gets the ID once it declares its length");
    }
    close_device(&ctx, &cpu, req);
    finish(&ctx, "request without a length released");
}

static void test_short_abandoned_read(void)
{
    struct M68KEmuContext ctx;
    struct Cpu cpu;
    reset(&ctx, &cpu);
    m68k_write16(&ctx, REQ + MSG_LENGTH, STD_SIZE);
    CHECK(!open_device(&ctx, &cpu, CLIPBOARD, REQ, 0, PORT), "open for a partial read");
    memcpy(clipboard.bytes, "ab", 2);
    clipboard.size = 2;
    clipboard.write_id = 1;
    clipboard.updated = TRUE;
    command(&ctx, REQ, CMD_READ);
    m68k_write32(&ctx, REQ + IO_DATA, POOL);
    m68k_write32(&ctx, REQ + IO_LENGTH, 1);
    CHECK(!do_io(&ctx, &cpu, REQ) && memory[POOL] == 'a' && m68k_read32(&ctx, REQ + IO_OFFSET) == 1 &&
          clipboard.owner == &task && clipboard.unit_locks == 1, "the short read holds the unit");
    LONG id = clipboard.read_id;
    command(&ctx, REQ, CMD_WRITE);
    m68k_write32(&ctx, REQ + IO_OFFSET, 0);
    CHECK(do_io(&ctx, &cpu, REQ) == IOERR_ABORTED && clipboard.input_id == id &&
          !m68k_read32(&ctx, REQ + IO_ACTUAL) && clipboard.unit_locks == 1,
          "resetting the offset sends the private read ID to the write");
    CHECK(do_io(&ctx, &cpu, REQ) == IOERR_ABORTED && clipboard.input_id == id &&
          clipboard.write_id == 1 && clipboard.unit_locks == 1, "a failed write keeps the read ID");
    command(&ctx, REQ, CMD_UPDATE);
    CHECK(do_io(&ctx, &cpu, REQ) == IOERR_ABORTED && clipboard.input_id == id &&
          clipboard.owner == &task && clipboard.unit_locks == 1, "a failed update leaves the read lock");
    command(&ctx, REQ, CMD_WRITE);
    CHECK(do_io(&ctx, &cpu, REQ) == IOERR_ABORTED && !clipboard.input_id &&
          clipboard.write_id == 2 && clipboard.unit_locks == 1,
          "the next write starts at zero but cannot replace the open file");
    close_device(&ctx, &cpu, REQ);
    finish_with_owner(&ctx, "abandoned read releases the request", &task);
}

static void test_short_copy_eviction(void)
{
    struct M68KEmuContext ctx;
    struct Cpu cpu;
    reset(&ctx, &cpu);
    m68k_write16(&ctx, REQ + MSG_LENGTH, CLIP_SIZE);
    CHECK(!open_device(&ctx, &cpu, CLIPBOARD, REQ, 0, PORT), "open for short copy eviction");
    copy_request(&ctx, COPY, REQ, STD_SIZE);
    m68k_write16(&ctx, COPY + MSG_LENGTH, STD_SIZE);
    command(&ctx, COPY, CMD_WRITE);
    m68k_write32(&ctx, COPY + IO_DATA, POOL);
    m68k_write32(&ctx, COPY + IO_LENGTH, 1);
    CHECK(!do_io(&ctx, &cpu, COPY) && clipboard.write_id == 1 && clipboard.unit_locks == 1 &&
          io_find(&ctx, COPY), "the idle short copy holds a private write ID");
    for (ULONG i = 1; i < M68KEMU_MAX_IOREQS; i++)
    {
        ULONG addr = POOL + 0x40 * i;
        copy_request(&ctx, addr, REQ, CLIP_SIZE);
        command(&ctx, addr, CBD_CURRENTWRITEID);
        CHECK(!do_io(&ctx, &cpu, addr) && clip_result(&ctx, addr, 0, 0, 1),
              "a full copy queries the ID under slot pressure");
    }
    CHECK(io_find(&ctx, COPY) && clipboard.unit_locks == 1, "the open write keeps its request");
    command(&ctx, COPY, CMD_UPDATE);
    CHECK(!do_io(&ctx, &cpu, COPY) && clipboard.input_id == 1 && clipboard.updated &&
          !clipboard.unit_locks, "the update after slot pressure commits and releases the unit");
    for (ULONG i = 1; i < M68KEMU_MAX_IOREQS; i++)
    {
        ULONG addr = POOL + 0x40 * i;
        copy_request(&ctx, addr, REQ, CLIP_SIZE);
        command(&ctx, addr, CBD_CURRENTWRITEID);
        CHECK(!do_io(&ctx, &cpu, addr), "full copies still find a slot");
    }
    CHECK(!io_find(&ctx, COPY), "a finished short copy can be evicted");
    close_device(&ctx, &cpu, REQ);
    finish(&ctx, "close releases the copies");
}

/* A program can build a short request where it kept a full one. */
static void test_short_address_reuse(void)
{
    struct M68KEmuContext ctx;
    struct Cpu cpu;
    reset(&ctx, &cpu);
    clipboard.write_id = 1;
    m68k_write16(&ctx, REQ + MSG_LENGTH, CLIP_SIZE);
    CHECK(!open_device(&ctx, &cpu, CLIPBOARD, REQ, 0, PORT), "open for address reuse");
    copy_request(&ctx, COPY, REQ, CLIP_SIZE);
    command(&ctx, COPY, CBD_CURRENTWRITEID);
    CHECK(!do_io(&ctx, &cpu, COPY) && clip_result(&ctx, COPY, 0, 0, 1), "the full copy gets an ID");
    clipboard.write_id = 2;
    copy_request(&ctx, COPY, REQ, STD_SIZE);
    m68k_write16(&ctx, COPY + MSG_LENGTH, STD_SIZE);
    command(&ctx, COPY, CMD_WRITE);
    m68k_write32(&ctx, COPY + IO_DATA, POOL);
    m68k_write32(&ctx, COPY + IO_LENGTH, 1);
    CHECK(!do_io(&ctx, &cpu, COPY) && !clipboard.input_id && clipboard.write_id == 3,
          "a short request does not inherit the ID of the full one before it");
    command(&ctx, COPY, CMD_UPDATE);
    CHECK(!do_io(&ctx, &cpu, COPY) && clipboard.input_id == 3 && clipboard.updated &&
          !clipboard.unit_locks, "its own ID completes the write");
    close_device(&ctx, &cpu, REQ);
    finish(&ctx, "reused address released");
}

static void test_clipboard_bounds(void)
{
    struct M68KEmuContext ctx;
    struct Cpu cpu;
    const ULONG end = sizeof(memory) - CLIP_SIZE;
    reset(&ctx, &cpu);
    ctx.mem_size = end + STD_SIZE;
    clipboard.write_id = 7;
    m68k_write16(&ctx, REQ + MSG_LENGTH, CLIP_SIZE);
    CHECK(!open_device(&ctx, &cpu, CLIPBOARD, REQ, 0, PORT), "open for boundary copies");
    command(&ctx, REQ, CBD_CURRENTWRITEID);
    copy_request(&ctx, COPY, REQ, CLIP_SIZE);
    m68k_write16(&ctx, COPY + MSG_LENGTH, CLIP_SIZE - 1);
    m68k_write32(&ctx, COPY + CLIP_ID, 99);
    CHECK(do_io(&ctx, &cpu, COPY) == IOERR_BADLENGTH && !begins &&
          m68k_read32(&ctx, COPY + CLIP_ID) == 99,
          "a partial ID is absent even when the arena has room");
    m68k_write16(&ctx, COPY + MSG_LENGTH, 1);
    memory[COPY + IO_FLAGS] = IOF_QUICK;
    dev_BeginIO(&ctx, &cpu);
    CHECK((BYTE)memory[COPY + IO_ERROR] == IOERR_BADLENGTH && !begins &&
          memory[COPY + MSG_TYPE] == NT_FREEMSG && m68k_read32(&ctx, COPY + CLIP_ID) == 99,
          "quick BeginIO refuses the shortest declaration without a reply");
    m68k_write16(&ctx, COPY + MSG_LENGTH, CLIP_SIZE);
    CHECK(!do_io(&ctx, &cpu, COPY) && clipboard.input_id == 99 && clip_result(&ctx, COPY, 0, 0, 7),
          "the same binding accepts a full ID on resubmission");
    m68k_write32(&ctx, COPY + CLIP_ID, 0);
    send_io(&ctx, &cpu, COPY);
    CHECK(check_io(&ctx, &cpu, COPY) == COPY && clip_result(&ctx, COPY, 0, 0, 7),
          "poll the copy before its submitter exits");
    m68k_write32(&ctx, COPY + CLIP_ID, 0);
    m68k_devices_task_end(&ctx, &task, NULL);
    CHECK(!wait_io(&ctx, &cpu, COPY) && clip_result(&ctx, COPY, 0, 0, 0),
          "task exit cannot revive a result already published by CheckIO");
    copy_request(&ctx, end, REQ, STD_SIZE);
    memset(memory + ctx.mem_size, 0xa5, 4);
    unsigned before = begins;
    CHECK(do_io(&ctx, &cpu, end) == IOERR_BADLENGTH && begins == before,
          "a full declaration cannot extend a copy beyond program memory");
    close_device(&ctx, &cpu, REQ);
    m68k_write16(&ctx, end + MSG_LENGTH, 0);
    CHECK(!open_device(&ctx, &cpu, CLIPBOARD, end, 0, PORT) &&
          do_io(&ctx, &cpu, end) == IOERR_BADLENGTH && begins == before,
          "an unset length cannot extend an open beyond program memory");
    command(&ctx, end, CMD_WRITE);
    m68k_write32(&ctx, end + IO_DATA, POOL);
    m68k_write32(&ctx, end + IO_LENGTH, 1);
    CHECK(!do_io(&ctx, &cpu, end) && !clipboard.input_id, "a boundary request starts a write");
    command(&ctx, end, CMD_UPDATE);
    CHECK(!do_io(&ctx, &cpu, end) && clipboard.input_id == 8 && !clipboard.unit_locks &&
          !memcmp(memory + ctx.mem_size, "\xa5\xa5\xa5\xa5", 4),
          "the boundary request keeps its ID in the twin through update");
    close_device(&ctx, &cpu, end);
    finish(&ctx, "boundary requests released");
}

static void test_clipboard_close_pending(void)
{
    struct M68KEmuContext ctx;
    struct Cpu cpu;
    reset(&ctx, &cpu);
    m68k_write16(&ctx, REQ + MSG_LENGTH, CLIP_SIZE);
    CHECK(!open_device(&ctx, &cpu, CLIPBOARD, REQ, 0, PORT), "open for a pending read");
    /* Force the bounded drain too. The native clipboard normally replies inline. */
    reads_wait = TRUE;
    command(&ctx, REQ, CMD_READ);
    m68k_write32(&ctx, REQ + IO_LENGTH, 2);
    m68k_write32(&ctx, REQ + IO_OFFSET, 3);
    m68k_write32(&ctx, REQ + CLIP_ID, 7);
    send_io(&ctx, &cpu, REQ);
    CHECK(last_begin && !CheckIO(last_begin), "the device still holds the read at close");
    if (last_begin)
    {
        struct IOClipReq *clip = (struct IOClipReq *)last_begin;
        clip->io_Offset = 5;
        clip->io_ClipID = -1;
    }
    close_device(&ctx, &cpu, REQ);
    CHECK(aborts == 1 && closes[CLIPBOARD] == 1 && !io_find(&ctx, REQ) &&
          (BYTE)memory[REQ + IO_ERROR] == IOERR_ABORTED && memory[REQ + MSG_TYPE] == NT_FREEMSG &&
          m68k_read32(&ctx, REQ + IO_OFFSET) == 5 && m68k_read32(&ctx, REQ + CLIP_ID) == (ULONG)-1,
          "close aborts and drains the held read before releasing the open");
    finish(&ctx, "pending clipboard request released");
}

static void test_copy_refusals(void)
{
    static const struct { int device, kind; UWORD cmd; } cases[] = {
        { TRACKDISK, DEV_TRACKDISK, TD_ADDCHANGEINT },
        { TRACKDISK, DEV_TRACKDISK, TD_REMCHANGEINT },
        { TRACKDISK, DEV_TRACKDISK, TD_REMOVE },
        { TRACKDISK, DEV_TRACKDISK, ETD_READ },
        { TRACKDISK, DEV_TRACKDISK, ETD_WRITE },
        { TRACKDISK, DEV_TRACKDISK, ETD_UPDATE },
        { TRACKDISK, DEV_TRACKDISK, ETD_CLEAR },
        { INPUT, DEV_INPUT, IND_ADDEVENT },
        { CLIPBOARD, DEV_CLIPBOARD, CBD_POST },
        { CLIPBOARD, DEV_CLIPBOARD, CBD_CHANGEHOOK },
        { KEYBOARD, DEV_KEYBOARD, KBD_ADDRESETHANDLER },
        { KEYBOARD, DEV_KEYBOARD, KBD_REMRESETHANDLER },
        { KEYBOARD, DEV_KEYBOARD, KBD_RESETHANDLERDONE }
    };
    struct M68KEmuContext ctx;
    struct Cpu cpu;

    for (unsigned i = 0; i < sizeof(cases) / sizeof(cases[0]); i++)
    {
        int dev = cases[i].device;
        ULONG size = dev == CLIPBOARD ? CLIP_SIZE : STD_SIZE;
        UBYTE original[CLIP_SIZE];

        reset(&ctx, &cpu);
        m68k_write16(&ctx, REQ + MSG_LENGTH, size);
        CHECK(open_device(&ctx, &cpu, dev, REQ, 0, PORT) == 0, device_names[dev]);
        struct M68KIoMap *owner = io_find(&ctx, REQ);
        memcpy(original, memory + REQ, size);
        copy_request(&ctx, COPY, REQ, size);
        if (dev == CLIPBOARD)
        {
            m68k_write32(&ctx, COPY + IO_OFFSET, 23);
            m68k_write32(&ctx, COPY + CLIP_ID, 0x12345678);
        }
        m68k_write32(&ctx, COPY + IO_REPLYPORT, PORT2);
        m68k_write32(&ctx, COPY + IO_DATA, POOL);
        m68k_write32(&ctx, COPY + IO_ACTUAL, 1234);
        command(&ctx, COPY, cases[i].cmd);
        send_io(&ctx, &cpu, COPY);
        struct M68KIoMap *copy = io_find(&ctx, COPY);
        struct MsgPort *port = shadow_lookup(&ctx, PORT2);
        CHECK(copy && owner && port && copy->copy_owner == owner &&
              copy->kind == cases[i].kind && copy->kind == owner->kind &&
              copy->native != owner->native && copy->native->io_Device == owner->native->io_Device &&
              copy->native->io_Unit == owner->native->io_Unit && opens[dev] == 1,
              "the copy inherits the open binding and has its own request");
        if (!copy || !owner || !port)
        {
            m68k_devices_cleanup(&ctx);
            finish(&ctx, "failed copy setup");
            continue;
        }
        struct Message *reply = &copy->native->io_Message;
        if (dev == CLIPBOARD)
            CHECK(reply->mn_Length == sizeof(struct IOClipReq), "a clipboard copy has room for its ID");
        CHECK(!begins && copy->refused && !copy->result_pending && !copy->pending &&
              copy->queued && copy->submitter == &task && reply->mn_ReplyPort == port &&
              port->mp_MsgList.lh_Head == &reply->mn_Node && !((struct IOStdReq *)copy->native)->io_Data &&
              (BYTE)memory[COPY + IO_ERROR] == IOERR_NOCMD && memory[COPY + IO_MSGTYPE] == NT_REPLYMSG,
              "SendIO replies locally to the copied request");
        m68k_AbortIO(&ctx, &cpu);
        dev_AbortIO(&ctx, &cpu);
        CHECK(!aborts && check_io(&ctx, &cpu, COPY) == COPY && copy->queued &&
              wait_io(&ctx, &cpu, COPY) == IOERR_NOCMD && !copy->queued && !copy->submitter &&
              IsListEmpty(&port->mp_MsgList), "poll and abort leave the copy's reply for WaitIO");
        memory[COPY + IO_ERROR] = (UBYTE)IOERR_ABORTED;
        CHECK(wait_io(&ctx, &cpu, COPY) == IOERR_ABORTED, "an idle copy returns the program error");

        memory[COPY + IO_FLAGS] = 0x80;
        dev_BeginIO(&ctx, &cpu);
        struct Message *msg = GetMsg(port);
        CHECK(msg == reply && m68k_ioreq_getmsg(&ctx, msg) == COPY && !copy->queued &&
              !copy->submitter && memory[COPY + IO_FLAGS] == 0x80 &&
              wait_io(&ctx, &cpu, COPY) == IOERR_NOCMD && IsListEmpty(&port->mp_MsgList),
              "non-quick BeginIO replies with the copy and GetMsg consumes it once");
        memory[COPY + IO_FLAGS] = IOF_QUICK | 0x80;
        memory[COPY + IO_ERROR] = 0;
        dev_BeginIO(&ctx, &cpu);
        CHECK((BYTE)memory[COPY + IO_ERROR] == IOERR_NOCMD &&
              memory[COPY + IO_FLAGS] == (IOF_QUICK | 0x80) && !copy->queued &&
              do_io(&ctx, &cpu, COPY) == IOERR_NOCMD && !begins && IsListEmpty(&port->mp_MsgList) &&
              m68k_read32(&ctx, COPY + IO_ACTUAL) == 1234 && m68k_read32(&ctx, COPY + IO_DATA) == POOL,
              "quick BeginIO and DoIO preserve the count and payload without posting");
        if (dev == CLIPBOARD)
        {
            CHECK(m68k_read32(&ctx, COPY + IO_OFFSET) == 23 &&
                  m68k_read32(&ctx, COPY + CLIP_ID) == 0x12345678,
                  "refused clipboard commands preserve the program's offset and ID");
            m68k_write32(&ctx, COPY + IO_OFFSET, 0);
            m68k_write32(&ctx, COPY + CLIP_ID, 0);
        }
        CHECK(!memcmp(original, memory + REQ, size) && !owner->refused && !owner->queued &&
              IsListEmpty(&owner->native->io_Message.mn_ReplyPort->mp_MsgList),
              "the open and its port are untouched");
        command(&ctx, COPY, read_command(dev));
        CHECK(!do_io(&ctx, &cpu, COPY) && begins == 1 && last_begin == copy->native &&
              !copy->refused &&
              m68k_read32(&ctx, COPY + IO_ACTUAL) == (dev == INPUT ? 1234 : device_actual[dev]),
              "an ordinary command on the same copy publishes the count the device leaves");
        command(&ctx, COPY, cases[i].cmd);
        send_io(&ctx, &cpu, COPY);
        close_device(&ctx, &cpu, REQ);
        CHECK(begins == 1 && closes[dev] == 1 && !io_find(&ctx, COPY) &&
              IsListEmpty(&port->mp_MsgList) && !aborts, "owner close collects the unread refusal");
        finish(&ctx, "refused copies leave nothing behind");
    }
}

static void test_copy_refusal_reuse(void)
{
    struct M68KEmuContext ctx;
    struct Cpu cpu;

    reset(&ctx, &cpu);
    CHECK(!open_device(&ctx, &cpu, TRACKDISK, REQ, 0, PORT), "open trackdisk");
    m68k_write16(&ctx, REQ2 + MSG_LENGTH, CLIP_SIZE);
    CHECK(!open_device(&ctx, &cpu, CLIPBOARD, REQ2, 0, PORT2), "open clipboard");
    struct MsgPort *first = shadow_lookup(&ctx, PORT);
    struct MsgPort *second = shadow_lookup(&ctx, PORT2);
    copy_request(&ctx, COPY, REQ, STD_SIZE);
    command(&ctx, COPY, CMD_READ);
    m68k_write32(&ctx, COPY + IO_ACTUAL, 42);
    send_io(&ctx, &cpu, COPY);
    m68k_devices_task_end(&ctx, &task, NULL);
    struct M68KIoMap *copy = io_find(&ctx, COPY);
    CHECK(copy && copy->result_pending && !copy->queued && begins == 1 &&
          ((struct IOStdReq *)copy->native)->io_Actual == device_actual[TRACKDISK] &&
          m68k_read32(&ctx, COPY + IO_ACTUAL) == 42,
          "the copy has an unpublished native count before reuse");
    copy_request(&ctx, COPY, REQ2, CLIP_SIZE);
    m68k_write32(&ctx, COPY + IO_REPLYPORT, 0);
    fail_allocation = 2;
    CHECK(do_io(&ctx, &cpu, COPY) == IOERR_NOCMD && copy && copy->result_pending &&
          copy->copy_owner == io_find(&ctx, REQ) && begins == 1,
          "replacement port allocation failure preserves the saved result");
    copy_request(&ctx, COPY, REQ, STD_SIZE);
    m68k_write32(&ctx, COPY + IO_ACTUAL, 42);
    begins = 0;
    command(&ctx, COPY, TD_ADDCHANGEINT);
    m68k_write32(&ctx, COPY + IO_DATA, POOL);
    send_io(&ctx, &cpu, COPY);
    CHECK(first && !IsListEmpty(&first->mp_MsgList) && !begins && copy &&
          copy->refused && !copy->result_pending && m68k_read32(&ctx, COPY + IO_ACTUAL) == 42,
          "the refusal replaces the saved result without copying its count");
    struct M68KIoMap *owner = io_find(&ctx, REQ);
    if (owner)
    {
        owner->close_deferred = TRUE;
        CHECK(!io_submit_map(&ctx, COPY) && copy && copy->queued && first &&
              first->mp_MsgList.lh_Head == &copy->native->io_Message.mn_Node,
              "a deferred owner blocks reuse before the copy's reply is touched");
        owner->close_deferred = FALSE;
    }
    m68k_write32(&ctx, COPY + IO_REPLYPORT, PORT2);
    command(&ctx, COPY, TD_REMCHANGEINT);
    dev_BeginIO(&ctx, &cpu);
    CHECK(first && second && IsListEmpty(&first->mp_MsgList) && !IsListEmpty(&second->mp_MsgList) &&
          !begins && copy && copy->native->io_Command == TD_REMCHANGEINT &&
          (BYTE)memory[COPY + IO_ERROR] == IOERR_NOCMD,
          "the add is collected on its old port before the remove replies on the new port");
    /* The same command number is native on trackdisk and local on clipboard. */
    copy_request(&ctx, COPY, REQ2, CLIP_SIZE);
    command(&ctx, COPY, CBD_POST);
    m68k_write32(&ctx, COPY + IO_DATA, POOL);
    m68k_write32(&ctx, COPY + IO_UNIT, 0x9999);
    send_io(&ctx, &cpu, COPY);
    CHECK(copy && copy->queued && copy->copy_owner == owner && copy->native->io_Command == TD_REMCHANGEINT,
          "an unmatched replacement leaves the old refusal alone");
    m68k_write32(&ctx, COPY + IO_UNIT, m68k_read32(&ctx, REQ2 + IO_UNIT));
    fail_allocation = 1;
    send_io(&ctx, &cpu, COPY);
    CHECK(copy && copy->queued && copy->copy_owner == owner && second &&
          second->mp_MsgList.lh_Head == &copy->native->io_Message.mn_Node,
          "a failed replacement keeps the old refusal linked");
    send_io(&ctx, &cpu, COPY);
    copy = io_find(&ctx, COPY);
    CHECK(copy && copy->copy_owner == io_find(&ctx, REQ2) && copy->kind == DEV_CLIPBOARD &&
          copy->refused && copy->queued && !begins, "reuse collects the remove before matching the new open");
    m68k_devices_task_end(&ctx, &task, NULL);
    memory[COPY + IO_ERROR] = (UBYTE)IOERR_ABORTED;
    CHECK(second && IsListEmpty(&second->mp_MsgList) && copy && !copy->queued &&
          !copy->result_pending && wait_io(&ctx, &cpu, COPY) == IOERR_ABORTED,
          "task exit collects a refusal whose error was already published");
    copy_request(&ctx, COPY, REQ, STD_SIZE);
    command(&ctx, COPY, TD_MOTOR);
    CHECK(!do_io(&ctx, &cpu, COPY) && begins == 1 && device_of(last_begin) == TRACKDISK,
          "the overlapping trackdisk command reaches its own device");
    m68k_write32(&ctx, COPY + IO_REPLYPORT, 0);
    command(&ctx, COPY, TD_ADDCHANGEINT);
    send_io(&ctx, &cpu, COPY);
    struct M68KHoldWaiter exiting = { .task = &task };
    ULONG slots[2];
    ctx.hold_exiting = &exiting;
    m68k_devices_task_end(&ctx, &task, NULL);
    CHECK(copy && copy->queued && copy->ownport && !copy->submitter &&
          m68k_devices_take_hold(&ctx, &task, slots) && wait_io(&ctx, &cpu, COPY) == IOERR_NOCMD,
          "a private refusal holds the child's request until collection");
    m68k_devices_cleanup(&ctx);
    finish(&ctx, "rebound copies leave nothing behind");
}

static void test_owner_close_in_flight(void)
{
    struct M68KEmuContext ctx;
    struct Cpu cpu;
    struct M68KIoMap *copy;
    struct IORequest *native;

    reset(&ctx, &cpu);
    CHECK(open_device(&ctx, &cpu, TIMER, REQ, UNIT_MICROHZ, PORT) == 0, "open timer.device");
    copy_request(&ctx, COPY, REQ, TR_SIZE);
    m68k_write32(&ctx, COPY + IO_REPLYPORT, PORT2);
    command(&ctx, COPY, TR_ADDREQUEST);
    send_io(&ctx, &cpu, COPY);
    copy = io_find(&ctx, COPY);
    CHECK(copy && copy->native->io_Message.mn_ReplyPort == shadow_lookup(&ctx, PORT2),
          "the copy replies to its own port");

    /* The device finishes on abort: the close collects the copy first. */
    close_device(&ctx, &cpu, REQ);
    CHECK(aborts == 1 && closes[TIMER] == 1 && !io_find(&ctx, COPY) && !io_find(&ctx, REQ),
          "the owner's close aborts and collects the copy, then closes once");
    CHECK((BYTE)ctx.mem[COPY + IO_ERROR] == IOERR_ABORTED && ctx.mem[COPY + MSG_TYPE] == NT_FREEMSG,
          "the copy gets its completion fields");
    finish(&ctx, "the close frees both requests");

    /* The device does not finish: the close defers and frees nothing. */
    reset(&ctx, &cpu);
    CHECK(open_device(&ctx, &cpu, TIMER, REQ, UNIT_MICROHZ, PORT) == 0, "open timer.device again");
    copy_request(&ctx, COPY, REQ, TR_SIZE);
    command(&ctx, COPY, TR_ADDREQUEST);
    send_io(&ctx, &cpu, COPY);
    copy = io_find(&ctx, COPY);
    native = copy ? copy->native : NULL;
    ignore_abort = TRUE;
    close_device(&ctx, &cpu, REQ);
    CHECK(delays >= IO_DRAIN_TICKS && closes[TIMER] == 0 && io_find(&ctx, REQ) &&
          io_find(&ctx, COPY) == copy && copy && copy->native == native && is_live(native),
          "a copy that does not finish keeps itself and its open");
    command(&ctx, REQ, TR_GETSYSTIME);
    CHECK(do_io(&ctx, &cpu, REQ) == IOERR_NOCMD, "the closing open takes no new work");
    copy_request(&ctx, COPY2, REQ, TR_SIZE);
    command(&ctx, COPY2, TR_GETSYSTIME);
    CHECK(do_io(&ctx, &cpu, COPY2) == IOERR_NOCMD && !io_find(&ctx, COPY2),
          "the closing open takes no new copy");
    ignore_abort = FALSE;
    if (native && !CheckIO(native))
        complete(native, 0);
    CHECK(wait_io(&ctx, &cpu, COPY) == 0, "the program collects the late reply");
    close_device(&ctx, &cpu, REQ);
    CHECK(closes[TIMER] == 1 && !io_find(&ctx, REQ) && !io_find(&ctx, COPY),
          "a second close frees the copy and closes the device");
    finish(&ctx, "the deferred close leaves nothing behind");
}

/* The close of the first open timed out on this copy. An equal open made
   later inherits it, and the copy works again. */
static void test_deferred_inheritance(void)
{
    struct M68KEmuContext ctx;
    struct Cpu cpu;

    reset(&ctx, &cpu);
    CHECK(!open_device(&ctx, &cpu, TIMER, REQ, UNIT_VBLANK, PORT), "open the first timer");
    copy_request(&ctx, COPY, REQ, TR_SIZE);
    command(&ctx, COPY, TR_ADDREQUEST);
    send_io(&ctx, &cpu, COPY);
    ignore_abort = TRUE;
    close_device(&ctx, &cpu, REQ);
    CHECK(!closes[TIMER] && io_find(&ctx, COPY)->close_deferred, "the copy defers the close");
    CHECK(!open_device(&ctx, &cpu, TIMER, REQ2, UNIT_VBLANK, PORT2), "open an equal timer");
    complete(last_begin, 0);
    CHECK(!wait_io(&ctx, &cpu, COPY), "collect the late reply");
    close_device(&ctx, &cpu, REQ);
    command(&ctx, COPY, TR_GETSYSTIME);
    CHECK(closes[TIMER] == 1 && !do_io(&ctx, &cpu, COPY) &&
          io_find(&ctx, COPY)->copy_owner == io_find(&ctx, REQ2),
          "the inherited copy takes new work");
    close_device(&ctx, &cpu, REQ2);
    finish(&ctx, "both timers and the copy are released");
}

/* A unit without a handle would read as zero, the unit of another open. */
static void test_open_without_handle(void)
{
    struct M68KEmuContext ctx;
    struct Cpu cpu;

    reset(&ctx, &cpu);
    no_handles = TRUE;
    CHECK(open_device(&ctx, &cpu, TIMER, REQ, UNIT_VBLANK, PORT) == IOERR_OPENFAIL &&
          opens[TIMER] == 1 && closes[TIMER] == 1 && !io_find(&ctx, REQ) &&
          !m68k_read32(&ctx, REQ + IO_DEVICE), "an open without a unit handle fails and closes");
    CHECK(!open_device(&ctx, &cpu, TIMER, REQ, UNIT_MICROHZ, PORT), "a null unit needs no handle");
    no_handles = FALSE;
    close_device(&ctx, &cpu, REQ);
    finish(&ctx, "the failed open leaves nothing behind");
}

static struct M68KEmuContext *peer_ctx;
static struct Cpu *peer_cpu;
static LONG peer_result;

enum submit { WITH_DOIO, WITH_SENDIO, WITH_BEGINIO };
static enum submit submitted;
static void update_first_clip(void)
{
    struct Task *waiter = current_task;
    struct Cpu poll = { 0 };

    delay_hook = NULL;
    CHECK(clipboard.owner == &task && waiter != &task && clipboard.unit_locks == 1 &&
          clipboard.write_id == 1 && !clipboard.updated, "the second writer waits for the first");
    CHECK(submitted == WITH_DOIO || !check_io(peer_ctx, &poll, REQ2), "the waiting write is not done");
    if (submitted == WITH_BEGINIO)
    {
        const struct M68KIoMap *m = io_find(peer_ctx, REQ2);
        CHECK(!wait_io(peer_ctx, &poll, REQ2) && m->queued && m->draining &&
              clip_result(peer_ctx, REQ2, 0, 0, 0),
              "WaitIO returns from a quick write in the device without collecting it");
    }
    current_task = &task;
    command(peer_ctx, REQ, CMD_UPDATE);
    CHECK(!do_io(peer_ctx, peer_cpu, REQ) && clipboard.updated && !clipboard.unit_locks &&
          !clipboard.owner && clip_result(peer_ctx, REQ, 1, 1, -1), "update releases the first write");
    current_task = waiter;
}

static void test_clipboard_openers(enum submit how)
{
    struct M68KEmuContext ctx;
    struct Cpu cpu, peer = { 0 };
    struct Task second = { 0 };

    reset(&ctx, &cpu);
    m68k_write16(&ctx, REQ + MSG_LENGTH, CLIP_SIZE);
    CHECK(!open_device(&ctx, &cpu, CLIPBOARD, REQ, 0, PORT), "first clipboard open");
    command(&ctx, REQ, CMD_WRITE);
    m68k_write32(&ctx, REQ + IO_DATA, POOL);
    m68k_write32(&ctx, REQ + IO_LENGTH, 1);
    CHECK(!do_io(&ctx, &cpu, REQ) && clip_result(&ctx, REQ, 1, 1, 1) &&
          clipboard.owner == &task && clipboard.unit_locks == 1, "the first writer owns the unit");

    current_task = &second;
    m68k_write16(&ctx, REQ2 + MSG_LENGTH, CLIP_SIZE);
    CHECK(!open_device(&ctx, &peer, CLIPBOARD, REQ2, 0, PORT2) && opens[CLIPBOARD] == 2,
          "another task opens the same unit while the write is in progress");
    command(&ctx, REQ2, CMD_WRITE);
    m68k_write32(&ctx, REQ2 + IO_DATA, POOL);
    m68k_write32(&ctx, REQ2 + IO_LENGTH, 1);
    peer_ctx = &ctx;
    peer_cpu = &cpu;
    delay_hook = update_first_clip;
    submitted = how;
    if (how == WITH_DOIO)
        CHECK(!do_io(&ctx, &peer, REQ2), "DoIO gets the unit");
    else if (how == WITH_SENDIO)
    {
        send_io(&ctx, &peer, REQ2);
        CHECK(check_io(&ctx, &peer, REQ2) == REQ2 && !wait_io(&ctx, &peer, REQ2), "SendIO gets the unit");
    }
    else
    {
        memory[REQ2 + IO_FLAGS] = IOF_QUICK;
        peer.a[1] = REQ2;
        dev_BeginIO(&ctx, &peer);
        CHECK(memory[REQ2 + IO_FLAGS] == IOF_QUICK && !memory[REQ2 + IO_ERROR] &&
              !io_find(&ctx, REQ2)->queued, "a quick BeginIO gets the unit");
    }
    CHECK(!delay_hook && lock_held && !clipboard.input_id &&
          clip_result(&ctx, REQ2, 1, 1, 2) &&
          clipboard.owner == &second && clipboard.unit_locks == 1 && !clipboard.updated,
          "the waiting opener starts its own write after update");
    close_device(&ctx, &peer, REQ2);
    CHECK(closes[CLIPBOARD] == 1 && !io_find(&ctx, REQ2) && io_find(&ctx, REQ) &&
          clipboard.owner == &second && clipboard.unit_locks == 1 && clipboard.writing &&
          !clipboard.updated, "CloseDevice during a write leaves the shared unit locked");

    /* The same task can nest the semaphore through the surviving open. */
    command(&ctx, REQ, CMD_WRITE);
    m68k_write32(&ctx, REQ + CLIP_ID, 0);
    m68k_write32(&ctx, REQ + IO_OFFSET, 0);
    CHECK(do_io(&ctx, &peer, REQ) == IOERR_ABORTED && !clipboard.input_id &&
          !m68k_read32(&ctx, REQ + IO_ACTUAL) && m68k_read32(&ctx, REQ + CLIP_ID) == (ULONG)-1 &&
          clipboard.write_id == 3 && clipboard.owner == &second && clipboard.unit_locks == 1,
          "a second new write fails and releases only the nested obtain");
    current_task = &task;
    close_device(&ctx, &cpu, REQ);
    CHECK(closes[CLIPBOARD] == 2, "both opens reached the device");
    finish_with_owner(&ctx, "both clipboard requests released", &second);
}

static void close_first_open(void)
{
    delay_hook = NULL;
    close_device(peer_ctx, peer_cpu, REQ);
    struct M68KIoMap *other = io_find(peer_ctx, REQ2);
    struct M68KIoMap *copy = io_find(peer_ctx, COPY);
    CHECK(other && copy && copy->copy_owner == other && !aborts,
          "the copy moves to the equal open while its close sleeps");
    if (other)
        other->waiting = FALSE;
}

static void test_closing_survivor(void)
{
    struct M68KEmuContext ctx;
    struct Cpu cpu, peer = { 0 };

    reset(&ctx, &cpu);
    CHECK(!open_device(&ctx, &cpu, TIMER, REQ, UNIT_VBLANK, PORT) &&
          !open_device(&ctx, &cpu, TIMER, REQ2, UNIT_VBLANK, PORT2),
          "open equal timers for overlapping closes");
    copy_request(&ctx, COPY, REQ, TR_SIZE);
    command(&ctx, COPY, TR_ADDREQUEST);
    send_io(&ctx, &cpu, COPY);
    io_find(&ctx, REQ2)->waiting = TRUE;
    peer_ctx = &ctx;
    peer_cpu = &peer;
    delay_hook = close_first_open;
    close_device(&ctx, &cpu, REQ2);
    CHECK(!delay_hook && closes[TIMER] == 2 && aborts == 1 && !io_find(&ctx, COPY) &&
          !io_find(&ctx, REQ) && !io_find(&ctx, REQ2),
          "the last close scans again and drains its inherited request once");
    finish(&ctx, "overlapping closes release both opens and their copy");
}

static void move_draining_copy(void)
{
    delay_hook = NULL;
    const struct M68KIoMap *copy = io_find(peer_ctx, COPY);
    CHECK(copy && copy->close_deferred && aborts == 1, "close has aborted the waiting copy");
    CHECK(!open_device(peer_ctx, peer_cpu, TIMER, REQ2, UNIT_VBLANK, PORT2),
          "peer opens an equal timer during close");
    close_device(peer_ctx, peer_cpu, REQ);
    CHECK(copy && copy->copy_owner == io_find(peer_ctx, REQ2) && !io_find(peer_ctx, REQ),
          "peer transfers the copy before the first close wakes");
    /* End the simulated wait before entering the timer collector. */
    io_find(peer_ctx, COPY)->waiting = FALSE;
    CHECK(wait_io(peer_ctx, peer_cpu, COPY) == IOERR_ABORTED, "waiter collects its abort");
}

static void test_moved_copy(void)
{
    struct M68KEmuContext ctx;
    struct Cpu cpu, peer = { 0 };

    reset(&ctx, &cpu);
    CHECK(!open_device(&ctx, &cpu, TIMER, REQ, UNIT_VBLANK, PORT), "open the first timer");
    copy_request(&ctx, COPY, REQ, TR_SIZE);
    command(&ctx, COPY, TR_ADDREQUEST);
    send_io(&ctx, &cpu, COPY);
    io_find(&ctx, COPY)->waiting = TRUE;
    peer_ctx = &ctx;
    peer_cpu = &peer;
    delay_hook = move_draining_copy;
    close_device(&ctx, &cpu, REQ);
    command(&ctx, COPY, TR_GETSYSTIME);
    CHECK(!delay_hook && closes[TIMER] == 1 && !do_io(&ctx, &cpu, COPY) &&
          io_find(&ctx, COPY)->copy_owner == io_find(&ctx, REQ2),
          "the copy works immediately on the surviving open");
    close_device(&ctx, &cpu, REQ2);
    finish(&ctx, "the last timer releases the transferred copy");
}

static void move_finished_copy(void)
{
    delay_hook = NULL;
    const struct M68KIoMap *copy = io_find(peer_ctx, COPY);
    ignore_abort = FALSE;
    complete(copy->native, IOERR_ABORTED);
    CHECK(!open_device(peer_ctx, peer_cpu, TIMER, REQ2, UNIT_VBLANK, PORT2),
          "peer opens an equal timer after the reply arrives");
    close_device(peer_ctx, peer_cpu, REQ);
    CHECK(copy->copy_owner == io_find(peer_ctx, REQ2) && !io_find(peer_ctx, REQ),
          "peer transfers the finished copy");
}

/* The drain succeeds, but the reply now belongs to the surviving open. */
static void test_moved_reply(void)
{
    struct M68KEmuContext ctx;
    struct Cpu cpu, peer = { 0 };

    reset(&ctx, &cpu);
    CHECK(!open_device(&ctx, &cpu, TIMER, REQ, UNIT_VBLANK, PORT), "open the first timer");
    copy_request(&ctx, COPY, REQ, TR_SIZE);
    command(&ctx, COPY, TR_ADDREQUEST);
    send_io(&ctx, &cpu, COPY);
    peer_ctx = &ctx;
    peer_cpu = &peer;
    ignore_abort = TRUE;
    delay_hook = move_finished_copy;
    close_device(&ctx, &cpu, REQ);
    const struct M68KIoMap *copy = io_find(&ctx, COPY);
    const struct MsgPort *port = shadow_lookup(&ctx, PORT);
    CHECK(!delay_hook && closes[TIMER] == 1 && copy && copy->queued && !copy->draining &&
          copy->copy_owner == io_find(&ctx, REQ2) && port &&
          port->mp_MsgList.lh_Head == &copy->native->io_Message.mn_Node,
          "the unread reply stays queued for the surviving open");
    CHECK(wait_io(&ctx, &cpu, COPY) == IOERR_ABORTED, "the program collects the reply");
    close_device(&ctx, &cpu, REQ2);
    finish(&ctx, "the last timer releases the finished copy");
}

static void peer_copies_open(void)
{
    delay_hook = NULL;
    copy_request(peer_ctx, COPY2, REQ, TR_SIZE);
    command(peer_ctx, COPY2, TR_GETSYSTIME);
    peer_result = do_io(peer_ctx, peer_cpu, COPY2);
}

static void test_copy_during_close(void)
{
    struct M68KEmuContext ctx;
    struct Cpu cpu, peer = { 0 };
    struct M68KIoMap *open;

    reset(&ctx, &cpu);
    CHECK(open_device(&ctx, &cpu, TIMER, REQ, UNIT_MICROHZ, PORT) == 0, "open timer.device");
    command(&ctx, REQ, TR_GETSYSTIME);
    CHECK(do_io(&ctx, &cpu, REQ) == 0, "the open reads the time");

    /* A peer's waiter on the open does not return within the bound. While
       the close sleeps, the peer copies the open and uses the copy. */
    open = io_find(&ctx, REQ);
    open->waiting = TRUE;
    peer_ctx = &ctx;
    peer_cpu = &peer;
    peer_result = 1;
    delay_hook = peer_copies_open;
    close_device(&ctx, &cpu, REQ);
    CHECK(peer_result == 0 && io_find(&ctx, COPY2), "a copy made during the close's wait works");
    CHECK(closes[TIMER] == 0 && io_find(&ctx, REQ) == open, "the close defers on the waiter");
    command(&ctx, COPY2, TR_GETSYSTIME);
    CHECK(do_io(&ctx, &cpu, COPY2) == IOERR_NOCMD, "after the close deferred the copy takes no new work");
    open->waiting = FALSE;
    close_device(&ctx, &cpu, REQ);
    CHECK(closes[TIMER] == 1 && !io_find(&ctx, REQ) && !io_find(&ctx, COPY2),
          "the retried close frees the copy and closes once");
    finish(&ctx, "a copy made during a close leaves nothing behind");
}

enum { TAKE_POLL = 1, TAKE_ABORT = 2, TAKE_SPLIT = 4 };
static ULONG taken_addr;
static struct Message *taken_reply;
static unsigned take_how, peer_takes;

static void peer_ends_getmsg(void)
{
    CHECK(m68k_ioreq_getmsg(peer_ctx, taken_reply) == taken_addr, "the peer gets the request");
    peer_takes++;
}

/* The peer runs GetMsg() under the program lock while the waiter sleeps.
   The reply has woken the waiter, which can run before that call ends. */
static void peer_takes_reply(void)
{
    struct IORequest *io = last_begin;

    peer_cpu->a[1] = taken_addr;
    if (take_how & TAKE_ABORT)
        m68k_AbortIO(peer_ctx, peer_cpu);
    if (!CheckIO(io))
        complete(io, IOERR_UNITBUSY);
    if (take_how & TAKE_POLL)
        CHECK(check_io(peer_ctx, peer_cpu, taken_addr) == taken_addr, "the peer polls the result first");
    taken_reply = GetMsg(io->io_Message.mn_ReplyPort);
    if (take_how & TAKE_SPLIT)
        obtain_hook = peer_ends_getmsg;
    else
        peer_ends_getmsg();
}

/* A peer takes the reply to a console read, sent on the open itself or on
   a copy, that another task waits for from the shared port. */
static void test_peer_takes_awaited_reply(void)
{
    struct M68KEmuContext ctx;
    struct Cpu cpu, peer = { 0 };

    reset(&ctx, &cpu);
    CHECK(!open_device(&ctx, &cpu, CONSOLE, REQ, 0, PORT), "open console.device");
    copy_request(&ctx, COPY, REQ, STD_SIZE);
    peer_ctx = &ctx;
    peer_cpu = &peer;
    reads_wait = TRUE;
    for (unsigned i = 0; i < 32; i++)
    {
        const ULONG addr = (i & 16) ? COPY : REQ;
        LONG err;

        take_how = i & 7;
        taken_addr = addr;
        aborts = peer_takes = 0;
        command(&ctx, addr, CMD_READ);
        if (!(i & 8))
            send_io(&ctx, &cpu, addr);
        wait_hook = peer_takes_reply;
        err = (i & 8) ? do_io(&ctx, &cpu, addr) : wait_io(&ctx, &cpu, addr);
        const struct M68KIoMap *m = io_find(&ctx, addr);
        CHECK(peer_takes == 1 && !bad_unlinks && err == ((aborts) ? IOERR_ABORTED : IOERR_UNITBUSY) &&
              (BYTE)memory[addr + IO_ERROR] == err, "the waiter returns the result without another removal");
        CHECK(m && !m->waiting && !m->queued && !m->pending && !m->submitter &&
              IsListEmpty(&m->native->io_Message.mn_ReplyPort->mp_MsgList),
              "the request is idle on an empty port");
    }
    close_device(&ctx, &cpu, REQ);
    finish(&ctx, "shared replies leave nothing behind");
}

static void test_console_keymaps(ULONG unit)
{
    struct M68KEmuContext ctx;
    struct Cpu cpu;
    const UWORD commands[] = { CD_ASKKEYMAP, CD_ASKDEFAULTKEYMAP, CD_SETKEYMAP, CD_SETDEFAULTKEYMAP };
    UBYTE pattern[64];
    reset(&ctx, &cpu);
    CHECK(!open_device(&ctx, &cpu, CONSOLE, REQ, unit, PORT), "open for keymap commands");
    copy_request(&ctx, COPY, REQ, STD_SIZE);
    memset(pattern, 0x5a, sizeof(pattern));
    memcpy(memory + BUFFER, pattern, sizeof(pattern));
    for (unsigned i = 0; i < sizeof(commands) / sizeof(*commands); i++)
        for (ULONG len = 32; len <= 64; len += 32)
        {
            const ULONG addr = len == 32 ? REQ : COPY;
            command(&ctx, addr, commands[i]);
            m68k_write32(&ctx, addr + IO_LENGTH, len);
            m68k_write32(&ctx, addr + IO_ACTUAL, 123);
            m68k_write32(&ctx, addr + IO_DATA, BUFFER);
            CHECK(do_io(&ctx, &cpu, addr) == IOERR_BADLENGTH &&
                  (BYTE)memory[addr + IO_ERROR] == IOERR_BADLENGTH, "DoIO rejects the map");
            send_io(&ctx, &cpu, addr);
            CHECK(check_io(&ctx, &cpu, addr) == addr &&
                  wait_io(&ctx, &cpu, addr) == IOERR_BADLENGTH, "SendIO posts a local error");
            struct MsgPort *port = shadow_lookup(&ctx, PORT);
            memory[addr + IO_FLAGS] = IOF_QUICK;
            dev_BeginIO(&ctx, &cpu);
            CHECK(IsListEmpty(&port->mp_MsgList) &&
                  (BYTE)memory[addr + IO_ERROR] == IOERR_BADLENGTH, "quick refusal has no reply");
            memory[addr + IO_FLAGS] = 0;
            dev_BeginIO(&ctx, &cpu);
            struct Message *reply = GetMsg(port);
            CHECK(reply && m68k_ioreq_getmsg(&ctx, reply) == addr &&
                  (BYTE)memory[addr + IO_ERROR] == IOERR_BADLENGTH, "collect local BeginIO reply");
            CHECK(!begins && !aborts && m68k_read32(&ctx, addr + IO_ACTUAL) == 123 &&
                  m68k_read32(&ctx, addr + IO_DATA) == BUFFER &&
                  !memcmp(pattern, memory + BUFFER, sizeof(pattern)),
                  "no native command or change to the map or count");
        }
    close_device(&ctx, &cpu, REQ);
    finish(&ctx, "keymap refusal leaves no reply behind");
}

static void test_other_kinds(void)
{
    struct M68KEmuContext ctx;
    struct Cpu cpu;
    static const int kinds[] = { KEYBOARD, CONSOLE, INPUT };
    static const ULONG opens_at[] = { REQ, REQ2, REQ3 };

    reset(&ctx, &cpu);
    for (int k = 0; k < 3; k++)
    {
        int dev = kinds[k];

        CHECK(open_device(&ctx, &cpu, dev, opens_at[k], 0, PORT) == 0, device_names[dev]);
        copy_request(&ctx, COPY, opens_at[k], STD_SIZE);
        command(&ctx, COPY, dev == INPUT ? CMD_START : read_command(dev));
        m68k_write32(&ctx, COPY + IO_ACTUAL, 0xffffffff);
        CHECK(do_io(&ctx, &cpu, COPY) == 0 && last_begin && device_of(last_begin) == dev &&
              last_begin != io_find(&ctx, opens_at[k])->native,
              "a copy of a standard request runs on the open's device");
        CHECK(m68k_read32(&ctx, COPY + IO_ACTUAL) == (dev == INPUT ? 0xffffffff : device_actual[dev]),
              "the copy receives the count the device leaves");
    }

    /* The program reuses the copy's memory for a copy of another open. */
    copy_request(&ctx, COPY, REQ2, STD_SIZE);
    command(&ctx, COPY, CMD_READ);
    CHECK(do_io(&ctx, &cpu, COPY) == 0 && device_of(last_begin) == CONSOLE &&
          m68k_read32(&ctx, COPY + IO_ACTUAL) == device_actual[CONSOLE],
          "a reused copy goes to the device it now names");

    /* A read that waits, then the input open closes with it in flight. */
    reads_wait = TRUE;
    copy_request(&ctx, COPY2, REQ, STD_SIZE);
    command(&ctx, COPY2, KBD_READEVENT);
    send_io(&ctx, &cpu, COPY2);
    CHECK(io_find(&ctx, COPY2) && !CheckIO(io_find(&ctx, COPY2)->native),
          "a keyboard copy waits with the device");
    close_device(&ctx, &cpu, REQ3);
    CHECK(closes[INPUT] == 1 && handler_removals == 1 && io_find(&ctx, COPY2),
          "closing input.device removes its handlers once and leaves other copies");
    close_device(&ctx, &cpu, REQ);
    CHECK(closes[KEYBOARD] == 1 && aborts == 1 && !io_find(&ctx, COPY2),
          "closing keyboard.device aborts and frees its copy");
    close_device(&ctx, &cpu, REQ2);
    CHECK(closes[CONSOLE] == 1 && !io_find(&ctx, COPY), "closing console.device frees its copy");
    finish(&ctx, "standard copies leave nothing behind");
}

static void test_input_error(void)
{
    struct M68KEmuContext ctx;
    struct Cpu cpu;

    reset(&ctx, &cpu);
    CHECK(!open_device(&ctx, &cpu, INPUT, REQ, 0, PORT), "open input.device");
    io_find(&ctx, REQ)->native->io_Error = IOERR_BADADDRESS;
    command(&ctx, REQ, CMD_START);
    CHECK(!do_io(&ctx, &cpu, REQ) && !memory[REQ + IO_ERROR],
          "an earlier error is not returned for a command that succeeds");
    close_device(&ctx, &cpu, REQ);
    finish(&ctx, "input request released");
}

static void test_input_intervals(void)
{
    struct M68KEmuContext ctx;
    struct Cpu cpu;

    reset(&ctx, &cpu);
    CHECK(!open_device(&ctx, &cpu, INPUT, REQ, 0, PORT), "open input.device");
    copy_request(&ctx, COPY, REQ, STD_SIZE);
    for (unsigned i = 0; i < 2; i++)
    {
        const ULONG addr = i ? COPY : REQ;
        const struct timeval *set = i ? &key_period : &key_threshold;
        command(&ctx, addr, i ? IND_SETPERIOD : IND_SETTHRESH);
        m68k_write32(&ctx, addr + IO_ACTUAL, i);
        m68k_write32(&ctx, addr + IO_LENGTH, 500000 + i);
        CHECK(!do_io(&ctx, &cpu, addr) && set->tv_secs == i && set->tv_micro == 500000 + i &&
              m68k_read32(&ctx, addr + IO_ACTUAL) == i && m68k_read32(&ctx, addr + IO_LENGTH) == 500000 + i,
              "the device receives the interval and the program keeps it");
    }
    /* These commands take a timerequest: a copy can end with its time. */
    const ULONG end = sizeof(memory) - TR_SIZE;
    copy_request(&ctx, end, REQ, TR_SIZE);
    command(&ctx, end, CMD_START);
    CHECK(do_io(&ctx, &cpu, end) == IOERR_NOCMD, "other commands need a whole standard request");
    command(&ctx, end, IND_SETPERIOD);
    m68k_write32(&ctx, end + IO_ACTUAL, 2);
    m68k_write32(&ctx, end + IO_LENGTH, 300000);
    CHECK(!do_io(&ctx, &cpu, end) && key_period.tv_secs == 2 && key_period.tv_micro == 300000,
          "a copy at the end of program memory sets the key repeat period");
    close_device(&ctx, &cpu, REQ);
    finish(&ctx, "input requests released");
}

static void test_quick_flag(void)
{
    struct M68KEmuContext ctx;
    struct Cpu cpu;

    reset(&ctx, &cpu);
    CHECK(!open_device(&ctx, &cpu, TIMER, REQ, UNIT_VBLANK, PORT), "open for quick requests");
    command(&ctx, REQ, TR_ADDREQUEST);
    memory[REQ + IO_FLAGS] = IOF_QUICK;
    cpu.a[1] = REQ;
    dev_BeginIO(&ctx, &cpu);
    CHECK(!(memory[REQ + IO_FLAGS] & IOF_QUICK) && !check_io(&ctx, &cpu, REQ),
          "the program sees that a queued request was not quick");
    complete(last_begin, 0);
    CHECK(!wait_io(&ctx, &cpu, REQ), "the queued request completes");
    memory[REQ + IO_FLAGS] = IOF_QUICK;
    send_io(&ctx, &cpu, REQ);
    CHECK(!(memory[REQ + IO_FLAGS] & IOF_QUICK), "SendIO clears the quick bit as Exec does");
    complete(last_begin, 0);
    CHECK(!wait_io(&ctx, &cpu, REQ), "the sent request completes");
    close_device(&ctx, &cpu, REQ);
    finish(&ctx, "quick requests collected");
}

static void test_table_pressure(void)
{
    struct M68KEmuContext ctx;
    struct Cpu cpu;
    const ULONG unread = POOL;

    reset(&ctx, &cpu);
    CHECK(open_device(&ctx, &cpu, TIMER, REQ, UNIT_MICROHZ, PORT) == 0, "open timer.device");

    /* A task-exit drain collects the native reply but leaves a result to copy. */
    copy_request(&ctx, COPY, REQ, TR_SIZE);
    command(&ctx, COPY, TR_ADDREQUEST);
    send_io(&ctx, &cpu, COPY);
    struct M68KIoMap *saved = io_find(&ctx, COPY);
    m68k_devices_task_end(&ctx, &task, NULL);
    CHECK(saved && saved->result_pending && !saved->queued && !saved->pending &&
          !memory[COPY + IO_ERROR], "a drained copy keeps its unpublished result");

    /* One copy keeps an uncollected reply on the program's port. */
    copy_request(&ctx, unread, REQ, TR_SIZE);
    command(&ctx, unread, TR_ADDREQUEST);
    send_io(&ctx, &cpu, unread);
    if (io_find(&ctx, unread))
        complete(io_find(&ctx, unread)->native, 0);
    /* CheckIO copies the result out; the reply stays on the port. */
    CHECK(check_io(&ctx, &cpu, unread) == unread, "CheckIO sees the copy done");

    /* More copies than the table holds, each collected. */
    BOOL all = TRUE;
    for (ULONG i = 1; i < M68KEMU_MAX_IOREQS + 4; i++)
    {
        ULONG addr = POOL + 0x40 * i;

        copy_request(&ctx, addr, REQ, TR_SIZE);
        command(&ctx, addr, TR_GETSYSTIME);
        if (do_io(&ctx, &cpu, addr) != 0 || m68k_read32(&ctx, addr + IO_ACTUAL) != SYS_SECS)
            all = FALSE;
    }
    CHECK(all, "idle copies make room for new ones");
    CHECK(saved && io_find(&ctx, COPY) == saved && saved->result_pending &&
          wait_io(&ctx, &cpu, COPY) == IOERR_ABORTED && !saved->result_pending &&
          (BYTE)memory[COPY + IO_ERROR] == IOERR_ABORTED,
          "slot pressure preserves the drained copy until a peer receives its result");
    CHECK(io_find(&ctx, unread) != NULL, "a copy with an uncollected reply keeps its map");
    CHECK(wait_io(&ctx, &cpu, unread) == 0, "and its reply is still collected");

    /* The program opens a device in memory that held an idle copy. */
    ULONG last = POOL + 0x40 * (M68KEMU_MAX_IOREQS + 3);
    CHECK(io_find(&ctx, last) != NULL, "the newest copy is mapped");
    CHECK(open_device(&ctx, &cpu, KEYBOARD, last, 0, PORT) == 0, "open keyboard.device over a copy");
    close_device(&ctx, &cpu, last);
    CHECK(closes[KEYBOARD] == 1 && closes[TIMER] == 0, "that open owns its close");

    /* Context cleanup collects copies, then closes the open once. */
    copy_request(&ctx, COPY, REQ, TR_SIZE);
    command(&ctx, COPY, TR_ADDREQUEST);
    send_io(&ctx, &cpu, COPY);
    m68k_devices_cleanup(&ctx);
    CHECK(closes[TIMER] == 1 && !io_find(&ctx, REQ) && !io_find(&ctx, COPY),
          "cleanup frees the copies and closes the open once");
    finish(&ctx, "cleanup leaves nothing behind");

    /* Cleanup keeps an open whose copy does not finish. */
    reset(&ctx, &cpu);
    CHECK(open_device(&ctx, &cpu, TIMER, REQ, UNIT_MICROHZ, PORT) == 0, "open timer.device again");
    copy_request(&ctx, COPY, REQ, TR_SIZE);
    command(&ctx, COPY, TR_ADDREQUEST);
    send_io(&ctx, &cpu, COPY);
    struct IORequest *native = io_find(&ctx, COPY) ? io_find(&ctx, COPY)->native : NULL;
    ignore_abort = TRUE;
    m68k_devices_cleanup(&ctx);
    CHECK(closes[TIMER] == 0 && io_find(&ctx, REQ) && io_find(&ctx, COPY) && is_live(native),
          "cleanup keeps the open of a copy that does not finish");
    ignore_abort = FALSE;
    if (native && !CheckIO(native))
        complete(native, 0);
    m68k_devices_cleanup(&ctx);
    CHECK(closes[TIMER] == 1 && !io_find(&ctx, REQ) && !io_find(&ctx, COPY),
          "once it finishes, both go");
    finish(&ctx, "the kept requests are freed afterwards");
}

int main(void)
{
    test_delete_copy();
    test_equal_opens();
    test_closing_survivor();
    test_moved_copy();
    test_moved_reply();
    test_copy_reuse();
    test_owned_port();
    test_timer_copy();
    test_refused_copies();
    test_clipboard();
    test_clipboard_errors();
    test_clipboard_openers(WITH_DOIO);
    test_clipboard_openers(WITH_SENDIO);
    test_clipboard_openers(WITH_BEGINIO);
    test_clipboard_stopped();
    test_short_clipboard(STD_SIZE);
    test_short_clipboard(0);
    test_unset_clipboard(FALSE);
    test_unset_clipboard(TRUE);
    test_short_abandoned_read();
    test_short_copy_eviction();
    test_short_address_reuse();
    test_clipboard_bounds();
    test_clipboard_close_pending();
    test_copy_refusals();
    test_copy_refusal_reuse();
    test_owner_close_in_flight();
    test_deferred_inheritance();
    test_open_without_handle();
    test_copy_during_close();
    test_peer_takes_awaited_reply();
    test_other_kinds();
    test_console_keymaps((ULONG)-1);
    test_input_error();
    test_input_intervals();
    test_quick_flag();
    test_table_pressure();
    printf("io_copied_requests: %u checks, %u failures\n", checks, failures);
    return failures ? EXIT_FAILURE : EXIT_SUCCESS;
}
