/*
 * Copyright (C) 2026-2027, The AROS Development Team. All rights reserved.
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
    union {
        struct { WORD x, y; } xy;
        UBYTE keys[4];
        APTR address;
    } ie_position;
    struct timeval ie_TimeStamp;
};
#define ie_X ie_position.xy.x
#define ie_Y ie_position.xy.y

#include "io_copy_map.inc"
#include "console_window.h"
struct M68KChild { ULONG slot; BOOL released; };
struct M68KHoldWaiter {
    struct M68KHoldWaiter *next;
    struct Task *task;
};
struct M68KEmuContext {
    UBYTE *mem;
    ULONG mem_size;
    struct { ULONG depth; } gil;
    BOOL eng_kept, trace_calls, trace_end, faulted;
    char program_name[32];
    struct M68KIoMap ioreqs[M68KEMU_MAX_IOREQS];
    UWORD num_console_units;
    BOOL console_blocks[4];
    struct M68KSysRequestText *sysrequest_texts;
    struct Message *wb_startup;
    struct M68KChild *held_children;
    struct M68KHoldWaiter *hold_exiting;
    struct MsgPort *retired_twins;
    UWORD num_port_twins;
    struct IORequest *paula_holder;
    struct MsgPort *owned_ports[M68KEMU_MAX_OWNED_PORTS];
    UWORD num_owned_ports;
    ULONG pubports[4];
    ULONG num_shadows;
    struct { ULONG m68k_addr; UWORD type; APTR native_ptr; BOOL saved_addr_only; } shadow_map[32];
};
struct M68KThunkEntry {
    int vector;
    IPTR (*handler)(struct M68KEmuContext *, void *);
};
struct Cpu { ULONG a[2], d[2]; };

#include "console_heap.h"

static unsigned checks, failures;
#define CHECK(test, what) do { \
    checks++; \
    if (!(test)) { printf("FAIL line %d: %s\n", __LINE__, what); failures++; } \
} while (0)

/* ---- native allocations ---- */

enum { LEDGER = 128 };
static void *live[LEDGER];
static unsigned live_count, bad_frees, fail_allocation;

/* Reserve freed requests for deterministic reuse, in this order. */
static APTR recycle_request[2], recycled_request[2];

