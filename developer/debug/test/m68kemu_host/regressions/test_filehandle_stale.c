/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.
    Author: Michele Dipace (@kaffeine1)

    Verify stale FileHandle BPTRs after Close() never cross into native DOS
    as containment pointers across manual thunks, generated thunks, tag lists,
    CreateNewProc, and Exec PutMsg packets.
*/
#include <assert.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* POSIX, used by proc_name() in m68kemu_tasks.c; glibc hides it in strict C99 mode */
size_t strnlen(const char *s, size_t maxlen);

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
typedef APTR RAWARG;

#include "constants.inc"
#include "file-record.inc"

enum {
    FALSE = 0, TRUE = 1, MEMF_ANY = 0, MEMF_CLEAR = 1, MEMF_PUBLIC = 2,
    NT_MSGPORT = 4, NT_MESSAGE = 5, NT_REPLYMSG = 7,
    PA_SIGNAL = 0, PA_IGNORE = 2, PF_ACTION = 3,
    NOTIFY_CLASS = 1, NOTIFY_CODE = 2,
    GSLI_68KHUNK = 5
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
struct Process { struct Task pr_Task; };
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
struct FileInfoBlock { LONG fib_Size; };
struct FileHandle { struct MsgPort *fh_Type; };
struct M68KStructLayout { UWORD shadow_type; ULONG m68k_size; };
struct M68KGuestSeg { ULONG entry; };

struct M68KEmuContext {
    UBYTE *mem;
    ULONG mem_size;
    ULONG pc_ring[512];
    ULONG pc_ring_pos;
    BOOL trace_calls, trace_end, low_guard, fh_refused_said, faulted;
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
    struct Task *emu_task;
    struct { struct Task *task; } tasks[1];
    struct { ULONG m68k_addr; void *native_ptr; UWORD type; } shadow_map[2];
    struct Message *wb_startup;
    LONG num_children;
    APTR native_procs[8];
    ULONG entry_point, seg_start;
    char program_name[32];
};

static unsigned checks, failures, native_calls, closes, log_count;
static char last_log[256];
static BPTR last_fh, last_fh2, last_sys_in, last_sys_out, last_sys_err, last_sys_script;
static BPTR last_np_in, last_np_out, last_np_err, last_np_cd, last_np_home;
static BOOL guest_zeroed_before_free;
static struct Task caller;
static struct Process child_proc;

static const BPTR opened_fh = UINT64_C(0x103005010);
static const BPTR legacy_in = UINT64_C(0x103008010);
static const BPTR legacy_out = UINT64_C(0x103009010);
static const BPTR owned_lock = UINT64_C(0x10300a010);
static const BPTR returned_lock = UINT64_C(0x10300b010);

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
    va_list ap;
    (void)ctx;
    va_start(ap, fmt);
    vsnprintf(last_log, sizeof(last_log), fmt, ap);
    va_end(ap);
    log_count++;
}

#include "accessors.inc"

static void *AllocVec(size_t size, ULONG flags)
{
    return flags & MEMF_CLEAR ? calloc(1, size) : malloc(size);
}
static void FreeVec(void *p) { free(p); }
static void FreeMem(void *p, ULONG size) { (void)size; free(p); }
static ULONG M68KEmu_GetD(void *cpu, int n) { return ((struct Registers *)cpu)->d[n]; }

