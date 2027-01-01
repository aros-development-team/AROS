/*
    Copyright (C) 2026-2027, The AROS Development Team. All rights reserved.

    Host regression: an audio request stays marked while Paula attaches.
    m68k_paula_attach() can release the program lock. With the request
    table full, another task that submits a new audio copy meanwhile must
    not evict and free the copy whose ADCMD_ALLOCATE is being completed,
    quickly from DoIO() or from BeginIO() with IOF_QUICK. Each case checks
    that the copy is still mapped and live, that nothing touched a freed
    IOAudio, and that the copy became the Paula holder. The mark another
    task holds during its holder check can clear in time for a submit or
    release. The other cases check refusal at recursive depth or on
    timeout, and what happens if a peer evicts the copy during the wait.
*/
#include <assert.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef uint8_t  UBYTE;
typedef int8_t   BYTE;
typedef uint16_t UWORD;
typedef int16_t  WORD;
typedef uint32_t ULONG;
typedef int32_t  LONG;
typedef uintptr_t IPTR;
typedef int BOOL;
typedef void *APTR;
typedef char *STRPTR;
typedef const char *CONST_STRPTR;
typedef IPTR BPTR;

#define TRUE  1
#define FALSE 0

#define MEMF_ANY    0
#define MEMF_PUBLIC 1
#define MEMF_CLEAR  (1UL << 16)

#define NT_TASK     1
#define NT_MSGPORT  4
#define NT_MESSAGE  5
#define NT_FREEMSG  6
#define NT_REPLYMSG 7
#define NT_PROCESS  13

#define PA_SIGNAL   0
#define PA_SOFTINT  1
#define PA_IGNORE   2
#define PF_ACTION   3

#define IOF_QUICK          1
#define IOERR_OPENFAIL    (-1)
#define IOERR_ABORTED     (-2)
#define IOERR_NOCMD       (-3)
#define IOERR_BADLENGTH   (-4)
#define IOERR_BADADDRESS  (-5)
#define IOERR_UNITBUSY    (-6)

#define CMD_READ            2
#define CMD_WRITE           3
#define IND_ADDHANDLER      9
#define IND_REMHANDLER     10
#define ADCMD_ALLOCATE     32
#define ADCMD_FREE          9
#define ADIOF_WRITEMESSAGE (1U << 7)

#define D(x) ((void)0)
#define bug(...) ((void)0)

struct __attribute__((__may_alias__)) Node {
    struct Node *ln_Succ;
    struct Node *ln_Pred;
    UBYTE ln_Type;
    BYTE  ln_Pri;
    char *ln_Name;
};

struct __attribute__((__may_alias__)) List {
    struct Node *lh_Head;
    struct Node *lh_Tail;
    struct Node *lh_TailPred;
};

#define NEWLIST(l) do { \
    (l)->lh_Head = (struct Node *)&(l)->lh_Tail; \
    (l)->lh_Tail = NULL; \
    (l)->lh_TailPred = (struct Node *)&(l)->lh_Head; \
} while (0)

struct Task {
    struct Node tc_Node;
    ULONG signals;
};

struct MsgPort {
    struct Node mp_Node;
    UBYTE mp_Flags;
    UBYTE mp_SigBit;
    APTR  mp_SigTask;
    struct List mp_MsgList;
};

struct Process {
    struct Task pr_Task;
    struct MsgPort pr_MsgPort;
};

struct Message {
    struct Node mn_Node;
    struct MsgPort *mn_ReplyPort;
    UWORD mn_Length;
};

/* open_device() copies the native version into the 68k device base. */
#define M68K_LIB_VERSION 20
#define M68K_LIB_REVISION 22
struct Device { struct { UWORD lib_Version, lib_Revision; } dd_Library; };
struct Unit { int dummy; };

struct IORequest {
    struct Message io_Message;
    struct Device *io_Device;
    struct Unit   *io_Unit;
    UWORD io_Command;
    UBYTE io_Flags;
    BYTE  io_Error;
};

struct IOStdReq {
    struct IORequest io_Req;
    ULONG io_Actual;
    ULONG io_Length;
    APTR  io_Data;
    ULONG io_Offset;
};

struct aros_timeval { ULONG tv_secs; ULONG tv_micro; };
struct timerequest {
    struct IORequest tr_node;
    struct aros_timeval tr_time;
};

struct IOAudio {
    struct IORequest ioa_Request;
    WORD  ioa_AllocKey;
    UBYTE *ioa_Data;
    ULONG ioa_Length;
    UWORD ioa_Period;
    UWORD ioa_Volume;
    UWORD ioa_Cycles;
    struct Message ioa_WriteMsg;
};

struct M68KThunkEntry {
    UWORD lvo;
    IPTR (*fn)(void *, void *);
};

#include "constants.inc"
#include "iomap.inc"

struct M68KChild;
struct M68KEmuContext {
    UBYTE *mem;
    ULONG mem_size;
    struct { ULONG depth; } gil;
    BOOL trace_calls;
    char program_name[32];
    ULONG num_libs;
    struct {
        ULONG m68k_addr;
        APTR native_ptr;
        UWORD type;
    } shadow_map[M68KEMU_MAX_SHADOWS];
    UWORD num_shadows;
    BOOL shadow_full_logged;
    struct M68KIoMap ioreqs[M68KEMU_MAX_IOREQS];
    struct M68KChild *held_children;
};

struct FakeCpu {
    ULONG d[8];
    ULONG a[8];
};

static ULONG M68KEmu_GetD(void *cpu, int n) { return ((struct FakeCpu *)cpu)->d[n]; }
static ULONG M68KEmu_GetA(void *cpu, int n) { return ((struct FakeCpu *)cpu)->a[n]; }
#define THUNK_A(n) M68KEmu_GetA(cpu, n)

static BOOL m68k_in_mem(struct M68KEmuContext *ctx, ULONG addr, ULONG len)
{
    return addr != 0 && addr < ctx->mem_size && len <= ctx->mem_size - addr;
}

static APTR m68k_to_host(struct M68KEmuContext *ctx, ULONG addr)
{
    return m68k_in_mem(ctx, addr, 1) ? ctx->mem + addr : NULL;
}

static BOOL m68k_write_allowed(struct M68KEmuContext *ctx, ULONG addr)
{
    (void)ctx; (void)addr;
    return TRUE;
}

static int g_child_hold_clears = 0;
static ULONG g_child_hold_cleared_mask[2] = { 0, 0 };
static void m68k_child_hold_clear(struct M68KEmuContext *ctx, ULONG slot)
{
    (void)ctx;
    g_child_hold_clears++;
    g_child_hold_cleared_mask[slot / 32] |= 1UL << (slot & 31);
}
static BOOL m68k_guest_write_guarded(struct M68KEmuContext *ctx, ULONG addr, ULONG size)
{
    (void)ctx; (void)addr; (void)size;
    return FALSE;
}

static UWORD m68k_read16(struct M68KEmuContext *ctx, ULONG addr)
{
    if (!m68k_in_mem(ctx, addr, 2)) return 0;
    return ((UWORD)ctx->mem[addr] << 8) | ctx->mem[addr + 1];
}

static ULONG m68k_read32(struct M68KEmuContext *ctx, ULONG addr)
{
    if (!m68k_in_mem(ctx, addr, 4)) return 0;
    return ((ULONG)ctx->mem[addr] << 24) | ((ULONG)ctx->mem[addr + 1] << 16) |
           ((ULONG)ctx->mem[addr + 2] << 8) | ctx->mem[addr + 3];
}

static void m68k_write16(struct M68KEmuContext *ctx, ULONG addr, UWORD val)
{
    if (!m68k_in_mem(ctx, addr, 2)) return;
    ctx->mem[addr]     = (UBYTE)(val >> 8);
    ctx->mem[addr + 1] = (UBYTE)val;
}

