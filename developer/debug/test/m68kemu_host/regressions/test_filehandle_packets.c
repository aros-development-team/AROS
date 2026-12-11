/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.
    Author: Michele Dipace (@kaffeine1)

    Recording DOS and Exec for the 68k FileHandle packet path.
*/
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef uint8_t UBYTE;
typedef uint16_t UWORD;
typedef uint32_t ULONG;
typedef int32_t LONG;
typedef uintptr_t IPTR;
typedef uintptr_t BPTR;
typedef int BOOL;
typedef void *APTR;
typedef char *STRPTR;
typedef const char *CONST_STRPTR;

#include "constants.inc"
#include "file-record.inc"

enum {
    FALSE = 0, TRUE = 1, MEMF_CLEAR = 1, MEMF_PUBLIC = 2,
    NT_MSGPORT = 4, NT_MESSAGE = 5, NT_REPLYMSG = 7,
    PA_SIGNAL = 0, PA_SOFTINT = 1, PA_IGNORE = 2, PF_ACTION = 3,
    NOTIFY_CLASS = 1, NOTIFY_CODE = 2
};

#define BNULL ((BPTR)0)
#define MKBADDR(ptr) ((BPTR)(ptr))
#define BADDR(bptr) ((void *)(bptr))
#define THUNK_D(n) (((struct Registers *)cpu)->d[n])
#define THUNK_A(n) (((struct Registers *)cpu)->a[n])
#define THUNK_PTR(n) m68k_to_host_or_shadow(ctx, THUNK_A(n))
#define THUNK_DPTR(n) m68k_to_host_or_shadow(ctx, THUNK_D(n))
#define bug(...) do { } while (0)

struct Registers { ULONG a[8], d[8]; };
struct Task { LONG ioerr; };
struct TagItem { ULONG ti_Tag; IPTR ti_Data; };
struct Message { struct { char *ln_Name; } mn_Node; UWORD mn_Length; };
struct List { struct Message *lh_Head; };
struct MsgPort {
    struct Task *mp_SigTask;
    UBYTE mp_Flags, mp_SigBit;
    struct List mp_MsgList;
};
struct IntuiMessage { struct Message ExecMessage; };
struct NotifyMessage { struct Message msg; ULONG nm_Class, nm_Code; };
struct WBStartup { struct Message msg; };
struct WBArg { LONG stub; };
struct M68KStructLayout { UWORD shadow_type; ULONG m68k_size; };
struct FileHandle { struct MsgPort *fh_Type; };

struct M68KEmuContext {
    UBYTE *mem;
    ULONG mem_size;
    ULONG pc_ring[512];
    ULONG pc_ring_pos;
    BOOL trace_calls, low_guard, fh_refused_said, lock_read_refused_said;
    BPTR *handles;
    ULONG num_handles;
    UBYTE handle_lock[M68KEMU_MAX_HANDLES];
    ULONG handle_releases[M68KEMU_MAX_HANDLES];
    UWORD handle_owned[M68KEMU_MAX_HANDLES];
    UBYTE handle_lent[M68KEMU_MAX_HANDLES];
    struct M68KFileHandle *files;
#if HAVE_FILE_PORTS
    struct M68KFileHandle *files_closed;
    ULONG file_token;
#else
    ULONG file_port, file_token;
#endif
    UWORD num_shadows;
    struct { ULONG m68k_addr; void *native_ptr; UWORD type; } shadow_map[8];
    struct Message *wb_startup;
    char program_name[32];
};

static unsigned checks, failures, opens, closes, reads, writes, seeks, resizes;
static unsigned releases, obtains, freed;
static unsigned foreign_port_logs;
static LONG position, file_size;
static BOOL gil = TRUE, interactive = TRUE, fail_close, fail_heap, probe_close, console_ended;
static BPTR active_native, last_file;
static UBYTE contents[48];
static struct Task caller, peer, handler;
static struct Task *running = &caller;
static const BPTR legacy_out = UINT64_C(0x103009010);
/* The native files and the handler ports in their fh_Type */
static struct MsgPort console_port, second_port, old_console, boot_fs;
/* pr_MsgPort of the program's main process, of another process and of a
   handler's process */
static struct MsgPort main_proc_port = { .mp_SigTask = &caller };
static struct MsgPort peer_proc_port = { .mp_SigTask = &peer };
static struct MsgPort handler_proc_port = { .mp_SigTask = &handler };
/* ports that signal no task: none to signal, a soft interrupt, ignored */
static struct MsgPort untasked_port;
static struct MsgPort softint_port = { .mp_SigTask = &handler, .mp_Flags = PA_SOFTINT };
static struct MsgPort ignore_port = { .mp_SigTask = &handler, .mp_Flags = PA_IGNORE };
/* the native twin of a port in program memory that served a device */
static struct MsgPort twin_port = { .mp_SigTask = &caller };
static struct FileHandle opened_fh = { &console_port }, second_fh = { &second_port };
#define opened ((BPTR)&opened_fh)
#define second ((BPTR)&second_fh)
static const BPTR legacy = UINT64_C(0x103008010);

#define CHECK(expr) do {                                                          \
    checks++;                                                                     \
    if (!(expr)) {                                                                \
        fprintf(stderr, "line %d: %s\n", __LINE__, #expr);                         \
        failures++;                                                               \
    }                                                                             \
} while (0)

static void m68k_low_write_trap(struct M68KEmuContext *ctx, ULONG addr, const char *who)
{
    abort();
}
static void m68k_log(struct M68KEmuContext *ctx, const char *fmt, ...)
{
    (void)ctx;
    if (strstr(fmt, "outside the program"))
        foreign_port_logs++;
}
#include "accessors.inc"

static void *AllocVec(size_t size, ULONG flags)
{
    return flags & MEMF_CLEAR ? calloc(1, size) : malloc(size);
}
static void FreeVec(void *p) { free(p); }

static ULONG heap_next = 0x1000, reusable_addr, reusable_size;
static ULONG M68KEmu_HeapAlloc(struct M68KEmuContext *ctx, ULONG size, ULONG flags)
{
    ULONG addr = heap_next;
    if (fail_heap)
        return 0;
    if (size == reusable_size)
    {
        addr = reusable_addr;
        reusable_size = 0;
    }
    else
        heap_next += (size + 7) & ~7u;
    assert(m68k_in_mem(ctx, addr, size));
    if (flags & MEMF_CLEAR)
        memset(ctx->mem + addr, 0, size);
    return addr;
}
static void M68KEmu_HeapFree(struct M68KEmuContext *ctx, ULONG addr, ULONG size)
{
    assert(m68k_in_mem(ctx, addr, size));
    memset(ctx->mem + addr, 0xcd, size);
    reusable_addr = addr;
    reusable_size = size;
    freed++;
}