static APTR AllocVec(size_t size, ULONG flags)
{
    if (fail_allocation && !--fail_allocation)
        return NULL;
    void *p;
    const unsigned next = !recycled_request[0];
    if (recycled_request[next] && size == sizeof(struct IOStdReq) + sizeof(struct MsgPort))
    {
        p = recycled_request[next];
        recycled_request[next] = NULL;
        memset(p, 0, size);
    }
    else
        p = calloc(1, size);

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
            const unsigned n = p != recycle_request[0];
            if (p == recycle_request[n])
            {
                recycled_request[n] = p;
                recycle_request[n] = NULL;
            }
            else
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
static unsigned disables;
static void Disable(void) { disables++; }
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
static void m68k_child_hold_clear(const struct M68KEmuContext *ctx, ULONG slot)
{
    if (ctx->held_children && ctx->held_children->slot == slot)
        ctx->held_children->released = TRUE;
}
static void m68k_child_holds_cleanup(const struct M68KEmuContext *ctx, BOOL free_mem) {}
static ULONG M68KEmu_GetA(void *cpu, int reg) { return ((struct Cpu *)cpu)->a[reg]; }
static ULONG M68KEmu_GetD(void *cpu, int reg) { return ((struct Cpu *)cpu)->d[reg]; }
static BOOL lock_held;    /* the program lock, whichever task has it */
static unsigned lock_drops;
static void m68k_gil_release(const struct M68KEmuContext *ctx) { lock_held = FALSE; lock_drops++; }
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
static BOOL task_stopped, stop_later;
static BOOL m68k_task_removed(const struct M68KEmuContext *ctx) { return task_stopped; }
static const BOOL *m68k_task_stop_flag(const struct M68KEmuContext *ctx)
{
    return task_stopped || stop_later ? &task_stopped : NULL;
}
static void m68k_exec_detach(const struct M68KEmuContext *ctx, const struct Task *t) { abort(); }
/* No running CPU: a timer wait takes the native path. */
static BOOL m68k_wait_timer(const struct M68KEmuContext *ctx, const struct M68KIoMap *m) { return FALSE; }
static void m68k_paula_attach(const struct M68KEmuContext *ctx, const struct IORequest *io) { abort(); }
/* Paula can release the program lock while it looks for the holder. */
static void (*paula_hook)(void);
static BOOL m68k_paula_holder(const struct M68KEmuContext *ctx, const struct IORequest *io)
{
    void (*hook)(void) = paula_hook;

    paula_hook = NULL;
    if (hook)
        hook();
    return FALSE;
}
static void m68k_paula_free(const struct M68KEmuContext *ctx) {}
static void AddTime(const struct timeval *d, const struct timeval *s) {}
static void SubTime(const struct timeval *d, const struct timeval *s) {}
static LONG CmpTime(const struct timeval *d, const struct timeval *s) { return 0; }
static void GetSysTime(struct timeval *t) { memset(t, 0, sizeof(*t)); }
static ULONG ReadEClock(struct EClockVal *e) { memset(e, 0, sizeof(*e)); return 0; }
static LONG RawKeyConvert(const struct InputEvent *event, STRPTR str, LONG len, const void *map)
{
    if (len != 1 || map)
        abort();
    *str = 'k';
    return 1;
}

/* Handler installation is outside this fixture: count removals by open. */
static unsigned handler_removals;
static void input_remove_handlers(struct M68KEmuContext *ctx, struct M68KIoMap *m, struct Task *t)
{
    handler_removals++;
}
static void (*control_hook)(void);  /* runs once, while the control has dropped the lock */
static void input_handler_complete(struct M68KEmuContext *ctx, struct M68KIoMap *m, UBYTE flags)
{
    if (!control_hook)
        abort();
    control_hook();
    control_hook = NULL;
    m->native->io_Flags = flags;
    m->native->io_Message.mn_Node.ln_Type = NT_FREEMSG;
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
static struct ConUnit console_units[4];
static BOOL console_live[4];
static BOOL set_up[DEVICES];
static unsigned opens[DEVICES], closes[DEVICES], begins, aborts;
static unsigned closed_in_flight, freed_io_calls, bad_waits, stuck_aborts;
static struct IORequest *last_begin;
static APTR open_window;
static ULONG open_unit;
static unsigned console_calls;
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

    if (i == CONSOLE)
    {
        console_calls++;
        open_window = ((struct IOStdReq *)io)->io_Data;
        open_unit = unit;
        if (unit != (ULONG)-1 && unit != 0 && unit != 1 && unit != 3)
            return IOERR_OPENFAIL;
    }
    if (i < 0 || (i != TIMER && i != CONSOLE && unit) ||
        (i == CLIPBOARD && io->io_Message.mn_Length < sizeof(struct IOClipReq)))
        return IOERR_OPENFAIL;
    io->io_Device = &devices[i];
    /* timer.device keeps the unit number; UNIT_MICROHZ is NULL. */
    io->io_Unit = i == TIMER || i == AUDIO ? (struct Unit *)(IPTR)unit : &units[i];
    if (i == CONSOLE && unit == (ULONG)-1)
        io->io_Unit = (struct Unit *)(intptr_t)-1;
    else if (i == CONSOLE)
    {
        unsigned n = 0;
        while (n < 4 && console_live[n])
            n++;
        if (n == 4)
            abort();
        console_live[n] = TRUE;
        struct ConUnit *u = &console_units[n];
        memset(u, 0, sizeof(*u));
        u->cu_Window = open_window;
        u->cu_XMax = 79;
        u->cu_YMax = 24;
        u->cu_XRSize = 8;
        u->cu_YRSize = 16;
        u->cu_XROrigin = 4;
        u->cu_YROrigin = 12;
        u->cu_XRExtant = 0x1234;
        u->cu_YRExtant = 0x2345;
        u->cu_XMinShrink = 0x3456;
        u->cu_YMinShrink = 0x4567;
        u->cu_XCCP = 0x5678;
        u->cu_YCCP = 0x6789;
        for (unsigned j = 0; j < MAXTABS; j++)
            u->cu_TabStops[j] = 0x1200 + j;
        u->cu_Mask = -2;
        u->cu_FgPen = 7;
        u->cu_BgPen = 8;
        u->cu_AOLPen = 9;
        u->cu_DrawMode = 10;
        u->cu_Obsolete1 = 11;
        u->cu_Obsolete2 = open_window;
        for (unsigned j = 0; j < 8; j++)
            u->cu_Minterms[j] = 0x80 + j;
        u->cu_AlgoStyle = 0x91;
        u->cu_TxFlags = 0x92;
        u->cu_TxHeight = 0x102;
        u->cu_TxWidth = 0x203;
        u->cu_TxBaseline = 0x304;
        u->cu_TxSpacing = -3;
        for (unsigned j = 0; j < 3; j++)
        {
            u->cu_Modes[j] = 0x40 + j;
            u->cu_RawEvents[j] = 0x60 + j;
        }
        u->cu_KeyMapStruct.km_LoCapsable = (const UBYTE *)open_window;
        u->cu_Font = (struct TextFont *)open_window;
        io->io_Unit = (struct Unit *)u;
    }
    opens[i]++;
    return 0;
}

static void (*check_hook)(void);    /* runs once, after a request was seen in flight */
static struct IORequest *CheckIO(struct IORequest *io)
{
    void (*hook)(void) = check_hook;

    if ((io->io_Flags & IOF_QUICK) || io->io_Message.mn_Node.ln_Type != NT_MESSAGE)
        return io;
    check_hook = NULL;
    if (hook)
        hook();
    return NULL;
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
    if (device_of(io) == CONSOLE && io->io_Unit != (struct Unit *)(intptr_t)-1)
    {
        const unsigned n = (unsigned)((struct ConUnit *)io->io_Unit - console_units);
        if (n >= 4 || !console_live[n])
            abort();
        console_live[n] = FALSE;
    }
}

#define TIMERF_REPLYING 0x40        /* private to timer.device */

/* The device finishes a request it kept. */
static void complete(struct IORequest *io, BYTE error)
{
    if (!take_in_flight(io))
        abort();
    io->io_Error = error;
    if (device_of(io) == TIMER)
        io->io_Flags |= TIMERF_REPLYING;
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
    return dev == KEYBOARD ? KBD_READMATRIX : CMD_READ;
}

static struct timeval key_threshold, key_period;

static BOOL typed_first;            /* the device sets the type early and links the node itself */
static void (*begin_hook)(void);    /* runs once, before the device reads the request */
static void BeginIO(struct IORequest *io)
{
    int dev = device_of(io);
    void (*hook)(void) = begin_hook;

    begin_hook = NULL;
    if (hook)
        hook();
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
    if (dev == CONSOLE && io->io_Command == CMD_WRITE)
    {
        struct ConUnit *u = (struct ConUnit *)io->io_Unit;
        u->cu_XCP += 3;
        u->cu_YCP++;
        u->cu_FgPen = 5;
    }
    if ((dev == TIMER && io->io_Command == TR_ADDREQUEST) ||
        (dev != TIMER && reads_wait && (io->io_Command == read_command(dev) ||
                                        (dev == INPUT && io->io_Command == IND_SETPERIOD))))
    {
        for (unsigned i = 0; i < sizeof(in_flight) / sizeof(in_flight[0]); i++)
            if (!in_flight[i])
            {
                in_flight[i] = io;
                io->io_Flags &= ~(dev == TIMER ? IOF_QUICK | TIMERF_REPLYING : IOF_QUICK);
                if (!typed_first)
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
    else if (dev == KEYBOARD && io->io_Command != KBD_READMATRIX)
        io->io_Error = IOERR_NOCMD;
    else if (dev != AUDIO)
        ((struct IOStdReq *)io)->io_Actual = io->io_Command == read_command(dev) ? device_actual[dev] : 0;
    if (!(io->io_Flags & IOF_QUICK))
        ReplyMsg(&io->io_Message);
}

static LONG AbortIO(struct IORequest *io)
{
    aborts++;
    if (!is_live(io))
        freed_io_calls++;
    /* The real device loops here until the node has the reply type. */
    if (device_of(io) == TIMER && (io->io_Flags & TIMERF_REPLYING) &&
        io->io_Message.mn_Node.ln_Type != NT_REPLYMSG)
        stuck_aborts++;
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

/* ---- the program ---- */

#define NAMES 0x100
#define PORT 0x400
#define PORT2 0x440
#define REQ 0x500
#define REQ2 0x560
#define REQ3 0x5c0
#define COPY 0x620
#define COPY2 0x680
#define WIN 0x800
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
static unsigned request_frees;
/* The fixture frees adjacent program blocks in reverse allocation order.
   As in the bridge heap, each size word includes the eight-byte header. */
#define HEAP_HEADER 8
static ULONG heap_next;
static ULONG M68KEmu_HeapAlloc(struct M68KEmuContext *ctx, ULONG size, ULONG flags)
{
    if (size == 296)
        return console_heap_alloc(ctx, size, flags);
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
static void M68KEmu_HeapFree(struct M68KEmuContext *ctx, ULONG addr, ULONG size)
{
    if (size == 296)
    {
        console_heap_free(ctx, addr, size);
        return;
    }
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

struct Window { APTR UserPort, WScreen; struct Image *CheckMark; ULONG Flags; };
#include "io_copy_bridge.inc"

static ULONG shadow_create(struct M68KEmuContext *ctx, const struct M68KStructLayout *layout, APTR p)
{
    return shadow_register(ctx, PORT, p, layout->shadow_type);
}
static unsigned window_copies_freed;
static void shadow_destroy(struct M68KEmuContext *ctx, const struct M68KStructLayout *layout,
                           ULONG addr)
{
    if (layout == shadow_find_layout("Window"))
        window_copies_freed++;
    for (ULONG i = 0; i < ctx->num_shadows; i++)
        if (ctx->shadow_map[i].m68k_addr == addr)
        {
            ctx->shadow_map[i] = ctx->shadow_map[--ctx->num_shadows];
            return;
        }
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
    begins = aborts = delays = handler_removals = stuck_aborts = 0;
    console_calls = 0;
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
    CHECK(live_count == twins && !recycle_request[0] && !recycled_request[0] &&
          !recycle_request[1] && !recycled_request[1], what);
    CHECK(clipboard.owner == owner && clipboard.unit_locks == (owner ? 1 : 0),
          "clipboard lock owner and depth at close");
    CHECK(!ctx->num_console_units && !memchr(ctx->console_blocks, 1, sizeof(ctx->console_blocks)) &&
          !memchr(console_live, 1, sizeof(console_live)), "all console copies and native units freed");
    CHECK(bad_frees == 0 && freed_io_calls == 0 && closed_in_flight == 0 &&
          bad_waits == 0 && bad_unlinks == 0, "nothing is freed twice or used after free");
    CHECK(!stuck_aborts, "no abort finds a replied timer request without its reply type");
    for (ULONG i = 0; i < ctx->num_shadows; i++)
        if (ctx->shadow_map[i].type == SHADOW_PORT_TWIN)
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

static BOOL filled_with(const void *p, UBYTE value, size_t size)
{
    const UBYTE *bytes = p;

    while (size && *bytes == value)
    {
        bytes++;
        size--;
    }
    return !size;
}

static void test_lost_copy_port(void)
{
    struct M68KEmuContext ctx;
    struct Cpu cpu;
    struct Process { struct Task pr_Task; struct MsgPort pr_MsgPort; } child = { 0 };
    struct MsgPort *port = &child.pr_MsgPort;

    reset(&ctx, &cpu);
    CHECK(!open_device(&ctx, &cpu, TIMER, REQ, UNIT_VBLANK, PORT) &&
          !open_device(&ctx, &cpu, TIMER, REQ2, UNIT_VBLANK, PORT), "two equal timer opens");
    current_task = &child.pr_Task;
    NEWLIST(&port->mp_MsgList);
    port->mp_SigTask = current_task;
    shadow_register(&ctx, PORT2, port, 0);
    copy_request(&ctx, COPY, REQ, TR_SIZE);
    m68k_write32(&ctx, COPY + IO_REPLYPORT, PORT2);
    command(&ctx, COPY, TR_ADDREQUEST);
    send_io(&ctx, &cpu, COPY);
    struct M68KIoMap *copy = io_find(&ctx, COPY);
    CHECK(copy && copy->copy_owner == io_find(&ctx, REQ) && copy->submitter == current_task &&
          copy->native->io_Message.mn_ReplyPort == port, "the child submits on its Process port");
    ignore_abort = TRUE;
    m68k_devices_task_end(&ctx, current_task, port);
    current_task = &task;
    CHECK(copy && copy->lost_process_port && copy->close_deferred, "task exit cannot drain the copy");
    /* DOS frees the Process before the device replies. */
    memset(&child, 0xa5, sizeof(child));
    complete(last_begin, IOERR_ABORTED);
    CHECK(filled_with(&child, 0xa5, sizeof(child)), "a late reply leaves the freed Process alone");
    port = copy->native->io_Message.mn_ReplyPort;
    struct Node *node = port->mp_MsgList.lh_Head;
    unsigned before = begins, locks = disables;
    close_device(&ctx, &cpu, REQ);
    CHECK(closes[TIMER] == 1 && copy && copy->copy_owner == io_find(&ctx, REQ2) &&
          copy->lost_process_port && copy->close_deferred, "the copy keeps the lost port on its new open");
    m68k_write32(&ctx, COPY + IO_REPLYPORT, PORT);
    command(&ctx, COPY, TR_GETSYSTIME);
    send_io(&ctx, &cpu, COPY);
    CHECK(do_io(&ctx, &cpu, COPY) == IOERR_NOCMD && begins == before, "the moved copy refuses reuse");
    copy->close_deferred = FALSE;
    dev_BeginIO(&ctx, &cpu);
    CHECK(!io_submit_map(&ctx, COPY) && begins == before && disables == locks &&
          node == &copy->native->io_Message.mn_Node && port->mp_MsgList.lh_Head == node &&
          port->mp_MsgList.lh_TailPred == node && copy->queued,
          "the lost port alone prevents a search or removal on the old list");

    /* Only the fixture still owns the Process and can retire its reply. */
    copy->lost_process_port = FALSE;
    close_device(&ctx, &cpu, REQ2);
    finish(&ctx, "lost port fixture released");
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

struct Image { int unused; };
struct DrawInfo { struct Image *dri_CheckMark; };
static struct Window native_window, second_window;

static void test_copy_reuse(void)
{
    struct M68KEmuContext ctx;
    struct Cpu cpu;
    reset(&ctx, &cpu);
    shadow_register(&ctx, WIN, &native_window, 1);
    m68k_write32(&ctx, REQ2 + IO_DATA, WIN);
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
    CHECK(copy && !copy->waiters && copy != open && copy->native != open->native,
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
    CHECK(wait_io(&ctx, &cpu, COPY) == 0 && !copy->waiters, "WaitIO collects the copy and drops its hold");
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

static void test_clipboard(UWORD length)
{
    struct M68KEmuContext ctx;
    struct Cpu cpu;
    const LONG write_id = 1, read_id = 0x12340001;

    reset(&ctx, &cpu);
    /* Build a full request by hand. */
    memset(memory + REQ, 0, CLIP_SIZE);
    m68k_write16(&ctx, REQ + MSG_LENGTH, length);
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
    CHECK(io_find(&ctx, COPY) && !io_find(&ctx, COPY)->private_clip &&
          clipboard.input_id == read_id + 1, "the copy takes its read ID from program memory");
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
    CHECK(!do_io(&ctx, &cpu, REQ) && m && !m->waiters && m->result_pending && !m->pending &&
          clip_result(&ctx, REQ, 0, 0, 0), "stopped DoIO saves the unpublished ID");
    task_stopped = FALSE;
    CHECK(!wait_io(&ctx, &cpu, REQ) && m && !m->result_pending && clip_result(&ctx, REQ, 0, 0, 7),
          "a surviving waiter collects the DoIO result");

    m68k_write32(&ctx, REQ + CLIP_ID, 0);
    send_io(&ctx, &cpu, REQ);
    task_stopped = TRUE;
    CHECK(!wait_io(&ctx, &cpu, REQ) && m && !m->waiters && m->result_pending && !m->pending && !m->queued &&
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

/* A short declaration protects the following bytes even in a full allocation. */
static void test_short_declaration(BOOL full)
{
    struct M68KEmuContext ctx;
    struct Cpu cpu;
    reset(&ctx, &cpu);
    const ULONG req = M68KEmu_HeapAlloc(&ctx, full ? CLIP_SIZE : STD_SIZE, MEMF_PUBLIC);
    M68KEmu_HeapAlloc(&ctx, 16, MEMF_PUBLIC);
    m68k_write32(&ctx, req + CLIP_ID, 0xa5a5a5a5);
    m68k_write16(&ctx, req + MSG_LENGTH, STD_SIZE);
    CHECK(!open_device(&ctx, &cpu, CLIPBOARD, req, 0, PORT), "open with a short declaration");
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
    finish(&ctx, "request with a short declaration released");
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
    m68k_write16(&ctx, end + MSG_LENGTH, 0);
    command(&ctx, end, CBD_CURRENTREADID);
    CHECK(do_io(&ctx, &cpu, end) == IOERR_BADLENGTH && begins == before &&
          io_find(&ctx, end) && io_find(&ctx, end)->private_clip,
          "an unset length cannot extend a copy beyond program memory");
    close_device(&ctx, &cpu, REQ);
    command(&ctx, end, CBD_CURRENTWRITEID);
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

static void check_refusal(struct M68KEmuContext *ctx, struct Cpu *cpu, ULONG addr, BYTE error,
                          const char *what)
{
    unsigned before = begins;

    memory[addr + IO_ERROR] = 0;
    m68k_write32(ctx, addr + IO_ACTUAL, 0x12345678);
    CHECK(do_io(ctx, cpu, addr) == error && (BYTE)memory[addr + IO_ERROR] == error &&
          begins == before && m68k_read32(ctx, addr + IO_ACTUAL) == 0x12345678, what);
}

static void test_device_queries(void)
{
    static const int kinds[] = { TIMER, CONSOLE, INPUT, KEYBOARD, TRACKDISK, CLIPBOARD, AUDIO };
    struct M68KEmuContext ctx;
    struct Cpu cpu;

    for (unsigned i = 0; i < sizeof(kinds) / sizeof(kinds[0]); i++)
    {
        int dev = kinds[i];
        reset(&ctx, &cpu);
        CHECK(!open_device(&ctx, &cpu, dev, REQ, dev == CONSOLE ? (ULONG)-1 : 0, PORT),
              device_names[dev]);
        command(&ctx, REQ, NSCMD_DEVICEQUERY);
        m68k_write32(&ctx, REQ + IO_DATA, BUFFER);
        m68k_write32(&ctx, REQ + IO_LENGTH, 32);
        check_refusal(&ctx, &cpu, REQ, IOERR_NOCMD, device_names[dev]);
        CHECK(m68k_read32(&ctx, REQ + IO_LENGTH) == 32, "a query leaves the length intact");
        close_device(&ctx, &cpu, REQ);
        finish(&ctx, "query request released");
    }
}

static void test_data_spans(void)
{
    static const struct { int device; UWORD cmd; ULONG length; } cases[] = {
        { TRACKDISK, CMD_READ, 512 },
        { TRACKDISK, CMD_WRITE, 512 },
        { TRACKDISK, TD_FORMAT, 512 },
        { KEYBOARD, KBD_READMATRIX, 16 },
        { CLIPBOARD, CMD_READ, 4 },
        { CLIPBOARD, CMD_WRITE, 4 },
        { CONSOLE, CMD_READ, 4 },
        { CONSOLE, CMD_WRITE, 4 }
    };
    struct M68KEmuContext ctx;
    struct Cpu cpu;

    for (unsigned i = 0; i < sizeof(cases) / sizeof(cases[0]); i++)
    {
        int dev = cases[i].device;
        ULONG length = cases[i].length, data = sizeof(memory) - length;
        reset(&ctx, &cpu);
        if (dev == CONSOLE)
        {
            /* Keep the ConUnit copy clear of the last bytes under test. */
            ctx.console_blocks[0] = TRUE;
            shadow_register(&ctx, WIN, &native_window, 1);
            m68k_write32(&ctx, REQ + IO_DATA, WIN);
        }
        CHECK(!open_device(&ctx, &cpu, dev, REQ, 0, PORT), device_names[dev]);
        if (dev == CONSOLE)
            ctx.console_blocks[0] = FALSE;
        copy_request(&ctx, COPY, REQ, STD_SIZE);
        command(&ctx, COPY, cases[i].cmd);
        m68k_write32(&ctx, COPY + IO_DATA, data);
        m68k_write32(&ctx, COPY + IO_LENGTH, length);
        CHECK(!do_io(&ctx, &cpu, COPY) && begins == 1 && last_begin &&
              ((struct IOStdReq *)last_begin)->io_Data == memory + data &&
              ((struct IOStdReq *)last_begin)->io_Length == length,
              "the last byte of a transfer can be the last byte of program memory");
        m68k_write32(&ctx, COPY + IO_LENGTH, length + 1);
        check_refusal(&ctx, &cpu, COPY, IOERR_BADLENGTH, "one byte beyond the end");
        if (dev == CLIPBOARD && cases[i].cmd == CMD_WRITE)
        {
            command(&ctx, COPY, CMD_UPDATE);
            m68k_write32(&ctx, COPY + IO_LENGTH, 0);
            CHECK(!do_io(&ctx, &cpu, COPY) && clipboard.updated,
                  "the refused write leaves the clipboard transaction intact");
        }
        if (dev == CONSOLE && cases[i].cmd == CMD_WRITE)
        {
            memcpy(memory + data, "abc", 4);
            m68k_write32(&ctx, COPY + IO_LENGTH, (ULONG)-1);
            CHECK(!do_io(&ctx, &cpu, COPY) && begins == 2 && last_begin &&
                  ((struct IOStdReq *)last_begin)->io_Data == memory + data &&
                  ((struct IOStdReq *)last_begin)->io_Length == 3 &&
                  m68k_read32(&ctx, COPY + IO_LENGTH) == (ULONG)-1,
                  "the last byte terminates a console write");
            memcpy(memory + data, "abcd", 4);
            check_refusal(&ctx, &cpu, COPY, IOERR_BADLENGTH, "unterminated console write");
            m68k_write32(&ctx, COPY + IO_DATA, 0);
            check_refusal(&ctx, &cpu, COPY, IOERR_BADLENGTH, "no console string");
        }
        if (dev == TRACKDISK && cases[i].cmd == CMD_READ)
        {
            m68k_write32(&ctx, COPY + IO_LENGTH, (ULONG)-1);
            check_refusal(&ctx, &cpu, COPY, IOERR_BADLENGTH, "a wrapping length is not a string");
            m68k_write32(&ctx, COPY + IO_LENGTH, 0);
            CHECK(!do_io(&ctx, &cpu, COPY) && begins == 2 && last_begin &&
                  ((struct IOStdReq *)last_begin)->io_Data == memory + data &&
                  !((struct IOStdReq *)last_begin)->io_Length, "zero length passes");
            m68k_write32(&ctx, COPY + IO_DATA, sizeof(memory));
            m68k_write32(&ctx, COPY + IO_LENGTH, 1);
            check_refusal(&ctx, &cpu, COPY, IOERR_BADLENGTH, "invalid start is not a null buffer");
        }
        close_device(&ctx, &cpu, REQ);
        finish(&ctx, "buffer checks leave nothing behind");
    }
}

static void test_copy_refusals(void)
{
    static const struct { int device, kind; UWORD cmd; } cases[] = {
        { TRACKDISK, DEV_TRACKDISK, TD_ADDCHANGEINT },
        { TRACKDISK, DEV_TRACKDISK, TD_REMCHANGEINT },
        { TRACKDISK, DEV_TRACKDISK, TD_REMOVE },
        { TRACKDISK, DEV_TRACKDISK, TD_GETGEOMETRY },
        { TRACKDISK, DEV_TRACKDISK, ETD_READ },
        { TRACKDISK, DEV_TRACKDISK, ETD_WRITE },
        { TRACKDISK, DEV_TRACKDISK, ETD_UPDATE },
        { TRACKDISK, DEV_TRACKDISK, ETD_CLEAR },
        { INPUT, DEV_INPUT, IND_ADDEVENT },
        { CLIPBOARD, DEV_CLIPBOARD, CBD_POST },
        { CLIPBOARD, DEV_CLIPBOARD, CBD_CHANGEHOOK },
        { KEYBOARD, DEV_KEYBOARD, KBD_READEVENT },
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
        if (dev == KEYBOARD)
            m68k_write32(&ctx, COPY + IO_LENGTH, 16);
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
    CHECK(!open_device(&ctx, &cpu, CONSOLE, REQ, (ULONG)-1, PORT), "open console.device");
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

static unsigned windows_closed, units_at_close, strips_detached;

static void strip_detach_window(const struct M68KEmuContext *ctx, const struct Window *w) { strips_detached++; }
/* The message copies are outside this fixture. Keep the port checks. */
static BOOL idcmp_release_window(struct M68KEmuContext *ctx, ULONG mw, struct Window *w,
                                 struct MsgPort *port, BOOL closing)
{
    ULONG mp = m68k_read32(ctx, mw + 86);   /* UserPort */
    if (!mp) w->UserPort = NULL;
    if (mp && port && !m68k_devices_detach_port(ctx, port)) return FALSE;
    if (closing && mp && port) shadow_destroy(ctx, shadow_find_layout("MsgPort"), mp);
    return TRUE;
}
static ULONG idcmp_head(const struct M68KEmuContext *ctx, const struct MsgPort *port, BOOL take) { return 0; }
static void idcmp_collected(const struct M68KEmuContext *ctx, ULONG mi) {}
static struct DrawInfo *GetScreenDrawInfo(const void *screen) { return NULL; }
static void FreeScreenDrawInfo(const void *screen, const struct DrawInfo *info) { abort(); }
static void image_free(const struct Image *image) { abort(); }
static void grow_forget(const struct M68KEmuContext *ctx, const struct Window *w) {}
static void requesters_close_window(const struct M68KEmuContext *ctx, ULONG addr) {}
/* Native close deletes the port the Window still has. */
static struct MsgPort *port_at_close, *stripped_port;
static void idcmp_strip(struct MsgPort *port, const struct Window *w)
{
    CHECK(!w->UserPort, "no new input reaches a port that is being stripped");
    stripped_port = port;
}
static void CloseWindow(const struct Window *w)
{
    windows_closed++;
    port_at_close = w->UserPort;
    units_at_close = closes[CONSOLE];
}
#define WFLG_RMBTRAP 1
#define WFLG_REPORTMOUSE 2
#define AROS_ATOMIC_OR(field, mask) ((field) |= (mask))
#define AROS_ATOMIC_AND(field, mask) ((field) &= (mask))
static void m68k_screen_bitmap_flush(const struct M68KEmuContext *ctx) {}
static void (*wait_hook)(void);
static ULONG m68k_port_wait(const struct M68KEmuContext *ctx, ULONG addr) { abort(); }
static struct Message *WaitPort(const struct MsgPort *port) { abort(); }
static ULONG m68k_wait_sigs(const struct M68KEmuContext *ctx, ULONG mask)
{
    if (wait_hook)
        wait_hook();
    else if (console_live[0])
        console_units[0].cu_YMax = 39;
    else
        abort();
    return mask;
}
struct IntuiMessage { struct Message ExecMessage; };
struct NotifyMessage { struct Message message; ULONG nm_Class, nm_Code; };
#define NOTIFY_CLASS 1
#define NOTIFY_CODE 2
static BOOL m68k_port_is_68k(const struct M68KEmuContext *ctx, ULONG addr) { return FALSE; }
static ULONG m68k_port_getmsg(const struct M68KEmuContext *ctx, ULONG addr) { abort(); }
static ULONG m68k_msg_from_native(const struct M68KEmuContext *ctx, const struct Message *msg) { return 0; }
static ULONG m68k_wbstartup_in(const struct M68KEmuContext *ctx, const struct Message *msg) { abort(); }
static ULONG notifymsg_to_m68k(const struct M68KEmuContext *ctx, const struct NotifyMessage *msg) { abort(); }
static ULONG imsg_to_m68k(const struct M68KEmuContext *ctx, const struct IntuiMessage *msg) { abort(); }
struct M68KSysRequestText { struct M68KSysRequestText *next; ULONG window; };
static void free_sysrequest_text(const struct M68KSysRequestText *texts) { abort(); }
static const struct Window *requester = &native_window;
static void FreeSysRequest(const struct Window *w)
{
    CHECK(w == requester, "free the mapped requester");
    windows_closed++;
    units_at_close = closes[CONSOLE];
}
#include "console_thunks.inc"

#include "console_method_defs.inc"
typedef struct Class { const char *cl_ID; struct Class *cl_Super; } Class;
static Class window_class = { "window.class", NULL };
static Class private_class = { NULL, &window_class };
static Class program_class = { "program.window", &private_class };
typedef struct {
    Class *cl;
    struct Window *window;
    ULONG called;
    BOOL keep_open;
    struct M68KEmuContext *ctx;
    unsigned queries, hooks;
} Object;
struct Requester;
struct opGet { ULONG MethodID, opg_AttrID; IPTR *opg_Storage; };
typedef struct opGet *Msg;
#define OCLASS(o) ((o)->cl)
static BOOL GetAttr(ULONG attr, Object *o, IPTR *value)
{
    if (attr != WINDOW_Window)
        abort();
    if (o->cl != &window_class)
    {
        o->hooks++;
        *value = 0;
        return o->cl == &program_class;  /* forwarded zero or outright refusal */
    }
    *value = (IPTR)o->window;
    return TRUE;
}
static IPTR DoMethod(Object *o, ULONG id);
static IPTR CoerceMethodA(const Class *cl, Object *o, const struct opGet *get)
{
    if (get->MethodID != OM_GET)
        return DoMethod(o, get->MethodID);
    if (get->opg_AttrID != WINDOW_Window)
        abort();
    if (cl != &window_class)
        return GetAttr(get->opg_AttrID, o, get->opg_Storage);
    o->queries++;
    *get->opg_Storage = (IPTR)o->window;
    return TRUE;
}
static IPTR (*dispatcher)(Object *, ULONG);
static IPTR DoMethod(Object *o, ULONG id)
{
    if (dispatcher)
        return dispatcher(o, id);
    if (o->called && !(o->called == WM_CLOSE && id == OM_DISPOSE))
        abort();
    o->called = id;
    if (id == WM_ICONIFY && o->keep_open)
        return TRUE;
    if (o->window)
    {
        CloseWindow(o->window);
        o->window = NULL;
    }
    return TRUE;
}
static void DisposeObject(Object *o)
{
    if (o->window)
        CHECK(shadow_lookup(o->ctx, WIN) == o->window &&
              shadow_lookup(o->ctx, WIN + 768) == o->window,
              "both Window mappings survive until the destructor");
    DoMethod(o, OM_DISPOSE);
}
static void shadow_remove(struct M68KEmuContext *ctx, ULONG addr) { shadow_destroy(ctx, NULL, addr); }
static void finish_object_dispose(struct M68KEmuContext *ctx, ULONG mo, const void *o) { shadow_remove(ctx, mo); }
static void sync_gadget(const struct M68KEmuContext *ctx, ULONG mo, const Object *o) { abort(); }
static ULONG value_to_m68k(const struct M68KEmuContext *ctx, IPTR v) { return (ULONG)v; }
static BOOL guest_owned(const struct M68KEmuContext *ctx, ULONG mo) { abort(); }
static BOOL guest_in_new(const struct M68KEmuContext *ctx, ULONG mo) { abort(); }
static void guest_disown(const struct M68KEmuContext *ctx, ULONG mo) { abort(); }
static ULONG guest_method(const struct M68KEmuContext *ctx, ULONG mo, ULONG id, ULONG a, ULONG b) { abort(); }
struct M68KTaskState {
    struct WindowClose *window_dispose;
    UWORD msgdepth;
    struct { APTR obj; Msg native; } msgstack[1];
};
static struct M68KTaskState method_task;
static struct M68KTaskState *m68k_ts(const struct M68KEmuContext *ctx) { return &method_task; }
/* Only this class has a dispatcher in the program. */
static BOOL class_rec(const struct M68KEmuContext *ctx, const Class *cl) { return cl == &program_class; }
/* These close methods carry no attribute list. */
static void native_super_list(const struct M68KEmuContext *ctx, const Class *cl,
                              const struct opGet *msg) {}
#define CoerceMethod(cl, obj, id) DoMethod(obj, id)
#include "console_methods.inc"

static void test_console_open(void)
{
    struct M68KEmuContext ctx, other = {0};
    struct Cpu cpu;
    int foreign_window;
    const ULONG invalid[] = { 0, (ULONG)-1, WIN + 4, WIN + 8, WIN + 12 };
    const ULONG numbers[] = { 0, 1, 3 };

    reset(&ctx, &cpu);
    shadow_register(&other, WIN + 8, &foreign_window, 1);
    shadow_register(&ctx, WIN + 12, &task, 2);
    shadow_register(&ctx, WIN, &native_window, 1);
    for (unsigned i = 0; i < sizeof(invalid) / sizeof(*invalid); i++)
    {
        m68k_write32(&ctx, REQ + IO_DATA, invalid[i]);
        m68k_write32(&ctx, REQ + IO_DEVICE, 123);
        m68k_write32(&ctx, REQ + IO_UNIT, 456);
        CHECK(open_device(&ctx, &cpu, CONSOLE, REQ, 0, PORT) == IOERR_OPENFAIL &&
              !console_calls && !io_find(&ctx, REQ) &&
              !m68k_read32(&ctx, REQ + IO_DEVICE) && !m68k_read32(&ctx, REQ + IO_UNIT) &&
              (BYTE)memory[REQ + IO_ERROR] == IOERR_OPENFAIL &&
              m68k_read32(&ctx, REQ + IO_DATA) == invalid[i],
              "unknown, other-context, sentinel and non-Window addresses fail before native open");
    }
    m68k_write32(&ctx, REQ + IO_DATA, WIN);
    m68k_write32(&ctx, REQ + IO_DEVICE, 123);
    m68k_write32(&ctx, REQ + IO_UNIT, 456);
    CHECK(open_device(&ctx, &cpu, CONSOLE, REQ, 2, 0) == IOERR_OPENFAIL &&
          console_calls == 1 && open_unit == 2 && open_window == &native_window &&
          !live_count && !io_find(&ctx, REQ) && !closes[CONSOLE] &&
          !m68k_read32(&ctx, REQ + IO_DEVICE) && !m68k_read32(&ctx, REQ + IO_UNIT) &&
          (BYTE)memory[REQ + IO_ERROR] == IOERR_OPENFAIL && m68k_read32(&ctx, REQ + IO_DATA) == WIN,
          "native unit rejection releases the request and its private port");
    m68k_write32(&ctx, REQ + IO_DATA, 0xdeadbeef);
    CHECK(open_device(&ctx, &cpu, CONSOLE, REQ, (ULONG)-1, PORT) == 0 &&
          open_unit == (ULONG)-1 && !open_window && !ctx.num_console_units &&
          m68k_read32(&ctx, REQ + IO_UNIT) == (ULONG)-1 &&
          m68k_read32(&ctx, REQ + IO_DATA) == 0xdeadbeef, "library ignores io_Data");
    close_device(&ctx, &cpu, REQ);
    m68k_write32(&ctx, REQ + IO_DATA, WIN);
    CHECK(!open_device(&ctx, &cpu, CONSOLE, REQ, (ULONG)-1, PORT) && !open_window,
          "the library unit ignores even a valid Window address");
    close_device(&ctx, &cpu, REQ);
    const ULONG short_req = sizeof(memory) - 32;
    CHECK(open_device(&ctx, &cpu, CONSOLE, short_req, 0, PORT) == IOERR_OPENFAIL &&
          !open_device(&ctx, &cpu, CONSOLE, short_req, (ULONG)-1, PORT) && !open_window,
          "only the library unit can open without space for io_Data");
    close_device(&ctx, &cpu, short_req);
    for (unsigned i = 0; i < sizeof(numbers) / sizeof(*numbers); i++)
    {
        m68k_write32(&ctx, REQ + IO_DATA, WIN);
        CHECK(open_device(&ctx, &cpu, CONSOLE, REQ, numbers[i], PORT) == 0 &&
              open_unit == numbers[i] && open_window == &native_window &&
              m68k_read32(&ctx, REQ + IO_DATA) == WIN, "native open receives the Window twin");
        copy_request(&ctx, COPY, REQ, STD_SIZE);
        command(&ctx, COPY, CMD_READ);
        m68k_write32(&ctx, COPY + IO_DATA, BUFFER);
        m68k_write32(&ctx, COPY + IO_LENGTH, 1);
        reads_wait = TRUE;
        send_io(&ctx, &cpu, COPY);
        CHECK(last_begin && !CheckIO(last_begin) &&
              last_begin->io_Unit == io_find(&ctx, REQ)->native->io_Unit &&
              ((struct IOStdReq *)last_begin)->io_Data == memory + BUFFER,
              "the copy reads bytes from the same native unit");
        if (last_begin && !CheckIO(last_begin))
        {
            struct IORequest *pending = last_begin;
            struct IOStdReq *read = (struct IOStdReq *)pending;
            command(&ctx, REQ, CMD_WRITE);
            m68k_write32(&ctx, REQ + IO_DATA, BUFFER + 8);
            m68k_write32(&ctx, REQ + IO_LENGTH, 1);
            memory[BUFFER + 8] = '?';
            CHECK(do_io(&ctx, &cpu, REQ) == 0 && last_begin != pending &&
                  last_begin->io_Unit == pending->io_Unit && !CheckIO(pending),
                  "the owner can write while the copy waits for a key");
            *(UBYTE *)read->io_Data = 'k';
            read->io_Actual = 1;
            complete(pending, 0);
        }
        CHECK(wait_io(&ctx, &cpu, COPY) == 0 && memory[BUFFER] == 'k' &&
              m68k_read32(&ctx, COPY + IO_ACTUAL) == 1, "read completes on the copy");
        last_begin = NULL;
        close_device(&ctx, &cpu, REQ);
    }
    finish(&ctx, "console opens release their requests");
}

static void test_console_close(BOOL stall)
{
    struct M68KEmuContext ctx;
    struct Cpu cpu;
    reset(&ctx, &cpu);
    windows_closed = units_at_close = strips_detached = 0;
    shadow_register(&ctx, WIN, &native_window, 1);
    shadow_register(&ctx, WIN + 256, &second_window, 1);
    m68k_write32(&ctx, REQ + IO_DATA, WIN);
    m68k_write32(&ctx, REQ2 + IO_DATA, WIN + 256);
    m68k_write32(&ctx, REQ3 + IO_DATA, WIN);
    CHECK(!open_device(&ctx, &cpu, CONSOLE, REQ3, 3, PORT) &&
          !open_device(&ctx, &cpu, CONSOLE, REQ2, 0, PORT2) &&
          !open_device(&ctx, &cpu, CONSOLE, REQ, 1, PORT), "open units on separate windows");
    copy_request(&ctx, COPY, REQ, STD_SIZE);
    command(&ctx, COPY, CMD_READ);
    m68k_write32(&ctx, COPY + IO_DATA, BUFFER);
    m68k_write32(&ctx, COPY + IO_LENGTH, 1);
    reads_wait = TRUE;
    ignore_abort = stall;
    send_io(&ctx, &cpu, COPY);
    CHECK(last_begin && !CheckIO(last_begin), "copied read pending before window close");
    /* A program can reuse io_Data before it closes the window. */
    m68k_write32(&ctx, REQ + IO_DATA, BUFFER + 8);
    m68k_write32(&ctx, m68k_read32(&ctx, REQ + IO_UNIT) + 34, WIN + 256);
    cpu.a[0] = WIN;
    thunk_intuition_CloseWindow(&ctx, &cpu);
    if (stall)
    {
        CHECK(!windows_closed && !strips_detached && closes[CONSOLE] == 1 &&
              !io_find(&ctx, REQ3) && io_find(&ctx, REQ) &&
              shadow_lookup(&ctx, WIN) == &native_window && io_find(&ctx, COPY) &&
              delays == IO_DRAIN_TICKS, "one unit closed before the stall, the window stays open");
        ignore_abort = FALSE;
        thunk_intuition_CloseWindow(&ctx, &cpu);
    }
    CHECK(aborts && (BYTE)memory[COPY + IO_ERROR] == IOERR_ABORTED &&
          memory[COPY + IO_MSGTYPE] == NT_FREEMSG &&
          IsListEmpty(&((struct MsgPort *)shadow_lookup(&ctx, PORT))->mp_MsgList),
          "the pending read was aborted and its reply collected");
    CHECK(windows_closed == 1 && units_at_close == 2 && !shadow_lookup(&ctx, WIN) &&
          !io_find(&ctx, REQ) && !io_find(&ctx, REQ3) && !io_find(&ctx, COPY) &&
          io_find(&ctx, REQ2), "only this window's units closed before native CloseWindow");
    close_device(&ctx, &cpu, REQ);
    close_device(&ctx, &cpu, COPY);
    CHECK(closes[CONSOLE] == 2, "late closes are harmless");
    CHECK(do_io(&ctx, &cpu, COPY) == IOERR_NOCMD, "the retired copy cannot submit again");
    close_device(&ctx, &cpu, REQ2);
    finish(&ctx, "window close releases the copied read");
}

static void open_console_window(struct M68KEmuContext *ctx, struct Cpu *cpu)
{
    reset(ctx, cpu);
    windows_closed = units_at_close = strips_detached = 0;
    shadow_register(ctx, WIN, &native_window, 1);
    m68k_write32(ctx, REQ + IO_DATA, WIN);
    CHECK(!open_device(ctx, cpu, CONSOLE, REQ, 0, PORT), "open window unit");
}

static void pending_read(struct M68KEmuContext *ctx, struct Cpu *cpu, ULONG addr)
{
    command(ctx, addr, read_command(m68k_read32(ctx, addr + IO_DEVICE) == device_bases[KEYBOARD] ?
                                    KEYBOARD : CONSOLE));
    m68k_write32(ctx, addr + IO_DATA, BUFFER);
    m68k_write32(ctx, addr + IO_LENGTH, 1);
    reads_wait = TRUE;
    send_io(ctx, cpu, addr);
    CHECK(last_begin && !CheckIO(last_begin), "read waits for input");
}

static void peer_frees_requester(void)
{
    delay_hook = NULL;
    CHECK(wait_io(peer_ctx, peer_cpu, REQ) == IOERR_ABORTED, "peer collects the requester read");
    peer_cpu->a[0] = WIN;
    thunk_intuition_FreeSysRequest_m(peer_ctx, peer_cpu);
}

static void test_console_requester(void)
{
    struct M68KEmuContext ctx;
    struct Cpu cpu;
    open_console_window(&ctx, &cpu);
    pending_read(&ctx, &cpu, REQ);
    cpu.a[0] = WIN;
    ignore_abort = TRUE;
    CHECK(!thunk_intuition_FreeSysRequest_m(&ctx, &cpu) && !windows_closed &&
          !closes[CONSOLE] && io_find(&ctx, REQ) && shadow_lookup(&ctx, WIN) == &native_window,
          "FreeSysRequest leaves a busy requester mapped");
    ignore_abort = FALSE;
    CHECK(!thunk_intuition_FreeSysRequest_m(&ctx, &cpu) && windows_closed == 1 &&
          units_at_close == 1 && !io_find(&ctx, REQ) && !shadow_lookup(&ctx, WIN),
          "retry drains the read and closes the unit before freeing the requester");
    finish(&ctx, "requester released after retry");

    struct Cpu peer = { 0 };
    open_console_window(&ctx, &cpu);
    pending_read(&ctx, &peer, REQ);
    io_find(&ctx, REQ)->waiting = TRUE;
    peer_ctx = &ctx;
    peer_cpu = &peer;
    delay_hook = peer_frees_requester;
    cpu.a[0] = WIN;
    thunk_intuition_FreeSysRequest_m(&ctx, &cpu);
    CHECK(!delay_hook && windows_closed == 1 && units_at_close == 1 &&
          !shadow_lookup(&ctx, WIN), "peer free during drain prevents a second free");
    finish(&ctx, "peer released the requester");
}

/* A second device can keep the Window's UserPort busy after the console
   has drained. Retry without closing the same unit twice. */
static void test_console_userport(BOOL sysrequest)
{
    struct M68KEmuContext ctx;
    struct Cpu cpu;
    reset(&ctx, &cpu);
    windows_closed = units_at_close = strips_detached = 0;
    struct MsgPort *port = CreateMsgPort();
    struct Window w = { .UserPort = port };
    shadow_register(&ctx, WIN, &w, 1);
    shadow_register(&ctx, PORT, port, 4);
    m68k_write32(&ctx, WIN + M68K_WIN_USERPORT, PORT);
    m68k_write32(&ctx, REQ + IO_DATA, WIN);
    CHECK(!open_device(&ctx, &cpu, CONSOLE, REQ, 0, PORT) &&
          !open_device(&ctx, &cpu, KEYBOARD, REQ2, 0, PORT), "share the Window's UserPort");
    pending_read(&ctx, &cpu, REQ);
    pending_read(&ctx, &cpu, REQ2);
    IPTR (*const close)(struct M68KEmuContext *, void *) =
        sysrequest ? thunk_intuition_FreeSysRequest_m : thunk_intuition_CloseWindow;
    requester = &w;
    cpu.a[0] = WIN;
    close(&ctx, &cpu);
    CHECK(!windows_closed && !strips_detached && closes[CONSOLE] == 1 &&
          !ctx.num_console_units && !io_find(&ctx, REQ) && aborts == 1 &&
          shadow_lookup(&ctx, WIN) == &w && shadow_lookup(&ctx, PORT) == port &&
          !CheckIO(last_begin), "the keyboard keeps the UserPort and Window live");
    complete(last_begin, 0);
    close(&ctx, &cpu);
    requester = &native_window;
    CHECK(windows_closed == 1 && strips_detached == !sysrequest && closes[CONSOLE] == 1 &&
          !shadow_lookup(&ctx, PORT) && !shadow_lookup(&ctx, WIN) &&
          !io_find(&ctx, REQ2)->native->io_Message.mn_ReplyPort &&
          IsListEmpty(&port->mp_MsgList), "retry detaches the completed keyboard reply");
    DeleteMsgPort(port);
    CHECK(!wait_io(&ctx, &cpu, REQ2), "the saved keyboard result survives port deletion");
    close_device(&ctx, &cpu, REQ2);
    finish(&ctx, "shared UserPort released after retry");
}

/* Model the interval in which the peer has released the program lock
   for WaitIO, or has finished a quick DoIO and is waiting for the lock. */
enum peer_action { CLOSE_DEVICE, CLOSE_WINDOW, FINISH_WRITE, REOPEN_ORIGINAL, REOPEN_COPY, REOPEN_BOTH };
static enum peer_action action;
static void peer_finishes_io(void)
{
    delay_hook = NULL;
    CHECK(!windows_closed && !closes[CONSOLE], "close waits for the peer");
    if (action == FINISH_WRITE)
    {
        io_find(peer_ctx, REQ)->waiting = FALSE;
        return;
    }
    peer_result = wait_io(peer_ctx, peer_cpu, action == REOPEN_ORIGINAL ? REQ : COPY);
    if (action >= REOPEN_ORIGINAL)
    {
        const struct M68KIoMap *slot = io_find(peer_ctx, REQ), *copy = io_find(peer_ctx, COPY);
        struct IORequest *io = slot->native, *copied = action == REOPEN_BOTH ? copy->native : NULL;
        recycle_request[0] = io;
        recycle_request[1] = copied;
        close_device(peer_ctx, peer_cpu, REQ);
        m68k_write32(peer_ctx, REQ + IO_DATA, WIN + 256);
        CHECK(!open_device(peer_ctx, peer_cpu, CONSOLE, REQ, 0, PORT) &&
              io_find(peer_ctx, REQ) == slot && slot->native == io,
              "peer reuses the slot and both request addresses on another window");
        if (action == REOPEN_BOTH)
            copy_request(peer_ctx, COPY, REQ, STD_SIZE);
        pending_read(peer_ctx, peer_cpu, action == REOPEN_BOTH ? COPY : REQ);
        CHECK(action != REOPEN_BOTH || (io_find(peer_ctx, COPY) == copy && copy->native == copied),
              "the new copy reuses the old copy's slot and allocation");
    }
    else if (action == CLOSE_DEVICE)
        close_device(peer_ctx, peer_cpu, REQ);
    else
    {
        peer_cpu->a[0] = WIN;
        thunk_intuition_CloseWindow(peer_ctx, peer_cpu);
    }
}

static void test_console_peer(enum peer_action what)
{
    struct M68KEmuContext ctx;
    struct Cpu cpu, peer = { 0 };
    open_console_window(&ctx, &cpu);
    if (what == FINISH_WRITE)
    {
        command(&ctx, REQ, CMD_WRITE);
        m68k_write32(&ctx, REQ + IO_DATA, BUFFER);
        m68k_write32(&ctx, REQ + IO_LENGTH, 1);
        CHECK(!do_io(&ctx, &peer, REQ), "peer writes synchronously");
        io_find(&ctx, REQ)->waiting = TRUE;
    }
    else if (what == REOPEN_ORIGINAL)
    {
        pending_read(&ctx, &peer, REQ);
        io_find(&ctx, REQ)->waiting = TRUE;
    }
    else
    {
        copy_request(&ctx, COPY, REQ, STD_SIZE);
        pending_read(&ctx, &peer, COPY);
        io_find(&ctx, COPY)->waiting = TRUE;
    }
    if (what >= REOPEN_ORIGINAL)
        shadow_register(&ctx, WIN + 256, &second_window, 1);
    peer_ctx = &ctx;
    peer_cpu = &peer;
    peer_result = 0;
    action = what;
    delay_hook = peer_finishes_io;
    cpu.a[0] = WIN;
    thunk_intuition_CloseWindow(&ctx, &cpu);
    if (what >= REOPEN_ORIGINAL)
    {
        const struct M68KIoMap *m = io_find(&ctx, REQ), *copy = io_find(&ctx, COPY);
        const struct M68KIoMap *reader = what == REOPEN_BOTH ? copy : m;
        CHECK(delays == 1 && !delay_hook && peer_result == IOERR_ABORTED &&
              windows_closed == 1 && units_at_close == 1 && closes[CONSOLE] == 1 &&
              !shadow_lookup(&ctx, WIN) && shadow_lookup(&ctx, WIN + 256) == &second_window &&
              !copy == (what != REOPEN_BOTH) && (!copy || copy->copy_owner == m) &&
              m && m->console_window == &second_window && !m->close_deferred &&
              reader && !reader->close_deferred && reader->queued && !CheckIO(reader->native) && aborts == 1,
              "closing the first window leaves the second window's read pending");
        close_device(&ctx, &peer, REQ);
        CHECK(closes[CONSOLE] == 2 && aborts == 2, "only the peer's close aborts the new read");
        finish(&ctx, "reopened request released");
        return;
    }
    CHECK(delays == 1 && !delay_hook && windows_closed == 1 && strips_detached == 1 &&
          units_at_close == 1 && closes[CONSOLE] == 1 && !shadow_lookup(&ctx, WIN) &&
          !io_find(&ctx, REQ) && !io_find(&ctx, COPY), "peer and closer retire the window once");
    CHECK(what == FINISH_WRITE ? !aborts :
          aborts == 1 && peer_result == IOERR_ABORTED && (BYTE)memory[COPY + IO_ERROR] == IOERR_ABORTED,
          "only a pending read is aborted and the peer collects it");
    finish(&ctx, "peer close leaves no requests");
}

static void peer_posts_other_reply(void)
{
    wait_hook = NULL;
    command(peer_ctx, REQ2, CMD_WRITE);
    send_io(peer_ctx, peer_cpu, REQ2);
}

static void peer_closes_window(void)
{
    wait_hook = peer_posts_other_reply;
    peer_cpu->a[0] = WIN;
    thunk_intuition_CloseWindow(peer_ctx, peer_cpu);
}

static void test_console_port_wait(BOOL wait_port)
{
    struct M68KEmuContext ctx;
    struct Cpu cpu, peer = { 0 };
    open_console_window(&ctx, &cpu);
    CHECK(!open_device(&ctx, &cpu, KEYBOARD, REQ2, 0, PORT), "another device shares the port");
    pending_read(&ctx, &cpu, REQ);
    peer_ctx = &ctx;
    peer_cpu = &peer;
    wait_hook = peer_closes_window;
    cpu.a[0] = PORT;
    cpu.d[0] = 1UL << memory[PORT + 15];
    if (wait_port)
    {
        CHECK(thunk_exec_WaitPort(&ctx, &cpu) == REQ2 && !wait_hook &&
              thunk_exec_GetMsg(&ctx, &cpu) == REQ2, "WaitPort waits again for an unrelated reply");
    }
    else
        CHECK(thunk_exec_Wait_m(&ctx, &cpu) == cpu.d[0] && wait_hook == peer_posts_other_reply,
              "Wait can wake on the port signal");
    wait_hook = NULL;
    CHECK(windows_closed == 1 && units_at_close == 1 && aborts == 1 &&
          (BYTE)memory[REQ + IO_ERROR] == IOERR_ABORTED && !thunk_exec_GetMsg(&ctx, &cpu) &&
          wait_io(&ctx, &cpu, REQ) == IOERR_NOCMD, "close consumed the original read's reply");
    close_device(&ctx, &cpu, REQ2);
    finish(&ctx, "port waiter leaves no requests");
}

static BOOL own_dispose, reuse_window;
static IPTR reopen_in_dispatch(Object *o, ULONG id)
{
    struct M68KEmuContext *ctx = o->ctx;
    struct Cpu cpu = { 0 };
    struct opGet msg = { id, 0, NULL };
    dispatcher = NULL;
    CHECK(!io_find(ctx, REQ) && closes[CONSOLE] == 1, "first drain precedes dispatch");
    m68k_write32(ctx, REQ2 + IO_DATA, WIN);
    CHECK(!open_device(ctx, &cpu, CONSOLE, REQ2, 0, PORT), "dispatcher opens another unit");
    pending_read(ctx, &cpu, REQ2);
    method_task.msgdepth = 1;
    method_task.msgstack[0].obj = o;
    method_task.msgstack[0].native = &msg;
    const IPTR result = forward_close(ctx, WIN + 256, o, &msg, own_dispose);
    method_task.msgdepth = 0;
    method_task.msgstack[0].native = NULL;
    CHECK((shadow_lookup(ctx, WIN) != NULL) == ignore_abort &&
          (shadow_lookup(ctx, WIN + 768) != NULL) == ignore_abort,
          "the dispatcher cannot reach a Window its superclass freed");
    if (reuse_window)
        shadow_register(ctx, WIN, &native_window, 1);
    if (id == OM_DISPOSE)
        CHECK(window_dispose_refused(&method_task, o) == ignore_abort,
              "class hook sees a refused superclass disposal");
    return result;
}

static void test_console_super(ULONG id, BOOL own, BOOL stall, BOOL reuse)
{
    struct M68KEmuContext ctx;
    struct Cpu cpu;
    Object o = { .cl = &program_class, .window = &native_window, .ctx = &ctx };
    const ULONG mo = WIN + 256, msg = WIN + 512;

    open_console_window(&ctx, &cpu);
    shadow_register(&ctx, mo, &o, 31);
    shadow_register(&ctx, WIN + 768, o.window, shadow_find_layout("Window")->shadow_type);
    m68k_write32(&ctx, msg, id);
    own_dispose = own;
    reuse_window = reuse;
    ignore_abort = stall;
    dispatcher = reopen_in_dispatch;
    const IPTR result = do_method(&ctx, mo, &o, msg, NULL, NULL, FALSE);
    CHECK(!dispatcher && !method_task.window_dispose, "dispatcher and disposal scope returned");
    if (stall)
    {
        CHECK(!result && !o.called && !windows_closed && closes[CONSOLE] == 1 &&
              io_find(&ctx, REQ2) && shadow_lookup(&ctx, mo) == &o &&
              shadow_lookup(&ctx, WIN) == &native_window && shadow_lookup(&ctx, WIN + 768) == &native_window,
              "refusal keeps the object and both Window mappings live");
        ignore_abort = FALSE;
        do_method(&ctx, mo, &o, msg, NULL, NULL, FALSE);
    }
    if (reuse)
    {
        CHECK(shadow_lookup(&ctx, WIN) == &native_window,
              "a window opened at the freed address keeps its mapping");
        shadow_remove(&ctx, WIN);
        reuse_window = FALSE;
    }
    CHECK(o.called == id && windows_closed == 1 && units_at_close == 2 &&
          !io_find(&ctx, REQ2) && !shadow_lookup(&ctx, WIN) && !shadow_lookup(&ctx, WIN + 768) &&
          shadow_lookup(&ctx, mo) == (id == OM_DISPOSE ? NULL : &o),
          "superclass closes only after the dispatcher's unit");
    finish(&ctx, "superclass close releases the new unit");
}

static void test_console_method(ULONG id, BOOL direct, Class *cl)
{
    struct M68KEmuContext ctx;
    struct Cpu cpu;
    Object o = { .cl = cl, .window = &native_window, .ctx = &ctx };
    const ULONG mo = WIN + 256, msg = WIN + 512;
    open_console_window(&ctx, &cpu);
    shadow_register(&ctx, mo, &o, 31);
    shadow_register(&ctx, WIN + 768, &native_window, shadow_find_layout("Window")->shadow_type);
    pending_read(&ctx, &cpu, REQ);
    m68k_write32(&ctx, msg, id);
    cpu.a[0] = mo;
    window_copies_freed = 0;
    for (int attempt = 0; attempt < 2; attempt++)
    {
        ignore_abort = !attempt;
        const IPTR result = direct ? m68k_DisposeObject(&ctx, &cpu) :
                      do_method(&ctx, mo, &o, msg, NULL, NULL, FALSE);
        if (!attempt)
            CHECK(!result && !o.called && !windows_closed && !closes[CONSOLE] &&
                  shadow_lookup(&ctx, WIN) == &native_window && shadow_lookup(&ctx, mo) == &o &&
                  io_find(&ctx, REQ), "busy console blocks the native window method");
        else
            CHECK(result == (id != OM_DISPOSE) && o.called == id && windows_closed == 1 &&
                  units_at_close == 1 && !io_find(&ctx, REQ) &&
                  (BYTE)memory[REQ + IO_ERROR] == IOERR_ABORTED &&
                  !shadow_lookup(&ctx, WIN) && !shadow_lookup(&ctx, WIN + 768) &&
                  window_copies_freed == 2 &&
                  shadow_lookup(&ctx, mo) == (id == OM_DISPOSE ? NULL : &o),
                  "native method closes after the unit and only disposal retires the object");
    }
    CHECK(o.queries >= 2 && !o.hooks, "only window.class sees the Window queries");
    close_device(&ctx, &cpu, REQ);
    CHECK(closes[CONSOLE] == 1, "late CloseDevice after a window method does nothing");
    if (id == WM_ICONIFY)
    {
        o = (Object){ .cl = cl, .window = &second_window, .keep_open = TRUE, .ctx = &ctx };
        shadow_register(&ctx, WIN, &second_window, 1);
        m68k_write32(&ctx, REQ + IO_DATA, WIN);
        CHECK(!open_device(&ctx, &cpu, CONSOLE, REQ, 0, PORT), "open a console after iconify");
        CHECK(do_method(&ctx, mo, &o, msg, NULL, NULL, FALSE) && o.called == WM_ICONIFY &&
              o.queries >= 2 && !o.hooks && windows_closed == 1 &&
              shadow_lookup(&ctx, WIN) == &second_window && closes[CONSOLE] == 2 &&
              !io_find(&ctx, REQ), "a second iconify can leave the window open without its console");
    }
    finish(&ctx, "window method releases the request");
}

/* The class frees its Window's own port. A port the program made stays,
   and a request may go on replying to it. */
static void test_class_userport(ULONG id, BOOL program)
{
    struct M68KEmuContext ctx;
    struct Cpu cpu;
    const ULONG mo = WIN + 256, msg = WIN + 512;
    reset(&ctx, &cpu);
    windows_closed = 0;
    CHECK(!open_device(&ctx, &cpu, KEYBOARD, REQ2, 0, PORT), "open with the port");
    struct MsgPort *port = shadow_lookup(&ctx, PORT);
    if (!program)
    {
        port = CreateMsgPort();
        shadow_register(&ctx, PORT2, port, 4);
        m68k_write32(&ctx, REQ2 + IO_REPLYPORT, PORT2);
    }
    struct Window w = { .UserPort = port };
    Object o = { .cl = &window_class, .window = &w, .ctx = &ctx };
    shadow_register(&ctx, WIN, &w, 1);
    shadow_register(&ctx, WIN + 768, &w, shadow_find_layout("Window")->shadow_type);
    shadow_register(&ctx, mo, &o, 31);
    m68k_write32(&ctx, msg, id);
    pending_read(&ctx, &cpu, REQ2);
    const struct M68KIoMap *m = io_find(&ctx, REQ2);
    CHECK(m->native->io_Message.mn_ReplyPort == port, "the read replies to the UserPort");
    do_method(&ctx, mo, &o, msg, NULL, NULL, FALSE);
    if (!program)
    {
        CHECK(!windows_closed && shadow_lookup(&ctx, WIN) == &w && shadow_lookup(&ctx, mo) == &o &&
              !CheckIO(m->native), "the class keeps the window while a request needs its port");
        complete(m->native, 0);
        do_method(&ctx, mo, &o, msg, NULL, NULL, FALSE);
        CHECK(!m->native->io_Message.mn_ReplyPort && IsListEmpty(&port->mp_MsgList) &&
              !shadow_lookup(&ctx, PORT2), "nothing names the port that went with the window");
        DeleteMsgPort(port);
    }
    else
    {
        CHECK(m->native->io_Message.mn_ReplyPort == port && !CheckIO(m->native) && !aborts &&
              shadow_lookup(&ctx, PORT) == port, "the program's port and its read outlive the window");
        complete(m->native, 0);
    }
    CHECK(port_at_close == (program ? NULL : port), "native close deletes only the class's own port");
    CHECK(windows_closed == 1 && !shadow_lookup(&ctx, WIN) && !shadow_lookup(&ctx, WIN + 768) &&
          !wait_io(&ctx, &cpu, REQ2), "the window closes once and the read's result is collected");
    if (id == WM_CLOSE)
        shadow_remove(&ctx, mo);
    close_device(&ctx, &cpu, REQ2);
    finish(&ctx, "class close leaves the request alone");
}

static BOOL reopen_object;
static IPTR refuse_in_dispatch(Object *o, ULONG id)
{
    CHECK(o->window->UserPort, "a program dispatcher still finds the window's port");
    return 0;
}

/* Another window uses the port of a class window. */
static void test_class_shared_port(ULONG id)
{
    struct M68KEmuContext ctx;
    struct Cpu cpu;
    const ULONG mo = WIN + 256, msg = WIN + 512;
    reset(&ctx, &cpu);
    struct MsgPort *port = CreateMsgPort();
    struct Window w = { .UserPort = port }, other = { .UserPort = port };
    Object o = { .cl = &program_class, .window = &w, .ctx = &ctx };
    shadow_register(&ctx, PORT2, port, 4);
    shadow_register(&ctx, WIN, &w, 1);
    shadow_register(&ctx, WIN + 768, &w, shadow_find_layout("Window")->shadow_type);
    shadow_register(&ctx, BUFFER, &other, 1);
    shadow_register(&ctx, mo, &o, 31);
    CHECK(!open_device(&ctx, &cpu, KEYBOARD, REQ2, 0, PORT2), "open with the shared port");
    pending_read(&ctx, &cpu, REQ2);
    struct IORequest *io = io_find(&ctx, REQ2)->native;
    windows_closed = 0;
    port_at_close = stripped_port = NULL;
    if (id != OM_DISPOSE)
    {
        m68k_write32(&ctx, msg, id);
        dispatcher = refuse_in_dispatch;
        do_method(&ctx, mo, &o, msg, NULL, NULL, FALSE);
        dispatcher = NULL;
        o.cl = &window_class;
        o.keep_open = TRUE;
        m68k_write32(&ctx, msg, WM_ICONIFY);
        do_method(&ctx, mo, &o, msg, NULL, NULL, FALSE);
        CHECK(!windows_closed && w.UserPort == port, "a window that stays open keeps its port");
        o.keep_open = FALSE;
        o.called = 0;
        stripped_port = NULL;
    }
    o.cl = &window_class;
    m68k_write32(&ctx, msg, id);
    do_method(&ctx, mo, &o, msg, NULL, NULL, FALSE);
    CHECK(windows_closed == 1 && !port_at_close && stripped_port == port && other.UserPort == port &&
          !shadow_lookup(&ctx, WIN) && !shadow_lookup(&ctx, WIN + 768) &&
          shadow_lookup(&ctx, BUFFER) == &other && shadow_lookup(&ctx, PORT2) == port,
          "native close leaves the port to the other window");
    CHECK(io->io_Message.mn_ReplyPort == port && !CheckIO(io) && !aborts, "the read still replies there");
    complete(io_find(&ctx, REQ2)->native, 0);
    CHECK(!wait_io(&ctx, &cpu, REQ2), "the read's result is collected");
    if (id != OM_DISPOSE)
        shadow_remove(&ctx, mo);
    close_device(&ctx, &cpu, REQ2);
    shadow_remove(&ctx, PORT2);
    DeleteMsgPort(port);
    finish(&ctx, "the port outlives the class window");
}

static void peer_closes_object(void)
{
    const ULONG mo = WIN + 256, msg = WIN + 512;
    Object *o = shadow_lookup(peer_ctx, mo);
    delay_hook = NULL;
    CHECK(wait_io(peer_ctx, peer_cpu, REQ) == IOERR_ABORTED, "peer collects the aborted read");
    m68k_write32(peer_ctx, msg, WM_CLOSE);
    CHECK(do_method(peer_ctx, mo, o, msg, NULL, NULL, FALSE) && !o->window &&
          !shadow_lookup(peer_ctx, WIN) && !shadow_lookup(peer_ctx, WIN + 768) &&
          shadow_lookup(peer_ctx, mo) == o, "peer closes the window and keeps the object");
    if (reopen_object)
    {
        o->window = &second_window;
        shadow_register(peer_ctx, WIN, o->window, 1);
        shadow_register(peer_ctx, WIN + 768, o->window, shadow_find_layout("Window")->shadow_type);
        m68k_write32(peer_ctx, REQ2 + IO_DATA, WIN);
        CHECK(!open_device(peer_ctx, peer_cpu, CONSOLE, REQ2, 0, PORT),
              "peer opens another console on the replacement window");
    }
}

static void test_console_peer_dispose(BOOL reopen)
{
    struct M68KEmuContext ctx;
    struct Cpu cpu, peer = { 0 };
    Object o = { .cl = &program_class, .window = &native_window, .ctx = &ctx };
    const ULONG mo = WIN + 256;
    open_console_window(&ctx, &cpu);
    shadow_register(&ctx, mo, &o, 31);
    shadow_register(&ctx, WIN + 768, o.window, shadow_find_layout("Window")->shadow_type);
    pending_read(&ctx, &peer, REQ);
    io_find(&ctx, REQ)->waiting = TRUE;
    peer_ctx = &ctx;
    peer_cpu = &peer;
    reopen_object = reopen;
    delay_hook = peer_closes_object;
    cpu.a[0] = mo;
    m68k_DisposeObject(&ctx, &cpu);
    CHECK(delays == 1 && !delay_hook && aborts == 1 && !o.hooks && o.called == OM_DISPOSE &&
          windows_closed == (reopen ? 2u : 1u) && units_at_close == windows_closed &&
          closes[CONSOLE] == windows_closed && !shadow_lookup(&ctx, mo) &&
          !shadow_lookup(&ctx, WIN) && !shadow_lookup(&ctx, WIN + 768),
          "disposal completes after peer WM_CLOSE and drains any replacement window");
    finish(&ctx, "peer WM_CLOSE leaves no console open");
}

static void test_console_convert(BOOL library)
{
    struct M68KEmuContext ctx;
    struct Cpu cpu;
    open_console_window(&ctx, &cpu);
    if (library)
        CHECK(!open_device(&ctx, &cpu, CONSOLE, REQ2, (ULONG)-1, PORT2), "keep the library open");
    cpu.a[0] = BUFFER;
    cpu.a[1] = BUFFER + 32;
    cpu.d[1] = 1;
    CHECK(con_RawKeyConvert(&ctx, &cpu) == 1 && memory[BUFFER + 32] == 'k', "live console base");
    cpu.a[0] = WIN;
    thunk_intuition_CloseWindow(&ctx, &cpu);
    cpu.a[0] = BUFFER;
    memory[BUFFER + 32] = 0;
    CHECK(con_RawKeyConvert(&ctx, &cpu) == (library ? 1 : (IPTR)-1) &&
          memory[BUFFER + 32] == (library ? 'k' : 0), "conversion needs a surviving console open");
    if (library)
        close_device(&ctx, &cpu, REQ2);
    finish(&ctx, "conversion leaves no console open");
}

static void test_console_keymaps(ULONG unit)
{
    struct M68KEmuContext ctx;
    struct Cpu cpu;
    const UWORD commands[] = { CD_ASKKEYMAP, CD_ASKDEFAULTKEYMAP, CD_SETKEYMAP, CD_SETDEFAULTKEYMAP };
    UBYTE pattern[64];
    reset(&ctx, &cpu);
    shadow_register(&ctx, WIN, &native_window, 1);
    m68k_write32(&ctx, REQ + IO_DATA, WIN);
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

static void test_console_unit(void)
{
    struct M68KEmuContext ctx;
    struct Cpu cpu;
    reset(&ctx, &cpu);
    shadow_register(&ctx, WIN, &native_window, shadow_find_layout("Window")->shadow_type);
    m68k_write32(&ctx, REQ + IO_DATA, WIN);
    fail_console_alloc = TRUE;
    CHECK(open_device(&ctx, &cpu, CONSOLE, REQ, 0, PORT) == IOERR_OPENFAIL &&
          opens[CONSOLE] == 1 && closes[CONSOLE] == 1 && !ctx.num_console_units &&
          !io_find(&ctx, REQ) && !m68k_read32(&ctx, REQ + IO_UNIT) &&
          !m68k_read32(&ctx, REQ + IO_DEVICE) && (BYTE)memory[REQ + IO_ERROR] == IOERR_OPENFAIL,
          "out of program memory closes the native unit and fails the open");
    fail_console_alloc = FALSE;
    CHECK(!open_device(&ctx, &cpu, CONSOLE, REQ, 0, PORT), "open after allocation failure");
    const ULONG a = m68k_read32(&ctx, REQ + IO_UNIT);
    CHECK(m68k_in_mem(&ctx, a, 296), "ConUnit is readable in program memory");
    if (!m68k_in_mem(&ctx, a, 296))
        return;
    CHECK(m68k_read32(&ctx, a + 34) == WIN &&
          m68k_read16(&ctx, a + 42) == 79 && m68k_read16(&ctx, a + 44) == 24 &&
          m68k_read16(&ctx, a + 46) == 8 && m68k_read16(&ctx, a + 48) == 16 &&
          m68k_read16(&ctx, a + 50) == 4 && m68k_read16(&ctx, a + 52) == 12,
          "window, grid, cell and origin are in 68k layout");
    CHECK(m68k_read16(&ctx, a + 54) == 0x1234 && m68k_read16(&ctx, a + 56) == 0x2345 &&
          m68k_read16(&ctx, a + 58) == 0x3456 && m68k_read16(&ctx, a + 60) == 0x4567 &&
          m68k_read16(&ctx, a + 62) == 0x5678 && m68k_read16(&ctx, a + 64) == 0x6789,
          "raster extent, minimum shrink and character cursor");
    for (unsigned j = 0; j < 80; j++)
        CHECK(m68k_read16(&ctx, a + 98 + 2 * j) == 0x1200 + j, "tab stops in order");
    CHECK(memory[a + 258] == 0xfe && memory[a + 259] == 7 && memory[a + 260] == 8 &&
          memory[a + 261] == 9 && memory[a + 262] == 10, "mask, pens and draw mode");
    CHECK(!memory[a + 263] && !m68k_read32(&ctx, a + 264) &&
          !m68k_read32(&ctx, a + 74) && !m68k_read32(&ctx, a + 276),
          "obsolete fields and native keymap and font addresses are hidden");
    CHECK(memory[a + 280] == 0x91 && memory[a + 281] == 0x92 &&
          m68k_read16(&ctx, a + 282) == 0x102 && m68k_read16(&ctx, a + 284) == 0x203 &&
          m68k_read16(&ctx, a + 286) == 0x304 && m68k_read16(&ctx, a + 288) == 0xfffd,
          "style, flags, height, width, baseline and signed spacing");
    for (unsigned j = 0; j < 8; j++)
        CHECK(memory[a + 268 + j] == 0x80 + j, "minterms");
    for (unsigned j = 0; j < 3; j++)
        CHECK(memory[a + 290 + j] == 0x40 + j && memory[a + 293 + j] == 0x60 + j,
              "modes and raw events");
    m68k_write32(&ctx, REQ2 + IO_DATA, WIN);
    CHECK(!open_device(&ctx, &cpu, CONSOLE, REQ2, 3, PORT2), "second unit on same window");
    const ULONG b = m68k_read32(&ctx, REQ2 + IO_UNIT);
    CHECK(a != b && ctx.num_console_units == 2 && io_find(&ctx, REQ)->open_unit == a &&
          io_find(&ctx, REQ2)->open_unit == b, "the opens save independent unit addresses");

    command(&ctx, REQ, CMD_WRITE);
    m68k_write32(&ctx, REQ + IO_DATA, BUFFER);
    m68k_write32(&ctx, REQ + IO_LENGTH, 3);
    memcpy(memory + BUFFER, "abc", 3);
    send_io(&ctx, &cpu, REQ);
    CHECK(m68k_read16(&ctx, a + 38) == 3 && m68k_read16(&ctx, a + 40) == 1 &&
          memory[a + 259] == 5 && m68k_read32(&ctx, a + 34) == WIN &&
          !m68k_read16(&ctx, b + 38), "SendIO publishes the cursor before collection");
    console_units[0].cu_XCP = 7;
    CHECK(wait_io(&ctx, &cpu, REQ) == 0 && m68k_read16(&ctx, a + 38) == 7,
          "WaitIO refreshes the same unit again");
    copy_request(&ctx, COPY, REQ, STD_SIZE);
    cpu.a[1] = COPY;
    dev_BeginIO(&ctx, &cpu);
    CHECK(m68k_read16(&ctx, a + 38) == 10 && m68k_read16(&ctx, a + 40) == 2,
          "non-quick copied BeginIO updates its owner before GetMsg");
    console_units[0].cu_XCP = 11;
    cpu.a[0] = PORT;
    CHECK(thunk_exec_GetMsg(&ctx, &cpu) == COPY && m68k_read16(&ctx, a + 38) == 11,
          "GetMsg collects the copied reply");
    memory[COPY + IO_FLAGS] = IOF_QUICK;
    dev_BeginIO(&ctx, &cpu);
    CHECK(m68k_read16(&ctx, a + 38) == 14 && !io_find(&ctx, COPY)->queued,
          "quick copied BeginIO refreshes at completion");
    CHECK(!do_io(&ctx, &cpu, REQ) && m68k_read16(&ctx, a + 38) == 17,
          "DoIO completion publishes the cursor");
    console_units[0].cu_XMax = 99;
    CHECK(check_io(&ctx, &cpu, REQ) == REQ && m68k_read16(&ctx, a + 42) == 79,
          "an idle poll has no result to copy out");
    memory[a + 66] = 0xff;
    CHECK(!thunk_exec_GetMsg(&ctx, &cpu) && m68k_read16(&ctx, a + 42) == 99 &&
          !memory[a + 66], "even an empty GetMsg refreshes units and erases program edits");
    cpu.d[0] = 0x100;
    CHECK(thunk_exec_Wait_m(&ctx, &cpu) == 0x100 && m68k_read16(&ctx, a + 44) == 39,
          "Wait sees a resize during the native wait and preserves its mask");
    pending_read(&ctx, &cpu, COPY);
    console_units[0].cu_XMax = 101;
    CHECK(!check_io(&ctx, &cpu, COPY) && m68k_read16(&ctx, a + 42) == 99,
          "an unfinished poll does not refresh the unit");
    complete(last_begin, 0);
    CHECK(check_io(&ctx, &cpu, COPY) == COPY && m68k_read16(&ctx, a + 42) == 101 &&
          !wait_io(&ctx, &cpu, COPY), "a completed poll refreshes without consuming the reply");
    close_device(&ctx, &cpu, COPY);
    CHECK(ctx.num_console_units == 2, "the copy cannot free its owner's unit");
    close_device(&ctx, &cpu, REQ);
    CHECK(ctx.num_console_units == 1 && !console_live[0], "only the closed unit was released");
    shadow_register(&ctx, WIN + 256, &second_window, 1);
    m68k_write32(&ctx, REQ3 + IO_DATA, WIN + 256);
    CHECK(!open_device(&ctx, &cpu, CONSOLE, REQ3, 1, PORT) &&
          m68k_read32(&ctx, REQ3 + IO_UNIT) == a && !m68k_read16(&ctx, a + 38) &&
          m68k_read32(&ctx, a + 34) == WIN + 256 && m68k_read16(&ctx, a + 44) == 24,
          "reused native and program storage gets fresh state for a different window");
    CHECK(!io_find(&ctx, COPY) && io_find(&ctx, REQ3) &&
          io_copy_owner(&ctx, COPY) == io_find(&ctx, REQ3),
          "a retired copy can have the same device and unit as the new open");
    m68k_devices_cleanup(&ctx);
    finish(&ctx, "context teardown frees the remaining units");
}

static BOOL peer_sends_again;

static void peer_sends(void)
{
    send_io(peer_ctx, peer_cpu, taken_addr);
}

/* The peer waits for the same request, and is the first to run again. */
static void peer_collects_first(void)
{
    const struct M68KIoMap *m = io_find(peer_ctx, taken_addr);

    complete(m->native, IOERR_UNITBUSY);
    peer_result = wait_io(peer_ctx, peer_cpu, taken_addr);
    /* The other waiter has seen the completion and queues for the lock. */
    if (peer_sends_again)
        obtain_hook = peer_sends;
}

/* Two tasks wait for one console read, sent on the open itself or on a
   copy. The first waits in WaitIO() or DoIO(), the peer in WaitIO(). */
static void test_two_waiters(void)
{
    struct M68KEmuContext ctx;
    struct Cpu cpu, peer = { 0 };

    reset(&ctx, &cpu);
    CHECK(!open_device(&ctx, &cpu, CONSOLE, REQ, (ULONG)-1, PORT), "open for two waiters");
    copy_request(&ctx, COPY, REQ, STD_SIZE);
    peer_ctx = &ctx;
    peer_cpu = &peer;
    reads_wait = TRUE;
    for (unsigned i = 0; i < 8; i++)
    {
        const ULONG addr = (i & 2) ? COPY : REQ;
        LONG err;

        peer_sends_again = (i & 4) != 0;
        taken_addr = addr;
        aborts = 0;
        peer_result = 1;
        command(&ctx, addr, CMD_READ);
        memory[addr + IO_MSGTYPE] = 0x5a;
        if (!(i & 1))
            send_io(&ctx, &cpu, addr);
        wait_hook = peer_collects_first;
        err = (i & 1) ? do_io(&ctx, &cpu, addr) : wait_io(&ctx, &cpu, addr);
        const struct M68KIoMap *m = io_find(&ctx, addr);
        const struct MsgPort *port = m->native->io_Message.mn_ReplyPort;
        CHECK(peer_result == IOERR_UNITBUSY && !bad_unlinks && !bad_waits &&
              memory[addr + IO_MSGTYPE] == 0x5a,
              "one waiter removes the reply and neither changes the program's node");
        if (peer_sends_again)
        {
            CHECK(err == IOERR_NOCMD && m->queued && m->pending && m->submitter &&
                  !CheckIO(m->native) && !check_io(&ctx, &cpu, addr),
                  "the late waiter leaves the request that was sent again alone");
            complete(m->native, 0);
            CHECK(!wait_io(&ctx, &cpu, addr), "the new command is collected");
        }
        else
            CHECK(err == IOERR_UNITBUSY && (BYTE)memory[addr + IO_ERROR] == err,
                  "both waiters return the result");
        cpu.a[1] = addr;
        m68k_AbortIO(&ctx, &cpu);
        CHECK(check_io(&ctx, &cpu, addr) == addr && !aborts && !bad_unlinks && !m->waiting &&
              wait_io(&ctx, &cpu, addr) == (peer_sends_again ? 0 : IOERR_UNITBUSY) &&
              !m->queued && !m->submitter && IsListEmpty(&port->mp_MsgList),
              "poll, abort and a later wait find an idle request");
    }

    /* Another task's DoIO() is still inside the device's BeginIO(). */
    struct M68KIoMap *open = io_find(&ctx, REQ);
    open->native->io_Flags = IOF_QUICK;
    open->native->io_Message.mn_Node.ln_Type = 0;
    open->waiting = TRUE;
    wait_io(&ctx, &cpu, REQ);
    CHECK(!open->native->io_Message.mn_Node.ln_Type && open->waiting,
          "a waiter leaves the node and the mark of a running command alone");
    open->waiting = FALSE;
    close_device(&ctx, &cpu, REQ);
    finish(&ctx, "two waiters leave nothing behind");
}

/* The peer collects the reply, and the program sends the request again
   while the late waiter queues for the lock. */
enum { LATE_REPLY, LATE_STOP, LATE_POLLED_STOP };
static unsigned late_case;

static void reply_after_check(void)
{
    complete(io_find(peer_ctx, taken_addr)->native, 0);
}

static void late_send(void)
{
    send_io(peer_ctx, peer_cpu, taken_addr);
    if (late_case == LATE_REPLY)
        check_hook = reply_after_check;
    else
        task_stopped = TRUE;
}

static void late_first_reply(void)
{
    delay_hook = NULL;
    complete(io_find(peer_ctx, taken_addr)->native, IOERR_UNITBUSY);
    peer_result = wait_io(peer_ctx, peer_cpu, taken_addr);
    task_stopped = late_case == LATE_POLLED_STOP;
    obtain_hook = late_send;
}

static void test_late_waiter(void)
{
    struct M68KEmuContext ctx;
    struct Cpu cpu, peer = { 0 };
    struct Task other = { 0 };

    reset(&ctx, &cpu);
    CHECK(!open_device(&ctx, &cpu, CONSOLE, REQ, (ULONG)-1, PORT), "open for a late waiter");
    copy_request(&ctx, COPY, REQ, STD_SIZE);
    peer_ctx = &ctx;
    peer_cpu = &peer;
    reads_wait = TRUE;
    for (unsigned i = 0; i < 12; i++)
    {
        const ULONG addr = (i & 1) ? COPY : REQ;
        const BOOL synchronous = (i & 2) != 0;
        struct MsgPort *port;
        const struct M68KIoMap *m;
        LONG err;

        late_case = i >> 2;
        /* DoIO() neither polls nor looks at the stop flag. */
        if (synchronous && late_case != LATE_REPLY)
            continue;
        taken_addr = addr;
        aborts = 0;
        stop_later = late_case != LATE_REPLY;
        command(&ctx, addr, CMD_READ);
        if (!synchronous)
            send_io(&ctx, &cpu, addr);
        if (late_case == LATE_POLLED_STOP)
        {
            shadow_lookup(&ctx, PORT);
            io_find(&ctx, addr)->native->io_Message.mn_ReplyPort->mp_SigTask = &other;
            delay_hook = late_first_reply;
        }
        else
            wait_hook = late_first_reply;
        err = synchronous ? do_io(&ctx, &cpu, addr) : wait_io(&ctx, &cpu, addr);
        m = io_find(&ctx, addr);
        port = m->native->io_Message.mn_ReplyPort;
        port->mp_SigTask = &task;
        CHECK(!wait_hook && !delay_hook && !obtain_hook && !check_hook && peer_result == IOERR_UNITBUSY &&
              !aborts && !bad_unlinks && !bad_waits, "the late waiter ran after the request was sent again");
        task_stopped = stop_later = FALSE;
        CHECK(err == IOERR_NOCMD && m->queued && m->pending && m->submitter && !m->result_pending &&
              m->native->io_Message.mn_Node.ln_Type == (late_case == LATE_REPLY ? NT_REPLYMSG : NT_MESSAGE),
              "a late waiter leaves the new command alone");
        if (late_case != LATE_REPLY)
            complete(m->native, 0);
        CHECK(!wait_io(&ctx, &cpu, addr) && IsListEmpty(&port->mp_MsgList) && !bad_unlinks,
              "the new reply is collected once");
    }
    close_device(&ctx, &cpu, REQ);
    finish(&ctx, "a late waiter leaves nothing behind");
}

enum late_action { PRESSURE, CLOSE_LATE, RESEND_GETMSG, RESEND_PORT, REARM };
static enum late_action late_action;
static struct Task newer_task;

enum { TAKES_MESSAGE, COLLECTS_FIRST, SENDS_QUICK, REFUSED_QUICK, LEAVES_DOIO, CHILD_CASES };
enum { HELD, UNHELD, LOST_PORT };
static unsigned child_case, leave_end;
static struct Task child_task;
static struct M68KChild exit_child;
static BOOL exit_held;
static UBYTE reused_frame[STD_SIZE];

/* As in the child's exit. Without a hold its stack goes back to the heap,
   where the next owner of the block writes its own data. */
static void child_exits(void)
{
    struct M68KHoldWaiter leaving = { NULL, &child_task };
    ULONG slots[2];

    current_task = &child_task;
    peer_ctx->hold_exiting = &leaving;
    m68k_devices_task_end(peer_ctx, &child_task, NULL);
    exit_held = m68k_devices_take_hold(peer_ctx, &child_task, slots);
    peer_ctx->hold_exiting = NULL;
    if (exit_held)
    {
        exit_child.slot = (ULONG)(io_find(peer_ctx, taken_addr) - peer_ctx->ioreqs);
        CHECK(slots[0] == 1UL << exit_child.slot && !slots[1], "the child holds only its own request");
        peer_ctx->held_children = &exit_child;
    }
    else if (leave_end == HELD)
    {
        memset(memory + taken_addr, 0xa5, STD_SIZE);
        memcpy(reused_frame, memory + taken_addr, STD_SIZE);
    }
    current_task = &task;
}

/* The task in WaitIO() sleeps while the child takes the result and ends. */
static void child_finishes(void)
{
    struct M68KIoMap *m = io_find(peer_ctx, taken_addr);

    delay_hook = NULL;
    current_task = &child_task;
    lock_held = TRUE;
    complete(m->native, 0);
    if (child_case == TAKES_MESSAGE)
    {
        struct Message *reply = GetMsg(m->native->io_Message.mn_ReplyPort);
        CHECK(reply && m68k_ioreq_getmsg(peer_ctx, reply) == taken_addr, "the child takes its reply");
    }
    else
        CHECK(!wait_io(peer_ctx, peer_cpu, taken_addr), "the child collects its own request");
    if (child_case == SENDS_QUICK || child_case == REFUSED_QUICK)
    {
        const unsigned before = begins;

        command(peer_ctx, taken_addr, child_case == SENDS_QUICK ? CMD_CLEAR : NSCMD_DEVICEQUERY);
        memory[taken_addr + IO_FLAGS] = IOF_QUICK;
        peer_cpu->a[1] = taken_addr;
        dev_BeginIO(peer_ctx, peer_cpu);
        CHECK(!m->queued && m->waiters && begins == before + (child_case == SENDS_QUICK) &&
              m->refused == (child_case == REFUSED_QUICK), "the child's quick request gets through");
    }
    if (leave_end != HELD)
    {
        /* This one was made with AddTask(). A child gets its address later. */
        m->lost_process_port = leave_end == LOST_PORT;
        m68k_devices_task_end(peer_ctx, &child_task, NULL);
        CHECK(!m->submitter, "a task that takes no hold leaves no address behind");
    }
    child_exits();
    lock_held = FALSE;
}

/* The other task enters WaitIO() during the child's DoIO() and is still
   there when the DoIO() returns. One stack cannot interleave the two
   calls, so the fixture counts the waiter and later runs its copy-out. */
static void late_wait_begins(void)
{
    struct M68KIoMap *m = io_find(peer_ctx, taken_addr);

    m->waiters++;
    complete(m->native, 0);
}

static void test_child_leaves_waiter(BOOL audio, ULONG addr, unsigned how, unsigned end)
{
    struct M68KEmuContext ctx;
    struct Cpu cpu, child_cpu = { 0 };
    const ULONG size = audio ? IOA_SIZE : STD_SIZE;

    reset(&ctx, &cpu);
    child_case = how;
    leave_end = end;
    exit_child.released = exit_held = FALSE;
    CHECK(!open_device(&ctx, &cpu, audio ? AUDIO : CONSOLE, REQ, audio ? 0 : (ULONG)-1, PORT),
          "open for a child's read");
    m68k_write16(&ctx, REQ + MSG_LENGTH, size);
    copy_request(&ctx, COPY, REQ, size);
    peer_ctx = &ctx;
    peer_cpu = &child_cpu;
    taken_addr = addr;
    reads_wait = TRUE;
    command(&ctx, addr, CMD_READ);
    current_task = &child_task;
    struct MsgPort *port = shadow_lookup(&ctx, PORT);
    port->mp_SigTask = &child_task;
    if (how == LEAVES_DOIO)
    {
        wait_hook = late_wait_begins;
        CHECK(!do_io(&ctx, &child_cpu, addr) && !wait_hook, "the child's DoIO returns first");
        child_exits();
        struct M68KIoMap *m = io_find(&ctx, addr);
        if (!audio)
            m68k_ioreq_out(&ctx, m->native);
        io_waiter_done(&ctx, m, addr);
    }
    else
    {
        send_io(&ctx, &child_cpu, addr);
        current_task = &task;
        delay_hook = child_finishes;
        CHECK(!wait_io(&ctx, &cpu, addr) || how == REFUSED_QUICK, "the late waiter returns");
        CHECK(!delay_hook, "the child ran during the wait");
    }
    if (end == HELD)
    {
        CHECK(exit_held || !memcmp(reused_frame, memory + addr, STD_SIZE),
              "a late waiter does not write into the freed stack of a child");
        CHECK(exit_held && exit_child.released, "the child's stack stays until the last waiter leaves");
    }
    else
        CHECK(!exit_held, "a child is not held for the request of an earlier task");
    struct M68KIoMap *m = io_find(&ctx, addr);
    CHECK(m && !m->waiters && !m->submitter && !m->queued && !bad_unlinks, "the request is idle again");
    ctx.held_children = NULL;
    /* Only the fixture knows that the port is still there. */
    if (m)
        m->lost_process_port = FALSE;
    close_device(&ctx, &cpu, REQ);
    finish(&ctx, "a child's exit leaves nothing behind");
}

/* A peer enters WaitIO() while the lock is free. As above, the fixture only
   counts it and later runs the end of its call. */
static void peer_begins_wait(void)
{
    struct M68KIoMap *m = io_find(peer_ctx, taken_addr);

    m->waiters++;
    m->waiting = TRUE;
}

static void test_wait_during_exit_drain(void)
{
    struct M68KEmuContext ctx;
    struct Cpu cpu, child_cpu = { 0 };

    reset(&ctx, &cpu);
    CHECK(!open_device(&ctx, &cpu, CONSOLE, REQ, (ULONG)-1, PORT), "open for a wait during the drain");
    peer_ctx = &ctx;
    taken_addr = REQ;
    leave_end = UNHELD;
    reads_wait = TRUE;
    command(&ctx, REQ, CMD_READ);
    struct MsgPort *port = shadow_lookup(&ctx, PORT);
    port->mp_SigTask = &child_task;
    current_task = &child_task;
    send_io(&ctx, &child_cpu, REQ);
    obtain_hook = peer_begins_wait;
    m68k_devices_task_end(&ctx, &child_task, NULL);
    struct M68KIoMap *m = io_find(&ctx, REQ);
    CHECK(!obtain_hook && m->waiters == 1 && m->queued, "the drain leaves the reply to the peer");
    CHECK(!m->submitter && !m->departed, "a task without a hold leaves no address after the drain");
    child_exits();
    CHECK(!exit_held, "a later child is not held for the drained request");
    port->mp_SigTask = &task;
    CHECK(wait_io(&ctx, &cpu, REQ) == IOERR_ABORTED, "the reply is still there");
    io_waiter_done(&ctx, m, REQ);
    ctx.held_children = NULL;
    close_device(&ctx, &cpu, REQ);
    finish(&ctx, "a wait during the drain leaves nothing behind");
}

static void test_wait_during_paula(BOOL with_getmsg, ULONG addr)
{
    struct M68KEmuContext ctx;
    struct Cpu cpu, child_cpu = { 0 };

    reset(&ctx, &cpu);
    CHECK(!open_device(&ctx, &cpu, AUDIO, REQ, 0, PORT), "open for a wait during a Paula call");
    m68k_write16(&ctx, REQ + MSG_LENGTH, IOA_SIZE);
    copy_request(&ctx, COPY, REQ, IOA_SIZE);
    peer_ctx = &ctx;
    taken_addr = addr;
    leave_end = HELD;
    exit_child.released = FALSE;
    command(&ctx, addr, ADCMD_FREE);
    current_task = &child_task;
    struct MsgPort *port = shadow_lookup(&ctx, PORT);
    port->mp_SigTask = &child_task;
    if (with_getmsg)
    {
        send_io(&ctx, &child_cpu, addr);
        struct Message *reply = GetMsg(port);
        paula_hook = peer_begins_wait;
        CHECK(reply && m68k_ioreq_getmsg(&ctx, reply) == addr, "the child takes its audio reply");
    }
    else
    {
        memory[addr + IO_FLAGS] = IOF_QUICK;
        child_cpu.a[1] = addr;
        paula_hook = peer_begins_wait;
        dev_BeginIO(&ctx, &child_cpu);
    }
    struct M68KIoMap *m = io_find(&ctx, addr);
    CHECK(!paula_hook && m->waiters == 1 && !m->queued, "the peer came in during the Paula call");
    child_exits();
    CHECK(exit_held && !exit_child.released, "the peer keeps the child's audio request");
    m->waiting = FALSE;
    io_waiter_done(&ctx, m, addr);
    CHECK(!m->submitter && (!exit_held || exit_child.released), "the peer releases the storage");
    ctx.held_children = NULL;
    port->mp_SigTask = &task;
    close_device(&ctx, &cpu, REQ);
    finish(&ctx, "a wait during a Paula call leaves nothing behind");
}

/* A peer's GetMsg() takes the reply while the exit drain is in Paula, and
   then releases the lock there itself. One stack cannot interleave the two,
   so this leaves the state of that moment and the test finishes the call. */
static struct Message *taken_reply;
static void getmsg_begins(void)
{
    struct M68KIoMap *m = io_find(peer_ctx, taken_addr);

    CHECK(m->draining, "the exit drains the request");
    taken_reply = GetMsg(m->native->io_Message.mn_ReplyPort);
    m->queued = FALSE;
}

static void test_getmsg_during_exit_drain(BOOL child, ULONG addr)
{
    struct M68KEmuContext ctx;
    struct Cpu cpu, sender = { 0 };

    reset(&ctx, &cpu);
    CHECK(!open_device(&ctx, &cpu, AUDIO, REQ, 0, PORT), "open for GetMsg during the exit drain");
    m68k_write16(&ctx, REQ + MSG_LENGTH, IOA_SIZE);
    copy_request(&ctx, COPY, REQ, IOA_SIZE);
    peer_ctx = &ctx;
    taken_addr = addr;
    leave_end = UNHELD;
    taken_reply = NULL;
    command(&ctx, addr, ADCMD_FREE);
    struct MsgPort *port = shadow_lookup(&ctx, PORT);
    port->mp_SigTask = &child_task;
    current_task = &child_task;
    send_io(&ctx, &sender, addr);
    paula_hook = getmsg_begins;
    if (child)
        child_exits();
    else
        m68k_devices_task_end(&ctx, &child_task, NULL);
    struct M68KIoMap *m = io_find(&ctx, addr);
    CHECK(!paula_hook && taken_reply && !m->queued, "the peer took the reply during the drain");
    CHECK(!m->submitter && !m->departed, "the ended task leaves no address on the request");
    current_task = &task;
    peer_begins_wait();
    CHECK(taken_reply && m68k_ioreq_getmsg(&ctx, taken_reply) == addr, "the peer's GetMsg returns");
    child_exits();
    CHECK(!exit_held, "a later child is not held for the request of the ended task");
    m->waiting = FALSE;
    io_waiter_done(&ctx, m, addr);
    ctx.held_children = NULL;
    port->mp_SigTask = &task;
    close_device(&ctx, &cpu, REQ);
    finish(&ctx, "GetMsg during the exit drain leaves nothing behind");
}

/* The end of a close that was already in Paula, and then another open. The
   close would remove the reply a second time, which is a stated limit, so
   the fixture marks the reply free first. */
static void close_ends_during_paula(void)
{
    struct Cpu cpu = { 0 };
    struct M68KIoMap *m = io_find(peer_ctx, taken_addr);

    m->native->io_Message.mn_Node.ln_Type = NT_FREEMSG;
    CHECK(audio_close_finish(peer_ctx, m, FALSE) && !io_find(peer_ctx, taken_addr), "the close frees the request");
    memory[taken_addr + IO_MSGTYPE] = 0x5a;
    CHECK(!open_device(peer_ctx, &cpu, AUDIO, REQ2, 0, PORT) && io_find(peer_ctx, REQ2) == m,
          "another open takes the slot");
    m->submitter = &child_task;
}

static void test_close_during_getmsg(void)
{
    struct M68KEmuContext ctx;
    struct Cpu cpu;

    reset(&ctx, &cpu);
    CHECK(!open_device(&ctx, &cpu, AUDIO, REQ, 0, PORT), "open for a close during GetMsg");
    peer_ctx = &ctx;
    taken_addr = REQ;
    command(&ctx, REQ, ADCMD_FREE);
    send_io(&ctx, &cpu, REQ);
    struct M68KIoMap *m = io_find(&ctx, REQ);
    struct Message *reply = GetMsg(shadow_lookup(&ctx, PORT));
    m->draining = TRUE;
    paula_hook = close_ends_during_paula;
    CHECK(reply && m68k_ioreq_getmsg(&ctx, reply) == REQ && !paula_hook, "GetMsg returns the program's request");
    CHECK(memory[REQ + IO_MSGTYPE] == 0x5a, "GetMsg leaves the freed request alone");
    CHECK(m->submitter == &child_task, "GetMsg leaves the new open alone");
    m->submitter = NULL;
    close_device(&ctx, &cpu, REQ2);
    finish(&ctx, "a close during GetMsg leaves nothing behind");
}

/* A peer takes the reply with GetMsg() and then calls WaitIO(), before the
   task that marked the request as draining has the lock back. */
static void reply_taken_then_awaited(void)
{
    struct Task other = { 0 };
    struct Task *running = current_task;
    struct M68KIoMap *m = io_find(peer_ctx, taken_addr);

    current_task = &other;
    lock_held = TRUE;
    struct Message *reply = GetMsg(m->native->io_Message.mn_ReplyPort);
    CHECK(reply && m->draining, "the device has replied to the marked request");
    CHECK(reply && m68k_ioreq_getmsg(peer_ctx, reply) == taken_addr, "the peer takes the reply");
    const LONG err = (BYTE)memory[taken_addr + IO_ERROR];
    const unsigned before = bad_unlinks;
    CHECK(wait_io(peer_ctx, peer_cpu, taken_addr) == err && bad_unlinks == before,
          "WaitIO does not remove a reply that GetMsg has taken");
    CHECK(!m->waiting && !m->waiters && !m->queued, "WaitIO leaves no mark behind");
    current_task = running;
    lock_held = FALSE;
}

enum { DURING_SENDIO, DURING_BEGINIO, DURING_EXIT, DURING_CLOSE };

static void test_reply_taken_while_draining(unsigned how, int dev, ULONG addr)
{
    struct M68KEmuContext ctx;
    struct Cpu cpu, peer = { 0 };
    const ULONG size = dev == CLIPBOARD ? CLIP_SIZE : dev == TIMER ? TR_SIZE : STD_SIZE;

    reset(&ctx, &cpu);
    CHECK(!open_device(&ctx, &cpu, dev, REQ, 0, PORT), "open for a reply taken early");
    m68k_write16(&ctx, REQ + MSG_LENGTH, size);
    copy_request(&ctx, COPY, REQ, size);
    peer_ctx = &ctx;
    peer_cpu = &peer;
    taken_addr = addr;
    reads_wait = TRUE;
    command(&ctx, addr, dev == CLIPBOARD ? CMD_WRITE : dev == TIMER ? TR_ADDREQUEST : KBD_READMATRIX);
    if (dev == CLIPBOARD)
    {
        m68k_write32(&ctx, addr + IO_DATA, BUFFER);
        m68k_write32(&ctx, addr + IO_LENGTH, 1);
    }
    if (how == DURING_SENDIO || how == DURING_BEGINIO)
        obtain_hook = reply_taken_then_awaited;
    cpu.a[1] = addr;
    if (how == DURING_BEGINIO)
        dev_BeginIO(&ctx, &cpu);
    else
        send_io(&ctx, &cpu, addr);
    if (how == DURING_EXIT || how == DURING_CLOSE)
    {
        obtain_hook = reply_taken_then_awaited;
        if (how == DURING_EXIT)
            m68k_devices_task_end(&ctx, &task, NULL);
        else
            close_device(&ctx, &cpu, addr);
    }
    CHECK(!obtain_hook && !bad_waits, "the peer ran while the request was marked");
    const struct M68KIoMap *m = io_find(&ctx, addr);
    CHECK(!m || (!m->draining && !m->queued && !m->waiting), "the request is idle after the early reply");
    if (dev == CLIPBOARD)
    {
        command(&ctx, addr, CMD_UPDATE);
        CHECK(!do_io(&ctx, &cpu, addr), "the request can be sent again");
    }
    if (io_find(&ctx, REQ))
        close_device(&ctx, &cpu, REQ);
    finish(&ctx, "a reply taken early leaves nothing behind");
}

static void resend_during_close(void)
{
    const unsigned before = begins;

    send_io(peer_ctx, peer_cpu, taken_addr);
    CHECK(begins == before, "a closing request cannot be sent again");
}

static void check_both_waiters(void)
{
    const struct M68KIoMap *m = io_find(peer_ctx, taken_addr);

    CHECK(m && m->waiters == 2 && m->waiting, "both callers hold the request before collection");
}

static void collect_before_return(void)
{
    struct Task other = { 0 };
    struct M68KIoMap *m = io_find(peer_ctx, taken_addr);
    struct IORequest *io = m->native;
    struct MsgPort *port = io->io_Message.mn_ReplyPort;

    current_task = &other;
    lock_held = TRUE;
    peer_ctx->held_children->slot = (ULONG)(m - peer_ctx->ioreqs);
    complete(io, IOERR_UNITBUSY);
    obtain_hook = check_both_waiters;
    CHECK(wait_io(peer_ctx, peer_cpu, taken_addr) == IOERR_UNITBUSY && !obtain_hook &&
          !m->waiting && !m->queued && !m->pending && m->waiters == 1 && m68k_devices_busy(peer_ctx),
          "the first collector leaves only the late waiter");
    CHECK(!m68k_devices_detach_port(peer_ctx, port), "a late waiter keeps its reply port");
    if (late_action == PRESSURE)
    {
        unsigned before = begins;
        CHECK(do_io(peer_ctx, peer_cpu, COPY2) == IOERR_NOCMD && !io_find(peer_ctx, COPY2) &&
              io_find(peer_ctx, COPY) == m && m->native == io && is_live(io) && begins == before,
              "no slot can be taken from the late waiter");
        peer_cpu->a[0] = COPY;
        thunk_exec_DeleteIORequest_m(peer_ctx, peer_cpu);
        CHECK(!request_frees && io_find(peer_ctx, COPY) == m &&
              open_device(peer_ctx, peer_cpu, TIMER, COPY, UNIT_VBLANK, PORT) == IOERR_OPENFAIL,
              "neither deletion nor an open can retire the copy");
        copy_request(peer_ctx, COPY, POOL, TR_SIZE);
        command(peer_ctx, COPY, TR_GETSYSTIME);
        CHECK(do_io(peer_ctx, peer_cpu, COPY) == IOERR_NOCMD && !io_new_copy(peer_ctx, COPY, m) &&
              m->native == io && is_live(io), "a different device cannot replace the native request");
    }
    else if (late_action == CLOSE_LATE)
    {
        m68k_devices_cleanup(peer_ctx);
        CHECK(io_find(peer_ctx, taken_addr) == m && m->native == io && !closes[CONSOLE],
              "cleanup keeps the late waiter's binding and open");
        delay_hook = resend_during_close;
        close_device(peer_ctx, peer_cpu, REQ);
        delay_hook = NULL;
        CHECK(delays == IO_DRAIN_TICKS && !closes[CONSOLE] && m->close_deferred && !aborts &&
              m->native == io && is_live(io), "close waits for the late caller and defers at the bound");
    }
    else if (late_action == RESEND_PORT)
    {
        unsigned before = begins;
        const BOOL own = m->ownport != NULL;
        m68k_write32(peer_ctx, taken_addr + IO_REPLYPORT, PORT2);
        send_io(peer_ctx, peer_cpu, taken_addr);
        CHECK(begins == before && !m->queued && (!own || m->ownport == port) &&
              io->io_Message.mn_ReplyPort == port, "a late waiter keeps the port of its request");
        m68k_write32(peer_ctx, taken_addr + IO_REPLYPORT, 0);
        if (m->copy_owner && !own)
        {
            send_io(peer_ctx, peer_cpu, taken_addr);
            CHECK(begins == before && !m->queued && !m->ownport && io->io_Message.mn_ReplyPort == port,
                  "a private port cannot replace the one a late waiter uses");
        }
    }
    else if (late_action == REARM)
        io_port_task(m->ownport, &newer_task);
    else
    {
        send_io(peer_ctx, peer_cpu, taken_addr);
        CHECK(m->queued && m->native == io && !CheckIO(io), "the same request can be sent again");
        complete(io, 0);
        struct Message *reply = GetMsg(port);
        CHECK(reply && m68k_ioreq_getmsg(peer_ctx, reply) == taken_addr &&
              io->io_Message.mn_Node.ln_Type == NT_FREEMSG, "GetMsg tells the late caller it took the reply");
    }
    CHECK(!peer_ctx->held_children->released, "the late caller still needs the child's storage");
    current_task = &task;
    lock_held = FALSE;
}

static void test_waiter_lifetime(BOOL synchronous, enum late_action peer_action, ULONG addr,
                                 BOOL private_port)
{
    struct M68KEmuContext ctx;
    struct Cpu cpu, peer = { 0 };
    struct M68KChild child = { M68KEMU_MAX_IOREQS, FALSE };

    reset(&ctx, &cpu);
    ctx.held_children = &child;
    CHECK(!open_device(&ctx, &cpu, CONSOLE, REQ, (ULONG)-1, PORT), "open for a shared console read");
    m68k_write16(&ctx, REQ + MSG_LENGTH, STD_SIZE);
    copy_request(&ctx, COPY, REQ, STD_SIZE);
    if (private_port)
        m68k_write32(&ctx, COPY + IO_REPLYPORT, 0);
    if (peer_action == PRESSURE)
    {
        for (ULONG i = 0; i < M68KEMU_MAX_IOREQS - 2; i++)
            CHECK(!open_device(&ctx, &cpu, TIMER, POOL + i * 0x40, UNIT_VBLANK, PORT2),
                  "fill the other slots with opens");
        copy_request(&ctx, COPY2, REQ, STD_SIZE);
        command(&ctx, COPY2, CMD_START);
    }
    peer_ctx = &ctx;
    peer_cpu = &peer;
    taken_addr = addr;
    late_action = peer_action;
    reads_wait = TRUE;
    command(&ctx, addr, CMD_READ);
    if (!synchronous)
        send_io(&ctx, &cpu, addr);
    wait_hook = collect_before_return;
    LONG err = synchronous ? do_io(&ctx, &cpu, addr) : wait_io(&ctx, &cpu, addr);
    CHECK(!wait_hook && lock_held && !bad_unlinks && err == (peer_action == RESEND_GETMSG ? 0 : IOERR_UNITBUSY),
          "the late caller returns without removing another reply");
    CHECK(child.released, "the last caller releases the child's storage");
    ctx.held_children = NULL;
    if (peer_action == CLOSE_LATE)
    {
        CHECK(!closes[CONSOLE] && io_find(&ctx, REQ), "the late caller does not close for the program");
        close_device(&ctx, &cpu, REQ);
        CHECK(closes[CONSOLE] == 1 && !io_find(&ctx, REQ) && !io_find(&ctx, addr),
              "a second close finishes after the last caller");
    }
    else
    {
        struct M68KIoMap *m = io_find(&ctx, addr);
        CHECK(m && !m->waiters && !m68k_devices_busy(&ctx), "the last caller releases its hold");
        if (peer_action == REARM && m)
        {
            CHECK(m->ownport && m->ownport->mp_SigTask == &newer_task &&
                  (m->ownport->mp_Flags & PF_ACTION) == PA_SIGNAL,
                  "a late DoIO leaves the port to a newer one");
            io_port_task(m->ownport, NULL);
        }
        if (peer_action == PRESSURE)
            CHECK(!do_io(&ctx, &cpu, COPY2) && io_find(&ctx, COPY2) == m && !io_find(&ctx, COPY),
                  "the new copy can now take the same slot");
    }
    m68k_devices_cleanup(&ctx);
    finish(&ctx, "shared request and all other slots released");
}

static BOOL takes_reply, sends_quick;

/* The peer collects the reply, then prepares the request again before the
   late caller has the program lock. */
static void prepare_again(void)
{
    struct Task other = { 0 };
    struct M68KIoMap *m = io_find(peer_ctx, taken_addr);
    const UWORD cmd = m->native->io_Command;

    current_task = &other;
    lock_held = TRUE;
    complete(m->native, IOERR_UNITBUSY);
    if (takes_reply)
    {
        struct Message *reply = GetMsg(m->native->io_Message.mn_ReplyPort);
        CHECK(reply && m68k_ioreq_getmsg(peer_ctx, reply) == taken_addr, "the peer takes the reply");
    }
    else
        CHECK(wait_io(peer_ctx, peer_cpu, taken_addr) == IOERR_UNITBUSY, "the peer collects the result");
    if (sends_quick)
    {
        command(peer_ctx, taken_addr, CMD_START);
        CHECK(!do_io(peer_ctx, peer_cpu, taken_addr), "the peer runs a quick command before it prepares another");
        m68k_write16(peer_ctx, taken_addr + IO_COMMAND, cmd);
    }
    memory[taken_addr + IO_ERROR] = 0x5a;
    memory[taken_addr + IO_FLAGS] = IOF_QUICK;
    m68k_write32(peer_ctx, taken_addr + IO_ACTUAL, 7);
    m68k_write32(peer_ctx, taken_addr + IO_LENGTH, 8);
    current_task = &task;
    lock_held = FALSE;
}

static void test_prepared_again(int dev, UWORD cmd, BOOL synchronous, ULONG addr)
{
    struct M68KEmuContext ctx;
    struct Cpu cpu, peer = { 0 };
    const ULONG size = dev == TIMER ? TR_SIZE : STD_SIZE;

    reset(&ctx, &cpu);
    CHECK(!open_device(&ctx, &cpu, dev, REQ, dev == CONSOLE ? (ULONG)-1 : 0, PORT),
          "open for a request prepared again");
    m68k_write16(&ctx, REQ + MSG_LENGTH, size);
    copy_request(&ctx, COPY, REQ, size);
    peer_ctx = &ctx;
    peer_cpu = &peer;
    taken_addr = addr;
    reads_wait = TRUE;
    command(&ctx, addr, cmd);
    m68k_write32(&ctx, addr + IO_ACTUAL, 1);
    m68k_write32(&ctx, addr + IO_LENGTH, 2);
    if (!synchronous)
        send_io(&ctx, &cpu, addr);
    wait_hook = prepare_again;
    const LONG err = synchronous ? do_io(&ctx, &cpu, addr) : wait_io(&ctx, &cpu, addr);
    CHECK(err == (sends_quick ? 0 : IOERR_UNITBUSY) && !wait_hook && !bad_unlinks,
          "the late caller returns the error of the last command");
    CHECK(memory[addr + IO_ERROR] == 0x5a && memory[addr + IO_FLAGS] == IOF_QUICK &&
          m68k_read32(&ctx, addr + IO_ACTUAL) == 7 && m68k_read32(&ctx, addr + IO_LENGTH) == 8,
          "a late caller leaves a request prepared again alone");
    const struct M68KIoMap *m = io_find(&ctx, addr);
    CHECK(m && !m->waiters && !m->waiting && !m->queued && !m->pending && !m->result_pending,
          "the request is free after the late caller");
    if (dev == INPUT)
    {
        reads_wait = FALSE;
        CHECK(!do_io(&ctx, &cpu, addr) && key_period.tv_secs == 7 && key_period.tv_micro == 8,
              "the device gets the new period");
    }
    wait_hook = NULL;
    close_device(&ctx, &cpu, REQ);
    finish(&ctx, "a request prepared again leaves nothing behind");
}

/* RemTask() stops the peer, which still collects the reply of the DoIO(). */
static void stopped_peer_collects(void)
{
    struct Task other = { 0 };
    const struct M68KIoMap *m = io_find(peer_ctx, taken_addr);

    complete(m->native, IOERR_UNITBUSY);
    ((struct IOStdReq *)m->native)->io_Actual = 5;
    current_task = &other;
    lock_held = TRUE;
    task_stopped = TRUE;
    wait_io(peer_ctx, peer_cpu, taken_addr);
    CHECK(m->native->io_Message.mn_Node.ln_Type == NT_FREEMSG && !memory[taken_addr + IO_ERROR],
          "the stopped peer collects the reply without a copy-out");
    task_stopped = FALSE;
    current_task = &task;
    lock_held = FALSE;
}

static void test_stopped_peer(ULONG addr)
{
    struct M68KEmuContext ctx;
    struct Cpu cpu, peer = { 0 };

    reset(&ctx, &cpu);
    CHECK(!open_device(&ctx, &cpu, CONSOLE, REQ, (ULONG)-1, PORT), "open for a stopped peer");
    copy_request(&ctx, COPY, REQ, STD_SIZE);
    peer_ctx = &ctx;
    peer_cpu = &peer;
    taken_addr = addr;
    reads_wait = TRUE;
    command(&ctx, addr, CMD_READ);
    wait_hook = stopped_peer_collects;
    CHECK(do_io(&ctx, &cpu, addr) == IOERR_UNITBUSY && !wait_hook && !bad_unlinks,
          "the DoIO returns its error after a stopped peer");
    CHECK((BYTE)memory[addr + IO_ERROR] == IOERR_UNITBUSY && m68k_read32(&ctx, addr + IO_ACTUAL) == 5,
          "the DoIO copies out the result that a stopped peer collected");
    const struct M68KIoMap *m = io_find(&ctx, addr);
    CHECK(m && !m->waiters && !m->waiting && !m->result_pending, "the request is free after the DoIO");
    close_device(&ctx, &cpu, REQ);
    finish(&ctx, "a stopped peer leaves nothing behind");
}

static void finish_taken(void);

/* One task waits for its own timer request. Its result is copied out once,
   also if CheckIO() has done that before the wait. */
static void test_timer_result_once(BOOL synchronous, BOOL checked, ULONG addr)
{
    struct M68KEmuContext ctx;
    struct Cpu cpu, peer = { 0 };

    reset(&ctx, &cpu);
    CHECK(!open_device(&ctx, &cpu, TIMER, REQ, UNIT_VBLANK, PORT), "open for a timer result");
    copy_request(&ctx, COPY, REQ, TR_SIZE);
    peer_ctx = &ctx;
    peer_cpu = &peer;
    taken_addr = addr;
    command(&ctx, addr, TR_ADDREQUEST);
    LONG err;
    if (synchronous)
    {
        wait_hook = finish_taken;
        err = do_io(&ctx, &cpu, addr);
    }
    else
    {
        send_io(&ctx, &cpu, addr);
        finish_taken();
        if (checked)
        {
            CHECK(check_io(&ctx, &cpu, addr) == addr && (BYTE)memory[addr + IO_ERROR] == IOERR_UNITBUSY,
                  "CheckIO copies the timer result out");
            memory[addr + IO_ERROR] = 0x5a;
        }
        err = wait_io(&ctx, &cpu, addr);
    }
    const struct M68KIoMap *m = io_find(&ctx, addr);
    CHECK(err == IOERR_UNITBUSY && !wait_hook && !bad_unlinks, "the timer wait returns the error");
    CHECK(memory[addr + IO_ERROR] == (checked ? 0x5a : (UBYTE)IOERR_UNITBUSY), "the timer result is copied out once");
    CHECK(m->native->io_Message.mn_Node.ln_Type == NT_REPLYMSG && !m->pending && !m->queued && !m->waiting &&
          !m->result_pending, "the timer request is idle after the wait");
    close_device(&ctx, &cpu, REQ);
    finish(&ctx, "the timer request leaves nothing behind");
}

static BOOL quick_between;

/* The peer collects the reply and sends a handler command. One stack cannot
   leave that call open, so the fixture stops where input_request() has
   marked the request and the control has released the lock. */
static void handler_command_runs(void)
{
    struct Task other = { 0 };
    struct M68KIoMap *m = io_find(peer_ctx, taken_addr);

    current_task = &other;
    lock_held = TRUE;
    complete(m->native, 0);
    CHECK(!wait_io(peer_ctx, peer_cpu, taken_addr), "the peer collects the period command");
    if (quick_between)
    {
        command(peer_ctx, taken_addr, CMD_START);
        CHECK(!do_io(peer_ctx, peer_cpu, taken_addr), "the peer runs a quick command");
    }
    command(peer_ctx, taken_addr, IND_ADDHANDLER);
    CHECK(io_submit_map(peer_ctx, taken_addr) == m && io_prepare(peer_ctx, m, 0),
          "the peer can send a handler command");
    m->waiting = TRUE;
    current_task = &task;
    lock_held = FALSE;
}

static void test_late_waiter_meets_handler(BOOL synchronous, BOOL quick)
{
    struct M68KEmuContext ctx;
    struct Cpu cpu, peer = { 0 };

    reset(&ctx, &cpu);
    CHECK(!open_device(&ctx, &cpu, INPUT, REQ, 0, PORT), "open for a late handler command");
    peer_ctx = &ctx;
    peer_cpu = &peer;
    taken_addr = REQ;
    quick_between = quick;
    reads_wait = TRUE;
    command(&ctx, REQ, IND_SETPERIOD);
    if (!synchronous)
        send_io(&ctx, &cpu, REQ);
    wait_hook = handler_command_runs;
    const LONG err = synchronous ? do_io(&ctx, &cpu, REQ) : wait_io(&ctx, &cpu, REQ);
    struct M68KIoMap *m = io_find(&ctx, REQ);
    CHECK(err == IOERR_NOCMD && !wait_hook && !m->waiters, "the late caller leaves the handler command");
    CHECK(m->waiting, "the handler command keeps its mark");
    const unsigned before = begins;
    command(&ctx, REQ, IND_SETPERIOD);
    send_io(&ctx, &peer, REQ);
    CHECK(begins == before && !m->queued && m->native->io_Command == IND_ADDHANDLER,
          "a request with a running handler command cannot be sent again");
    if (m->queued)
        complete(m->native, 0);
    m->waiting = FALSE;
    close_device(&ctx, &cpu, REQ);
    finish(&ctx, "a late handler command leaves nothing behind");
}

static void leave_wait(void)
{
    struct M68KIoMap *m = io_find(peer_ctx, REQ);

    if (delays == 3 && m)
        io_waiter_done(peer_ctx, m, REQ);
}

static void test_close_after_waiter(void)
{
    struct M68KEmuContext ctx;
    struct Cpu cpu;

    reset(&ctx, &cpu);
    CHECK(!open_device(&ctx, &cpu, INPUT, REQ, 0, PORT), "open for a waiter that leaves");
    io_find(&ctx, REQ)->waiters++;
    peer_ctx = &ctx;
    delay_hook = leave_wait;
    close_device(&ctx, &cpu, REQ);
    delay_hook = NULL;
    CHECK(delays == 3 && closes[INPUT] == 1 && !io_find(&ctx, REQ),
          "the close finishes when the waiter is out");
    finish(&ctx, "nothing stays behind the waiter");
}

/* A child Process ends while another task is still inside WaitIO() or DoIO()
   for a request that replies to the child's own port. */
enum child_end { END_WAIT, END_GETMSG, END_DOIO, END_QUICK, END_BEGIN, END_UNREAD, END_IN_FLIGHT };
static enum child_end child_end;
struct child_process { struct Task pr_Task; struct MsgPort pr_MsgPort; };
static struct child_process *child_process;
static struct MsgPort *write_port;  /* where the audio write message went */

static UWORD slow_command(int dev) { return dev == TIMER ? TR_ADDREQUEST : CMD_READ; }
static UWORD quick_command(int dev) { return dev == TIMER ? TR_GETSYSTIME : CMD_START; }

static void finish_taken(void)
{
    struct IORequest *io = io_find(peer_ctx, taken_addr)->native;

    delay_hook = NULL;
    complete(io, IOERR_UNITBUSY);
}

/* DOS frees the Process with its port. No native message may lead there. */
static BOOL process_gone;
static void process_goes(const struct M68KIoMap *m, struct child_process *child)
{
    const struct MsgPort *port = &child->pr_MsgPort;

    CHECK(IsListEmpty(&port->mp_MsgList) && m->native->io_Message.mn_ReplyPort != port &&
          (m->kind != DEV_AUDIO || ((struct IOAudio *)m->native)->ioa_WriteMsg.mn_ReplyPort != port),
          "no message stays on the port of an ended Process");
    memset(child, 0xa5, sizeof(*child));
    process_gone = TRUE;
}

static void end_child(void)
{
    struct M68KHoldWaiter leaving = { NULL, &child_process->pr_Task };
    const struct M68KIoMap *m = io_find(peer_ctx, taken_addr);
    ULONG slots[2];

    peer_ctx->hold_exiting = &leaving;
    m68k_devices_task_end(peer_ctx, &child_process->pr_Task, &child_process->pr_MsgPort);
    peer_ctx->hold_exiting = NULL;
    process_goes(m, child_process);
    CHECK(m68k_devices_take_hold(peer_ctx, &child_process->pr_Task, slots) &&
          slots[0] == 1U << (m - peer_ctx->ioreqs), "the other caller keeps the child's storage");
    peer_ctx->held_children->slot = (ULONG)(m - peer_ctx->ioreqs);
    CHECK(m68k_devices_busy(peer_ctx), "the request is in use until the other caller returns");
}

static void child_collects_and_ends(void)
{
    struct M68KIoMap *m = io_find(peer_ctx, taken_addr);
    struct MsgPort *port = &child_process->pr_MsgPort;

    delay_hook = NULL;
    current_task = &child_process->pr_Task;
    lock_held = TRUE;
    if (child_end != END_IN_FLIGHT)
        complete(m->native, IOERR_UNITBUSY);
    if (m->kind == DEV_TIMER)
        CHECK(wait_io(peer_ctx, peer_cpu, taken_addr) == IOERR_NOCMD &&
              do_io(peer_ctx, peer_cpu, taken_addr) == IOERR_NOCMD && m->waiting && m->waiters == 1,
              "timer.device refuses a second caller");
    if (child_end == END_GETMSG)
    {
        struct Message *reply = GetMsg(port);
        CHECK(reply && m68k_ioreq_getmsg(peer_ctx, reply) == taken_addr && m->waiting,
              "the child takes the reply from under the waiter");
        CHECK(m->native->io_Message.mn_Node.ln_Type == (m->kind == DEV_TIMER ? NT_REPLYMSG : NT_FREEMSG),
              "only a timer request keeps its reply type");
    }
    else if (child_end < END_UNREAD)
        CHECK(wait_io(peer_ctx, peer_cpu, taken_addr) == IOERR_UNITBUSY && !m->waiting,
              "the child collects the reply");
    if (child_end == END_DOIO || child_end == END_QUICK)
    {
        if (child_end == END_DOIO)
            wait_hook = finish_taken;
        else
            command(peer_ctx, taken_addr, CMD_START);
        CHECK(do_io(peer_ctx, peer_cpu, taken_addr) == (child_end == END_DOIO ? IOERR_UNITBUSY : 0) &&
              !wait_hook && m->waiters == 1, "the child's DoIO finishes before the late waiter returns");
    }
    if (child_end == END_BEGIN)
    {
        command(peer_ctx, taken_addr, CMD_START);
        memory[taken_addr + IO_FLAGS] = IOF_QUICK;
        peer_cpu->a[1] = taken_addr;
        dev_BeginIO(peer_ctx, peer_cpu);
    }
    if (write_port)
        ((struct IOAudio *)m->native)->ioa_WriteMsg.mn_ReplyPort = write_port;
    end_child();
    if (child_end < END_UNREAD)
    {
        const unsigned before = begins;

        CHECK(!m->lost_process_port && !m->close_deferred && !m->native->io_Message.mn_ReplyPort,
              "a collected request is not lost with the child's port");
        m68k_write32(peer_ctx, taken_addr + IO_REPLYPORT, PORT);
        send_io(peer_ctx, peer_cpu, taken_addr);
        CHECK(begins == before && !m->queued, "no new port while the late waiter is inside");
        if (!CheckIO(m->native))
            complete(m->native, 0);
    }
    if (child_end == END_IN_FLIGHT)
        delay_hook = finish_taken;
    current_task = &task;
    lock_held = FALSE;
}

static void start_child(struct M68KEmuContext *ctx, struct Cpu *cpu, struct Cpu *peer,
                        struct M68KChild *held, int dev, ULONG addr)
{
    reset(ctx, cpu);
    memset(peer, 0, sizeof(*peer));
    *held = (struct M68KChild){ M68KEMU_MAX_IOREQS, FALSE };
    ctx->held_children = held;
    peer_ctx = ctx;
    peer_cpu = peer;
    taken_addr = addr;
    reads_wait = TRUE;
    process_gone = FALSE;
    child_process = calloc(1, sizeof(*child_process));
    if (!child_process)
        abort();
    NEWLIST(&child_process->pr_MsgPort.mp_MsgList);
    child_process->pr_MsgPort.mp_SigTask = &child_process->pr_Task;
    shadow_register(ctx, PORT2, &child_process->pr_MsgPort, 0);
    CHECK(!open_device(ctx, cpu, dev, REQ, dev == CONSOLE ? (ULONG)-1 : 0, PORT2),
          "open on the child's Process port");
    if (addr == COPY)
        copy_request(ctx, COPY, REQ, dev == AUDIO ? IOA_SIZE : STD_SIZE);
}

/* The Process is gone. Only the fixture can retire a request that kept it. */
static void forget_child(struct M68KEmuContext *ctx, struct Cpu *cpu, struct M68KIoMap *m)
{
    if (m && m->lost_process_port)
    {
        m->lost_process_port = FALSE;
        m->native->io_Message.mn_ReplyPort = NULL;
        close_device(ctx, cpu, REQ);
    }
    CHECK(!process_gone || filled_with(child_process, 0xa5, sizeof(*child_process)),
          "the device leaves the memory of an ended Process alone");
    shadow_destroy(ctx, NULL, PORT2);
    free(child_process);
}

static void test_child_collected(enum child_end how, int dev, ULONG addr, BOOL reuse)
{
    struct M68KEmuContext ctx;
    struct Cpu cpu, peer;
    struct M68KChild held;

    start_child(&ctx, &cpu, &peer, &held, dev, addr);
    child_end = how;
    command(&ctx, addr, slow_command(dev));
    send_io(&ctx, &cpu, addr);
    struct M68KIoMap *m = io_find(&ctx, addr);
    delay_hook = child_collects_and_ends;
    LONG err = wait_io(&ctx, &cpu, addr);
    CHECK(!delay_hook && err == (how == END_QUICK || how == END_BEGIN ? 0 : IOERR_UNITBUSY) && !bad_unlinks && !bad_waits,
          "the late waiter returns the result without the child's port");
    CHECK(held.released && !m->waiters && !m->waiting && !m68k_devices_busy(&ctx),
          "the last caller leaves the request idle");
    ctx.held_children = NULL;
    if (reuse)
    {
        const unsigned before = begins;

        m68k_write32(&ctx, addr + IO_REPLYPORT, PORT);
        command(&ctx, addr, quick_command(dev));
        CHECK(!do_io(&ctx, &cpu, addr) && begins == before + 1, "the request can be sent again with DoIO");
        send_io(&ctx, &cpu, addr);
        CHECK(!wait_io(&ctx, &cpu, addr) && begins == before + 2, "the request can be sent again with SendIO");
        close_device(&ctx, &cpu, REQ);
    }
    else
        m68k_devices_cleanup(&ctx);
    CHECK(closes[dev] == 1 && !io_find(&ctx, REQ) && !io_find(&ctx, addr) && !m68k_devices_busy(&ctx),
          reuse ? "CloseDevice closes the request" : "program end closes the request and is not busy");
    forget_child(&ctx, &cpu, io_find(&ctx, addr));
    finish(&ctx, "nothing stays behind the child");
}

/* Each way in which the child can complete a request and have its reply off
   the port. The other caller is still inside. timer.device lets no second
   caller in, so the count alone stands for it. */
enum child_way { WAY_DOIO, WAY_DOIO_QUICK, WAY_WAIT, WAY_ABORT, WAY_BEGIN_QUICK, WAYS };

static void test_child_way(enum child_way way, int dev, ULONG addr)
{
    struct M68KEmuContext ctx;
    struct Cpu cpu, peer;
    struct M68KChild held;
    const BOOL quick = way == WAY_DOIO_QUICK || way == WAY_BEGIN_QUICK;
    const LONG expected = quick ? 0 : way == WAY_ABORT ? IOERR_ABORTED : IOERR_UNITBUSY;
    LONG err;

    start_child(&ctx, &cpu, &peer, &held, dev, addr);
    current_task = &child_process->pr_Task;
    command(&ctx, addr, quick ? quick_command(dev) : slow_command(dev));
    if (way == WAY_DOIO || way == WAY_DOIO_QUICK)
    {
        if (way == WAY_DOIO)
            wait_hook = finish_taken;
        err = do_io(&ctx, &cpu, addr);
    }
    else if (way == WAY_BEGIN_QUICK)
    {
        memory[addr + IO_FLAGS] = IOF_QUICK;
        cpu.a[1] = addr;
        dev_BeginIO(&ctx, &cpu);
        err = (BYTE)memory[addr + IO_ERROR];
    }
    else
    {
        send_io(&ctx, &cpu, addr);
        cpu.a[1] = addr;
        if (way == WAY_ABORT)
            m68k_AbortIO(&ctx, &cpu);
        else
            finish_taken();
        err = wait_io(&ctx, &cpu, addr);
    }
    struct M68KIoMap *m = io_find(&ctx, addr);
    CHECK(err == expected && !wait_hook && !m->waiting && !m->queued, "the child's request is complete");
    const UBYTE type = m->native->io_Message.mn_Node.ln_Type;
    CHECK(dev != TIMER || (quick ? type != NT_FREEMSG : type == NT_REPLYMSG),
          "a timer request is not marked free");
    m->waiters++;
    end_child();
    current_task = &task;
    CHECK(!m->lost_process_port && !m->close_deferred, "a completed request is not lost with the child's port");
    io_waiter_done(&ctx, m, addr);
    CHECK(held.released && !m68k_devices_busy(&ctx), "the other caller leaves the completed request idle");
    ctx.held_children = NULL;
    if (dev != AUDIO || addr == COPY)
    {
        m68k_write32(&ctx, addr + IO_REPLYPORT, PORT);
        command(&ctx, addr, quick_command(dev));
        CHECK(!do_io(&ctx, &cpu, addr), "the completed request can be sent again");
    }
    close_device(&ctx, &cpu, REQ);
    CHECK(closes[dev] == 1 && !io_find(&ctx, addr), "CloseDevice closes the completed request");
    forget_child(&ctx, &cpu, io_find(&ctx, addr));
    finish(&ctx, "the completed request leaves nothing behind");
}

/* An abort tests the request without the program lock. The timer can expire
   and a peer can take the reply before the device sees the abort. */
static unsigned sightings;
static BOOL stopped_abort;
static void taken_before_abort(void)
{
    struct M68KIoMap *m = io_find(peer_ctx, taken_addr);

    if (sightings++ == 0)
    {
        check_hook = taken_before_abort;
        return;
    }
    CHECK(!lock_held, "the last test before the abort runs without the lock");
    lock_held = TRUE;
    complete(m->native, 0);
    if (stopped_abort)
    {
        struct Message *reply = GetMsg(&child_process->pr_MsgPort);

        CHECK(reply && m68k_ioreq_getmsg(peer_ctx, reply) == taken_addr, "the child takes the timer reply");
        end_child();
        CHECK(!m->lost_process_port, "a timer request under a stopped waiter is not lost");
    }
    else
        CHECK(!wait_io(peer_ctx, peer_cpu, taken_addr) && !m->queued, "the peer collects the timer reply");
    CHECK(m->native->io_Message.mn_Node.ln_Type == NT_REPLYMSG, "a collected timer node keeps its reply type");
    lock_held = FALSE;
}

static void test_timer_abort(BOOL stopped, ULONG addr)
{
    struct M68KEmuContext ctx;
    struct Cpu cpu, peer;
    struct M68KChild held;

    start_child(&ctx, &cpu, &peer, &held, TIMER, addr);
    command(&ctx, addr, TR_ADDREQUEST);
    send_io(&ctx, &cpu, addr);
    sightings = 0;
    stopped_abort = stopped;
    check_hook = taken_before_abort;
    if (stopped)
    {
        task_stopped = TRUE;
        CHECK(!wait_io(&ctx, &cpu, addr), "the stopped waiter returns the result");
        task_stopped = FALSE;
        CHECK(held.released, "the stopped waiter releases the child's storage");
    }
    ctx.held_children = NULL;
    close_device(&ctx, &cpu, REQ);
    CHECK(!check_hook && sightings == 2 && aborts == 1 && closes[TIMER] == 1 && !io_find(&ctx, addr),
          "the close finishes after the late abort");
    forget_child(&ctx, &cpu, io_find(&ctx, addr));
    finish(&ctx, "the late abort leaves nothing behind");
}

/* Count the sleeps on a port that should not happen. */
static unsigned port_sleeps;
static void no_wait(void)
{
    port_sleeps++;
    wait_hook = no_wait;
}

/* All of it happens after a DoIO() has seen its command in flight and before
   it looks for the signal of the port. */
static void test_child_collected_doio(enum child_end how, int dev, ULONG addr)
{
    struct M68KEmuContext ctx;
    struct Cpu cpu, peer;
    struct M68KChild held;

    start_child(&ctx, &cpu, &peer, &held, dev, addr);
    child_end = how;
    command(&ctx, addr, slow_command(dev));
    check_hook = child_collects_and_ends;
    port_sleeps = 0;
    wait_hook = no_wait;
    CHECK(do_io(&ctx, &cpu, addr) == IOERR_UNITBUSY && !check_hook && !bad_unlinks && !bad_waits,
          "the late DoIO returns the result without the child's port");
    CHECK(!port_sleeps, "the late DoIO does not sleep on a port that is gone");
    wait_hook = NULL;
    CHECK(held.released && !m68k_devices_busy(&ctx), "the late DoIO leaves the request idle");
    ctx.held_children = NULL;
    close_device(&ctx, &cpu, REQ);
    CHECK(closes[dev] == 1 && !io_find(&ctx, addr), "CloseDevice closes the request of a late DoIO");
    forget_child(&ctx, &cpu, io_find(&ctx, addr));
    finish(&ctx, "a late DoIO leaves nothing behind");
}

/* RemTask() stops the child after it has collected the reply of the DoIO().
   It copies nothing out, and its port goes with it. */
static void stopped_child_ends(void)
{
    const struct M68KIoMap *m = io_find(peer_ctx, taken_addr);

    complete(m->native, IOERR_UNITBUSY);
    ((struct IOStdReq *)m->native)->io_Actual = 5;
    current_task = &child_process->pr_Task;
    lock_held = TRUE;
    task_stopped = TRUE;
    wait_io(peer_ctx, peer_cpu, taken_addr);
    task_stopped = FALSE;
    end_child();
    CHECK(!m->lost_process_port && !m->native->io_Message.mn_ReplyPort && m->result_pending,
          "the stopped child leaves the port and a result to copy out");
    current_task = &task;
    lock_held = FALSE;
}

static void test_stopped_child_collected(ULONG addr)
{
    struct M68KEmuContext ctx;
    struct Cpu cpu, peer;
    struct M68KChild held;

    start_child(&ctx, &cpu, &peer, &held, CONSOLE, addr);
    command(&ctx, addr, CMD_READ);
    check_hook = stopped_child_ends;
    CHECK(do_io(&ctx, &cpu, addr) == IOERR_UNITBUSY && !check_hook && !bad_unlinks && !bad_waits,
          "the DoIO returns its error without the child's port");
    CHECK((BYTE)memory[addr + IO_ERROR] == IOERR_UNITBUSY && m68k_read32(&ctx, addr + IO_ACTUAL) == 5,
          "the DoIO copies out the result that the stopped child left");
    CHECK(held.released && !m68k_devices_busy(&ctx), "the DoIO leaves the request idle after the child");
    ctx.held_children = NULL;
    close_device(&ctx, &cpu, REQ);
    CHECK(closes[CONSOLE] == 1 && !io_find(&ctx, addr), "CloseDevice closes the request of the DoIO");
    forget_child(&ctx, &cpu, io_find(&ctx, addr));
    finish(&ctx, "the stopped child leaves nothing behind");
}

/* A reply that nobody collected, or a command still in the device. */
static void test_child_uncollected(enum child_end how, int dev, ULONG addr)
{
    struct M68KEmuContext ctx;
    struct Cpu cpu, peer;
    struct M68KChild held;

    start_child(&ctx, &cpu, &peer, &held, dev, addr);
    child_end = how;
    command(&ctx, addr, slow_command(dev));
    send_io(&ctx, &cpu, addr);
    struct M68KIoMap *m = io_find(&ctx, addr);
    write_port = dev == AUDIO ? &child_process->pr_MsgPort : NULL;
    delay_hook = child_collects_and_ends;
    const LONG err = wait_io(&ctx, &cpu, addr);
    write_port = NULL;
    CHECK(err == IOERR_UNITBUSY, "the late waiter returns after the child");
    CHECK(!delay_hook && !bad_unlinks && !bad_waits && m->lost_process_port && m->close_deferred,
          "the request is lost with the child's port");
    const struct Message *reply = &m->native->io_Message;
    CHECK(reply->mn_ReplyPort && reply->mn_ReplyPort->mp_MsgList.lh_Head == &reply->mn_Node &&
          reply->mn_Node.ln_Type == (dev == AUDIO ? NT_FREEMSG : NT_REPLYMSG),
          "the late waiter leaves the reply on the request's own port");
    const unsigned before = begins;
    m68k_write32(&ctx, addr + IO_REPLYPORT, PORT);
    command(&ctx, addr, quick_command(dev));
    CHECK(do_io(&ctx, &cpu, addr) == IOERR_NOCMD && begins == before, "a lost request is refused");
    m68k_devices_cleanup(&ctx);
    CHECK(!closes[dev] && m68k_devices_busy(&ctx), "program end keeps a lost request");
    ctx.held_children = NULL;
    forget_child(&ctx, &cpu, m);
    finish(&ctx, "the lost request is released by the fixture");
}

/* A peer's WaitIO() during the device's BeginIO(): before the device has
   dropped the quick flag, or between that and setting the message type. */
enum early_wait { NO_WAIT, WAIT_QUICK, WAIT_UNTYPED };
static enum early_wait early_wait;

static void child_ends_during_doio(void)
{
    const struct M68KIoMap *m = io_find(peer_ctx, taken_addr);

    if (early_wait)
    {
        if (early_wait == WAIT_UNTYPED)
            m->native->io_Flags &= ~IOF_QUICK;
        wait_io(peer_ctx, peer_cpu, taken_addr);
        CHECK(m->waiting && m->waiters == 1, "an early WaitIO leaves the mark of a running DoIO");
        /* A quick command on the same request would make the node look free. */
        const unsigned before = begins;
        memory[taken_addr + IO_FLAGS] = IOF_QUICK;
        peer_cpu->a[1] = taken_addr;
        dev_BeginIO(peer_ctx, peer_cpu);
        CHECK(do_io(peer_ctx, peer_cpu, taken_addr) == IOERR_NOCMD && begins == before,
              "nobody can send a request that a DoIO still has inside the device");
    }
    end_child();
    CHECK(m->lost_process_port && m->close_deferred && m->native->io_Message.mn_ReplyPort,
          "a running DoIO is lost, but the device can still reply");
    lock_held = FALSE;
    if (!CheckIO(m->native))
        finish_taken();
}

/* Another task's DoIO() is inside the device, or waits for the reply. */
static void test_child_ends_during_doio(int dev, UWORD cmd, enum early_wait early, ULONG addr)
{
    struct M68KEmuContext ctx;
    struct Cpu cpu, peer;
    struct M68KChild held;

    start_child(&ctx, &cpu, &peer, &held, dev, addr);
    early_wait = early;
    command(&ctx, addr, quick_command(dev));
    CHECK(!do_io(&ctx, &cpu, addr), "an earlier command leaves a free node");
    command(&ctx, addr, cmd);
    if (cmd == slow_command(dev))
        wait_hook = child_ends_during_doio;
    else
        begin_hook = child_ends_during_doio;
    do_io(&ctx, &cpu, addr);
    CHECK(!wait_hook && !begin_hook && !bad_unlinks && !bad_waits, "the DoIO returns");
    ctx.held_children = NULL;
    forget_child(&ctx, &cpu, io_find(&ctx, addr));
    finish(&ctx, "the interrupted DoIO leaves nothing behind");
}

/* A loop that does not pause sees the running command again and again. */
static unsigned sights;
static void running_again(void)
{
    if (++sights < 3)
        check_hook = running_again;
    else
        finish_taken();
}

/* No signal can come for a request without a port. */
static void test_wait_without_port(void)
{
    struct M68KEmuContext ctx;
    struct Cpu cpu, peer;
    struct M68KChild held;

    start_child(&ctx, &cpu, &peer, &held, TRACKDISK, REQ);
    command(&ctx, REQ, CMD_READ);
    send_io(&ctx, &cpu, REQ);
    struct M68KIoMap *m = io_find(&ctx, REQ);
    m->native->io_Message.mn_ReplyPort = NULL;
    sights = 0;
    check_hook = running_again;
    delay_hook = finish_taken;
    port_sleeps = 0;
    wait_hook = no_wait;
    lock_held = FALSE;
    io_wait_done(m, REQ, m->native);
    lock_held = TRUE;
    CHECK(!port_sleeps && sights == 1 && delays == 1, "a wait without a port pauses until the device finishes");
    wait_hook = check_hook = NULL;
    ctx.held_children = NULL;
    close_device(&ctx, &cpu, REQ);
    forget_child(&ctx, &cpu, io_find(&ctx, REQ));
    finish(&ctx, "a wait without a port leaves nothing behind");
}

static BOOL drops_quick;            /* the device clears the quick flag before the wait */

static void stopped_wait_during_doio(void)
{
    struct M68KIoMap *m = io_find(peer_ctx, taken_addr);

    if (drops_quick)
        m->native->io_Flags &= ~IOF_QUICK;
    else if (typed_first)
        m->native->io_Message.mn_Node.ln_Type = NT_MESSAGE;
    task_stopped = TRUE;
    wait_io(peer_ctx, peer_cpu, taken_addr);
    task_stopped = FALSE;
    CHECK(m->waiting && !m->result_pending, "a stopped WaitIO leaves no result of a running DoIO");
    /* The device sets the type after the last test of WaitIO(). A free mark
       that WaitIO() makes then would replace it. */
    if (drops_quick && m->native->io_Message.mn_Node.ln_Type != NT_FREEMSG)
        m->native->io_Message.mn_Node.ln_Type = NT_MESSAGE;
    end_child();
    lock_held = FALSE;
}

/* A stopped WaitIO() returns while another task's DoIO() is inside the
   device, and the child ends before the device queues the command. */
static void test_stopped_wait_during_doio(ULONG addr, BOOL typed, BOOL drops)
{
    struct M68KEmuContext ctx;
    struct Cpu cpu, peer;
    struct M68KChild held;

    start_child(&ctx, &cpu, &peer, &held, TRACKDISK, addr);
    command(&ctx, addr, CMD_READ);
    typed_first = typed;
    drops_quick = drops;
    begin_hook = stopped_wait_during_doio;
    wait_hook = delay_hook = finish_taken;
    do_io(&ctx, &cpu, addr);
    CHECK(!begin_hook && !delay_hook && !bad_unlinks && !bad_waits, "the DoIO waits for the device");
    typed_first = FALSE;
    wait_hook = delay_hook = NULL;
    struct M68KIoMap *m = io_find(&ctx, addr);
    CHECK(m->lost_process_port && m->close_deferred, "the running DoIO is lost with the child's port");
    m68k_devices_cleanup(&ctx);
    CHECK(!closes[TRACKDISK] && !closed_in_flight, "program end leaves a request that the device has");
    ctx.held_children = NULL;
    forget_child(&ctx, &cpu, io_find(&ctx, addr));
    finish(&ctx, "the stopped wait leaves nothing behind");
}

static BOOL control_running;

static void end_child_during_control(void)
{
    struct M68KIoMap *m = io_find(peer_ctx, taken_addr);
    BOOL mine = TRUE;

    CHECK(m->waiting && m->native->io_Message.mn_Node.ln_Type == NT_FREEMSG,
          "a handler control keeps the old node type");
    CHECK(io_collect(m, taken_addr, m->native, &mine) == IOERR_NOCMD && !mine,
          "a late waiter leaves a running handler control alone");
    if (control_running)
        end_child();
}

/* A handler control runs without the program lock and with the old type.
   Once it is done the request is like any other. */
static void test_child_ends_during_control(BOOL running)
{
    struct M68KEmuContext ctx;
    struct Cpu cpu, peer;
    struct M68KChild held;

    start_child(&ctx, &cpu, &peer, &held, INPUT, REQ);
    struct M68KIoMap *m = io_find(&ctx, REQ);
    m->native->io_Message.mn_Node.ln_Type = NT_FREEMSG;
    m->waiters = 1;
    command(&ctx, REQ, IND_ADDHANDLER);
    control_running = running;
    control_hook = end_child_during_control;
    do_io(&ctx, &cpu, REQ);
    if (running)
        CHECK(m->lost_process_port && m->close_deferred, "a running handler control is lost");
    else
    {
        end_child();
        CHECK(!m->lost_process_port && !m->close_deferred, "a finished handler control is not lost");
    }
    io_waiter_done(&ctx, m, REQ);
    ctx.held_children = NULL;
    if (!running)
    {
        close_device(&ctx, &cpu, REQ);
        CHECK(closes[INPUT] == 1 && !io_find(&ctx, REQ), "CloseDevice closes a finished handler control");
        m = NULL;
    }
    forget_child(&ctx, &cpu, m);
    finish(&ctx, "the handler control leaves nothing behind");
}

/* An audio open needs a close after it lost its port, and can have one. */
static void test_child_collected_audio(enum child_end how, BOOL write_message)
{
    struct M68KEmuContext ctx;
    struct Cpu cpu, peer;
    struct M68KChild held;

    start_child(&ctx, &cpu, &peer, &held, AUDIO, REQ);
    child_end = how;
    command(&ctx, REQ, CMD_READ);
    send_io(&ctx, &cpu, REQ);
    write_port = write_message ? &child_process->pr_MsgPort : NULL;
    delay_hook = child_collects_and_ends;
    CHECK(wait_io(&ctx, &cpu, REQ) == IOERR_UNITBUSY && !delay_hook && !bad_unlinks && !bad_waits,
          "the late audio waiter returns the result");
    write_port = NULL;
    CHECK(held.released && !m68k_devices_busy(&ctx), "the last audio caller leaves the request idle");
    ctx.held_children = NULL;
    close_device(&ctx, &cpu, REQ);
    CHECK(closes[AUDIO] == 1 && !io_find(&ctx, REQ), "CloseDevice closes the audio request");
    forget_child(&ctx, &cpu, io_find(&ctx, REQ));
    finish(&ctx, "the audio request leaves nothing behind");
}

static struct child_process second_child;
static BOOL second_first;

/* One child ends while the other, which ended first, still drains. */
static void two_children_end(void)
{
    struct M68KIoMap *m = io_find(peer_ctx, taken_addr);
    struct child_process *const ending[2] = {
        second_first ? &second_child : child_process, second_first ? child_process : &second_child
    };
    struct M68KHoldWaiter leaving[2] = {
        { &leaving[1], &ending[0]->pr_Task }, { NULL, &ending[1]->pr_Task }
    };
    const ULONG slot = (ULONG)(m - peer_ctx->ioreqs);
    ULONG slots[2];

    delay_hook = NULL;
    lock_held = TRUE;
    current_task = &child_process->pr_Task;
    complete(m->native, IOERR_UNITBUSY);
    CHECK(wait_io(peer_ctx, peer_cpu, taken_addr) == IOERR_UNITBUSY, "the child collects the audio reply");
    /* The start of the write is already on the second child's port. */
    struct Message *start = &((struct IOAudio *)m->native)->ioa_WriteMsg;
    start->mn_ReplyPort = &second_child.pr_MsgPort;
    ReplyMsg(start);
    peer_ctx->hold_exiting = leaving;
    for (unsigned i = 0; i < 2; i++)
    {
        m68k_devices_task_end(peer_ctx, &ending[i]->pr_Task, &ending[i]->pr_MsgPort);
        process_goes(m, ending[i]);
    }
    peer_ctx->hold_exiting = NULL;
    m68k_devices_take_hold(peer_ctx, &ending[1]->pr_Task, slots);
    CHECK(m68k_devices_take_hold(peer_ctx, &ending[0]->pr_Task, slots) && slots[0] == 1U << slot,
          "a second child does not take over the hold of the first");
    CHECK(m->lost_process_port && m->close_deferred, "an audio request with two owners is lost");
    current_task = &task;
    lock_held = FALSE;
}

/* A peer sends a request on the child's port after the exit has passed its
   slot and while it drains another request. */
static void peer_sends_late(void)
{
    struct Task *running = current_task;

    delay_hook = NULL;
    current_task = &task;
    lock_held = TRUE;
    command(peer_ctx, REQ, CMD_READ);
    send_io(peer_ctx, peer_cpu, REQ);
    lock_held = FALSE;
    current_task = running;
}

/* More unread messages than any fixed count come before the reply. A list
   with a broken link, or one that leads back to its header, is not
   followed, and the request keeps the port. */
enum { SOUND, BROKEN_LINK, HEADER_CYCLE };
static void test_reply_behind_messages(int damaged)
{
    enum { UNREAD = 5000 };
    struct M68KEmuContext ctx;
    struct Cpu cpu, peer;
    struct M68KChild held;
    struct Message *unread = calloc(UNREAD, sizeof(*unread));

    if (!unread)
        abort();
    start_child(&ctx, &cpu, &peer, &held, CONSOLE, REQ);
    struct MsgPort *port = &child_process->pr_MsgPort;
    command(&ctx, REQ, CMD_READ);
    send_io(&ctx, &cpu, REQ);
    for (unsigned i = 0; i < UNREAD; i++)
        AddTail(&port->mp_MsgList, &unread[i].mn_Node);
    struct M68KIoMap *m = io_find(&ctx, REQ);
    struct Message *reply = &m->native->io_Message;
    complete(m->native, 0);
    m->waiters = 1;
    if (damaged == BROKEN_LINK)
        unread[UNREAD / 2].mn_Node.ln_Succ = &unread[1].mn_Node;
    if (damaged == HEADER_CYCLE)
    {
        unread[0].mn_Node.ln_Succ = (struct Node *)&port->mp_MsgList.lh_Head;
        port->mp_MsgList.lh_Tail = &unread[0].mn_Node;
    }
    m68k_devices_task_end(&ctx, &child_process->pr_Task, port);
    CHECK(m->lost_process_port && m->close_deferred && reply->mn_Node.ln_Type == NT_REPLYMSG,
          "the unread reply is lost with the child");
    if (damaged)
        CHECK(reply->mn_ReplyPort == port && port->mp_MsgList.lh_TailPred == &reply->mn_Node &&
              reply->mn_Node.ln_Pred == &unread[UNREAD - 1].mn_Node, "a damaged list is left as it is");
    else
        CHECK(reply->mn_ReplyPort != port && reply->mn_ReplyPort->mp_MsgList.lh_Head == &reply->mn_Node &&
              port->mp_MsgList.lh_TailPred == &unread[UNREAD - 1].mn_Node,
              "a reply behind many messages moves too");
    m->waiters = 0;
    ctx.held_children = NULL;
    forget_child(&ctx, &cpu, m);
    free(unread);
    finish(&ctx, "the reply behind the messages leaves nothing behind");
}

static void test_send_during_exit(BOOL damaged)
{
    struct M68KEmuContext ctx;
    struct Cpu cpu, peer;
    struct M68KChild held;
    struct Message unread = { .mn_ReplyPort = NULL };

    start_child(&ctx, &cpu, &peer, &held, CONSOLE, COPY);
    struct MsgPort *port = &child_process->pr_MsgPort;
    command(&ctx, COPY, CMD_READ);
    current_task = &child_process->pr_Task;
    send_io(&ctx, &cpu, COPY);
    if (damaged)
    {
        AddTail(&port->mp_MsgList, &unread.mn_Node);
        unread.mn_Node.ln_Succ = &unread.mn_Node;
    }
    ignore_abort = TRUE;
    delay_hook = peer_sends_late;
    m68k_devices_task_end(&ctx, current_task, &child_process->pr_MsgPort);
    current_task = &task;
    struct M68KIoMap *m = io_find(&ctx, REQ);
    CHECK(!delay_hook && m->queued && m->lost_process_port && m->close_deferred,
          "a request sent during the exit is lost too");
    if (damaged)
        CHECK(m->native->io_Message.mn_ReplyPort == port, "it keeps a port with a damaged list");
    else
    {
        process_goes(io_find(&ctx, COPY), child_process);
        CHECK(m->native->io_Message.mn_ReplyPort != port, "it does not keep the port");
    }
    complete(m->native, 0);
    complete(io_find(&ctx, COPY)->native, 0);
    ctx.held_children = NULL;
    io_find(&ctx, COPY)->lost_process_port = FALSE;
    forget_child(&ctx, &cpu, m);
    finish(&ctx, "a request sent during the exit leaves nothing behind");
}

static void test_two_children_end(BOOL second, ULONG addr)
{
    struct M68KEmuContext ctx;
    struct Cpu cpu, peer;
    struct M68KChild held;

    start_child(&ctx, &cpu, &peer, &held, AUDIO, REQ);
    if (addr == COPY)
        copy_request(&ctx, COPY, REQ, IOA_SIZE);
    taken_addr = addr;
    memset(&second_child, 0, sizeof(second_child));
    NEWLIST(&second_child.pr_MsgPort.mp_MsgList);
    second_child.pr_MsgPort.mp_SigTask = &second_child.pr_Task;
    second_first = second;
    command(&ctx, addr, CMD_READ);
    send_io(&ctx, &cpu, addr);
    delay_hook = two_children_end;
    wait_io(&ctx, &cpu, addr);
    CHECK(!delay_hook && !bad_unlinks && !bad_waits, "the late audio waiter returns after both children");
    ctx.held_children = NULL;
    struct M68KIoMap *m = io_find(&ctx, addr);
    CHECK(filled_with(&second_child, 0xa5, sizeof(second_child)), "the second Process is left alone too");
    audio_discard_write_msg(&((struct IOAudio *)m->native)->ioa_WriteMsg);
    ((struct IOAudio *)m->native)->ioa_WriteMsg.mn_ReplyPort = NULL;
    forget_child(&ctx, &cpu, m);
    finish(&ctx, "the two children leave nothing behind");
}

static void test_wrong_wait_address(void)
{
    struct M68KEmuContext ctx;
    struct Cpu cpu;
    BOOL mine = TRUE;

    reset(&ctx, &cpu);
    CHECK(!open_device(&ctx, &cpu, INPUT, REQ, 0, PORT), "open for an address mismatch");
    copy_request(&ctx, COPY2, REQ, STD_SIZE);
    command(&ctx, COPY2, CMD_START);
    send_io(&ctx, &cpu, COPY2);
    struct M68KIoMap *m = io_find(&ctx, COPY2);
    struct IORequest *io = m->native;
    struct MsgPort *port = io->io_Message.mn_ReplyPort;
    unsigned before = lock_drops;

    CHECK(io_wait(&ctx, m, COPY, &mine) == IOERR_NOCMD && !mine && lock_drops == before,
          "a different address is refused before waiting");
    mine = TRUE;
    CHECK(io_collect(m, COPY, io, &mine) == IOERR_NOCMD && !mine && m->queued &&
          port->mp_MsgList.lh_Head == &io->io_Message.mn_Node &&
          io->io_Message.mn_Node.ln_Type == NT_REPLYMSG,
          "even the same native pointer cannot collect another address's reply");
    CHECK(!wait_io(&ctx, &cpu, COPY2) && IsListEmpty(&port->mp_MsgList), "the owner gets its reply");
    close_device(&ctx, &cpu, REQ);
    finish(&ctx, "address mismatch leaves nothing behind");
}

static void device_queues_quick(void)
{
    struct IORequest *io = io_find(peer_ctx, REQ)->native;

    io->io_Flags = 0;
    io->io_Message.mn_Node.ln_Type = NT_MESSAGE;
}

static void device_replies(void)
{
    struct IORequest *io = io_find(peer_ctx, REQ)->native;

    io->io_Error = IOERR_UNITBUSY;
    ReplyMsg(&io->io_Message);
}

/* The device queues another task's DoIO() after a peer saw the quick flag. */
static void test_wait_on_quick_doio(void)
{
    struct M68KEmuContext ctx;
    struct Cpu cpu;

    reset(&ctx, &cpu);
    CHECK(!open_device(&ctx, &cpu, CONSOLE, REQ, (ULONG)-1, PORT), "open for a peer's DoIO");
    peer_ctx = &ctx;
    struct M68KIoMap *m = io_find(&ctx, REQ);
    m->native->io_Flags = IOF_QUICK;
    m->native->io_Message.mn_Node.ln_Type = 0;
    m->waiting = TRUE;
    obtain_hook = device_queues_quick;
    wait_hook = device_replies;
    CHECK(wait_io(&ctx, &cpu, REQ) == IOERR_UNITBUSY && !obtain_hook && !wait_hook && !bad_waits,
          "the peer waits for the command that the device queued");
    wait_hook = NULL;
    m->waiting = FALSE;
    close_device(&ctx, &cpu, REQ);
    finish(&ctx, "the peer's wait leaves nothing behind");
}

enum { AS_SENDIO, AS_DOIO, AS_BEGINIO };
static unsigned resend_call, late_turns;
static BOOL clears_quick;

static void resend_as(unsigned call)
{
    memory[taken_addr + IO_FLAGS] = call == AS_BEGINIO ? IOF_QUICK : 0;
    peer_cpu->a[1] = taken_addr;
    if (call == AS_SENDIO)
        m68k_SendIO(peer_ctx, peer_cpu);
    else if (call == AS_DOIO)
        m68k_DoIO(peer_ctx, peer_cpu);
    else
        dev_BeginIO(peer_ctx, peer_cpu);
}

/* The device has returned. The peer takes every later turn that DoIO()
   gives away before it has copied out the result. */
static void reuse_after_begin(void)
{
    struct Task other = { 0 };
    struct M68KIoMap *m = io_find(peer_ctx, taken_addr);

    late_turns++;
    current_task = &other;
    lock_held = TRUE;
    memory[taken_addr + IO_ERROR] = 0x5a;
    CHECK(!wait_io(peer_ctx, peer_cpu, taken_addr) && memory[taken_addr + IO_ERROR] == 0x5a,
          "the peer's WaitIO leaves the result to the DoIO");
    resend_as(resend_call);
    CHECK(m->native->io_Command == CMD_WRITE && m->waiting && !m->refused && !m->queued && begins == 1,
          "a request cannot be sent again before its result is copied out");
    obtain_hook = reuse_after_begin;
    current_task = &task;
    lock_held = FALSE;
}

/* While the peer's WaitIO() has given up the lock, the DoIO() finishes and
   its task ends. The next owner of the request's memory writes there. */
static void storage_reused(void)
{
    memory[taken_addr + IO_ERROR] = 0xa5;
}

/* A peer runs after DoIO() let go of the program lock, before the device
   reads the command. Its WaitIO() sees the quick flag. */
static void reuse_before_begin(void)
{
    struct Task other = { 0 };
    struct M68KIoMap *m = io_find(peer_ctx, taken_addr);
    const UWORD cmd = m->native->io_Command;
    const APTR data = ((struct IOStdReq *)m->native)->io_Data;

    CHECK(!lock_held, "the device call runs without the program lock");
    current_task = &other;
    lock_held = TRUE;
    if (clears_quick)
        m->native->io_Flags = 0;
    else
    {
        CHECK(check_io(peer_ctx, peer_cpu, taken_addr) == taken_addr && m->waiting,
              "CheckIO does not wait for another task's quick DoIO");
        obtain_hook = storage_reused;
    }
    const unsigned drops = lock_drops;
    const LONG err = wait_io(peer_ctx, peer_cpu, taken_addr);
    CHECK(lock_drops > drops && lock_held, "a poll lets the DoIO have the lock");
    CHECK(m->waiting, "an early WaitIO leaves the mark of a running DoIO");
    CHECK(clears_quick || (!err && !obtain_hook && memory[taken_addr + IO_ERROR] == 0xa5),
          "WaitIO does not write the request of a quick DoIO");
    if (!clears_quick)
    {
        m68k_write16(peer_ctx, taken_addr + IO_COMMAND, CBD_CHANGEHOOK);
        resend_as(resend_call);
        CHECK(m->native->io_Command == cmd && ((struct IOStdReq *)m->native)->io_Data == data &&
              m->native->io_Flags == IOF_QUICK && !m->refused && !m->queued,
              "a request cannot be sent again before the device has read it");
        obtain_hook = reuse_after_begin;
    }
    current_task = &task;
    lock_held = FALSE;
}

/* The device kept the request, so the DoIO() sleeps. */
static void reuse_in_flight(void)
{
    struct Task other = { 0 };
    const struct M68KIoMap *m = io_find(peer_ctx, taken_addr);
    const unsigned before = begins;

    current_task = &other;
    lock_held = TRUE;
    resend_as(resend_call);
    CHECK(begins == before && !m->queued && m->waiting, "a request the device keeps cannot be sent again");
    current_task = &task;
    lock_held = FALSE;
    complete(m->native, 0);
    take_in_flight(m->native);
}

static void test_reuse_inside_doio(void)
{
    struct M68KEmuContext ctx;
    struct Cpu cpu, peer = { 0 };

    for (unsigned i = 0; i < 12; i++)
    {
        clears_quick = i >= 6;
        resend_call = i % 3;
        /* A second DoIO() on a kept request would sleep like the first. */
        if (clears_quick && resend_call == AS_DOIO)
            continue;
        reset(&ctx, &cpu);
        taken_addr = (i % 6 >= 3) ? COPY : REQ;
        CHECK(!open_device(&ctx, &cpu, clears_quick ? KEYBOARD : CLIPBOARD, REQ, 0, PORT),
              "open for a peer inside DoIO");
        m68k_write16(&ctx, REQ + MSG_LENGTH, clears_quick ? STD_SIZE : CLIP_SIZE);
        copy_request(&ctx, COPY, REQ, CLIP_SIZE);
        peer_ctx = &ctx;
        peer_cpu = &peer;
        command(&ctx, taken_addr, clears_quick ? KBD_READMATRIX : CMD_WRITE);
        m68k_write32(&ctx, taken_addr + IO_DATA, BUFFER);
        m68k_write32(&ctx, taken_addr + IO_LENGTH, 1);
        reads_wait = clears_quick;
        late_turns = 0;
        begin_hook = reuse_before_begin;
        wait_hook = clears_quick ? reuse_in_flight : NULL;
        CHECK(!do_io(&ctx, &cpu, taken_addr) && !begin_hook && !wait_hook && begins == 1 && !bad_unlinks,
              "the device runs the command of the DoIO once");
        CHECK(clears_quick || (late_turns && obtain_hook && !memory[taken_addr + IO_ERROR] &&
              m68k_read32(&ctx, taken_addr + IO_ACTUAL) == 1), "the DoIO copies out its own result");
        obtain_hook = NULL;
        const struct M68KIoMap *m = io_find(&ctx, taken_addr);
        CHECK(m && !m->waiters && !m->waiting && !m->draining, "the request is free after the DoIO");
        if (!clears_quick)
        {
            command(&ctx, taken_addr, CMD_UPDATE);
            CHECK(!do_io(&ctx, &cpu, taken_addr), "the request can be sent again after the DoIO");
        }
        wait_hook = NULL;
        m68k_devices_cleanup(&ctx);
        finish(&ctx, "a peer inside DoIO leaves nothing behind");
    }
}

static void test_other_kinds(void)
{
    struct M68KEmuContext ctx;
    struct Cpu cpu;
    static const int kinds[] = { KEYBOARD, CONSOLE, INPUT };
    static const ULONG opens_at[] = { REQ, REQ2, REQ3 };

    reset(&ctx, &cpu);
    shadow_register(&ctx, WIN, &native_window, 1);
    m68k_write32(&ctx, REQ2 + IO_DATA, WIN);
    for (int k = 0; k < 3; k++)
    {
        int dev = kinds[k];

        CHECK(open_device(&ctx, &cpu, dev, opens_at[k], 0, PORT) == 0, device_names[dev]);
        copy_request(&ctx, COPY, opens_at[k], STD_SIZE);
        command(&ctx, COPY, dev == INPUT ? CMD_START : read_command(dev));
        if (dev == KEYBOARD)
        {
            m68k_write32(&ctx, COPY + IO_DATA, BUFFER);
            m68k_write32(&ctx, COPY + IO_LENGTH, 16);
        }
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
    command(&ctx, COPY2, KBD_READMATRIX);
    m68k_write32(&ctx, COPY2 + IO_DATA, BUFFER);
    m68k_write32(&ctx, COPY2 + IO_LENGTH, 16);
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
    command(&ctx, end, IND_WRITEEVENT);
    check_refusal(&ctx, &cpu, end, IOERR_BADLENGTH, "a bound repeat interval is too short for an event");
    close_device(&ctx, &cpu, REQ);
    finish(&ctx, "input requests released");
}

static void test_write_events(void)
{
    static const UBYTE keys[] = { 0x12, 0x34, 0x56, 0x78 };
    static const UBYTE classes[] = {
        IECLASS_RAWMOUSE, IECLASS_POINTERPOS, IECLASS_TIMER, IECLASS_NEWMOUSE, IECLASS_NULL,
        IECLASS_NEWPOINTERPOS
    };
    static const UBYTE addresses[] = { IESUBCLASS_PIXEL, IESUBCLASS_TABLET, IESUBCLASS_NEWTABLET };
    const ULONG tail = sizeof(memory) - 22;
    struct M68KEmuContext ctx;
    struct Cpu cpu;

    reset(&ctx, &cpu);
    CHECK(!open_device(&ctx, &cpu, INPUT, REQ, 0, PORT), "open input.device for events");
    copy_request(&ctx, COPY, REQ, STD_SIZE);
    command(&ctx, COPY, IND_WRITEEVENT);
    m68k_write32(&ctx, COPY + IO_DATA, BUFFER);
    m68k_write32(&ctx, COPY + IO_LENGTH, 22);
    memory[BUFFER + 4] = IECLASS_RAWKEY;
    memcpy(memory + BUFFER + 10, keys, sizeof(keys));
    m68k_write16(&ctx, COPY + MSG_LENGTH, TR_SIZE);
    check_refusal(&ctx, &cpu, COPY, IOERR_BADLENGTH, "a declared short copy cannot write an event");
    m68k_write16(&ctx, COPY + MSG_LENGTH, STD_SIZE);
    memory[tail + 4] = IECLASS_RAWMOUSE;
    m68k_write16(&ctx, tail + 10, 0xff23);
    m68k_write16(&ctx, tail + 12, 0x4567);
    for (unsigned i = 0; i < 2; i++)
    {
        m68k_write32(&ctx, BUFFER, i ? sizeof(memory) : tail);
        CHECK(!do_io(&ctx, &cpu, COPY) && begins == i + 1 && last_begin &&
              ((struct IOStdReq *)last_begin)->io_Length == sizeof(struct InputEvent),
              "the device receives one event regardless of the link");
        struct InputEvent *key = last_begin ? ((struct IOStdReq *)last_begin)->io_Data : NULL;
        CHECK(key && !key->ie_NextEvent && key->ie_Class == IECLASS_RAWKEY &&
              !memcmp(key->ie_position.keys, keys, sizeof(keys)), "only the first event reaches the device");
    }

    m68k_write32(&ctx, COPY + IO_DATA, tail);
    memory[tail + 5] = IESUBCLASS_COMPATIBLE;
    for (unsigned i = 0; i < sizeof(classes); i++)
    {
        memory[tail + 4] = classes[i];
        CHECK(!do_io(&ctx, &cpu, COPY) && begins == i + 3, "the device accepts a position");
        struct InputEvent *ie = last_begin ? ((struct IOStdReq *)last_begin)->io_Data : NULL;
        CHECK(ie && ie->ie_Class == classes[i] && ie->ie_SubClass == IESUBCLASS_COMPATIBLE &&
              ie->ie_X == -221 && ie->ie_Y == 0x4567 && !ie->ie_NextEvent,
              "position words are native and signed");
    }

    memory[tail + 4] = IECLASS_DISKINSERTED;
    m68k_write32(&ctx, tail + 10, 0);
    CHECK(!do_io(&ctx, &cpu, COPY) && begins == sizeof(classes) + 3,
          "a class without position data passes");
    m68k_write32(&ctx, tail + 10, BUFFER);
    memory[tail + 4] = IECLASS_NEWPOINTERPOS;
    for (unsigned i = 0; i < 2 * sizeof(addresses); i++)
    {
        memory[tail + 5] = addresses[i / 2];
        m68k_write32(&ctx, tail + 10, (i % 2) ? 0 : BUFFER);
        m68k_write32(&ctx, COPY + IO_ACTUAL, 1234);
        send_io(&ctx, &cpu, COPY);
        CHECK((BYTE)memory[COPY + IO_ERROR] == IOERR_NOCMD && wait_io(&ctx, &cpu, COPY) == IOERR_NOCMD &&
              begins == sizeof(classes) + 3 && m68k_read32(&ctx, COPY + IO_ACTUAL) == 1234,
              "PIXEL, TABLET and NEWTABLET are refused locally, also without an address");
    }
    m68k_write32(&ctx, COPY + IO_DATA, tail + 1);
    check_refusal(&ctx, &cpu, COPY, IOERR_BADLENGTH, "truncated first event");
    m68k_write32(&ctx, COPY + IO_DATA, 0);
    check_refusal(&ctx, &cpu, COPY, IOERR_BADLENGTH, "missing first event");
    close_device(&ctx, &cpu, REQ);
    finish(&ctx, "event copy released");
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
    test_lost_copy_port();
    test_closing_survivor();
    test_moved_copy();
    test_moved_reply();
    test_copy_reuse();
    test_owned_port();
    test_timer_copy();
    test_refused_copies();
    test_device_queries();
    test_data_spans();
    test_clipboard(CLIP_SIZE);
    test_clipboard(0);
    test_clipboard_errors();
    test_clipboard_openers(WITH_DOIO);
    test_clipboard_openers(WITH_SENDIO);
    test_clipboard_openers(WITH_BEGINIO);
    test_clipboard_stopped();
    test_short_clipboard(STD_SIZE);
    test_short_clipboard(CLIP_SIZE - 1);
    test_short_declaration(FALSE);
    test_short_declaration(TRUE);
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
    test_two_waiters();
    test_late_waiter();
    for (unsigned how = 0; how < CHILD_CASES; how++)
        for (unsigned audio = 0; audio < 2; audio++)
        {
            test_child_leaves_waiter(audio, REQ, how, HELD);
            test_child_leaves_waiter(audio, COPY, how, HELD);
        }
    test_child_leaves_waiter(FALSE, COPY, COLLECTS_FIRST, UNHELD);
    test_child_leaves_waiter(FALSE, COPY, COLLECTS_FIRST, LOST_PORT);
    test_wait_during_exit_drain();
    for (unsigned copy = 0; copy < 2; copy++)
    {
        const ULONG addr = copy ? COPY : REQ;

        test_reply_taken_while_draining(DURING_SENDIO, CLIPBOARD, addr);
        test_reply_taken_while_draining(DURING_BEGINIO, CLIPBOARD, addr);
        test_reply_taken_while_draining(DURING_EXIT, KEYBOARD, addr);
        test_reply_taken_while_draining(DURING_EXIT, TIMER, addr);
        test_reply_taken_while_draining(DURING_CLOSE, KEYBOARD, REQ);
        test_reply_taken_while_draining(DURING_CLOSE, TIMER, REQ);
    }
    test_close_during_getmsg();
    for (unsigned with_getmsg = 0; with_getmsg < 2; with_getmsg++)
    {
        test_wait_during_paula(with_getmsg, REQ);
        test_wait_during_paula(with_getmsg, COPY);
        test_getmsg_during_exit_drain(with_getmsg, REQ);
        test_getmsg_during_exit_drain(with_getmsg, COPY);
    }
    for (unsigned synchronous = 0; synchronous < 2; synchronous++)
    {
        test_waiter_lifetime(synchronous, PRESSURE, COPY, FALSE);
        test_waiter_lifetime(synchronous, CLOSE_LATE, COPY, FALSE);
        test_waiter_lifetime(synchronous, CLOSE_LATE, REQ, FALSE);
        test_waiter_lifetime(synchronous, RESEND_GETMSG, COPY, FALSE);
        test_waiter_lifetime(synchronous, RESEND_PORT, COPY, FALSE);
        test_waiter_lifetime(synchronous, RESEND_PORT, REQ, FALSE);
    }
    /* WaitIO polls a private port. DoIO sleeps on it. */
    test_waiter_lifetime(TRUE, RESEND_PORT, COPY, TRUE);
    test_waiter_lifetime(TRUE, REARM, COPY, TRUE);
    for (unsigned i = 0; i < 12; i++)
    {
        const BOOL synchronous = i & 1;
        const ULONG addr = (i & 2) ? COPY : REQ;

        takes_reply = (i & 4) != 0;
        /* A taken reply leaves the waiting mark, which refuses a command. */
        sends_quick = i >= 8;
        test_prepared_again(CONSOLE, CMD_READ, synchronous, addr);
        test_prepared_again(INPUT, IND_SETPERIOD, synchronous, addr);
        /* timer.device refuses a second waiter. */
        if (takes_reply)
            test_prepared_again(TIMER, TR_ADDREQUEST, synchronous, addr);
    }
    test_stopped_peer(REQ);
    test_stopped_peer(COPY);
    for (unsigned copy = 0; copy < 2; copy++)
    {
        test_timer_result_once(TRUE, FALSE, copy ? COPY : REQ);
        test_timer_result_once(FALSE, FALSE, copy ? COPY : REQ);
        test_timer_result_once(FALSE, TRUE, copy ? COPY : REQ);
    }
    for (unsigned i = 0; i < 4; i++)
        test_late_waiter_meets_handler(i & 1, i >= 2);
    test_close_after_waiter();
    for (unsigned copy = 0; copy < 2; copy++)
    {
        const ULONG addr = copy ? COPY : REQ;

        for (enum child_end how = END_WAIT; how <= END_BEGIN; how++)
        {
            test_child_collected(how, CONSOLE, addr, TRUE);
            test_child_collected(how, CONSOLE, addr, FALSE);
        }
        test_child_collected(END_GETMSG, TIMER, addr, TRUE);
        test_child_collected(END_GETMSG, TIMER, addr, FALSE);
        for (enum child_way way = WAY_DOIO; way < WAYS; way++)
        {
            test_child_way(way, TIMER, addr);
            test_child_way(way, AUDIO, addr);
            test_child_way(way, TRACKDISK, addr);
        }
        test_timer_abort(FALSE, addr);
        test_timer_abort(TRUE, addr);
        test_child_collected_doio(END_WAIT, CONSOLE, addr);
        test_child_collected_doio(END_GETMSG, TIMER, addr);
        test_child_collected_doio(END_GETMSG, AUDIO, addr);
        test_stopped_child_collected(addr);
        test_child_uncollected(END_UNREAD, CONSOLE, addr);
        test_child_uncollected(END_IN_FLIGHT, CONSOLE, addr);
        test_child_uncollected(END_UNREAD, TIMER, addr);
        test_child_uncollected(END_IN_FLIGHT, TIMER, addr);
        test_child_uncollected(END_UNREAD, AUDIO, addr);
        test_child_uncollected(END_IN_FLIGHT, AUDIO, addr);
        test_child_ends_during_doio(CONSOLE, CMD_READ, NO_WAIT, addr);
        test_child_ends_during_doio(CONSOLE, CMD_START, NO_WAIT, addr);
        test_child_ends_during_doio(CONSOLE, CMD_START, WAIT_QUICK, addr);
        test_child_ends_during_doio(CONSOLE, CMD_START, WAIT_UNTYPED, addr);
        test_child_ends_during_doio(TIMER, TR_ADDREQUEST, NO_WAIT, addr);
    }
    test_child_collected(END_GETMSG, AUDIO, COPY, TRUE);
    test_wait_without_port();
    for (unsigned typed = 0; typed < 2; typed++)
    {
        for (unsigned drops = 0; drops < 2; drops++)
        {
            test_stopped_wait_during_doio(REQ, typed, drops);
            test_stopped_wait_during_doio(COPY, typed, drops);
        }
    }
    test_child_ends_during_control(TRUE);
    test_child_ends_during_control(FALSE);
    for (unsigned second = 0; second < 2; second++)
    {
        test_child_collected_audio(END_WAIT, second);
        test_child_collected_audio(END_GETMSG, second);
        test_send_during_exit(second);
        test_reply_behind_messages(second ? BROKEN_LINK : SOUND);
        if (second)
            test_reply_behind_messages(HEADER_CYCLE);
        test_two_children_end(second, REQ);
        test_two_children_end(second, COPY);
    }
    test_wrong_wait_address();
    test_wait_on_quick_doio();
    test_reuse_inside_doio();
    test_other_kinds();
    test_console_open();
    test_console_close(FALSE);
    test_console_close(TRUE);
    test_console_userport(FALSE);
    test_console_userport(TRUE);
    for (unsigned program = 0; program < 2; program++)
    {
        test_class_userport(WM_CLOSE, program);
        test_class_userport(OM_DISPOSE, program);
    }
    test_class_shared_port(WM_CLOSE);
    test_class_shared_port(WM_ICONIFY);
    test_class_shared_port(OM_DISPOSE);
    test_console_requester();
    test_console_peer(CLOSE_DEVICE);
    test_console_peer(CLOSE_WINDOW);
    test_console_peer(FINISH_WRITE);
    test_console_peer(REOPEN_ORIGINAL);
    test_console_peer(REOPEN_COPY);
    test_console_peer(REOPEN_BOTH);
    for (unsigned stall = 0; stall < 2; stall++)
    {
        test_console_super(WM_CLOSE, FALSE, stall, FALSE);
        test_console_super(WM_ICONIFY, FALSE, stall, FALSE);
        test_console_super(OM_DISPOSE, FALSE, stall, FALSE);
        test_console_super(OM_DISPOSE, TRUE, stall, FALSE);
    }
    test_console_super(OM_DISPOSE, FALSE, FALSE, TRUE);
    test_console_super(OM_DISPOSE, TRUE, FALSE, TRUE);
    test_console_peer_dispose(FALSE);
    test_console_peer_dispose(TRUE);
    test_console_port_wait(FALSE);
    test_console_port_wait(TRUE);
    Class *const classes[] = { &window_class, &program_class, &private_class };
    for (unsigned i = 0; i < sizeof(classes) / sizeof(classes[0]); i++)
    {
        test_console_method(WM_CLOSE, FALSE, classes[i]);
        test_console_method(WM_ICONIFY, FALSE, classes[i]);
        test_console_method(OM_DISPOSE, FALSE, classes[i]);
        test_console_method(OM_DISPOSE, TRUE, classes[i]);
    }
    test_console_convert(FALSE);
    test_console_convert(TRUE);
    test_console_keymaps(0);
    test_console_keymaps((ULONG)-1);
    test_console_unit();
    test_input_error();
    test_input_intervals();
    test_write_events();
    test_quick_flag();
    test_table_pressure();
    printf("io_copied_requests: %u checks, %u failures\n", checks, failures);
    return failures ? EXIT_FAILURE : EXIT_SUCCESS;
}