static void m68k_write32(struct M68KEmuContext *ctx, ULONG addr, ULONG val)
{
    if (!m68k_in_mem(ctx, addr, 4)) return;
    ctx->mem[addr]     = (UBYTE)(val >> 24);
    ctx->mem[addr + 1] = (UBYTE)(val >> 16);
    ctx->mem[addr + 2] = (UBYTE)(val >> 8);
    ctx->mem[addr + 3] = (UBYTE)val;
}

static ULONG g_logs, g_heap_free_addr, g_heap_free_size, g_heap_frees;

static void m68k_log(struct M68KEmuContext *ctx, const char *fmt, ...)
{
    (void)ctx; (void)fmt;
    g_logs++;
}

/* These cases use a program allocation and never reach the native shadow path. */
struct M68KStructLayout { UWORD shadow_type; };
static const struct M68KStructLayout *shadow_find_layout(const char *name)
{
    static const struct M68KStructLayout port_layout = { 65 };

    if (!strcmp(name, "MsgPort"))
        return &port_layout;
    abort();
}

static void DeleteIORequest(APTR io)
{
    (void)io;
    abort();
}

static void shadow_destroy(struct M68KEmuContext *ctx, const struct M68KStructLayout *layout,
                           ULONG addr)
{
    (void)ctx; (void)layout; (void)addr;
    abort();
}

static void M68KEmu_HeapFree(struct M68KEmuContext *ctx, ULONG addr, ULONG size)
{
    (void)ctx;
    g_heap_frees++;
    g_heap_free_addr = addr;
    g_heap_free_size = size;
}

static ULONG m68k_bptr_out(struct M68KEmuContext *ctx, BPTR b)
{
    (void)ctx;
    return (ULONG)b;
}

static ULONG M68KEmu_FindLibBase(struct M68KEmuContext *ctx, const char *name)
{
    (void)ctx;
    if (!strcmp(name, "audio.device")) return 0x400;
    if (!strcmp(name, "timer.device")) return 0x300;
    return 0;
}

static ULONG M68KEmu_SetupDeviceOrResource(struct M68KEmuContext *ctx, const char *name,
                                           UWORD vectors, const struct M68KThunkEntry *tab,
                                           ULONG count)
{
    (void)vectors; (void)tab; (void)count;
    return M68KEmu_FindLibBase(ctx, name);
}

/* Freed blocks stay allocated and are recorded, so a use of a freed IOAudio
   is counted in the plain build too; the sanitizer build sees the rest. */
static void *g_allocs[512];
static BOOL g_alloc_freed[512];
static int g_nallocs = 0;
static int g_freed_io_ops = 0;

static BOOL is_freed(const void *p)
{
    if (!p) return FALSE;
    for (int i = g_nallocs - 1; i >= 0; i--)
        if (g_allocs[i] == p)
            return g_alloc_freed[i];
    return FALSE;
}

static APTR AllocVec(ULONG size, ULONG flags)
{
    (void)flags;
    void *p = calloc(1, size ? size : 1);
    assert(p && g_nallocs < 512);
    g_allocs[g_nallocs] = p;
    g_alloc_freed[g_nallocs] = FALSE;
    g_nallocs++;
    return p;
}

static void FreeVec(APTR p)
{
    if (!p) return;
    for (int i = g_nallocs - 1; i >= 0; i--)
        if (g_allocs[i] == p)
        {
            g_alloc_freed[i] = TRUE;
            break;
        }
    /* The block is released by free_all_tracked() at the end of a case, so
       that is_freed() can still answer for it. */
}

static void free_all_tracked(void)
{
    for (int i = 0; i < g_nallocs; i++)
        free(g_allocs[i]);
    g_nallocs = 0;
}

static struct Task *g_cur_task = NULL;
/* One release only gives up the lock at depth one. */
static int g_gil_errors = 0;
static void (*g_on_relock)(void);
static struct Task *FindTask(CONST_STRPTR name) { (void)name; return g_cur_task; }
static void m68k_gil_release(struct M68KEmuContext *ctx)
{
    if (!ctx->gil.depth)
        g_gil_errors++;
    else
        ctx->gil.depth--;
}

static void m68k_gil_release_wait(struct M68KEmuContext *ctx)
{
    m68k_gil_release(ctx);
}
static void m68k_gil_obtain(struct M68KEmuContext *ctx)
{
    if (g_on_relock)
    {
        void (*fn)(void) = g_on_relock;
        g_on_relock = NULL;
        fn();
    }
    ctx->gil.depth++;
}
static void Disable(void) {}
static void Enable(void) {}
static void Remove(struct Node *n)
{
    if (n->ln_Succ && n->ln_Pred)
    {
        n->ln_Succ->ln_Pred = n->ln_Pred;
        n->ln_Pred->ln_Succ = n->ln_Succ;
    }
}
static void Signal(struct Task *task, ULONG mask) { task->signals |= mask; }
static void PutMsg(struct MsgPort *port, struct Message *msg)
{
    struct List *list = &port->mp_MsgList;

    msg->mn_Node.ln_Pred = list->lh_TailPred;
    msg->mn_Node.ln_Succ = (struct Node *)&list->lh_Tail;
    list->lh_TailPred->ln_Succ = &msg->mn_Node;
    list->lh_TailPred = &msg->mn_Node;
    if (port->mp_SigTask)
        Signal(port->mp_SigTask, 1UL << port->mp_SigBit);
}
static ULONG g_replies;
static void ReplyMsg(struct Message *m) { (void)m; g_replies++; }
/* A wait of the caller lets the other tasks run: the hook stands for the
   task the caller waits for. */
static void (*g_delay_hook)(void) = NULL;
static ULONG g_delay_ticks;
static void Delay(ULONG ticks)
{
    g_delay_ticks += ticks;
    if (g_delay_hook)
    {
        void (*fn)(void) = g_delay_hook;
        g_delay_hook = NULL;
        fn();
    }
}

static struct MsgPort *CreateMsgPort(void)
{
    struct MsgPort *p = (struct MsgPort *)AllocVec(sizeof(*p), MEMF_CLEAR);
    p->mp_Node.ln_Type = NT_MSGPORT;
    p->mp_Flags = PA_SIGNAL;
    p->mp_SigTask = g_cur_task;
    NEWLIST(&p->mp_MsgList);
    return p;
}

static struct MsgPort g_prog_ports[4];
static ULONG g_prog_port_addrs[4];
static int g_nprog_ports = 0;

static struct MsgPort *m68k_port_twin(struct M68KEmuContext *ctx, ULONG mport, BOOL *own)
{
    *own = FALSE;
    if (!mport)
    {
        *own = TRUE;
        return CreateMsgPort();
    }
    for (int i = 0; i < g_nprog_ports; i++)
        if (g_prog_port_addrs[i] == mport)
            return &g_prog_ports[i];
    assert(g_nprog_ports < 4);
    struct MsgPort *p = &g_prog_ports[g_nprog_ports];
    g_prog_port_addrs[g_nprog_ports++] = mport;
    memset(p, 0, sizeof(*p));
    p->mp_Node.ln_Type = NT_MSGPORT;
    p->mp_Flags = PA_SIGNAL;
    p->mp_SigBit = ctx->mem[mport + 15];
    p->mp_SigTask = g_cur_task;
    NEWLIST(&p->mp_MsgList);
    return p;
}

static struct Device g_dev_audio, g_dev_timer;
static struct Unit g_unit_real;
static BOOL g_next_begin_quick = FALSE;
static ULONG g_aborts, g_native_waits;
static BOOL g_abort_completes;
static void (*g_in_wait)(struct IORequest *io);
static struct IORequest *g_in_flight;

static BYTE OpenDevice(CONST_STRPTR name, ULONG unit, struct IORequest *io, ULONG flags)
{
    (void)unit; (void)flags;
    io->io_Device = !strcmp(name, "audio.device") ? &g_dev_audio : &g_dev_timer;
    io->io_Unit = &g_unit_real;
    io->io_Error = 0;
    return 0;
}