static void *shadow_lookup(struct M68KEmuContext *ctx, ULONG addr)
{
    for (UWORD i = 0; i < ctx->num_shadows; i++)
        if (ctx->shadow_map[i].m68k_addr == addr)
            return ctx->shadow_map[i].native_ptr;
    return NULL;
}
static const struct M68KStructLayout *shadow_find_layout(const char *name)
{
    static const struct M68KStructLayout port = {193, 34};
    return !strcmp(name, "MsgPort") ? &port : NULL;
}

static LONG IoErr(void) { return running->ioerr; }
static void SetIoErr(LONG err) { running->ioerr = err; }

static BPTR Open(const char *name, LONG access)
{
    if (!strcmp(name, "second") && access == 1006 && gil)
        return second;
    assert(!strcmp(name, "file") && access == 1006 && gil);
    assert(active_native == BNULL);
    console_ended = FALSE;
    opens++;
    active_native = opened;
    return opened;
}
static BOOL Close(BPTR file)
{
    assert(gil);
    closes++;
    last_file = file;
    if (file == opened)
    {
        assert(active_native == file);
        active_native = BNULL;
        console_ended = TRUE;   /* the handler behind it ends with the file */
    }
    SetIoErr(fail_close ? ERROR_SEEK_ERROR : 0);
    return !fail_close;
}
static LONG IsInteractive(BPTR file) { return file == opened && interactive ? DOSTRUE : DOSFALSE; }
static BPTR Input(void) { return legacy; }
static BPTR Output(void) { return legacy_out; }

static struct M68KEmuContext *current_ctx;
static ULONG current_handle;
static IPTR thunk_dos_Close(struct M68KEmuContext *ctx, void *cpu);

static LONG Read(BPTR file, void *buffer, LONG len)
{
    LONG available = file_size > position ? file_size - position : 0;
    last_file = file;
    reads++;
    assert(file && (file == active_native || file == legacy));
    if (probe_close)
    {
        struct Registers cpu = { .d = {0, current_handle} };
        assert(!gil);
        unsigned before = closes;

        running = &peer;
        gil = TRUE;
        CHECK(thunk_dos_Close(current_ctx, &cpu) == DOSFALSE);
        CHECK(IoErr() == ERROR_OBJECT_IN_USE);
        CHECK(closes == before && active_native == file);
        gil = FALSE;
        running = &caller;
        CHECK(IoErr() == 0);
    }
    if (len > available)
        len = available;
    memcpy(buffer, contents + position, len);
    position += len;
    SetIoErr(0);
    return len;
}
static LONG Write(BPTR file, const void *buffer, LONG len)
{
    last_file = file;
    writes++;
    assert(file == active_native || file == legacy);
    assert(len >= 0 && position + len <= (LONG)sizeof(contents));
    memcpy(contents + position, buffer, len);
    position += len;
    if (position > file_size)
        file_size = position;
    SetIoErr(0);
    return len;
}
static LONG Seek(BPTR file, LONG offset, LONG mode)
{
    LONG old = position;
    LONG next = mode == -1 ? offset : position + offset;
    last_file = file;
    seeks++;
    assert(file == active_native || file == legacy);
    if (next < 0 || next > file_size)
    {
        SetIoErr(ERROR_SEEK_ERROR);
        return -1;
    }
    SetIoErr(0);
    position = next;
    return old;
}
static LONG SetFileSize(BPTR file, LONG size, LONG mode)
{
    last_file = file;
    resizes++;
    assert(file == active_native && mode == -1 && size >= 0);
    file_size = size;
    SetIoErr(0);
    return size;
}

static void m68k_gil_release(struct M68KEmuContext *ctx)
{
    assert(gil);
    gil = FALSE;
    releases++;
}
static void m68k_gil_obtain(struct M68KEmuContext *ctx)
{
    assert(!gil);
    gil = TRUE;
    obtains++;
}
static void m68k_wait_sigs(struct M68KEmuContext *ctx, ULONG mask)
{
    fprintf(stderr, "reply queue empty (signal mask %u)\n", mask);
    exit(2);
}
static void m68k_window_flags_in(struct M68KEmuContext *ctx) {}
static ULONG m68k_ioreq_of(struct M68KEmuContext *ctx, struct Message *msg) { return 0; }
static ULONG m68k_ioreq_getmsg(struct M68KEmuContext *ctx, struct Message *msg) { return 0; }
static ULONG m68k_wbstartup_in(struct M68KEmuContext *ctx, struct Message *msg) { return 0; }
static ULONG imsg_to_m68k(struct M68KEmuContext *ctx, struct IntuiMessage *msg) { return 0; }
static ULONG notifymsg_to_m68k(struct M68KEmuContext *ctx, struct NotifyMessage *msg) { return 0; }
static BOOL deliver_wbstartup(struct M68KEmuContext *ctx, struct MsgPort *port, ULONG msg)
{
    return FALSE;
}
static struct Task *FindTask(void *name) { return running; }
static BOOL IsListEmpty(struct List *list) { return !list->lh_Head; }
static void Signal(struct Task *task, ULONG mask) { assert(task == &caller && mask); }
static void PutMsg(struct MsgPort *port, struct Message *msg)
{
    assert(gil && !port->mp_MsgList.lh_Head);
    port->mp_MsgList.lh_Head = msg;
}
static struct Message *WaitPort(struct MsgPort *port)
{
    assert(port->mp_MsgList.lh_Head);
    return port->mp_MsgList.lh_Head;
}
static struct Message *GetMsg(struct MsgPort *port)
{
    struct Message *msg = port->mp_MsgList.lh_Head;
    port->mp_MsgList.lh_Head = NULL;
    return msg;
}

/* Only DOS tags are sent through this fixture. These other tag IDs are
   exempt from address inference in the common converter. */
enum {
    WA_IDCMP = 100, WA_Flags, SA_DisplayID, SA_Overscan, BIDTAG_SourceID,
    BIDTAG_MonitorID, BIDTAG_DIPFMustHave, BIDTAG_DIPFMustNotHave,
    ASLSM_InitialDisplayID, ASLSM_PropertyFlags, ASLSM_PropertyMask
};
static IPTR M68KEmu_GuestValue(struct M68KEmuContext *ctx, ULONG v, IPTR native)
{
    return native;
}

static struct TagItem *FindTagItem(ULONG wanted, struct TagItem *tags)
{
    while (tags)
    {
        if (tags->ti_Tag == TAG_DONE)
            return NULL;
        if (tags->ti_Tag == wanted)
            return tags;
        if (tags->ti_Tag == TAG_MORE)
            tags = (struct TagItem *)tags->ti_Data;
        else
            tags++;
    }
    return NULL;
}

static IPTR tag_value(ULONG wanted, struct TagItem *tags)
{
    struct TagItem *item = FindTagItem(wanted, tags);

    return item ? item->ti_Data : 0;
}