static ULONG heap_next = 0x1000, reusable_addr, reusable_size;
static ULONG M68KEmu_HeapAlloc(struct M68KEmuContext *ctx, ULONG size, ULONG flags)
{
    ULONG addr = heap_next;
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
    if (size == M68K_SIZEOF_FILEHANDLE)
    {
        guest_zeroed_before_free = TRUE;
        for (ULONG i = 0; i < size; i++)
            if (ctx->mem[addr + i] != 0)
                guest_zeroed_before_free = FALSE;
    }
    memset(ctx->mem + addr, 0xcd, size);
    reusable_addr = addr;
    reusable_size = size;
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

static LONG IoErr(void) { return caller.ioerr; }
static void SetIoErr(LONG err) { caller.ioerr = err; }
static struct Task *FindTask(void *name) { (void)name; return &caller; }
static void Forbid(void) {}
static void Permit(void) {}
static void m68k_gil_release(struct M68KEmuContext *ctx) { (void)ctx; }
static void m68k_gil_obtain(struct M68KEmuContext *ctx) { (void)ctx; }
static void m68k_wait_sigs(struct M68KEmuContext *ctx, ULONG mask) { (void)ctx; (void)mask; abort(); }
static void m68k_window_flags_in(struct M68KEmuContext *ctx) { (void)ctx; }
static ULONG m68k_ioreq_of(struct M68KEmuContext *ctx, struct Message *msg) { (void)ctx; (void)msg; return 0; }
static ULONG m68k_ioreq_getmsg(struct M68KEmuContext *ctx, struct Message *msg) { (void)ctx; (void)msg; return 0; }
static ULONG m68k_wbstartup_in(struct M68KEmuContext *ctx, struct Message *msg) { (void)ctx; (void)msg; return 0; }
static ULONG imsg_to_m68k(struct M68KEmuContext *ctx, struct IntuiMessage *msg) { (void)ctx; (void)msg; return 0; }
static ULONG notifymsg_to_m68k(struct M68KEmuContext *ctx, struct NotifyMessage *msg) { (void)ctx; (void)msg; return 0; }
static BOOL deliver_wbstartup(struct M68KEmuContext *ctx, struct MsgPort *port, ULONG msg) { (void)ctx; (void)port; (void)msg; return FALSE; }
static BOOL IsListEmpty(struct List *list) { return !list->lh_Head; }
static void Signal(struct Task *task, ULONG mask) { (void)task; (void)mask; }
static void PutMsg(struct MsgPort *port, struct Message *msg) { port->mp_MsgList.lh_Head = msg; }
static struct Message *WaitPort(struct MsgPort *port) { return port->mp_MsgList.lh_Head; }
static struct Message *GetMsg(struct MsgPort *port) { struct Message *m = port->mp_MsgList.lh_Head; port->mp_MsgList.lh_Head = NULL; return m; }
static ULONG m68k_process_of(struct M68KEmuContext *ctx, struct Task *task) { (void)ctx; (void)task; return 0x200; }
static void m68k_process_stream_selected(struct M68KEmuContext *ctx, ULONG mp, struct Task *t, int which, BPTR stream)
{ (void)ctx; (void)mp; (void)t; (void)which; (void)stream; }
static void m68k_process_forget(struct M68KEmuContext *ctx, struct Task *t) { (void)ctx; (void)t; }
static void m68k_set_child_stack(struct M68KEmuContext *ctx, ULONG mp, struct Task *t, ULONG lower, ULONG upper)
{ (void)ctx; (void)mp; (void)t; (void)lower; (void)upper; }
static void m68k_context_hold(struct M68KEmuContext *ctx) { (void)ctx; }
static void m68k_context_release(struct M68KEmuContext *ctx) { (void)ctx; }
static APTR m68k_windowptr_in(struct M68KEmuContext *ctx, ULONG v) { (void)ctx; (void)v; return NULL; }
static LONG GetSegListInfo(BPTR seg, struct TagItem *tags) { (void)seg; (void)tags; return 0; }
static ULONG M68KEmu_LoadHunks(struct M68KEmuContext *ctx, BPTR seg) { (void)ctx; (void)seg; return 0; }
static void M68KEmu_FreeHunks(struct M68KEmuContext *ctx, ULONG a) { (void)ctx; (void)a; }
static BOOL M68KEmu_SegListTake(struct M68KEmuContext *ctx, ULONG seg, struct M68KGuestSeg *out) { (void)ctx; (void)seg; (void)out; return FALSE; }
static LONG child_entry(void) { return 0; }
static void m68k_native_proc_exit(IPTR rc, IPTR data) { (void)rc; (void)data; }
static APTR AllocDosObject(ULONG type, const struct TagItem *tags)
{ (void)type; (void)tags; return calloc(1, sizeof(struct FileInfoBlock)); }
static void FreeDosObject(ULONG type, APTR ptr) { (void)type; free(ptr); }
static void fib_to_m68k(struct M68KEmuContext *ctx, ULONG m68k_fib, struct FileInfoBlock *fib)
{ (void)ctx; (void)m68k_fib; (void)fib; }
static APTR m68k_to_native_fmt_stream(struct M68KEmuContext *ctx, const char *fmt, ULONG args, ULONG *size)
{ (void)ctx; (void)fmt; (void)args; *size = 0; return NULL; }

enum {
    WA_IDCMP = 100, WA_Flags, SA_DisplayID, SA_Overscan, BIDTAG_SourceID,
    BIDTAG_MonitorID, BIDTAG_DIPFMustHave, BIDTAG_DIPFMustNotHave,
    ASLSM_InitialDisplayID, ASLSM_PropertyFlags, ASLSM_PropertyMask
};
static IPTR M68KEmu_GuestValue(struct M68KEmuContext *ctx, ULONG v, IPTR native)
{ (void)ctx; (void)v; return native; }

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

/* Recording native DOS functions */
static BPTR Open(const char *name, LONG access) { (void)name; (void)access; return opened_fh; }
static BOOL Close(BPTR fh) { closes++; last_fh = fh; return DOSTRUE; }
static BPTR Input(void) { return legacy_in; }
static BPTR Output(void) { return legacy_out; }

static LONG Read(BPTR fh, APTR buf, LONG len) { (void)buf; (void)len; native_calls++; last_fh = fh; return fh ? 1 : -1; }
static LONG Write(BPTR fh, const void *buf, LONG len) { (void)buf; (void)len; native_calls++; last_fh = fh; return fh ? 1 : -1; }
static LONG Seek(BPTR fh, LONG pos, LONG mode) { (void)pos; (void)mode; native_calls++; last_fh = fh; return fh ? 0 : -1; }
static LONG FPuts(BPTR fh, const char *str) { (void)str; native_calls++; last_fh = fh; return fh ? 0 : -1; }
static LONG VFPrintf(BPTR fh, const char *fmt, RAWARG args) { (void)fmt; (void)args; native_calls++; last_fh = fh; return fh ? 1 : -1; }
static void VFWritef(BPTR fh, const char *fmt, RAWARG args) { (void)fmt; (void)args; native_calls++; last_fh = fh; }
static LONG ExamineFH(BPTR fh, struct FileInfoBlock *fib) { (void)fib; native_calls++; last_fh = fh; return fh ? DOSTRUE : DOSFALSE; }
static BPTR SelectInput(BPTR fh) { native_calls++; last_fh = fh; return BNULL; }
static BPTR SelectOutput(BPTR fh) { native_calls++; last_fh = fh; return BNULL; }
static BOOL Execute(CONST_STRPTR cmd, BPTR in, BPTR out) { (void)cmd; native_calls++; last_fh = in; last_fh2 = out; return DOSTRUE; }

static LONG SystemTagList(CONST_STRPTR cmd, struct TagItem *tags)
{
    struct TagItem *ti;
    (void)cmd;
    native_calls++;
    last_sys_in = (ti = FindTagItem(SYS_Input, tags)) ? (BPTR)ti->ti_Data : BNULL;
    last_sys_out = (ti = FindTagItem(SYS_Output, tags)) ? (BPTR)ti->ti_Data : BNULL;
    last_sys_err = (ti = FindTagItem(SYS_Error, tags)) ? (BPTR)ti->ti_Data : BNULL;
    last_sys_script = (ti = FindTagItem(SYS_ScriptInput, tags)) ? (BPTR)ti->ti_Data : BNULL;
    return 0;
}

static struct Process *CreateNewProc(const struct TagItem *tags)
{
    native_calls++;
    last_np_in = last_np_out = last_np_err = last_np_cd = last_np_home = BNULL;
    for (unsigned i = 0; tags[i].ti_Tag != TAG_DONE; i++)
    {
        if (tags[i].ti_Tag == NP_Input) last_np_in = (BPTR)tags[i].ti_Data;
        else if (tags[i].ti_Tag == NP_Output) last_np_out = (BPTR)tags[i].ti_Data;
        else if (tags[i].ti_Tag == NP_Error) last_np_err = (BPTR)tags[i].ti_Data;
        else if (tags[i].ti_Tag == NP_CurrentDir) last_np_cd = (BPTR)tags[i].ti_Data;
        else if (tags[i].ti_Tag == NP_HomeDir) last_np_home = (BPTR)tags[i].ti_Data;
        else if (tags[i].ti_Tag == NP_UserData) free((void *)tags[i].ti_Data);
    }
    return &child_proc;
}

static LONG WaitForChar(BPTR fh, LONG timeout) { (void)timeout; native_calls++; last_fh = fh; return fh ? DOSTRUE : DOSFALSE; }
static LONG IsInteractive(BPTR fh) { native_calls++; last_fh = fh; return fh ? DOSTRUE : DOSFALSE; }
static BOOL LockRecord(BPTR fh, ULONG off, ULONG len, ULONG mode, ULONG to) { (void)off; (void)len; (void)mode; (void)to; native_calls++; last_fh = fh; return fh ? DOSTRUE : DOSFALSE; }
static BOOL UnLockRecord(BPTR fh, ULONG off, ULONG len) { (void)off; (void)len; native_calls++; last_fh = fh; return fh ? DOSTRUE : DOSFALSE; }
static LONG FGetC(BPTR fh) { native_calls++; last_fh = fh; return fh ? 'A' : -1; }
static LONG FPutC(BPTR fh, LONG ch) { (void)ch; native_calls++; last_fh = fh; return fh ? ch : -1; }
static LONG UnGetC(BPTR fh, LONG ch) { (void)ch; native_calls++; last_fh = fh; return fh ? DOSTRUE : DOSFALSE; }
static LONG FRead(BPTR fh, APTR block, ULONG bl, ULONG num) { (void)block; (void)bl; (void)num; native_calls++; last_fh = fh; return fh ? 1 : 0; }
static LONG FWrite(BPTR fh, APTR block, ULONG bl, ULONG num) { (void)block; (void)bl; (void)num; native_calls++; last_fh = fh; return fh ? 1 : 0; }
static STRPTR FGets(BPTR fh, CONST_STRPTR buf, ULONG len) { (void)buf; (void)len; native_calls++; last_fh = fh; return NULL; }
static LONG Flush(BPTR fh) { native_calls++; last_fh = fh; return fh ? DOSTRUE : DOSFALSE; }
static LONG SetVBuf(BPTR fh, CONST_STRPTR buf, LONG type, LONG size) { (void)buf; (void)type; (void)size; native_calls++; last_fh = fh; return fh ? 0 : -1; }
static BPTR DupLockFromFH(BPTR fh) { native_calls++; last_fh = fh; return fh ? returned_lock : BNULL; }
static BPTR ParentOfFH(BPTR fh) { native_calls++; last_fh = fh; return fh ? returned_lock : BNULL; }
static BOOL NameFromFH(BPTR fh, CONST_STRPTR buf, LONG len) { (void)buf; (void)len; native_calls++; last_fh = fh; return fh ? DOSTRUE : DOSFALSE; }
static BOOL SetMode(BPTR fh, LONG mode) { (void)mode; native_calls++; last_fh = fh; return fh ? DOSTRUE : DOSFALSE; }
static BOOL ChangeMode(ULONG type, BPTR obj, ULONG mode) { (void)type; (void)mode; native_calls++; last_fh = obj; return obj ? DOSTRUE : DOSFALSE; }
static LONG SetFileSize(BPTR fh, LONG off, LONG mode) { (void)off; (void)mode; native_calls++; last_fh = fh; return fh ? off : -1; }

/* No process of the program uses a lock here: a slot ends with the
   program's last hold (m68k_lock_in_use() is in m68kemu_tasks.c) */
static BOOL m68k_lock_in_use(struct M68KEmuContext *ctx, BPTR b, BOOL taken)
{
    (void)ctx;
    (void)b;
    (void)taken;
    return FALSE;
}

/* create_proc() copies the creator's pair; this fixture has no task states */
struct M68KTaskState { ULONG handler_port[2]; struct MsgPort *handler_native[2]; };
static BOOL m68k_port_remembered(struct M68KEmuContext *ctx, ULONG port) { (void)ctx; (void)port; return FALSE; }
static struct M68KTaskState *m68k_ts_find(struct M68KEmuContext *ctx, struct Task *task)
{
    (void)ctx;
    (void)task;
    return NULL;
}

#include "handles.inc"
#include "tags.inc"
/* create_proc() passes owned lock handles on and duplicates borrowed
   ones; only owned handles reach it here */
static BPTR m68k_lock_read(struct M68KEmuContext *ctx, ULONG v, BOOL *ok) { (void)ctx; (void)v; *ok = FALSE; return BNULL; }
static void m68k_lock_read_refused(struct M68KEmuContext *ctx, ULONG v, const char *what) { (void)ctx; (void)v; (void)what; }
static BPTR DupLock(BPTR lock) { (void)lock; abort(); }
static void UnLock(BPTR lock) { (void)lock; abort(); }
static BOOL m68k_task_removed(struct M68KEmuContext *ctx)
{
    (void)ctx;
    return FALSE;
}

#include "tasks.inc"
static ULONG idcmp_head(struct M68KEmuContext *ctx, struct MsgPort *port, BOOL take)
{ (void)ctx; (void)port; (void)take; return 0; }
static void idcmp_collected(struct M68KEmuContext *ctx, ULONG mi) { (void)ctx; (void)mi; }

#include "thunks.inc"

enum {
    NAME = 0x500, BUFFER = 0x600, FIB = 0x700, ENTRY = 0x800,
    MSG = 0x900, PKT = MSG + 20, REPLY = 0xa00, TAGS = 0xb00,
    MEM_SIZE = 0x40000
};

static void record_pc(struct M68KEmuContext *ctx, ULONG pc)
{
    ctx->pc_ring[ctx->pc_ring_pos & 511] = pc;
    ctx->pc_ring[(ctx->pc_ring_pos + 1) & 511] = 0x1e1e;
    ctx->pc_ring_pos += 2;
}

static void put_tag(struct M68KEmuContext *ctx, ULONG addr, ULONG tag, ULONG val)
{
    m68k_write32(ctx, addr, tag);
    m68k_write32(ctx, addr + 4, val);
}

static void check_all_fh_calls(struct M68KEmuContext *ctx, ULONG fh, BPTR expect)
{
    struct Registers cpu;

    memset(&cpu, 0, sizeof(cpu));
    cpu.d[1] = fh; cpu.d[2] = BUFFER; cpu.d[3] = 4;
    last_fh = (BPTR)-1; thunk_dos_Read(ctx, &cpu); CHECK(last_fh == expect);
    last_fh = (BPTR)-1; thunk_dos_Write(ctx, &cpu); CHECK(last_fh == expect);
    last_fh = (BPTR)-1; thunk_dos_Seek(ctx, &cpu); CHECK(last_fh == expect);
    last_fh = (BPTR)-1; thunk_dos_FPuts(ctx, &cpu); CHECK(last_fh == expect);
    last_fh = (BPTR)-1; thunk_dos_VFPrintf(ctx, &cpu); CHECK(last_fh == expect);
    last_fh = (BPTR)-1; thunk_dos_VFWritef(ctx, &cpu); CHECK(last_fh == expect);
    cpu.d[2] = FIB;
    last_fh = (BPTR)-1; thunk_dos_ExamineFH_m(ctx, &cpu); CHECK(last_fh == expect);
    last_fh = (BPTR)-1; thunk_dos_ExamineFH(ctx, &cpu); CHECK(last_fh == expect);
    last_fh = (BPTR)-1; thunk_dos_SelectInput_m(ctx, &cpu); CHECK(last_fh == expect);
    last_fh = (BPTR)-1; thunk_dos_SelectOutput_m(ctx, &cpu); CHECK(last_fh == expect);
    last_fh = (BPTR)-1; thunk_dos_SelectInput(ctx, &cpu); CHECK(last_fh == expect);
    last_fh = (BPTR)-1; thunk_dos_SelectOutput(ctx, &cpu); CHECK(last_fh == expect);

    /* Execute takes input in D2 and output in D3 */
    memset(&cpu, 0, sizeof(cpu));
    cpu.d[1] = NAME; cpu.d[2] = fh; cpu.d[3] = 0;
    last_fh = last_fh2 = (BPTR)-1; thunk_dos_Execute(ctx, &cpu);
    CHECK(last_fh == expect && last_fh2 == BNULL);
    cpu.d[2] = 0; cpu.d[3] = fh;
    last_fh = last_fh2 = (BPTR)-1; thunk_dos_Execute(ctx, &cpu);
    CHECK(last_fh == BNULL && last_fh2 == expect);

    /* SystemTagList: SYS_Input, SYS_Output, SYS_Error, SYS_ScriptInput */
    put_tag(ctx, TAGS + 0, SYS_Input, fh);
    put_tag(ctx, TAGS + 8, SYS_Output, fh);
    put_tag(ctx, TAGS + 16, SYS_Error, fh);
    put_tag(ctx, TAGS + 24, SYS_ScriptInput, fh);
    put_tag(ctx, TAGS + 32, TAG_DONE, 0);
    memset(&cpu, 0, sizeof(cpu));
    cpu.d[1] = NAME; cpu.d[2] = TAGS;
    last_sys_in = last_sys_out = last_sys_err = last_sys_script = (BPTR)-1;
    thunk_dos_SystemTagList(ctx, &cpu);
    CHECK(last_sys_in == expect && last_sys_out == expect &&
          last_sys_err == expect && last_sys_script == expect);

    /* CreateNewProc: NP_Input, NP_Output, NP_Error */
    put_tag(ctx, TAGS + 0, NP_Entry, ENTRY);
    put_tag(ctx, TAGS + 8, NP_Input, fh);
    put_tag(ctx, TAGS + 16, NP_Output, fh);
    put_tag(ctx, TAGS + 24, NP_Error, fh);
    put_tag(ctx, TAGS + 32, TAG_DONE, 0);
    memset(&cpu, 0, sizeof(cpu));
    cpu.d[1] = TAGS;
    last_np_in = last_np_out = last_np_err = (BPTR)-1;
    m68k_dos_CreateNewProc(ctx, &cpu);
    CHECK(last_np_in == expect && last_np_out == expect && last_np_err == expect);

    /* Generated DOS FileHandle thunks */
    memset(&cpu, 0, sizeof(cpu));
    cpu.d[1] = fh; cpu.d[2] = BUFFER; cpu.d[3] = 4; cpu.d[4] = 1;
    last_fh = (BPTR)-1; thunk_dos_WaitForChar(ctx, &cpu); CHECK(last_fh == expect);
    last_fh = (BPTR)-1; thunk_dos_IsInteractive(ctx, &cpu); CHECK(last_fh == expect);
    last_fh = (BPTR)-1; thunk_dos_LockRecord(ctx, &cpu); CHECK(last_fh == expect);
    last_fh = (BPTR)-1; thunk_dos_UnLockRecord(ctx, &cpu); CHECK(last_fh == expect);
    last_fh = (BPTR)-1; thunk_dos_FGetC(ctx, &cpu); CHECK(last_fh == expect);
    last_fh = (BPTR)-1; thunk_dos_FPutC(ctx, &cpu); CHECK(last_fh == expect);
    last_fh = (BPTR)-1; thunk_dos_UnGetC(ctx, &cpu); CHECK(last_fh == expect);
    last_fh = (BPTR)-1; thunk_dos_FRead(ctx, &cpu); CHECK(last_fh == expect);
    last_fh = (BPTR)-1; thunk_dos_FWrite(ctx, &cpu); CHECK(last_fh == expect);
    last_fh = (BPTR)-1; thunk_dos_FGets(ctx, &cpu); CHECK(last_fh == expect);
    last_fh = (BPTR)-1; thunk_dos_Flush(ctx, &cpu); CHECK(last_fh == expect);
    last_fh = (BPTR)-1; thunk_dos_SetVBuf(ctx, &cpu); CHECK(last_fh == expect);
    last_fh = (BPTR)-1; thunk_dos_DupLockFromFH(ctx, &cpu); CHECK(last_fh == expect);
    last_fh = (BPTR)-1; thunk_dos_ParentOfFH(ctx, &cpu); CHECK(last_fh == expect);
    last_fh = (BPTR)-1; thunk_dos_NameFromFH(ctx, &cpu); CHECK(last_fh == expect);
    last_fh = (BPTR)-1; thunk_dos_SetMode(ctx, &cpu); CHECK(last_fh == expect);
    last_fh = (BPTR)-1; thunk_dos_SetFileSize(ctx, &cpu); CHECK(last_fh == expect);

    /* ChangeMode with CHANGE_FH takes a FileHandle in D2 */
    memset(&cpu, 0, sizeof(cpu));
    cpu.d[1] = CHANGE_FH; cpu.d[2] = fh; cpu.d[3] = 0;
    last_fh = (BPTR)-1; thunk_dos_ChangeMode(ctx, &cpu); CHECK(last_fh == expect);
}

static void send_pkt(struct M68KEmuContext *ctx, ULONG port, ULONG token, LONG action)
{
    struct Registers cpu = {0};

    memset(ctx->mem + MSG, 0, 68);
    m68k_write32(ctx, MSG + 10, PKT);
    m68k_write32(ctx, PKT + M68K_DP_LINK, MSG);
    m68k_write32(ctx, PKT + M68K_DP_PORT, REPLY);
    m68k_write32(ctx, PKT + M68K_DP_TYPE, (ULONG)action);
    m68k_write32(ctx, PKT + M68K_DP_ARG1, token);
    m68k_write32(ctx, PKT + M68K_DP_ARG2, BUFFER);
    m68k_write32(ctx, PKT + M68K_DP_ARG3, 4);
    cpu.a[0] = port;
    cpu.a[1] = MSG;
    thunk_exec_PutMsg_m(ctx, &cpu);
    cpu.a[0] = REPLY;
    CHECK(thunk_exec_GetMsg(ctx, &cpu) == MSG);
}

int main(void)
{
    static UBYTE mem[MEM_SIZE];
    struct M68KEmuContext ctx;
    struct Registers cpu;
    ULONG fh, addr, port, token, reused, fh2, leg_in, lock_h;
    unsigned before_calls, before_closes;

    memset(mem, 0, sizeof(mem));
    memset(&ctx, 0, sizeof(ctx));
    ctx.mem = mem;
    ctx.mem_size = sizeof(mem);
    memcpy(mem + NAME, "file", 5);
    memcpy(mem + BUFFER, "%ld", 4);
    m68k_write32(&ctx, REPLY + 20, REPLY + 24);
    m68k_write32(&ctx, REPLY + 28, REPLY + 20);
    mem[REPLY + 14] = PA_IGNORE;
    record_pc(&ctx, 0x00024680);

    /* 1. Live Open() projection passes native BPTR to every file-handle thunk. */
    memset(&cpu, 0, sizeof(cpu));
    cpu.d[1] = NAME; cpu.d[2] = 1006;
    fh = thunk_dos_Open(&ctx, &cpu);
    addr = fh << 2;
    CHECK(fh != 0 && fh < M68KEMU_HANDLE_BASE);
    port = m68k_read32(&ctx, addr + M68K_FH_TYPE);
    token = m68k_read32(&ctx, addr + M68K_FH_ARG1);
    CHECK(port != 0 && token != 0);
    check_all_fh_calls(&ctx, fh, opened_fh);
    CHECK(log_count == 0);

    /* 2. Close(fh) zeroes the guest FileHandle block before freeing it. */
    memset(&cpu, 0, sizeof(cpu));
    cpu.d[1] = fh;
    guest_zeroed_before_free = FALSE;
    before_closes = closes;
    CHECK(thunk_dos_Close(&ctx, &cpu) != DOSFALSE);
    CHECK(closes == before_closes + 1 && last_fh == opened_fh);
    CHECK(guest_zeroed_before_free);
    CHECK(log_count == 0);

    /* 3. Stale FileHandle BPTR after Close(): native NEVER receives guest memory;
       exactly one refusal log line per context across all calls. */
    check_all_fh_calls(&ctx, fh, BNULL);
    CHECK(log_count == 1);
    CHECK(strstr(last_log, "Read(") != NULL);
    CHECK(strstr(last_log, "00024680") != NULL);
    CHECK(strstr(last_log, "not a live file handle") != NULL);

    /* Repeated Close(stale): rejected with ERROR_INVALID_LOCK, native Close not called. */
    ctx.fh_refused_said = FALSE;
    log_count = 0;
    before_closes = closes;
    memset(&cpu, 0, sizeof(cpu));
    cpu.d[1] = fh;
    CHECK(thunk_dos_Close(&ctx, &cpu) == DOSFALSE && IoErr() == ERROR_INVALID_LOCK);
    CHECK(closes == before_closes);
    CHECK(log_count == 1 && strstr(last_log, "Close(") != NULL);

    /* 4. Reused guest block at the same address: m68k_bptr_in() keeps its
       containment fallback, while file-handle thunks still refuse it. */
    reused = M68KEmu_HeapAlloc(&ctx, M68K_SIZEOF_FILEHANDLE, MEMF_CLEAR);
    CHECK(reused == addr);
    m68k_write32(&ctx, reused + M68K_FH_TYPE, port);
    m68k_write32(&ctx, reused + M68K_FH_ARG1, token);
    CHECK(m68k_bptr_in(&ctx, fh) == MKBADDR(ctx.mem + reused));
    check_all_fh_calls(&ctx, fh, BNULL);

    /* 5. Packet path (PutMsg to fh_Type of closed handle): never calls native I/O,
       even with cached token or token 0 or after another Open() reuses the address. */
    before_calls = native_calls;
    send_pkt(&ctx, port, token, ACTION_READ);
    CHECK((LONG)m68k_read32(&ctx, PKT + M68K_DP_RES1) == -1 &&
          (LONG)m68k_read32(&ctx, PKT + M68K_DP_RES2) == ERROR_INVALID_LOCK);
    send_pkt(&ctx, port, token, ACTION_WRITE);
    CHECK((LONG)m68k_read32(&ctx, PKT + M68K_DP_RES1) == -1 &&
          (LONG)m68k_read32(&ctx, PKT + M68K_DP_RES2) == ERROR_INVALID_LOCK);
    send_pkt(&ctx, port, token, ACTION_SEEK);
    CHECK((LONG)m68k_read32(&ctx, PKT + M68K_DP_RES1) == -1 &&
          (LONG)m68k_read32(&ctx, PKT + M68K_DP_RES2) == ERROR_INVALID_LOCK);
    send_pkt(&ctx, port, token, ACTION_SET_FILE_SIZE);
    CHECK((LONG)m68k_read32(&ctx, PKT + M68K_DP_RES1) == -1 &&
          (LONG)m68k_read32(&ctx, PKT + M68K_DP_RES2) == ERROR_INVALID_LOCK);
    send_pkt(&ctx, port, 0, ACTION_READ);
    CHECK((LONG)m68k_read32(&ctx, PKT + M68K_DP_RES1) == -1 &&
          (LONG)m68k_read32(&ctx, PKT + M68K_DP_RES2) == ERROR_INVALID_LOCK);
    CHECK(native_calls == before_calls);

    M68KEmu_HeapFree(&ctx, reused, M68K_SIZEOF_FILEHANDLE);
    memset(&cpu, 0, sizeof(cpu));
    cpu.d[1] = NAME; cpu.d[2] = 1006;
    fh2 = thunk_dos_Open(&ctx, &cpu);
    CHECK(fh2 == fh && m68k_read32(&ctx, (fh2 << 2) + M68K_FH_ARG1) != token);
    before_calls = native_calls;
    send_pkt(&ctx, port, token, ACTION_READ);
    CHECK((LONG)m68k_read32(&ctx, PKT + M68K_DP_RES1) == -1 &&
          (LONG)m68k_read32(&ctx, PKT + M68K_DP_RES2) == ERROR_INVALID_LOCK);
    CHECK(native_calls == before_calls);
    cpu.d[1] = fh2;
    CHECK(thunk_dos_Close(&ctx, &cpu) != DOSFALSE);

    /* 6. BNULL (0) is legal and produces no refusal log line. */
    ctx.fh_refused_said = FALSE;
    log_count = 0;
    check_all_fh_calls(&ctx, 0, BNULL);
    CHECK(log_count == 0);
    before_closes = closes;
    memset(&cpu, 0, sizeof(cpu));
    cpu.d[1] = 0;
    CHECK(thunk_dos_Close(&ctx, &cpu) != DOSFALSE);
    CHECK(closes == before_closes + 1 && last_fh == BNULL && log_count == 0);

    /* 7. Live opaque handles (Input()/Output()/Process streams) still work,
       and once released via Close() become BNULL with a refusal log line. */
    memset(&cpu, 0, sizeof(cpu));
    leg_in = thunk_dos_Input(&ctx, &cpu);
    CHECK(leg_in >= M68KEMU_HANDLE_BASE);
    check_all_fh_calls(&ctx, leg_in, legacy_in);
    CHECK(log_count == 0);
    cpu.d[1] = leg_in;
    CHECK(thunk_dos_Close(&ctx, &cpu) != DOSFALSE && last_fh == legacy_in);
    check_all_fh_calls(&ctx, leg_in, BNULL);
    CHECK(log_count == 1 && strstr(last_log, "a released or unused handle") != NULL);

    /* 8. Lock handles are refused as file handles, while ChangeMode(CHANGE_LOCK)
       and CreateNewProc(NP_CurrentDir/NP_HomeDir) keep using m68k_bptr_in(). */
    lock_h = m68k_lock_out(&ctx, owned_lock);
    CHECK(lock_h >= M68KEMU_HANDLE_BASE);
    ctx.fh_refused_said = FALSE;
    log_count = 0;
    check_all_fh_calls(&ctx, lock_h, BNULL);
    CHECK(log_count == 1 && strstr(last_log, "a lock handle") != NULL);

    ctx.fh_refused_said = FALSE;
    log_count = 0;
    memset(&cpu, 0, sizeof(cpu));
    cpu.d[1] = CHANGE_LOCK; cpu.d[2] = lock_h; cpu.d[3] = 0;
    last_fh = BNULL;
    thunk_dos_ChangeMode(&ctx, &cpu);
    CHECK(last_fh == owned_lock && log_count == 0);

    /* CreateNewProc: NP_Input before NP_HomeDir must not take home_b, and
       NP_CurrentDir / NP_HomeDir still resolve lock handles via m68k_bptr_in(). */
    put_tag(&ctx, TAGS + 0, NP_Entry, ENTRY);
    put_tag(&ctx, TAGS + 8, NP_Input, fh);
    put_tag(&ctx, TAGS + 16, NP_HomeDir, lock_h);
    put_tag(&ctx, TAGS + 24, TAG_DONE, 0);
    memset(&cpu, 0, sizeof(cpu));
    cpu.d[1] = TAGS;
    m68k_dos_CreateNewProc(&ctx, &cpu);
    CHECK(last_np_in == BNULL && last_np_home == owned_lock);
    CHECK(m68k_bptr_in(&ctx, lock_h) == BNULL); /* NP_HomeDir ownership dropped */

#if HAVE_FILE_PORTS
    while (ctx.files_closed)
    {
        struct M68KFileHandle *file = ctx.files_closed;

        ctx.files_closed = file->next;
        FreeVec(file);
    }
#endif
    FreeVec(ctx.handles);
    printf("filehandle_stale: %u checks, %u failed\n", checks, failures);
    return failures ? EXIT_FAILURE : EXIT_SUCCESS;
}