static void CloseDevice(struct IORequest *io)
{
    if (is_freed(io))
        g_freed_io_ops++;
}

static void BeginIO(struct IORequest *io)
{
    if (is_freed(io))
    {
        g_freed_io_ops++;
        return;
    }
    io->io_Error = 0;
    /* the device gives ADCMD_ALLOCATE its channels in io_Unit */
    if (io->io_Command == ADCMD_ALLOCATE)
        io->io_Unit = &g_unit_real;
    if (g_next_begin_quick)
    {
        io->io_Flags |= IOF_QUICK;
        io->io_Unit = &g_unit_real;
        io->io_Message.mn_Node.ln_Type = NT_MESSAGE;
        g_next_begin_quick = FALSE;
        g_child_hold_clears = 0;
        g_child_hold_cleared_mask[0] = 0;
        g_child_hold_cleared_mask[1] = 0;
    }
    else
    {
        io->io_Flags &= (UBYTE)~IOF_QUICK;
        io->io_Message.mn_Node.ln_Type = NT_MESSAGE;
        g_in_flight = io;
    }
}

static void SendIO(struct IORequest *io) { BeginIO(io); }
static BYTE DoIO(struct IORequest *io) { (void)io; return 0; }
/* Without a simulated completion, a non-quick request stays in flight.
   A NULL request is a stale slot access. */
static struct IORequest *CheckIO(struct IORequest *io)
{
    if (!io || is_freed(io))
    {
        g_freed_io_ops++;
        return NULL;
    }
    if (io->io_Message.mn_Node.ln_Type == NT_MESSAGE && !(io->io_Flags & IOF_QUICK))
        return NULL;
    return io;
}
static struct M68KIoMap *g_watched_slot;
/* Exec Wait() on the reply port: a peer or the device completes the request. */
static ULONG Wait(ULONG mask)
{
    void (*fn)(struct IORequest *) = g_in_wait;

    g_in_wait = NULL;
    if (fn)
        fn(g_watched_slot->native);
    else if (g_in_flight && !CheckIO(g_in_flight))
        g_in_flight->io_Message.mn_Node.ln_Type = NT_FREEMSG;
    else
        abort();
    return mask;
}
static void AbortIO(struct IORequest *io)
{
    g_aborts++;
    if (is_freed(io))
        g_freed_io_ops++;
    else if (g_abort_completes)
    {
        io->io_Error = IOERR_ABORTED;
        io->io_Message.mn_Node.ln_Type = NT_REPLYMSG;
        PutMsg(io->io_Message.mn_ReplyPort, &io->io_Message);
    }
}
static BYTE WaitIO(struct IORequest *io)
{
    g_native_waits++;
    if (is_freed(io))
    {
        g_freed_io_ops++;
        return 0;
    }
    if (io->io_Message.mn_Node.ln_Type == NT_REPLYMSG)
        Remove(&io->io_Message.mn_Node);
    io->io_Message.mn_Node.ln_Type = NT_FREEMSG;
    return io->io_Error;
}

static struct IORequest *g_paula_holder = NULL;
static void (*g_paula_attach_hook)(struct M68KEmuContext *ctx, struct IORequest *io) = NULL;
static void (*g_paula_holder_hook)(struct M68KEmuContext *ctx, struct IORequest *io) = NULL;
/* Like the real one, it can wait for the bound Paula queue only when io
   is the holder. Another task may run during that wait: the hook. */
static BOOL m68k_paula_holder(struct M68KEmuContext *ctx, struct IORequest *io)
{
    if (!io || g_paula_holder != io)
        return FALSE;
    if (g_paula_holder_hook)
    {
        void (*fn)(struct M68KEmuContext *, struct IORequest *) = g_paula_holder_hook;
        g_paula_holder_hook = NULL;
        fn(ctx, io);
    }
    return g_paula_holder == io;
}
static void m68k_paula_free(struct M68KEmuContext *ctx)
{
    (void)ctx;
    g_paula_holder = NULL;
}
static void m68k_paula_attach(struct M68KEmuContext *ctx, struct IORequest *io)
{
    if (g_paula_attach_hook)
    {
        void (*fn)(struct M68KEmuContext *, struct IORequest *) = g_paula_attach_hook;
        g_paula_attach_hook = NULL;
        fn(ctx, io);
    }
    /* like the real one: reads the request after the lock came back and
       records it as the holder */
    if (is_freed(io))
    {
        g_freed_io_ops++;
        return;
    }
    (void)io->io_Device;
    (void)((struct IOAudio *)io)->ioa_AllocKey;
    g_paula_holder = io;
}

static BOOL input_request(struct M68KEmuContext *ctx, struct M68KIoMap *m, UBYTE flags)
{ (void)ctx; (void)m; (void)flags; return FALSE; }
static void input_remove_handlers(struct M68KEmuContext *ctx, struct M68KIoMap *m, struct Task *task)
{ (void)ctx; (void)m; (void)task; }

static const struct M68KThunkEntry dev_std_tab[2] = {{0, NULL}, {0, NULL}};
static const struct M68KThunkEntry dev_console_tab[3] = {{0, NULL}, {0, NULL}, {0, NULL}};
static const struct M68KThunkEntry dev_timer_tab[7] = {{0, NULL}};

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

#include "no_console_window.h"
#include "production.inc"

static int g_checks = 0;
static int g_fails = 0;

#define CHECK(cond, msg) do { \
    g_checks++; \
    if (!(cond)) { \
        fprintf(stderr, "FAIL line %d: %s\n", __LINE__, (msg)); \
        g_fails++; \
    } \
} while (0)

static UBYTE g_arena[65536];

#define ORIG_ADDR  0x3000
#define COPY_ADDR  0x6000
#define PEER_ADDR  0x6100

static struct M68KIoMap *g_watched_slot = NULL;
static struct Task *g_peer_task = NULL;
static struct Task *g_owner_task = NULL;
static struct M68KEmuContext *g_delay_ctx = NULL;
static BOOL g_attach_saw_marked = FALSE;
static BOOL g_hook_ran = FALSE;
static BOOL g_owner_released = FALSE;

/* Port twins name the task that made them; tasks live on a case's stack,
   so every case starts and ends with the twins forgotten. */
static void forget_prog_ports(void)
{
    memset(g_prog_ports, 0, sizeof(g_prog_ports));
    memset(g_prog_port_addrs, 0, sizeof(g_prog_port_addrs));
    g_nprog_ports = 0;
}

static void setup_ctx(struct M68KEmuContext *ctx)
{
    free_all_tracked();
    memset(ctx, 0, sizeof(*ctx));
    memset(g_arena, 0, sizeof(g_arena));
    forget_prog_ports();
    g_freed_io_ops = 0;
    g_paula_holder = NULL;
    g_paula_attach_hook = NULL;
    g_paula_holder_hook = NULL;
    g_delay_hook = NULL;
    g_owner_released = FALSE;
    g_next_begin_quick = FALSE;
    g_abort_completes = FALSE;
    g_in_wait = NULL;
    g_native_waits = 0;
    g_gil_errors = 0;
    g_on_relock = NULL;
    g_delay_ticks = g_replies = g_logs = g_heap_frees = g_aborts = 0;
    g_heap_free_addr = g_heap_free_size = 0;
    ctx->gil.depth = 1;
    ctx->mem = g_arena;
    ctx->mem_size = sizeof(g_arena);
}

static void setup_task(struct Process *p)
{
    memset(p, 0, sizeof(*p));
    p->pr_Task.tc_Node.ln_Type = NT_PROCESS;
}

static ULONG make_port(struct M68KEmuContext *ctx, ULONG addr, UBYTE sigbit)
{
    memset(ctx->mem + addr, 0, 34);
    ctx->mem[addr + 8] = NT_MSGPORT;
    ctx->mem[addr + 14] = PA_SIGNAL;
    ctx->mem[addr + 15] = sigbit;
    m68k_write32(ctx, addr + 20, addr + 24);
    m68k_write32(ctx, addr + 28, addr + 20);
    return addr;
}