static BPTR shell_output;
static IPTR shell_input, shell_script, shell_scalar, shell_console;
static const ULONG scalar_tag = TAG_USER + 900;
static LONG SystemTagList(CONST_STRPTR cmd, struct TagItem *tags)
{
    assert(!strcmp(cmd, "file"));
    shell_output = tag_value(SYS_Output, tags);
    shell_input = tag_value(SYS_Input, tags);
    shell_script = tag_value(SYS_ScriptInput, tags);
    shell_scalar = tag_value(scalar_tag, tags);
    shell_console = tag_value(NP_ConsoleTask, tags);
    *(LONG *)FindTagItem(SYS_CliNumPtr, tags)->ti_Data = 21;
    return 17;
}

/* No process of the program uses a lock here: a slot ends with the
   program's last hold (m68k_lock_in_use() is in m68kemu_tasks.c) */
static BOOL m68k_lock_in_use(struct M68KEmuContext *ctx, BPTR b, BOOL taken)
{
    (void)ctx;
    (void)b;
    (void)taken;
    return FALSE;
}

/* Two processes of the program, each with its own task state */
struct M68KTaskState { ULONG handler_port[2]; struct MsgPort *handler_native[2]; };
static struct M68KTaskState main_state, other_state, *current_state = &main_state;
static struct M68KTaskState *m68k_ts(struct M68KEmuContext *ctx) { return current_state; }
/* The program's task is the caller; peer and handler are outside it. As in
   the real one, a NULL task matches a free slot. */
static struct M68KTaskState *m68k_ts_find(struct M68KEmuContext *ctx, struct Task *task)
{
    (void)ctx;
    return task == &caller || !task ? &main_state : NULL;
}
static BOOL m68k_port_remembered(struct M68KEmuContext *ctx, ULONG port)
{
    return main_state.handler_port[0] == port || main_state.handler_port[1] == port ||
           other_state.handler_port[0] == port || other_state.handler_port[1] == port;
}

/* Native DOS calls that take a MsgPort: the port they were given. pr_ConsoleTask
   and pr_FileSystemTask of the native process. */
static struct MsgPort *native_console = &old_console, *native_fs = &boot_fs, *last_port;
static unsigned program_shadows, ended_reads;
static struct MsgPort *SetConsoleTask(struct MsgPort *port)
{
    struct MsgPort *old = native_console;

    native_console = port;
    return old;
}
static struct MsgPort *GetConsoleTask(void) { return native_console; }
static struct MsgPort *SetFileSysTask(struct MsgPort *port)
{
    struct MsgPort *old = native_fs;

    native_fs = port;
    return old;
}
static struct MsgPort *GetFileSysTask(void) { return native_fs; }
static IPTR last_arg1;
static BOOL ErrorReport(LONG code, LONG type, IPTR arg1, struct MsgPort *device)
{
    last_arg1 = arg1;
    last_port = device;
    return FALSE;
}
/* Only lock handles the bridge marked are read as locks here. */
static BOOL m68k_filelock_valid(BPTR lock) { return FALSE; }
static LONG ReadLink(struct MsgPort *port, BPTR lock, CONST_STRPTR path, CONST_STRPTR buffer, ULONG size)
{
    last_port = port;
    return DOSFALSE;
}
static void AbortPkt(struct MsgPort *port, APTR packet) { last_port = port; }

/* A 68k copy of a native port; one over program memory is counted. */
static ULONG shadow_create_by_name(struct M68KEmuContext *ctx, const char *name, void *native)
{
    UWORD i;

    assert(!strcmp(name, "MsgPort"));
    if ((uintptr_t)native >= (uintptr_t)ctx->mem && (uintptr_t)native < (uintptr_t)ctx->mem + ctx->mem_size)
        program_shadows++;
    if (native == &console_port && console_ended)
        ended_reads++;   /* a copy reads the port of a handler that has ended */
    for (i = 0; i < ctx->num_shadows; i++)
        if (ctx->shadow_map[i].native_ptr == native)
            return ctx->shadow_map[i].m68k_addr;
    assert(i < 8);
    ctx->shadow_map[i].m68k_addr = 0x3800 + i * 0x40;
    ctx->shadow_map[i].native_ptr = native;
    ctx->shadow_map[i].type = 193;
    ctx->num_shadows++;
    return ctx->shadow_map[i].m68k_addr;
}

#include "handles.inc"
#include "ports.inc"
#include "tags.inc"
struct DosList;
#include "thunks.inc"

/* Offsets of the 68k wire layout used by the caller. */
enum {
    NAME = 0x500, BUFFER = 0x600, MSG = 0x700, PKT = MSG + 20,
    REPLY = 0x800, NATIVE_REPLY = 0x900, TAGS = 0xa00, CLI_NUM = 0xb00,
    HANDLER_PORT = 0x3300, MAIN_PROC = 0x3400, PEER_PROC = 0x3500, TWIN_REPLY = 0x3600,
    MEM_SIZE = 0x4000
};

static ULONG open_file(struct M68KEmuContext *ctx)
{
    struct Registers cpu = { .d = {0, NAME, 1006} };
    return thunk_dos_Open(ctx, &cpu);
}

static void make_packet(struct M68KEmuContext *ctx, ULONG reply, LONG action,
                        ULONG token, ULONG arg2, LONG arg3)
{
    memset(ctx->mem + MSG, 0, 68);
    m68k_write32(ctx, MSG + 10, PKT);
    m68k_write32(ctx, PKT, MSG);
    m68k_write32(ctx, PKT + 4, reply);
    m68k_write32(ctx, PKT + 8, action);
    m68k_write32(ctx, PKT + 12, 0x55555555);
    m68k_write32(ctx, PKT + 16, 0x55555555);
    m68k_write32(ctx, PKT + 20, token);
    m68k_write32(ctx, PKT + 24, arg2);
    m68k_write32(ctx, PKT + 28, arg3);
}
static void send_packet(struct M68KEmuContext *ctx, ULONG port, ULONG msg)
{
    struct Registers cpu = { .a = {port, msg} };
    thunk_exec_PutMsg_m(ctx, &cpu);
}
static void expect_reply(struct M68KEmuContext *ctx, ULONG from, ULONG reply, LONG res1, LONG res2)
{
    struct Registers cpu = { .a = {reply} };
    BOOL queued = reply == REPLY ? m68k_read32(ctx, reply + 20) == MSG :
                  ((struct MsgPort *)shadow_lookup(ctx, reply))->mp_MsgList.lh_Head != NULL;

    CHECK((LONG)m68k_read32(ctx, PKT + 12) == res1);
    CHECK((LONG)m68k_read32(ctx, PKT + 16) == res2);
    CHECK(m68k_read32(ctx, PKT + 4) == from);
    CHECK(ctx->mem[MSG + 8] == NT_REPLYMSG);
    CHECK(queued);
    if (queued)
    {
        CHECK(thunk_exec_WaitPort(ctx, &cpu) == (reply == REPLY ? MSG : reply));
        CHECK(thunk_exec_GetMsg(ctx, &cpu) == MSG);
        CHECK(thunk_exec_GetMsg(ctx, &cpu) == 0);
    }
    CHECK(IoErr() == 321);
}
static void packet(struct M68KEmuContext *ctx, ULONG port, ULONG reply, ULONG token,
                   LONG action, ULONG arg2, LONG arg3, LONG res1, LONG res2, BOOL native)
{
    unsigned before = releases;
    make_packet(ctx, reply, action, token, arg2, arg3);
    SetIoErr(321);
    send_packet(ctx, port, MSG);
    expect_reply(ctx, port, reply, res1, res2);
    CHECK(gil && releases == before + native && obtains == releases);
}