static ULONG open_dev(struct M68KEmuContext *ctx, ULONG io_addr, ULONG port_addr, const char *name)
{
    ULONG name_addr = 0x200;
    struct FakeCpu cpu;

    snprintf((char *)(ctx->mem + name_addr), 64, "%s", name);
    memset(ctx->mem + io_addr, 0, 64);
    m68k_write32(ctx, io_addr + IO_REPLYPORT, port_addr);
    memset(&cpu, 0, sizeof(cpu));
    cpu.a[0] = name_addr;
    cpu.a[1] = io_addr;
    return (ULONG)m68k_OpenDevice(ctx, &cpu);
}

/* the program copies its opened IOAudio and sets the command */
static void prep_audio_copy(struct M68KEmuContext *ctx, ULONG addr, ULONG port,
                            UWORD key, UWORD cmd, UBYTE flags)
{
    memset(ctx->mem + addr, 0, IOA_SIZE);
    m68k_write32(ctx, addr + IO_DEVICE, 0x400);
    m68k_write32(ctx, addr + IO_REPLYPORT, port);
    m68k_write16(ctx, addr + IO_COMMAND, cmd);
    m68k_write16(ctx, addr + IOA_ALLOCKEY, key);
    ctx->mem[addr + IO_FLAGS] = flags;
}

static IPTR call_io(struct M68KEmuContext *ctx, IPTR (*fn)(struct M68KEmuContext *, void *), ULONG addr)
{
    struct FakeCpu cpu;

    memset(&cpu, 0, sizeof(cpu));
    cpu.a[1] = addr;
    return fn(ctx, &cpu);
}

static IPTR do_beginio(struct M68KEmuContext *ctx, void *cpu) { return dev_BeginIO(ctx, cpu); }


/* While Paula attaches for the copy, the peer takes the lock and submits
   a new audio copy while every slot is in use, which looks for an idle
   copy to evict. */
static void hook_peer_submits_copy_during_attach(struct M68KEmuContext *ctx, struct IORequest *io)
{
    struct Task *saved = g_cur_task;

    (void)io;
    g_hook_ran = TRUE;
    g_attach_saw_marked = g_watched_slot && (g_watched_slot->waiting || g_watched_slot->draining);
    g_cur_task = g_peer_task;
    call_io(ctx, m68k_SendIO, PEER_ADDR);
    g_cur_task = saved;
}

/* While the peer's eviction scan waits in the holder check, the task that
   owns the idle holder copy submits it again, as a player task does. */
static void hook_owner_submits_copy_during_holder_check(struct M68KEmuContext *ctx, struct IORequest *io)
{
    struct Task *saved = g_cur_task;

    (void)io;
    g_hook_ran = TRUE;
    g_cur_task = g_owner_task;
    prep_audio_copy(ctx, COPY_ADDR, 0x1000, 1, CMD_WRITE, 0);
    call_io(ctx, m68k_SendIO, COPY_ADDR);
    g_cur_task = saved;
}

/* The same, but the owner deletes its completed copy: DeleteIORequest()
   releases it through m68k_release_copy(). */
static void hook_owner_releases_copy_during_holder_check(struct M68KEmuContext *ctx, struct IORequest *io)
{
    struct Task *saved = g_cur_task;
    struct M68KIoMap *m = io_find(ctx, COPY_ADDR);

    (void)io;
    g_hook_ran = TRUE;
    g_cur_task = g_owner_task;
    g_owner_released = m && m68k_release_copy(ctx, m);
    g_cur_task = saved;
}

/* The owner waits for the peer's mark: the peer's holder check returns
   and the peer drops its mark, as audio_copy_idle() does. */
static void peer_holder_check_returns(void)
{
    if (g_watched_slot)
        g_watched_slot->draining = FALSE;
}

/* Fill the table: the audio original, timer requests, and the copy in the
   last slot. The copy has allocated its channels once; then the original
   allocated again, so the original is the Paula holder and the next
   ADCMD_ALLOCATE of the copy goes through m68k_paula_attach(). */
static struct M68KIoMap *fill_table(struct M68KEmuContext *ctx, ULONG port, ULONG peer_port)
{
    CHECK(open_dev(ctx, ORIG_ADDR, port, "audio.device") == 0, "the program opens audio.device");
    ((struct IOAudio *)io_find(ctx, ORIG_ADDR)->native)->ioa_AllocKey = 1;
    m68k_write16(ctx, ORIG_ADDR + IOA_ALLOCKEY, 1);
    for (ULONG i = 0; i < M68KEMU_MAX_IOREQS - 2; i++)
        if (open_dev(ctx, 0x3100 + i * 0x40, port, "timer.device") != 0)
            return NULL;

    prep_audio_copy(ctx, COPY_ADDR, port, 1, ADCMD_ALLOCATE, 0);
    call_io(ctx, m68k_SendIO, COPY_ADDR);
    call_io(ctx, m68k_WaitIO, COPY_ADDR);
    struct M68KIoMap *copy = io_find(ctx, COPY_ADDR);
    if (!copy)
        return NULL;

    m68k_write16(ctx, ORIG_ADDR + IO_COMMAND, ADCMD_ALLOCATE);
    g_next_begin_quick = TRUE;
    call_io(ctx, m68k_DoIO, ORIG_ADDR);
    CHECK(g_paula_holder == io_find(ctx, ORIG_ADDR)->native,
          "the original holds Paula before the copy allocates again");

    prep_audio_copy(ctx, PEER_ADDR, peer_port, 1, CMD_WRITE, 0);
    return copy;
}

static BOOL any_slot_marked(struct M68KEmuContext *ctx)
{
    for (ULONG i = 0; i < M68KEMU_MAX_IOREQS; i++)
        if (ctx->ioreqs[i].waiters || ctx->ioreqs[i].waiting || ctx->ioreqs[i].draining)
            return TRUE;
    return FALSE;
}

static void end_case(void)
{
    g_watched_slot = NULL;
    g_peer_task = NULL;
    g_owner_task = NULL;
    g_cur_task = NULL;
    g_delay_ctx = NULL;
    g_paula_attach_hook = NULL;
    g_paula_holder_hook = NULL;
    g_delay_hook = NULL;
    g_on_relock = NULL;
    g_in_wait = NULL;
    forget_prog_ports();
    free_all_tracked();
}

/* A quick ADCMD_ALLOCATE completes in the submitting call, from DoIO() or
   from BeginIO() with IOF_QUICK, and goes through m68k_paula_attach(). */
static void test_quick_allocate_completion(BOOL doio, const char *what)
{
    struct M68KEmuContext ctx;
    struct Process task, peer;
    char msg[160];

    setup_ctx(&ctx);
    setup_task(&task);
    setup_task(&peer);
    g_cur_task = &task.pr_Task;
    struct M68KIoMap *copy = fill_table(&ctx, make_port(&ctx, 0x1000, 16), make_port(&ctx, 0x1040, 17));
    snprintf(msg, sizeof(msg), "%s: the table is full with the copy in it", what);
    CHECK(copy != NULL, msg);
    if (!copy)
    {
        end_case();
        return;
    }
    struct IORequest *copy_io = copy->native;

    g_watched_slot = copy;
    g_peer_task = &peer.pr_Task;
    g_attach_saw_marked = FALSE;
    g_hook_ran = FALSE;
    prep_audio_copy(&ctx, COPY_ADDR, 0x1000, 1, ADCMD_ALLOCATE, doio ? 0 : IOF_QUICK);
    g_next_begin_quick = TRUE;
    g_paula_attach_hook = hook_peer_submits_copy_during_attach;
    call_io(&ctx, doio ? m68k_DoIO : do_beginio, COPY_ADDR);

    snprintf(msg, sizeof(msg), "%s: the completion went through m68k_paula_attach()", what);
    CHECK(g_hook_ran, msg);
    snprintf(msg, sizeof(msg), "%s: nothing used the IOAudio after it was freed", what);
    CHECK(g_freed_io_ops == 0, msg);
    snprintf(msg, sizeof(msg), "%s: the copy was not evicted for the peer's new copy", what);
    CHECK(io_find(&ctx, COPY_ADDR) == copy && copy->native == copy_io &&
          io_find(&ctx, PEER_ADDR) == NULL, msg);
    snprintf(msg, sizeof(msg), "%s: the copy is the Paula holder afterwards", what);
    CHECK(g_paula_holder == copy_io && !is_freed(copy_io), msg);
    snprintf(msg, sizeof(msg), "%s: every lock release was paired with an obtain", what);
    CHECK(g_gil_errors == 0 && ctx.gil.depth == 1, msg);
    snprintf(msg, sizeof(msg), "%s: the copy was marked while Paula attached", what);
    CHECK(g_attach_saw_marked, msg);
    snprintf(msg, sizeof(msg), "%s: no slot keeps a mark afterwards", what);
    CHECK(!any_slot_marked(&ctx), msg);
    end_case();
}

/* The copy is idle and holds Paula. A peer's full-table scan reaches it
   and waits in the holder check, with the copy marked; meanwhile the
   owner submits the copy again, as a player task does, or deletes it.
   Either call can proceed once the peer drops its mark. */
static void test_owner_call_during_holder_check(BOOL release)
{
    struct M68KEmuContext ctx;
    struct Process task, peer;
    const char *what = release ? "owner release" : "owner submit";
    char msg[160];

    setup_ctx(&ctx);
    setup_task(&task);
    setup_task(&peer);
    g_cur_task = &task.pr_Task;
    struct M68KIoMap *copy = fill_table(&ctx, make_port(&ctx, 0x1000, 16), make_port(&ctx, 0x1040, 17));
    snprintf(msg, sizeof(msg), "%s: the table is full with the copy in it", what);
    CHECK(copy != NULL, msg);
    if (!copy)
    {
        end_case();
        return;
    }
    struct IORequest *copy_io = copy->native;

    /* the copy allocates again, quickly, and becomes the holder */
    prep_audio_copy(&ctx, COPY_ADDR, 0x1000, 1, ADCMD_ALLOCATE, 0);
    g_next_begin_quick = TRUE;
    call_io(&ctx, m68k_DoIO, COPY_ADDR);
    snprintf(msg, sizeof(msg), "%s: the idle copy holds Paula", what);
    CHECK(g_paula_holder == copy_io && !copy->pending, msg);

    g_watched_slot = copy;
    g_owner_task = &task.pr_Task;
    g_hook_ran = FALSE;
    g_paula_holder_hook = release ? hook_owner_releases_copy_during_holder_check :
                                    hook_owner_submits_copy_during_holder_check;
    g_delay_hook = peer_holder_check_returns;
    g_cur_task = &peer.pr_Task;
    call_io(&ctx, m68k_SendIO, PEER_ADDR);

    snprintf(msg, sizeof(msg), "%s: the peer's scan waited in the holder check", what);
    CHECK(g_hook_ran, msg);
    if (release)
    {
        CHECK(g_owner_released && io_find(&ctx, COPY_ADDR) == NULL && g_paula_holder == NULL,
              "owner release: the completed copy was released and let go of Paula");
        CHECK(g_freed_io_ops == 0 && io_find(&ctx, PEER_ADDR) == NULL,
              "owner release: the peer's scan did not touch the released copy");
    }
    else
    {
        CHECK(io_find(&ctx, COPY_ADDR) == copy && copy->native == copy_io && copy->pending &&
              copy_io->io_Command == CMD_WRITE,
              "owner submit: the owner's CMD_WRITE on its copy was accepted and sent");
        CHECK(g_freed_io_ops == 0 && !is_freed(copy_io) && io_find(&ctx, PEER_ADDR) == NULL,
              "owner submit: the busy copy was not evicted for the peer");
    }
    snprintf(msg, sizeof(msg), "%s: every lock release was paired with an obtain", what);
    CHECK(g_gil_errors == 0 && ctx.gil.depth == 1, msg);
    snprintf(msg, sizeof(msg), "%s: no slot keeps a mark afterwards", what);
    CHECK(!any_slot_marked(&ctx), msg);
    end_case();
}

static IPTR do_deleteio(struct M68KEmuContext *ctx, void *cpu)
{
    /* DeleteIORequest uses A0; the fixture's other entry points use A1. */
    ((struct FakeCpu *)cpu)->a[0] = M68KEmu_GetA(cpu, 1);
    return thunk_exec_DeleteIORequest_m(ctx, cpu);
}

enum { EXPECTED_WAIT_TICKS = 10 };

static BOOL request_unlinked(struct M68KEmuContext *ctx, ULONG addr, ULONG port)
{
    return m68k_read32(ctx, addr) == 0 && m68k_read32(ctx, addr + 4) == 0 &&
           m68k_read32(ctx, port + 20) == port + 24 &&
           m68k_read32(ctx, port + 28) == port + 20;
}

/* Leave the mark set for the whole polling allowance and clear it if the
   caller delays for one more tick. */
static void rescue_unbounded_wait(void)
{
    if (g_delay_ticks <= EXPECTED_WAIT_TICKS)
        g_delay_hook = rescue_unbounded_wait;
    else
        peer_holder_check_returns();
}

static void test_mark_wait_refusal(ULONG depth, const char *name,
                                   IPTR (*fn)(struct M68KEmuContext *, void *), IPTR expected)
{
    static struct M68KEmuContext ctx;
    static struct Process task;

    setup_ctx(&ctx);
    setup_task(&task);
    g_cur_task = &task.pr_Task;
    struct M68KIoMap *copy = fill_table(&ctx, make_port(&ctx, 0x1000, 16),
                                       make_port(&ctx, 0x1040, 17));
    CHECK(copy != NULL, "refusal: the copy is mapped");
    if (copy)
    {
        struct IORequest *io = copy->native;
        char msg[128];

        prep_audio_copy(&ctx, COPY_ADDR, 0x1000, 1, CMD_WRITE, IOF_QUICK);
        m68k_write16(&ctx, COPY_ADDR + 18, IOA_SIZE);
        ctx.mem[COPY_ADDR + IO_ERROR] = (UBYTE)IOERR_BADADDRESS;
        if (fn == m68k_SendIO || fn == do_beginio)
        {
            struct Message *start = &((struct IOAudio *)io)->ioa_WriteMsg;

            /* The old start reply still owns the request. */
            start->mn_ReplyPort = io->io_Message.mn_ReplyPort;
            start->mn_Node.ln_Type = NT_REPLYMSG;
        }
        ctx.gil.depth = depth;
        copy->draining = TRUE;
        g_watched_slot = copy;
        g_delay_hook = rescue_unbounded_wait;
        g_next_begin_quick = TRUE;

        snprintf(msg, sizeof(msg), "%s: result at lock depth %lu", name, (unsigned long)depth);
        CHECK(call_io(&ctx, fn, COPY_ADDR) == expected, msg);
        snprintf(msg, sizeof(msg), "%s: wait budget at lock depth %lu", name, (unsigned long)depth);
        CHECK(g_delay_ticks == (depth == 1 ? EXPECTED_WAIT_TICKS : 0), msg);
        snprintf(msg, sizeof(msg), "%s: request untouched at lock depth %lu", name, (unsigned long)depth);
        CHECK(copy->draining && copy->native == io && !is_freed(io) && !copy->pending &&
              io->io_Command == ADCMD_ALLOCATE && ctx.mem[COPY_ADDR + IO_ERROR] == (UBYTE)IOERR_BADADDRESS &&
              g_replies == 0 && g_heap_frees == 0, msg);
        CHECK(g_gil_errors == 0 && ctx.gil.depth == depth, "refusal: lock depth is restored");
    }
    end_case();
}