/* A handler's pr_MsgPort, reached through the separate copy that
   GetDeviceProc() makes for dvp_Port, and the pr_MsgPort of another
   process signal tasks outside the program. A packet that names one as
   its reply port is refused: no I/O, nothing in the packet, no carrier on
   the native port. A port that signals no task is accepted, as before.
   The main process's own pr_MsgPort takes the reply, and the program
   collects it with WaitPort() and GetMsg() before it calls DOS again;
   also before its first lookup of its Process, when that port is still a
   list in program memory. */
static void test_process_ports(struct M68KEmuContext *ctx, ULONG port, ULONG token)
{
    const ULONG foreign[] = {HANDLER_PORT, PEER_PROC + M68K_PR_MSGPORT};
    const ULONG own = MAIN_PROC + M68K_PR_MSGPORT;
    struct MsgPort *const quiet[] = {&untasked_port, &softint_port, &ignore_port};
    struct Registers cpu = { .a = {own} };
    UWORD shadows = ctx->num_shadows;
    unsigned before_reads;

    assert(shadows + 3 <= 8);
    ctx->shadow_map[shadows].m68k_addr = HANDLER_PORT;
    ctx->shadow_map[shadows].native_ptr = &handler_proc_port;
    ctx->shadow_map[shadows].type = 193;
    ctx->shadow_map[shadows + 1].m68k_addr = PEER_PROC + M68K_PR_MSGPORT;
    ctx->shadow_map[shadows + 1].native_ptr = &peer_proc_port;
    ctx->shadow_map[shadows + 1].type = 193;
    ctx->shadow_map[shadows + 2].m68k_addr = own;
    ctx->shadow_map[shadows + 2].native_ptr = &main_proc_port;
    ctx->shadow_map[shadows + 2].type = 193;
    ctx->num_shadows = shadows + 3;
    for (unsigned i = 0; i < sizeof(foreign) / sizeof(*foreign); i++)
    {
        unsigned before_io = releases, before_logs = foreign_port_logs;

        before_reads = reads;
        make_packet(ctx, foreign[i], ACTION_READ, token, BUFFER, 1);
        send_packet(ctx, port, MSG);
        CHECK(releases == before_io && reads == before_reads);
        CHECK(foreign_port_logs == before_logs + 1);
        CHECK(m68k_read32(ctx, PKT + 12) == 0x55555555 && m68k_read32(ctx, PKT + 4) == foreign[i]);
        CHECK(ctx->mem[MSG + 8] != NT_REPLYMSG);
    }
    CHECK(!handler_proc_port.mp_MsgList.lh_Head && !peer_proc_port.mp_MsgList.lh_Head);

    before_reads = reads;
    make_packet(ctx, own, ACTION_READ, token, BUFFER, 1);
    send_packet(ctx, port, MSG);
    CHECK(reads == before_reads + 1 && ctx->mem[MSG + 8] == NT_REPLYMSG);
    CHECK(main_proc_port.mp_MsgList.lh_Head != NULL);
    if (main_proc_port.mp_MsgList.lh_Head)
        CHECK(thunk_exec_WaitPort(ctx, &cpu) != 0);
    CHECK(thunk_exec_GetMsg(ctx, &cpu) == MSG);
    CHECK(!main_proc_port.mp_MsgList.lh_Head);

    /* a port that signals no task takes the reply, as before */
    for (unsigned i = 0; i < sizeof(quiet) / sizeof(*quiet); i++)
    {
        struct Registers quiet_cpu = { .a = {HANDLER_PORT} };

        ctx->shadow_map[shadows].native_ptr = quiet[i];
        before_reads = reads;
        make_packet(ctx, HANDLER_PORT, ACTION_READ, token, BUFFER, 1);
        send_packet(ctx, port, MSG);
        CHECK(reads == before_reads + 1 && quiet[i]->mp_MsgList.lh_Head != NULL);
        CHECK(thunk_exec_GetMsg(ctx, &quiet_cpu) == MSG);
        CHECK(!quiet[i]->mp_MsgList.lh_Head);
    }
    ctx->num_shadows = shadows;

    ctx->mem[own + 8] = NT_MSGPORT;
    m68k_write32(ctx, own + 20, own + 24);
    m68k_write32(ctx, own + 24, 0);
    m68k_write32(ctx, own + 28, own + 20);
    ctx->mem[own + 14] = PA_IGNORE;
    before_reads = reads;
    make_packet(ctx, own, ACTION_READ, token, BUFFER, 1);
    send_packet(ctx, port, MSG);
    CHECK(reads == before_reads + 1 && m68k_read32(ctx, own + 20) == MSG);
    CHECK(thunk_exec_GetMsg(ctx, &cpu) == MSG);
    CHECK(thunk_exec_GetMsg(ctx, &cpu) == 0);
}