static void peer_evicts_copy(void)
{
    struct M68KEmuContext *ctx = g_delay_ctx;
    struct Task *saved = g_cur_task;

    CHECK(ctx->gil.depth == 0, "eviction: the peer runs with the caller's lock released");
    g_cur_task = g_peer_task;
    m68k_gil_obtain(ctx);
    peer_holder_check_returns();
    call_io(ctx, m68k_SendIO, PEER_ADDR);
    /* Leave room for an erroneous resubmission, or for a rebound address. */
    io_release(ctx, io_find(ctx, 0x3100));
    m68k_gil_release(ctx);
    g_cur_task = saved;
}

static void peer_evicts_and_rebinds(void)
{
    struct M68KEmuContext *ctx = g_delay_ctx;
    struct Task *saved = g_cur_task;

    peer_evicts_copy();
    g_cur_task = g_peer_task;
    m68k_gil_obtain(ctx);
    CHECK(open_dev(ctx, COPY_ADDR, 0x1040, "timer.device") == 0,
          "eviction: the peer binds the same address in a different slot");
    m68k_write16(ctx, COPY_ADDR + 18, IOA_SIZE);
    m68k_gil_release(ctx);
    g_cur_task = saved;
}

static void test_copy_evicted_while_waiting(IPTR (*fn)(struct M68KEmuContext *, void *),
                                           BOOL rebind)
{
    static struct M68KEmuContext ctx;
    static struct Process task, peer;

    setup_ctx(&ctx);
    setup_task(&task);
    setup_task(&peer);
    g_cur_task = &task.pr_Task;
    struct M68KIoMap *copy = fill_table(&ctx, make_port(&ctx, 0x1000, 16),
                                       make_port(&ctx, 0x1040, 17));
    CHECK(copy != NULL, "eviction: the copy is mapped");
    if (copy)
    {
        struct IORequest *io = copy->native;

        m68k_write16(&ctx, COPY_ADDR + 18, IOA_SIZE);
        copy->draining = TRUE;
        g_watched_slot = copy;
        g_delay_ctx = &ctx;
        g_peer_task = &peer.pr_Task;
        g_delay_hook = rebind ? peer_evicts_and_rebinds : peer_evicts_copy;
        g_next_begin_quick = TRUE;

        IPTR result = call_io(&ctx, fn, COPY_ADDR);
        CHECK(copy == io_find(&ctx, PEER_ADDR) && is_freed(io) && g_freed_io_ops == 0,
              "eviction: the peer's copy replaced the old native request");
        CHECK(g_delay_ticks == 1 && g_gil_errors == 0 && ctx.gil.depth == 1,
              "eviction: the caller checked the mapping after retaking the lock");
        if (fn == do_deleteio && !rebind)
            CHECK(g_heap_frees == 1 && g_heap_free_addr == COPY_ADDR &&
                  g_heap_free_size == IOA_SIZE && g_logs == 0,
                  "eviction: deletion frees the unbound program allocation");
        else
            CHECK(g_heap_frees == 0, "eviction: the allocation is kept");
        if (rebind)
            CHECK(io_find(&ctx, COPY_ADDR) == &ctx.ioreqs[1] && g_logs == 1,
                  "eviction: deletion refuses a binding in another slot");
        else
            CHECK(io_find(&ctx, COPY_ADDR) == NULL,
                  "eviction: the caller did not recreate the mapping");
        if (fn == m68k_DoIO)
            CHECK(result == (IPTR)(LONG)IOERR_NOCMD, "eviction: submission refuses the lost copy");
        if (fn == m68k_SendIO)
        {
            CHECK(result == (IPTR)(LONG)IOERR_UNITBUSY &&
                  ctx.mem[COPY_ADDR + IO_ERROR] == (UBYTE)IOERR_UNITBUSY,
                  "eviction: SendIO reports a lost, unbound copy");
            CHECK(request_unlinked(&ctx, COPY_ADDR, 0x1000),
                  "eviction: refusal for the lost copy leaves no reply links");
        }
    }
    end_case();
}

static BOOL g_close_original;

static void close_during_attach(struct M68KEmuContext *ctx, struct IORequest *io)
{
    struct Task *saved = g_cur_task;

    (void)io;
    g_hook_ran = TRUE;
    g_cur_task = g_peer_task;
    call_io(ctx, m68k_CloseDevice, g_close_original ? ORIG_ADDR : COPY_ADDR);
    g_cur_task = saved;
}

static void check_during_close(struct M68KEmuContext *ctx, struct IORequest *io)
{
    (void)io;
    CHECK(g_watched_slot->draining && call_io(ctx, m68k_CheckIO, COPY_ADDR) == 0,
          "close: its own holder check protects the copy");
}

static void test_marked_close(BOOL original)
{
    static struct M68KEmuContext ctx;
    static struct Process task, peer;

    setup_ctx(&ctx);
    setup_task(&task);
    setup_task(&peer);
    g_cur_task = &task.pr_Task;
    struct M68KIoMap *copy = fill_table(&ctx, make_port(&ctx, 0x1000, 16),
                                       make_port(&ctx, 0x1040, 17));
    CHECK(copy != NULL, "close: the copy is mapped");
    if (copy)
    {
        struct IORequest *io = copy->native;

        g_close_original = original;
        g_peer_task = &peer.pr_Task;
        g_hook_ran = FALSE;
        g_paula_attach_hook = close_during_attach;
        g_next_begin_quick = TRUE;
        prep_audio_copy(&ctx, COPY_ADDR, 0x1000, 1, ADCMD_ALLOCATE, IOF_QUICK);
        call_io(&ctx, do_beginio, COPY_ADDR);
        CHECK(g_hook_ran && copy->native == io && !is_freed(io) && g_freed_io_ops == 0 &&
              g_paula_holder == io && io_find(&ctx, ORIG_ADDR),
              "close: a marked copy and its original survive the peer close");
        g_watched_slot = copy;
        g_paula_holder_hook = check_during_close;
        call_io(&ctx, m68k_CloseDevice, original ? ORIG_ADDR : COPY_ADDR);
        CHECK(io_find(&ctx, COPY_ADDR) == NULL && is_freed(io),
              "close: a later close can collect the unmarked copy");
    }
    end_case();
}

static void test_close_holds_its_copy(void)
{
    static struct M68KEmuContext ctx;
    static struct Process task;

    setup_ctx(&ctx);
    setup_task(&task);
    g_cur_task = &task.pr_Task;
    struct M68KIoMap *copy = fill_table(&ctx, make_port(&ctx, 0x1000, 16),
                                       make_port(&ctx, 0x1040, 17));
    CHECK(copy != NULL, "holder check: the copy is mapped");
    if (copy)
    {
        g_watched_slot = copy;
        g_paula_holder = copy->native;
        g_paula_holder_hook = check_during_close;
        call_io(&ctx, m68k_CloseDevice, COPY_ADDR);
        CHECK(!g_paula_holder_hook && io_find(&ctx, COPY_ADDR) == NULL,
              "holder check: close reached Paula and then released the copy");
    }
    end_case();
}

static IPTR (*g_abort_copy)(struct M68KEmuContext *, void *);

static void peer_aborts_waiting_copy(struct IORequest *io)
{
    struct M68KEmuContext *ctx = g_delay_ctx;
    struct Task *waiter = g_cur_task;
    struct MsgPort *port = io->io_Message.mn_ReplyPort;

    CHECK(ctx->gil.depth == 0 && g_watched_slot->waiting && g_watched_slot->waiters == 1 &&
          !CheckIO(io) && port->mp_SigTask == waiter,
          "abort: DoIO waits on an incomplete marked copy with its port bound");
    g_cur_task = g_peer_task;
    m68k_gil_obtain(ctx);
    call_io(ctx, g_abort_copy, COPY_ADDR);
    m68k_gil_release(ctx);
    g_cur_task = waiter;
    CHECK(port->mp_MsgList.lh_Head == &io->io_Message.mn_Node &&
          (waiter->signals & (1UL << port->mp_SigBit)),
          "abort: the native completion is queued and signals the waiter");
}