static void test_open_and_packets(struct M68KEmuContext *ctx)
{
    struct Registers cpu = {0};
    struct MsgPort native_port = { .mp_SigTask = &caller };
    ULONG handle = open_file(ctx), addr = handle << 2;
    ULONG port, token, reused, replacement, before, io_calls;

    CHECK(opens == 1 && handle != 0);
    CHECK(handle <= (MEM_SIZE - 44) / 4);
    if (!m68k_in_mem(ctx, addr, 44) || handle > (MEM_SIZE - 44) / 4)
    {
        /* Master returns an opaque value. Do not dereference it. */
        cpu.d[1] = handle;
        thunk_dos_Close(ctx, &cpu);
        return;
    }
    port = m68k_read32(ctx, addr + 8);
    token = m68k_read32(ctx, addr + 36);
    CHECK(m68k_in_mem(ctx, port, 34));
    CHECK(token != 0);
    if (!m68k_in_mem(ctx, port, 34))
        return;
    CHECK(ctx->mem[port + 8] == NT_MSGPORT && ctx->mem[port + 14] == PA_IGNORE);
    CHECK(m68k_read32(ctx, port + 20) == port + 24);
    CHECK((LONG)m68k_read32(ctx, addr + 4) == DOSTRUE);

    cpu.d[1] = handle;
    CHECK(thunk_dos_IsInteractive(ctx, &cpu) == (IPTR)DOSTRUE);
    cpu.d[2] = BUFFER;
    cpu.d[3] = 3;
    memcpy(ctx->mem + BUFFER, "abc", 3);
    CHECK(thunk_dos_Write(ctx, &cpu) == 3 && last_file == opened);
    cpu.d[2] = 0;
    cpu.d[3] = (ULONG)-1;
    CHECK(thunk_dos_Seek(ctx, &cpu) == 3 && last_file == opened);
    cpu.d[2] = BUFFER;
    cpu.d[3] = 3;
    CHECK(thunk_dos_Read(ctx, &cpu) == 3 && last_file == opened);

    m68k_write32(ctx, REPLY + 20, REPLY + 24);
    m68k_write32(ctx, REPLY + 28, REPLY + 20);
    ctx->mem[REPLY + 14] = PA_IGNORE;
    ctx->shadow_map[0].m68k_addr = NATIVE_REPLY;
    ctx->shadow_map[0].native_ptr = &native_port;
    ctx->shadow_map[0].type = 193;
    ctx->shadow_map[1].m68k_addr = TWIN_REPLY;
    ctx->shadow_map[1].native_ptr = &twin_port;
    ctx->shadow_map[1].type = SHADOW_PORT_TWIN;
    ctx->num_shadows = 2;

    memcpy(ctx->mem + BUFFER, "AROS", 4);
    packet(ctx, port, REPLY, token, ACTION_WRITE, BUFFER, 4, 4, 0, TRUE);
    packet(ctx, port, NATIVE_REPLY, token, ACTION_SEEK, 0, -1, 7, 0, TRUE);
    packet(ctx, port, TWIN_REPLY, token, ACTION_SEEK, 0, -1, 0, 0, TRUE);
    memset(ctx->mem + BUFFER, 0, 7);
    current_ctx = ctx;
    current_handle = handle;
    probe_close = TRUE;
    packet(ctx, port, REPLY, token, ACTION_READ, BUFFER, 7, 7, 0, TRUE);
    probe_close = FALSE;
    CHECK(!memcmp(ctx->mem + BUFFER, "abcAROS", 7));
    packet(ctx, port, REPLY, token, ACTION_SET_FILE_SIZE, 5, -1, 5, 0, TRUE);
    CHECK(file_size == 5 && resizes == 1);
    cpu.d[2] = 5;
    cpu.d[3] = (ULONG)-1;
    CHECK(thunk_dos_SetFileSize(ctx, &cpu) == 5 && resizes == 2 && last_file == opened);
    packet(ctx, port, REPLY, token, ACTION_SEEK, (ULONG)-1, -1, -1, ERROR_SEEK_ERROR, TRUE);

    io_calls = reads + writes + seeks + resizes;
    packet(ctx, port, REPLY, token, ACTION_END, 0, 0, 0, ERROR_ACTION_NOT_KNOWN, FALSE);
    packet(ctx, port, REPLY, token, ACTION_READ, 0, 0, 0, 0, FALSE);
    packet(ctx, port, REPLY, token, ACTION_READ, MEM_SIZE - 2, 4, -1, ERROR_BAD_NUMBER, FALSE);
    packet(ctx, port, REPLY, token, ACTION_WRITE, UINT32_MAX, 2, -1, ERROR_BAD_NUMBER, FALSE);
    packet(ctx, port, REPLY, token, ACTION_READ, BUFFER, -1, -1, ERROR_BAD_NUMBER, FALSE);
    ctx->low_guard = TRUE;
    packet(ctx, port, REPLY, token, ACTION_READ, 0x100, 2, -1, ERROR_BAD_NUMBER, FALSE);
    ctx->low_guard = FALSE;

    before = releases;
    make_packet(ctx, REPLY, ACTION_READ, token, BUFFER, 1);
    send_packet(ctx, port, MEM_SIZE - 4);
    m68k_write32(ctx, MSG + 10, MEM_SIZE - 10);
    send_packet(ctx, port, MSG);
    make_packet(ctx, REPLY, ACTION_READ, token, BUFFER, 1);
    m68k_write32(ctx, PKT, MSG + 2);
    send_packet(ctx, port, MSG);
    make_packet(ctx, MEM_SIZE - 8, ACTION_READ, token, BUFFER, 1);
    send_packet(ctx, port, MSG);
    make_packet(ctx, REPLY + 2, ACTION_READ, token, BUFFER, 1);
    send_packet(ctx, port, MSG);
    make_packet(ctx, port, ACTION_READ, token, BUFFER, 1);
    send_packet(ctx, port, MSG);
    CHECK(releases == before && reads + writes + seeks + resizes == io_calls);
    CHECK(m68k_read32(ctx, REPLY + 20) == REPLY + 24);
    CHECK(m68k_read32(ctx, PKT + 12) == 0x55555555 && IoErr() == 321);
    test_process_ports(ctx, port, token);

    before = closes;
    cpu.d[1] = handle | 0xc0000000U;
    CHECK(thunk_dos_Close(ctx, &cpu) == DOSFALSE && IoErr() == ERROR_INVALID_LOCK);
    CHECK(closes == before);
    cpu.d[1] = handle;
    before = freed;
    CHECK(thunk_dos_Close(ctx, &cpu) != DOSFALSE && last_file == opened);
    CHECK(freed == before + 1 && !active_native);
    CHECK(thunk_dos_Close(ctx, &cpu) == DOSFALSE && IoErr() == ERROR_INVALID_LOCK);
    reused = M68KEmu_HeapAlloc(ctx, 44, MEMF_CLEAR);
    CHECK(reused == addr);
    /* Looking up a reused block takes the ordinary guest BPTR path.
       Close and the packet handler still require a live FileHandle. */
    m68k_write32(ctx, reused + 8, port);
    m68k_write32(ctx, reused + 36, token);
    CHECK(m68k_bptr_in(ctx, handle) == MKBADDR(ctx->mem + reused));
    CHECK(thunk_dos_Close(ctx, &cpu) == DOSFALSE && IoErr() == ERROR_INVALID_LOCK);
    packet(ctx, port, REPLY, token, ACTION_READ, BUFFER, 1, -1, ERROR_INVALID_LOCK, FALSE);
    M68KEmu_HeapFree(ctx, reused, 44);

    interactive = FALSE;
    replacement = open_file(ctx);
    CHECK(replacement == handle);
    CHECK(m68k_read32(ctx, (replacement << 2) + 4) == DOSFALSE);
    packet(ctx, port, REPLY, token, ACTION_WRITE, BUFFER, 1, -1, ERROR_INVALID_LOCK, FALSE);
    fail_close = TRUE;
    before = freed;
    cpu.d[1] = replacement;
    CHECK(thunk_dos_Close(ctx, &cpu) == DOSFALSE && IoErr() == ERROR_SEEK_ERROR);
    CHECK(freed == before + 1 && !active_native);
    fail_close = FALSE;
    fail_heap = TRUE;
    CHECK(!open_file(ctx) && IoErr() == ERROR_NO_FREE_STORE && !active_native);
    fail_heap = FALSE;
    ctx->num_shadows = 0;
}

static void put_tag(struct M68KEmuContext *ctx, ULONG addr, ULONG tag, ULONG value)
{
    m68k_write32(ctx, addr, tag);
    m68k_write32(ctx, addr + 4, value);
}

/* fh_Type of an Open() handle is a port in program memory. Native code that
   takes a MsgPort gets the port in fh_Type of the native file instead:
   NULL once the handle is closed, until a later Open() takes the port. */
static void test_handler_ports(struct M68KEmuContext *ctx)
{
    struct Registers cpu = { .d = {0, NAME} };
    ULONG file = open_file(ctx), other, reused, port, port2, token, old;
    unsigned io_calls;

    CHECK(file != 0 && file < M68KEMU_HANDLE_BASE);
    if (!file || file >= M68KEMU_HANDLE_BASE)
        return;
    port = m68k_read32(ctx, (file << 2) + M68K_FH_TYPE);
    token = m68k_read32(ctx, (file << 2) + M68K_FH_ARG1);
    ctx->num_shadows = 0;
    program_shadows = ended_reads = 0;

    /* SetConsoleTask(fh_Type); GetConsoleTask() gives fh_Type back, as on
       native, and so does the old value; the restoring call */
    cpu.d[1] = port;
    old = thunk_dos_SetConsoleTask(ctx, &cpu);
    CHECK(native_console == &console_port);
    CHECK(old && shadow_lookup(ctx, old) == &old_console);
    CHECK(thunk_dos_GetConsoleTask(ctx, &cpu) == port);
    CHECK(thunk_dos_SetConsoleTask(ctx, &cpu) == port && native_console == &console_port);
    cpu.d[1] = old;
    CHECK(thunk_dos_SetConsoleTask(ctx, &cpu) == port && native_console == &old_console);
    CHECK(thunk_dos_GetConsoleTask(ctx, &cpu) == old);

    /* SetFileSysTask(), ErrorReport(), ReadLink() and AbortPkt() */
    cpu.d[1] = port;
    old = thunk_dos_SetFileSysTask(ctx, &cpu);
    CHECK(native_fs == &console_port && old && shadow_lookup(ctx, old) == &boot_fs);
    CHECK(thunk_dos_GetFileSysTask(ctx, &cpu) == port);
    cpu.d[1] = old;
    CHECK(thunk_dos_SetFileSysTask(ctx, &cpu) == port && native_fs == &boot_fs);
    cpu.d[1] = 218;
    cpu.d[2] = 0;
    cpu.d[3] = 0;
    cpu.d[4] = port;
    last_port = NULL;
    thunk_dos_ErrorReport(ctx, &cpu);
    CHECK(last_port == &console_port);
    cpu.d[1] = port;
    cpu.d[2] = 0;
    cpu.d[3] = NAME;
    cpu.d[4] = BUFFER;
    cpu.d[5] = 16;
    last_port = NULL;
    thunk_dos_ReadLink(ctx, &cpu);
    CHECK(last_port == &console_port);
    cpu.d[2] = 0;
    last_port = NULL;
    thunk_dos_AbortPkt(ctx, &cpu);
    CHECK(last_port == &console_port);

    /* NP_ConsoleTask of SystemTagList() becomes the shell's pr_ConsoleTask */
    put_tag(ctx, TAGS, NP_ConsoleTask, port);
    put_tag(ctx, TAGS + 8, TAG_DONE, 0);
    cpu.d[1] = NAME;
    cpu.d[2] = TAGS;
    CHECK(thunk_dos_SystemTagList(ctx, &cpu) == 17);
    CHECK(shell_console == (IPTR)&console_port);

    /* Each FileHandle has its own port, and a packet goes by the port */
    memcpy(ctx->mem + NAME + 8, "second", 7);
    cpu.d[1] = NAME + 8;
    cpu.d[2] = 1006;
    other = thunk_dos_Open(ctx, &cpu);
    CHECK(other != 0 && other < M68KEMU_HANDLE_BASE);
    port2 = other && other < M68KEMU_HANDLE_BASE ? m68k_read32(ctx, (other << 2) + M68K_FH_TYPE) : 0;
    CHECK(port2 && port2 != port);
    cpu.d[1] = port2;
    old = thunk_dos_SetConsoleTask(ctx, &cpu);
    CHECK(native_console == &second_port);
    cpu.d[1] = old;
    CHECK(thunk_dos_SetConsoleTask(ctx, &cpu) == port2 && native_console == &old_console);
    memset(ctx->mem + REPLY, 0, 34);
    m68k_write32(ctx, REPLY + 20, REPLY + 24);
    m68k_write32(ctx, REPLY + 28, REPLY + 20);
    ctx->mem[REPLY + 14] = PA_IGNORE;
    position = 0;
    io_calls = reads + writes + seeks + resizes;
    packet(ctx, port2, REPLY, token, ACTION_READ, BUFFER, 1, -1, ERROR_INVALID_LOCK, FALSE);
    CHECK(reads + writes + seeks + resizes == io_calls);
    cpu.d[1] = other;
    CHECK(thunk_dos_Close(ctx, &cpu) != DOSFALSE && last_file == second);

    /* SetConsoleTask(fh_Type), Close(), then the restoring call: neither it
       nor GetConsoleTask() reads the port of the handler that ended */
    cpu.d[1] = port;
    old = thunk_dos_SetConsoleTask(ctx, &cpu);
    cpu.d[1] = file;
    CHECK(thunk_dos_Close(ctx, &cpu) != DOSFALSE && last_file == opened && console_ended);
    CHECK(thunk_dos_GetConsoleTask(ctx, &cpu) == port);
    cpu.d[1] = old;
    CHECK(thunk_dos_SetConsoleTask(ctx, &cpu) == port && native_console == &old_console);
    CHECK(ended_reads == 0);

    /* The port of a closed handle reaches native code as NULL... */
    cpu.d[1] = port;
    old = thunk_dos_SetConsoleTask(ctx, &cpu);
    CHECK(native_console == NULL && old && shadow_lookup(ctx, old) == &old_console);
    CHECK(thunk_dos_GetConsoleTask(ctx, &cpu) == 0);
    cpu.d[1] = old;
    CHECK(thunk_dos_SetConsoleTask(ctx, &cpu) == 0 && native_console == &old_console);
    put_tag(ctx, TAGS, NP_ConsoleTask, port);
    cpu.d[1] = NAME;
    cpu.d[2] = TAGS;
    CHECK(thunk_dos_SystemTagList(ctx, &cpu) == 17 && shell_console == 0);
    packet(ctx, port, REPLY, token, ACTION_READ, BUFFER, 1, -1, ERROR_INVALID_LOCK, FALSE);

    /* ...until a later Open() takes the port: from then on it is that
       file's port. A packet with the old fh_Arg1 still gets no I/O. */
    cpu.d[1] = NAME + 8;
    cpu.d[2] = 1006;
    reused = thunk_dos_Open(ctx, &cpu);
    CHECK(reused != 0 && reused < M68KEMU_HANDLE_BASE);
    CHECK(reused && reused < M68KEMU_HANDLE_BASE &&
          m68k_read32(ctx, (reused << 2) + M68K_FH_TYPE) == port);
    cpu.d[1] = port;
    old = thunk_dos_SetConsoleTask(ctx, &cpu);
    CHECK(native_console == &second_port);
    cpu.d[1] = old;
    CHECK(thunk_dos_SetConsoleTask(ctx, &cpu) == port && native_console == &old_console);
    io_calls = reads + writes + seeks + resizes;
    packet(ctx, port, REPLY, token, ACTION_READ, BUFFER, 1, -1, ERROR_INVALID_LOCK, FALSE);
    CHECK(reads + writes + seeks + resizes == io_calls);
    cpu.d[1] = reused;
    CHECK(thunk_dos_Close(ctx, &cpu) != DOSFALSE && last_file == second);
    CHECK(program_shadows == 0 && ended_reads == 0);
    ctx->num_shadows = 0;
}