static void test_abort_wakes_waiter(IPTR (*fn)(struct M68KEmuContext *, void *))
{
    static struct M68KEmuContext ctx;
    static struct Process task, peer;

    setup_ctx(&ctx);
    setup_task(&task);
    setup_task(&peer);
    g_cur_task = &task.pr_Task;
    struct M68KIoMap *copy = fill_table(&ctx, make_port(&ctx, 0x1000, 16),
                                       make_port(&ctx, 0x1040, 17));
    CHECK(copy != NULL, "abort: the copy is mapped");
    if (copy)
    {
        struct IORequest *io = copy->native;

        prep_audio_copy(&ctx, COPY_ADDR, 0, 1, ADCMD_ALLOCATE, 0);
        g_delay_ctx = &ctx;
        g_watched_slot = copy;
        g_peer_task = &peer.pr_Task;
        g_abort_copy = fn;
        g_abort_completes = TRUE;
        g_in_wait = peer_aborts_waiting_copy;
        CHECK(call_io(&ctx, m68k_DoIO, COPY_ADDR) == (IPTR)(LONG)IOERR_ABORTED &&
              ctx.mem[COPY_ADDR + IO_ERROR] == (UBYTE)IOERR_ABORTED && g_aborts == 1 &&
              copy->native == io && !is_freed(io) && !copy->waiting && !copy->waiters && !copy->pending,
              "abort: DoIO collects the native error on the same live copy");
        CHECK(copy->ownport && !copy->ownport->mp_SigTask &&
              copy->ownport->mp_MsgList.lh_Head == (struct Node *)&copy->ownport->mp_MsgList.lh_Tail,
              "abort: the reply is removed before the private port is unbound");
    }
    end_case();
}

static void test_waiting_copy(void)
{
    static struct M68KEmuContext ctx;
    static struct Process task;

    setup_ctx(&ctx);
    setup_task(&task);
    g_cur_task = &task.pr_Task;
    struct M68KIoMap *copy = fill_table(&ctx, make_port(&ctx, 0x1000, 16),
                                       make_port(&ctx, 0x1040, 17));
    CHECK(copy != NULL, "waiting: the copy is mapped");
    if (copy)
    {
        struct IORequest *io = copy->native;

        copy->waiting = TRUE;
        copy->pending = TRUE;
        io->io_Message.mn_Node.ln_Type = NT_MESSAGE;
        io->io_Flags = 0;
        CHECK(call_io(&ctx, m68k_SendIO, COPY_ADDR) == 0 && g_delay_ticks == 0 &&
              copy->pending && io->io_Message.mn_Node.ln_Type == NT_MESSAGE,
              "waiting: a waiting-only copy refuses without a new submission or wait");

        io->io_Message.mn_Node.ln_Type = NT_REPLYMSG;
        call_io(&ctx, m68k_AbortIO, COPY_ADDR);
        call_io(&ctx, dev_AbortIO, COPY_ADDR);
        CHECK(g_aborts == 0, "waiting: neither abort entry aborts a completed request");
        CHECK(call_io(&ctx, m68k_CheckIO, COPY_ADDR) == 0 && copy->pending && copy->waiting,
              "waiting: CheckIO leaves completed native I/O for the marking task");
        CHECK(open_dev(&ctx, COPY_ADDR, 0x1000, "audio.device") == (ULONG)IOERR_OPENFAIL &&
              copy->native == io,
              "waiting: OpenDevice refuses to replace the marked copy");
        call_io(&ctx, m68k_CloseDevice, COPY_ADDR);
        CHECK(copy->native == io && !is_freed(io),
              "waiting: close keeps a copy pinned by a DoIO waiter");
    }
    end_case();
}

static void test_marked_refusal_completion(BOOL quick)
{
    static struct M68KEmuContext ctx;
    static struct Process task;

    setup_ctx(&ctx);
    setup_task(&task);
    g_cur_task = &task.pr_Task;
    struct M68KIoMap *copy = fill_table(&ctx, make_port(&ctx, 0x1000, 16),
                                       make_port(&ctx, 0x1040, 17));
    CHECK(copy != NULL, "completion: the copy is mapped");
    if (copy)
    {
        struct IORequest *io = copy->native;
        struct MsgPort *port = io->io_Message.mn_ReplyPort;
        IPTR (*fn)(struct M68KEmuContext *, void *) = quick ? do_beginio : m68k_SendIO;

        if (!quick)
        {
            prep_audio_copy(&ctx, COPY_ADDR, 0x1000, 1, ADCMD_ALLOCATE, IOF_QUICK);
            g_next_begin_quick = TRUE;
            call_io(&ctx, do_beginio, COPY_ADDR);
            CHECK(!copy->pending && io->io_Message.mn_Node.ln_Type == NT_FREEMSG &&
                  (io->io_Flags & IOF_QUICK),
                  "completion: the old quick BeginIO completed without a native reply");
        }
        prep_audio_copy(&ctx, COPY_ADDR, 0x1000, 1, CMD_WRITE, quick ? IOF_QUICK : 0);
        UBYTE native_type = io->io_Message.mn_Node.ln_Type;
        copy->draining = TRUE;
        g_watched_slot = copy;
        g_delay_hook = rescue_unbounded_wait;
        g_next_begin_quick = TRUE;
        CHECK(call_io(&ctx, fn, COPY_ADDR) == (IPTR)(LONG)IOERR_UNITBUSY &&
              ctx.mem[COPY_ADDR + IO_ERROR] == (UBYTE)IOERR_UNITBUSY &&
              ctx.mem[COPY_ADDR + IO_FLAGS] == (quick ? IOF_QUICK : 0) &&
              g_delay_ticks == EXPECTED_WAIT_TICKS && copy->draining &&
              io->io_Error == 0 && io->io_Command == ADCMD_ALLOCATE &&
              io->io_Message.mn_Node.ln_Type == native_type,
              "completion: a safe refusal completes without changing the native request");
        CHECK(request_unlinked(&ctx, COPY_ADDR, 0x1000) && !task.pr_Task.signals &&
              port->mp_MsgList.lh_Head == (struct Node *)&port->mp_MsgList.lh_Tail,
              "completion: neither reply port contains the refused request");
        CHECK(call_io(&ctx, m68k_CheckIO, COPY_ADDR) == 0,
              "completion: CheckIO still leaves the marked copy alone");
        ULONG waits = g_native_waits;
        CHECK(call_io(&ctx, m68k_WaitIO, COPY_ADDR) == (IPTR)(LONG)IOERR_UNITBUSY,
              "completion: WaitIO returns the refused submission's io_Error");
        CHECK(g_native_waits == waits &&
              ctx.mem[COPY_ADDR + IO_ERROR] == (UBYTE)IOERR_UNITBUSY,
              "completion: WaitIO preserves io_Error without a native wait");
        copy->draining = FALSE;
        CHECK(call_io(&ctx, m68k_CheckIO, COPY_ADDR) == COPY_ADDR &&
              ctx.mem[COPY_ADDR + IO_ERROR] == (UBYTE)IOERR_UNITBUSY,
              "completion: CheckIO can see the existing idle copy without replacing the error");
    }
    end_case();
}