/* A program gives back the port it has as pr_ConsoleTask or
   pr_FileSystemTask after the file that gave it was closed: native keeps
   that file's handler, also when another file has been opened since. */
static void test_handler_kept(struct M68KEmuContext *ctx)
{
    struct Registers cpu = { .d = {0, NAME} };
    ULONG file = open_file(ctx), other, port, old, got;

    if (!file || file >= M68KEMU_HANDLE_BASE)
        return;
    memcpy(ctx->mem + NAME + 8, "second", 7);
    port = m68k_read32(ctx, (file << 2) + M68K_FH_TYPE);
    ctx->num_shadows = 0;
    ended_reads = 0;

    /* SetConsoleTask() on A, Close(A), Open(B): B gets another port, and
       the port given back keeps A's handler */
    cpu.d[1] = port;
    old = thunk_dos_SetConsoleTask(ctx, &cpu);
    cpu.d[1] = file;
    CHECK(thunk_dos_Close(ctx, &cpu) != DOSFALSE && console_ended);
    cpu.d[1] = NAME + 8;
    cpu.d[2] = 1006;
    other = thunk_dos_Open(ctx, &cpu);
    CHECK(other && other < M68KEMU_HANDLE_BASE && m68k_read32(ctx, (other << 2) + M68K_FH_TYPE) != port);
    got = thunk_dos_GetConsoleTask(ctx, &cpu);
    CHECK(got == port);
    cpu.d[1] = got;
    CHECK(thunk_dos_SetConsoleTask(ctx, &cpu) == port && native_console == &console_port);
    cpu.d[1] = old;
    CHECK(thunk_dos_SetConsoleTask(ctx, &cpu) == port && native_console == &old_console);
    cpu.d[1] = other;
    CHECK(thunk_dos_Close(ctx, &cpu) != DOSFALSE);

    /* SetFileSysTask() on A, Close(A) with B still open, then
       SetFileSysTask(GetFileSysTask()) keeps A's handler */
    file = open_file(ctx);
    port = file && file < M68KEMU_HANDLE_BASE ? m68k_read32(ctx, (file << 2) + M68K_FH_TYPE) : 0;
    cpu.d[1] = NAME + 8;
    cpu.d[2] = 1006;
    other = thunk_dos_Open(ctx, &cpu);
    cpu.d[1] = port;
    old = thunk_dos_SetFileSysTask(ctx, &cpu);
    CHECK(port && native_fs == &console_port);
    cpu.d[1] = file;
    CHECK(thunk_dos_Close(ctx, &cpu) != DOSFALSE);
    got = thunk_dos_GetFileSysTask(ctx, &cpu);
    cpu.d[1] = got;
    CHECK(got == port && thunk_dos_SetFileSysTask(ctx, &cpu) == port && native_fs == &console_port);
    cpu.d[1] = old;
    CHECK(thunk_dos_SetFileSysTask(ctx, &cpu) == port && native_fs == &boot_fs);
    cpu.d[1] = other;
    CHECK(thunk_dos_Close(ctx, &cpu) != DOSFALSE);
    CHECK(ended_reads == 0);
    ctx->num_shadows = 0;
}

/* pr_ConsoleTask belongs to each process: what one process of the program
   set and gets back does not change what another one gets. */
static void test_handler_processes(struct M68KEmuContext *ctx)
{
    struct Registers cpu = { .d = {0, NAME} };
    ULONG file = open_file(ctx), port, old, copy;
    struct MsgPort *main_console;

    if (!file || file >= M68KEMU_HANDLE_BASE)
        return;
    port = m68k_read32(ctx, (file << 2) + M68K_FH_TYPE);
    ctx->num_shadows = 0;
    ended_reads = 0;
    cpu.d[1] = port;
    old = thunk_dos_SetConsoleTask(ctx, &cpu);
    CHECK(native_console == &console_port);

    /* another process: its own pr_ConsoleTask, and it sets another port */
    main_console = native_console;
    native_console = &old_console;
    current_state = &other_state;
    copy = thunk_dos_GetConsoleTask(ctx, &cpu);
    CHECK(copy && copy != port && shadow_lookup(ctx, copy) == &old_console);
    cpu.d[1] = copy;
    CHECK(thunk_dos_SetConsoleTask(ctx, &cpu) == copy && native_console == &old_console);

    /* the first process still gets fh_Type back, also after Close() */
    native_console = main_console;
    current_state = &main_state;
    cpu.d[1] = file;
    CHECK(thunk_dos_Close(ctx, &cpu) != DOSFALSE && console_ended);
    CHECK(thunk_dos_GetConsoleTask(ctx, &cpu) == port);
    cpu.d[1] = old;
    CHECK(thunk_dos_SetConsoleTask(ctx, &cpu) == port && native_console == &old_console);
    CHECK(ended_reads == 0);
    memset(&main_state, 0, sizeof(main_state));
    memset(&other_state, 0, sizeof(other_state));
    ctx->num_shadows = 0;
}

/* ErrorReport() arg1: native reads fh_Type of a REPORT_STREAM file handle
   and fl_Task of a REPORT_LOCK lock; other types go as they are. */
static int volume_node;   /* stands for a native DosList */
static void test_error_report_args(struct M68KEmuContext *ctx)
{
    static const BPTR native_lock = UINT64_C(0x103007010);
    struct Registers cpu = { .d = {0, 218, REPORT_STREAM} };
    ULONG file = open_file(ctx), lock;

    cpu.d[3] = file;
    last_arg1 = 1;
    thunk_dos_ErrorReport(ctx, &cpu);
    CHECK(last_arg1 == (IPTR)opened);
    cpu.d[1] = file;
    CHECK(thunk_dos_Close(ctx, &cpu) != DOSFALSE);
    cpu.d[1] = 218;
    cpu.d[3] = file;
    last_arg1 = 1;
    thunk_dos_ErrorReport(ctx, &cpu);
    CHECK(last_arg1 == 0);

    lock = m68k_bptr_out(ctx, native_lock);
    ctx->handle_lock[(lock - M68KEMU_HANDLE_BASE) / 4] = M68KEMU_LOCK_OWNED;
    cpu.d[2] = REPORT_LOCK;
    cpu.d[3] = lock;
    last_arg1 = 1;
    thunk_dos_ErrorReport(ctx, &cpu);
    CHECK(last_arg1 == (IPTR)native_lock);
    cpu.d[3] = BUFFER;
    last_arg1 = 1;
    thunk_dos_ErrorReport(ctx, &cpu);
    CHECK(last_arg1 == 0);
    ctx->handle_lock[(lock - M68KEMU_HANDLE_BASE) / 4] = 0;
    m68k_bptr_drop(ctx, lock);

    /* REPORT_VOLUME: a volume node copy the program was given stands for
       the native one; any other value is not a DosList */
    ctx->num_shadows = 1;
    ctx->shadow_map[0].m68k_addr = BUFFER + 0x40;
    ctx->shadow_map[0].native_ptr = &volume_node;
    ctx->shadow_map[0].type = 12;   /* SHADOW_DOSLIST */
    cpu.d[2] = REPORT_VOLUME;
    cpu.d[3] = BUFFER + 0x40;
    last_arg1 = 1;
    thunk_dos_ErrorReport(ctx, &cpu);
    CHECK(last_arg1 == (IPTR)&volume_node);
    cpu.d[3] = BUFFER;
    last_arg1 = 1;
    thunk_dos_ErrorReport(ctx, &cpu);
    CHECK(last_arg1 == 0);
    ctx->num_shadows = 0;

    /* REPORT_INSERT: the name in program memory, 0 outside it */
    cpu.d[2] = REPORT_INSERT;
    cpu.d[3] = NAME;
    last_arg1 = 1;
    thunk_dos_ErrorReport(ctx, &cpu);
    CHECK(last_arg1 == (IPTR)(ctx->mem + NAME));
    cpu.d[3] = MEM_SIZE + 0x100;
    last_arg1 = 1;
    thunk_dos_ErrorReport(ctx, &cpu);
    CHECK(last_arg1 == 0);

    /* REPORT_TASK is not read by native: it goes as it is */
    cpu.d[2] = REPORT_TASK;
    cpu.d[3] = BUFFER;
    thunk_dos_ErrorReport(ctx, &cpu);
    CHECK(last_arg1 == BUFFER);
}

static void test_legacy_and_locks(struct M68KEmuContext *ctx)
{
    struct Registers cpu = { .d = {0,0,BUFFER,1} };
    ULONG handle = thunk_dos_Input(ctx, &cpu);
    unsigned before = closes;

    CHECK(handle >= M68KEMU_HANDLE_BASE);
    CHECK(m68k_bptr_in(ctx, thunk_dos_Output(ctx, &cpu)) == legacy_out);
    cpu.d[1] = handle;
    position = 0;
    CHECK(thunk_dos_Write(ctx, &cpu) == 1 && last_file == legacy);
    cpu.d[2] = 0;
    cpu.d[3] = (ULONG)-1;
    CHECK(thunk_dos_Seek(ctx, &cpu) == 1 && last_file == legacy);
    CHECK(thunk_dos_IsInteractive(ctx, &cpu) == DOSFALSE);
    CHECK(thunk_dos_Close(ctx, &cpu) != DOSFALSE && closes == before + 1 && last_file == legacy);
    CHECK(m68k_bptr_in(ctx, handle) == BNULL);
#if HAVE_FILE_PROJECTION
    handle = m68k_bptr_out(ctx, legacy);
    ctx->handle_lock[(handle - M68KEMU_HANDLE_BASE) / 4] = M68KEMU_LOCK_OWNED;
    cpu.d[1] = handle;
    CHECK(thunk_dos_Close(ctx, &cpu) == DOSFALSE && closes == before + 1);
    CHECK(m68k_bptr_in(ctx, handle) == legacy);
#endif
}

static void test_child_output(struct M68KEmuContext *ctx)
{
    struct Registers cpu = { .d = {0, NAME, TAGS} };
    ULONG parent_input = thunk_dos_Input(ctx, &cpu);
    ULONG parent_output = thunk_dos_Output(ctx, &cpu);
    ULONG file = open_file(ctx);

    put_tag(ctx, TAGS, SYS_CliNumPtr, CLI_NUM);
    put_tag(ctx, TAGS + 8, TAG_MORE, TAGS + 24);
    put_tag(ctx, TAGS + 24, SYS_Output, file);
    put_tag(ctx, TAGS + 32, SYS_Input, SYS_DupStream);
    put_tag(ctx, TAGS + 40, SYS_ScriptInput, SYS_DupStream);
    put_tag(ctx, TAGS + 48, scalar_tag, file);
    put_tag(ctx, TAGS + 56, TAG_DONE, 0);
    CHECK(thunk_dos_SystemTagList(ctx, &cpu) == 17);
    CHECK(shell_output == opened);
    CHECK(shell_input == SYS_DupStream && shell_script == SYS_DupStream);
    if (file < M68KEMU_HANDLE_BASE)
        CHECK(shell_scalar == file);
    CHECK(m68k_read32(ctx, CLI_NUM) == 21);
    CHECK(thunk_dos_Input(ctx, &cpu) == parent_input);
    CHECK(thunk_dos_Output(ctx, &cpu) == parent_output);
    CHECK(m68k_bptr_in(ctx, parent_input) == legacy);
    CHECK(m68k_bptr_in(ctx, parent_output) == legacy_out);
    cpu.d[1] = file;
    CHECK(thunk_dos_Close(ctx, &cpu) != DOSFALSE);
}

int main(void)
{
    UBYTE mem[MEM_SIZE] = {0};
    struct M68KEmuContext ctx = { .mem = mem, .mem_size = sizeof(mem) };

    memcpy(mem + NAME, "file", 5);
    test_open_and_packets(&ctx);
    test_handler_ports(&ctx);
    test_handler_processes(&ctx);
    test_handler_kept(&ctx);
    test_error_report_args(&ctx);
    test_child_output(&ctx);
    test_legacy_and_locks(&ctx);
    CHECK(!ctx.files);
#if HAVE_FILE_PORTS
    while (ctx.files_closed)
    {
        struct M68KFileHandle *file = ctx.files_closed;

        ctx.files_closed = file->next;
        FreeVec(file);
    }
#endif
    FreeVec(ctx.handles);
    printf("FileHandle packets: %u checks, %u failures\n", checks, failures);
    return failures ? EXIT_FAILURE : EXIT_SUCCESS;
}