static void test_full_table_refusal(void)
{
    static struct M68KEmuContext ctx;
    static struct Process task;

    setup_ctx(&ctx);
    setup_task(&task);
    g_cur_task = &task.pr_Task;
    struct M68KIoMap *copy = fill_table(&ctx, make_port(&ctx, 0x1000, 16),
                                       make_port(&ctx, 0x1040, 17));
    CHECK(copy != NULL, "full table: the copy is mapped");
    if (copy)
    {
        copy->draining = TRUE;
        shadow_register(&ctx, 0x1080, &task.pr_Task, 0);
        m68k_write32(&ctx, 0x1040 + 16, 0x1080);
        CHECK(call_io(&ctx, do_beginio, PEER_ADDR) == (IPTR)(LONG)IOERR_UNITBUSY &&
              ctx.mem[PEER_ADDR + IO_ERROR] == (UBYTE)IOERR_UNITBUSY &&
              io_find(&ctx, PEER_ADDR) == NULL,
              "full table: the rejected BeginIO is completed in program memory");
        CHECK(request_unlinked(&ctx, PEER_ADDR, 0x1040) && !task.pr_Task.signals,
              "full table: the refused request is never linked on the program port");
        BOOL own = FALSE;
        struct MsgPort *twin = m68k_port_twin(&ctx, 0x1040, &own);
        CHECK(twin && !own && shadow_register(&ctx, 0x1040, twin, shadow_find_layout("MsgPort")->shadow_type),
              "full table: the same port later has an empty native twin");
        ULONG waits = g_native_waits;
        CHECK(call_io(&ctx, m68k_CheckIO, PEER_ADDR) == 0 &&
              call_io(&ctx, m68k_WaitIO, PEER_ADDR) == (IPTR)(LONG)IOERR_NOCMD &&
              g_native_waits == waits && ctx.mem[PEER_ADDR + IO_ERROR] == (UBYTE)IOERR_UNITBUSY,
              "full table: there is no native operation to check or collect");
        m68k_write16(&ctx, PEER_ADDR + 18, IOA_SIZE);
        call_io(&ctx, do_deleteio, PEER_ADDR);
        CHECK(g_heap_frees == 1 && g_heap_free_addr == PEER_ADDR &&
              request_unlinked(&ctx, PEER_ADDR, 0x1040) &&
              twin && twin->mp_MsgList.lh_Head == (struct Node *)&twin->mp_MsgList.lh_Tail,
              "full table: deletion frees the unlinked request even after the port gains a twin");
    }
    end_case();
}

static BOOL g_drop_waiting_mark;

static void collector_attach_peer(struct M68KEmuContext *ctx, struct IORequest *io)
{
    struct Task *saved = g_cur_task;

    (void)io;
    g_hook_ran = TRUE;
    if (g_drop_waiting_mark)
        g_watched_slot->waiting = FALSE;
    else
        g_watched_slot->draining = FALSE;
    g_cur_task = g_peer_task;
    call_io(ctx, m68k_CloseDevice, COPY_ADDR);
    g_cur_task = saved;
}

static void test_collector_copy_out_mark(BOOL waiting)
{
    static struct M68KEmuContext ctx;
    static struct Process task, peer;

    setup_ctx(&ctx);
    setup_task(&task);
    setup_task(&peer);
    g_cur_task = &task.pr_Task;
    struct M68KIoMap *copy = fill_table(&ctx, make_port(&ctx, 0x1000, 16),
                                       make_port(&ctx, 0x1040, 17));
    CHECK(copy != NULL, "collector: the copy is mapped");
    if (copy)
    {
        struct IORequest *io = copy->native;

        copy->pending = TRUE;
        copy->waiting = waiting;
        copy->draining = !waiting;
        io->io_Message.mn_Node.ln_Type = NT_REPLYMSG;
        g_hook_ran = FALSE;
        g_drop_waiting_mark = waiting;
        g_watched_slot = copy;
        g_peer_task = &peer.pr_Task;
        g_paula_attach_hook = collector_attach_peer;
        CHECK(m68k_ioreq_getmsg(&ctx, &io->io_Message) == COPY_ADDR && g_hook_ran &&
              copy->native == io && !is_freed(io) && g_freed_io_ops == 0 &&
              g_paula_holder == io && !any_slot_marked(&ctx),
              "collector: copy-out keeps its own mark after the other task clears its mark");
    }
    end_case();
}

static void observe_private_port_before_relock(void)
{
    CHECK(g_watched_slot->ownport && g_watched_slot->ownport->mp_SigTask == g_cur_task,
          "DoIO: the private port is still bound before taking the program lock");
}

static void test_private_port_reset_after_relock(void)
{
    static struct M68KEmuContext ctx;
    static struct Process task;

    setup_ctx(&ctx);
    setup_task(&task);
    g_cur_task = &task.pr_Task;
    struct M68KIoMap *copy = fill_table(&ctx, make_port(&ctx, 0x1000, 16),
                                       make_port(&ctx, 0x1040, 17));
    CHECK(copy != NULL, "DoIO: the copy is mapped");
    if (copy)
    {
        prep_audio_copy(&ctx, COPY_ADDR, 0, 1, ADCMD_ALLOCATE, 0);
        g_watched_slot = copy;
        g_on_relock = observe_private_port_before_relock;
        g_next_begin_quick = TRUE;
        CHECK(call_io(&ctx, m68k_DoIO, COPY_ADDR) == 0 && !g_on_relock &&
              copy->ownport && !copy->ownport->mp_SigTask,
              "DoIO: the private port is unbound afterwards");
    }
    end_case();
}

static void test_audio_begin_quick_releases_hold(void)
{
    static struct M68KEmuContext ctx;
    static struct Process task;

    setup_ctx(&ctx);
    setup_task(&task);
    g_cur_task = &task.pr_Task;
    ULONG port = make_port(&ctx, 0x1000, 16);
    CHECK(open_dev(&ctx, 0x2000, port, "audio.device") == 0,
          "L3c: open audio.device for quick audio_begin");
    struct M68KIoMap *m = io_find(&ctx, 0x2000);
    CHECK(m != NULL, "L3c: audio slot found");
    if (m)
    {
        ULONG idx = (ULONG)(m - ctx.ioreqs);

        ctx.held_children = (struct M68KChild *)(IPTR)1;
        g_child_hold_clears = 0;
        g_child_hold_cleared_mask[0] = 0;
        g_child_hold_cleared_mask[1] = 0;
        m68k_write16(&ctx, 0x2000 + IO_COMMAND, CMD_WRITE);
        ctx.mem[0x2000 + IO_FLAGS] = IOF_QUICK;
        g_next_begin_quick = TRUE;
        call_io(&ctx, do_beginio, 0x2000);
        CHECK(g_child_hold_clears == 1 &&
              (g_child_hold_cleared_mask[idx / 32] & (1UL << (idx & 31))) != 0,
              "L3c: quick audio_begin releases child hold after copy-out");
    }
    end_case();
}

int main(void)
{
    test_quick_allocate_completion(TRUE, "DoIO");
    test_quick_allocate_completion(FALSE, "quick BeginIO");
    test_audio_begin_quick_releases_hold();
    test_owner_call_during_holder_check(FALSE);
    test_owner_call_during_holder_check(TRUE);
    for (ULONG depth = 1; depth <= 2; depth++)
    {
        test_mark_wait_refusal(depth, "DoIO", m68k_DoIO, (IPTR)(LONG)IOERR_NOCMD);
        test_mark_wait_refusal(depth, "SendIO", m68k_SendIO, 0);
        test_mark_wait_refusal(depth, "BeginIO", do_beginio, 0);
        test_mark_wait_refusal(depth, "DeleteIORequest", do_deleteio, 0);
    }
    test_copy_evicted_while_waiting(do_deleteio, FALSE);
    test_copy_evicted_while_waiting(do_deleteio, TRUE);
    test_copy_evicted_while_waiting(m68k_DoIO, FALSE);
    test_copy_evicted_while_waiting(m68k_SendIO, FALSE);
    test_marked_close(FALSE);
    test_marked_close(TRUE);
    test_close_holds_its_copy();
    test_abort_wakes_waiter(m68k_AbortIO);
    test_abort_wakes_waiter(dev_AbortIO);
    test_waiting_copy();
    test_marked_refusal_completion(FALSE);
    test_marked_refusal_completion(TRUE);
    test_full_table_refusal();
    test_collector_copy_out_mark(FALSE);
    test_collector_copy_out_mark(TRUE);
    test_private_port_reset_after_relock();
    printf("audio_paula_attach_mark: %d checks, %d failures\n", g_checks, g_fails);
    return g_fails ? 1 : 0;
}
