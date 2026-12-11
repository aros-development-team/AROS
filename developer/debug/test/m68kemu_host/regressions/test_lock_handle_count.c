/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    Host fixture for a lock handle the program holds more than once,
    through the production handle table and lock helpers of
    m68kemu_runtime.c, the Lock, UnLock, Examine, Open, Close, GetDeviceProc
    and FreeDeviceProc thunks and the pattern match lock helpers of
    m68kemu_thunks.c, and DupLock, ParentDir, CreateDir, DupLockFromFH,
    ParentOfFH, OpenFromLock and AssignLock of m68kemu_thunks_gen.c. Native
    DOS is a mock handler that returns the same lock for the same object,
    as a handler does that shares one lock structure between shared locks,
    and counts its holders. The program gets one handle for both holds: it
    stays valid until the program has freed it as many times as it was
    given it, every UnLock reaches native DOS, and one more is refused. A
    lock held once, a reused slot, a borrowed lock and file handles behave
    as before; a call that takes the lock (OpenFromLock, AssignLock) takes
    one hold. A lock of its own that native DOS frees (the lock of a pattern
    match level, the lock a DevProc made for itself) is the same lock when
    the handler shares it: the program's handle and its holds stay. The
    CurrentDir and SetProgramDir thunks, CreateNewProc and the process
    directory helpers of m68kemu_tasks.c run with mock processes: a lock
    the program holds twice and gives to a child as its current or program
    directory, a child that changes directory and frees the one it was
    given, a program that exchanges its own current directory for a lock it
    also holds and back, a program directory put in from a lock held twice,
    and a program directory RunHunk put in that the program also holds.
    DosEntry frees what the process has at its end; the program's handle
    stays valid for the holds it has left, and the handler's count ends at
    nought when the program has freed them.
*/
#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef uint32_t ULONG;
typedef uint16_t UWORD;
typedef uint8_t UBYTE;
typedef int32_t LONG;
typedef uintptr_t IPTR;
typedef int BOOL;
typedef void *APTR;
typedef IPTR BPTR;
typedef const char *CONST_STRPTR;
typedef char *STRPTR;

struct Node { struct Node *ln_Succ, *ln_Pred; UBYTE ln_Type; };
struct MsgPort { struct Node mp_Node; UBYTE mp_Flags, mp_SigBit; APTR mp_SigTask; };
struct FileLock { BPTR fl_Link; IPTR fl_Key; LONG fl_Access; struct MsgPort *fl_Task; BPTR fl_Volume; };
struct FileInfoBlock { LONG fib_DiskKey; };
struct AChain { struct AChain *an_Child; BPTR an_Lock; };
struct AnchorPath { struct AChain *ap_Base; };
struct DosList;
struct DevProc { struct MsgPort *dvp_Port; BPTR dvp_Lock; ULONG dvp_Flags; struct DosList *dvp_DevNode; };
struct M68KTaskState { BPTR home_borrowed; BPTR curdir_put; BOOL process; ULONG handler_port[2]; struct MsgPort *handler_native[2]; };   /* the second is read by the tree that records it */
struct Task { struct Node tc_Node; };
struct Process { struct Task pr_Task; BPTR pr_CurrentDir; BPTR pr_HomeDir; ULONG pr_Flags; };
struct TagItem { IPTR ti_Tag; IPTR ti_Data; };
struct M68KGuestSeg { ULONG entry; };

#define TRUE  1
#define FALSE 0
#define BNULL ((BPTR)0)
#define NT_MSGPORT 4
#define SHARED_LOCK (-2)
#define EXCLUSIVE_LOCK (-1)
#define MODE_OLDFILE 1005
#define MEMF_CLEAR (1UL << 16)
#define DVPF_UNLOCK 1UL
#define NT_PROCESS 13
#define PRF_FREECURRDIR (1L << 2)
#define ERROR_INVALID_LOCK 211
#define ERROR_NO_FREE_STORE 103
#define TAG_DONE 0UL
#define NP_Dummy (0x80000000UL + 1000)
#define NP_Seglist (NP_Dummy + 1)
#define NP_FreeSeglist (NP_Dummy + 2)
#define NP_Entry (NP_Dummy + 3)
#define NP_Input (NP_Dummy + 4)
#define NP_Output (NP_Dummy + 5)
#define NP_CloseInput (NP_Dummy + 6)
#define NP_CloseOutput (NP_Dummy + 7)
#define NP_Error (NP_Dummy + 8)
#define NP_CloseError (NP_Dummy + 9)
#define NP_CurrentDir (NP_Dummy + 10)
#define NP_StackSize (NP_Dummy + 11)
#define NP_Name (NP_Dummy + 12)
#define NP_Priority (NP_Dummy + 13)
#define NP_WindowPtr (NP_Dummy + 15)
#define NP_HomeDir (NP_Dummy + 16)
#define NP_Cli (NP_Dummy + 18)
#define NP_ExitCode (NP_Dummy + 24)
#define NP_ExitData (NP_Dummy + 25)
#define NP_UserData (NP_Dummy + 26)
#define GSLI_68KHUNK 5
#define M68KEMU_MAX_HANDLES 1024
#define M68KEMU_HANDLE_BASE 0x7F000000UL
#define BADDR(b) ((APTR)((IPTR)(b) << 2))
#define MKBADDR(p) ((BPTR)(IPTR)(p) >> 2)
#define THUNK_D(n) M68KEmu_GetD(cpu, n)

/* the mapping record of an Open() FileHandle (m68kemu_intern.h) */
struct M68KFileHandle
{
    struct M68KFileHandle *next;
    BPTR native;
    ULONG guest, token;
    BOOL busy;
};

struct M68KEmuContext
{
    UBYTE *mem;
    ULONG mem_size;
    ULONG pc_ring[512];
    ULONG pc_ring_pos;
    BPTR *handles;
    ULONG num_handles;
    struct M68KFileHandle *files;
    UBYTE handle_lock[M68KEMU_MAX_HANDLES];
    ULONG handle_releases[M68KEMU_MAX_HANDLES];
    UWORD handle_owned[M68KEMU_MAX_HANDLES];   /* used by the tree that counts holds */
    UBYTE handle_lent[M68KEMU_MAX_HANDLES];
    BOOL lock_refused_said;
    BOOL lock_read_refused_said;
    BOOL fh_refused_said;
    struct { ULONG m68k_addr; void *native_ptr; UWORD type; } shadow_map[4];
    UWORD num_shadows;
    APTR emu_task;
    BPTR home_kept;
    BPTR curdir_kept;
    struct Task *curdir_caller_task;
    struct M68KTaskState tasks[2];   /* slot 0 is the main task's */
    BOOL trace_calls, trace_end;
    LONG num_children;
    APTR native_procs[8];
    ULONG entry_point, seg_start;
};

struct FakeCpu { ULONG d[8]; };
static struct M68KEmuContext ctx;
static UBYTE arena[0x1000];
static char last_log[512];
static unsigned log_count;

static void *AllocVec(size_t n, ULONG flags) { (void)flags; return calloc(1, n); }
static void FreeVec(void *p) { free(p); }
static void bug(const char *fmt, ...) { (void)fmt; }
static void m68k_log(struct M68KEmuContext *c, const char *fmt, ...)
{
    va_list ap;
    (void)c;
    va_start(ap, fmt);
    vsnprintf(last_log, sizeof(last_log), fmt, ap);
    va_end(ap);
    log_count++;
}
static ULONG TypeOfMem(APTR p) { (void)p; return 0; }
static void *m68k_to_host(struct M68KEmuContext *c, ULONG a) { return a && a < c->mem_size ? c->mem + a : NULL; }
static BOOL m68k_in_mem(struct M68KEmuContext *c, ULONG a, ULONG n) { return a && (uint64_t)a + n <= c->mem_size; }
static ULONG M68KEmu_GetD(void *cpu, int n) { return ((struct FakeCpu *)cpu)->d[n]; }
static void m68k_write32(struct M68KEmuContext *c, ULONG a, ULONG v)
{
    c->mem[a] = (UBYTE)(v >> 24); c->mem[a + 1] = (UBYTE)(v >> 16); c->mem[a + 2] = (UBYTE)(v >> 8); c->mem[a + 3] = (UBYTE)v;
}
static ULONG m68k_read32(struct M68KEmuContext *c, ULONG a)
{
    return (ULONG)c->mem[a] << 24 | (ULONG)c->mem[a + 1] << 16 | (ULONG)c->mem[a + 2] << 8 | c->mem[a + 3];
}

/* What the DevProc thunks need around them: a heap that hands out 16-byte
   blocks of the program's memory, the table of native structures behind
   them, and no port, DosList or program directory */
static ULONG heap_next = 0x800;
static ULONG M68KEmu_HeapAlloc(struct M68KEmuContext *c, ULONG size, ULONG flags)
{
    ULONG a = heap_next;
    (void)flags;
    if (size != 16)
        return 0x20000;   /* a child's stack: CreateNewProc only keeps its address */
    if (a + size > c->mem_size)
        return 0;
    heap_next += size;
    return a;
}
static void M68KEmu_HeapFree(struct M68KEmuContext *c, ULONG a, ULONG size) { (void)c; (void)a; (void)size; }
static ULONG shadow_register(struct M68KEmuContext *c, ULONG a, void *native, UWORD type)
{
    if (c->num_shadows == sizeof(c->shadow_map) / sizeof(c->shadow_map[0]))
        return 0;
    c->shadow_map[c->num_shadows].m68k_addr = a;
    c->shadow_map[c->num_shadows].native_ptr = native;
    c->shadow_map[c->num_shadows++].type = type;
    return a;
}
static void shadow_remove(struct M68KEmuContext *c, ULONG a)
{
    for (UWORD i = 0; i < c->num_shadows; i++)
        if (c->shadow_map[i].m68k_addr == a)
        {
            c->shadow_map[i] = c->shadow_map[--c->num_shadows];
            return;
        }
}
static ULONG shadow_create_by_name(struct M68KEmuContext *c, const char *name, void *native) { (void)c; (void)name; (void)native; return 0; }
static ULONG m68k_doslist_out(struct M68KEmuContext *c, struct DosList *dol) { (void)c; (void)dol; return 0; }

/* The program's processes: the emulator's own (the main task, state in
   slot 0) and one child at a time, each with its own directories */
static struct Process proc_main = { { { NULL, NULL, NT_PROCESS } }, BNULL, BNULL, PRF_FREECURRDIR };
static struct Process child_proc;
static struct Process *cur_proc = &proc_main;
static struct M68KTaskState ts_child;
static struct M68KTaskState *cur_ts = &ctx.tasks[0];
static void *child_data;
static struct Task *FindTask(const void *name) { (void)name; return &cur_proc->pr_Task; }
static struct M68KTaskState *m68k_ts(struct M68KEmuContext *c) { (void)c; return cur_ts; }
static struct M68KTaskState *m68k_ts_find(struct M68KEmuContext *c, struct Task *t) { (void)c; (void)t; return cur_ts; }
static BPTR GetProgramDir(void) { return cur_proc->pr_HomeDir; }
static BPTR SetProgramDir(BPTR l) { BPTR old = cur_proc->pr_HomeDir; cur_proc->pr_HomeDir = l; return old; }
static BPTR CurrentDir(BPTR l) { BPTR old = cur_proc->pr_CurrentDir; cur_proc->pr_CurrentDir = l; return old; }
static LONG io_err;
static LONG SetIoErr(LONG e) { LONG old = io_err; io_err = e; return old; }
static void m68k_gil_hold(struct M68KEmuContext *c) { (void)c; }
static void m68k_gil_unhold(struct M68KEmuContext *c) { (void)c; }
static void Forbid(void) {}
static void Permit(void) {}
static void m68k_context_hold(struct M68KEmuContext *c) { (void)c; }
static void m68k_context_release(struct M68KEmuContext *c) { (void)c; }
static void m68k_process_forget(struct M68KEmuContext *c, struct Task *t) { (void)c; (void)t; }
static ULONG m68k_process_of(struct M68KEmuContext *c, struct Task *t) { (void)c; (void)t; return 0x900; }
static void m68k_set_child_stack(struct M68KEmuContext *c, ULONG mproc, struct Task *t,
                                 ULONG lower, ULONG upper)
{ (void)c; (void)mproc; (void)t; (void)lower; (void)upper; }
static char *proc_name(struct M68KEmuContext *c, ULONG data) { (void)c; (void)data; return NULL; }
static APTR m68k_windowptr_in(struct M68KEmuContext *c, ULONG a) { (void)c; (void)a; abort(); } /* no NP_WindowPtr here */
static ULONG m68k_next_tag(struct M68KEmuContext *c, ULONG *state)
{
    ULONG ti = *state;
    if (!ti || m68k_read32(c, ti) == TAG_DONE)
        return *state = 0;
    *state = ti + 8;
    return ti;
}
static LONG GetSegListInfo(BPTR seg, struct TagItem *t) { (void)seg; (void)t; return 0; }
static ULONG M68KEmu_LoadHunks(struct M68KEmuContext *c, BPTR seg) { (void)c; (void)seg; return 0; }
static void M68KEmu_FreeHunks(struct M68KEmuContext *c, ULONG entry) { (void)c; (void)entry; }
static BOOL M68KEmu_SegListTake(struct M68KEmuContext *c, ULONG seglist, struct M68KGuestSeg *to) { (void)c; (void)seglist; (void)to; return FALSE; }
static LONG child_entry(void) { return 0; }
static void m68k_native_proc_exit(IPTR rc, IPTR data) { (void)rc; (void)data; }

/* The mock handler: one lock value per object, shared by its holders */
enum { OBJ_RAM, OBJ_WORK, OBJ_OTHER, OBJ_WB, OBJ_COUNT };
static const char *const obj_name[OBJ_COUNT] = { "RAM:", "WORK:", "OTHER:", "WB:" };
static const BPTR obj_lock[OBJ_COUNT] = { 0x4000, 0x4010, 0x4020, 0x4030 };
static int holders[OBJ_COUNT], unlocks[OBJ_COUNT];
static unsigned native_unlocks;
static BPTR examined = (BPTR)-1;
static BPTR next_fh = 0x9000;
static unsigned closes;
static BOOL assign_ok = TRUE;

static int obj_of(BPTR b)
{
    for (int k = 0; k < OBJ_COUNT; k++)
        if (obj_lock[k] == b)
            return k;
    return -1;
}
static BPTR hold(int k) { holders[k]++; return obj_lock[k]; }
static BPTR Lock(const char *name, LONG type)
{
    (void)type;
    for (int k = 0; k < OBJ_COUNT; k++)
        if (!strcmp(name, obj_name[k]))
            return hold(k);
    return BNULL;
}
static BPTR CreateDir(CONST_STRPTR name) { return Lock(name, EXCLUSIVE_LOCK); }
static BPTR DupLock(BPTR b) { int k = obj_of(b); return k < 0 ? BNULL : hold(k); }
static BPTR ParentDir(BPTR b) { return obj_of(b) == OBJ_WORK ? hold(OBJ_RAM) : BNULL; }   /* WORK: lies in RAM: here */
static BPTR DupLockFromFH(BPTR fh) { return fh ? hold(OBJ_RAM) : BNULL; }   /* every file lies in RAM: */
static BPTR ParentOfFH(BPTR fh) { return fh ? hold(OBJ_RAM) : BNULL; }
static BOOL freed_twice;
static void UnLock(BPTR b)
{
    int k = obj_of(b);
    native_unlocks++;
    if (k >= 0)
    {
        if (--holders[k] < 0)
            freed_twice = TRUE;
        unlocks[k]++;
    }
}
static LONG Examine(BPTR b, struct FileInfoBlock *fib) { (void)fib; examined = b; return TRUE; }
static struct FileInfoBlock fib_store;
static struct FileInfoBlock *fib_native(struct M68KEmuContext *c, ULONG mf) { (void)c; (void)mf; return &fib_store; }
static void fib_to_m68k(struct M68KEmuContext *c, ULONG mf, struct FileInfoBlock *fib) { (void)c; (void)mf; (void)fib; }
/* a FileHandle of its own for every Open, as AllocDosObject() gives */
static BPTR Open(const char *name, LONG mode) { (void)name; (void)mode; return next_fh += 4; }
static LONG Close(BPTR fh) { (void)fh; closes++; return TRUE; }
static BPTR OpenFromLock(BPTR l)
{
    int k = obj_of(l);
    if (k < 0)
        return BNULL;
    holders[k]--;   /* the file handle has the lock now */
    return next_fh += 4;
}
static BOOL AssignLock(CONST_STRPTR name, BPTR l)
{
    int k = obj_of(l);
    (void)name;
    if (!assign_ok || k < 0)
        return FALSE;
    holders[k]--;   /* the assign has the lock now */
    return TRUE;
}
/* A DevProc for a name: its dvp_Lock is a lock of its own on the object,
   freed with it. The name has one entry, so asking for the next frees the
   one given and finds none. */
static struct DevProc devproc;
static void FreeDeviceProc(struct DevProc *dp)
{
    if (dp->dvp_Flags & DVPF_UNLOCK)
        UnLock(dp->dvp_Lock);
    dp->dvp_Lock = BNULL;
}
static struct DevProc *GetDeviceProc(CONST_STRPTR name, struct DevProc *prev)
{
    if (prev)
    {
        FreeDeviceProc(prev);
        return NULL;
    }
    devproc.dvp_Lock = Lock(name, SHARED_LOCK);
    devproc.dvp_Flags = DVPF_UNLOCK;
    return devproc.dvp_Lock ? &devproc : NULL;
}

/* Native CreateNewProc: the first NP_CurrentDir and NP_HomeDir, else a
   lock of the parent's on the same directory (the handler shares it);
   PRF_FREECURRDIR with a current directory */
static struct Process *CreateNewProc(struct TagItem *t)
{
    BPTR cd = (BPTR)-1, home = (BPTR)-1;

    for (; t->ti_Tag != TAG_DONE; t++)
    {
        if (t->ti_Tag == NP_CurrentDir && cd == (BPTR)-1)
            cd = t->ti_Data;
        if (t->ti_Tag == NP_HomeDir && home == (BPTR)-1)
            home = t->ti_Data;
        if (t->ti_Tag == NP_UserData)
            child_data = (void *)t->ti_Data;
    }
    memset(&child_proc, 0, sizeof(child_proc));
    child_proc.pr_Task.tc_Node.ln_Type = NT_PROCESS;
    child_proc.pr_CurrentDir = cd != (BPTR)-1 ? cd : DupLock(cur_proc->pr_CurrentDir);
    child_proc.pr_HomeDir = home != (BPTR)-1 ? home : DupLock(cur_proc->pr_HomeDir);
    child_proc.pr_Flags = child_proc.pr_CurrentDir ? PRF_FREECURRDIR : 0;
    return &child_proc;
}
/* DosEntry at a process's end */
static void dos_entry_end(struct Process *p)
{
    if (p->pr_Flags & PRF_FREECURRDIR)
        UnLock(p->pr_CurrentDir);
    UnLock(p->pr_HomeDir);
}

#include "defines.inc"
#include "protos.inc"
#include "child.inc"
/* A lock a process of the program still uses keeps its slot when the
   program frees its holds (m68kemu_tasks.c); test-process-curdir covers
   that, here no slot is kept for it */
static BOOL m68k_lock_in_use(struct M68KEmuContext *c, BPTR b, BOOL taken) { (void)c; (void)b; (void)taken; return FALSE; }
#include "runtime.inc"
static void m68k_process_curdir_selected(struct M68KEmuContext *ctx, struct Task *task, BPTR lock)
{ (void)ctx; (void)task; (void)lock; }
/* The FileHandle that Open() builds in program memory is checked by the
   filehandle packets regression. Here a file keeps a table handle, as an
   OpenFromLock() one does, so the counts below are about locks only. */
static ULONG m68k_fh_project(struct M68KEmuContext *c, BPTR native)
{
    return m68k_bptr_out(c, native);
}
static BOOL m68k_fh_close(struct M68KEmuContext *c, ULONG handle)
{
    BPTR fh = m68k_bptr_in(c, handle);

    m68k_bptr_drop(c, handle);
    return Close(fh);
}
#include "thunks.inc"
#include "gen.inc"
#include "tasks.inc"

static unsigned checks;
#define CHECK(condition) do { ++checks; if (!(condition)) { \
    fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #condition); exit(1); } } while (0)

typedef IPTR (*thunk_fn)(struct M68KEmuContext *, void *);
static ULONG call(thunk_fn f, ULONG d1, ULONG d2)
{
    struct FakeCpu c;
    memset(&c, 0, sizeof(c));
    c.d[1] = d1;
    c.d[2] = d2;
    ctx.pc_ring[ctx.pc_ring_pos & 511] = 0x1234;
    ctx.pc_ring[(ctx.pc_ring_pos + 1) & 511] = 0x1e1e;
    ctx.pc_ring_pos += 2;
    return (ULONG)f(&ctx, &c);
}

/* names and a FileInfoBlock in the program's memory */
#define M_RAM   0x100
#define M_WORK  0x120
#define M_OTHER 0x140
#define M_FILE  0x160
#define M_ASSIGN 0x180
#define M_FIB   0x400

/* UnLock that must be refused: no native call, a refusal line */
static void unlock_refused(ULONG h, const char *why)
{
    unsigned before = native_unlocks, logs = log_count;
    ctx.lock_refused_said = FALSE;
    call(thunk_dos_UnLock, h, 0);
    CHECK(native_unlocks == before);
    CHECK(log_count == logs + 1);
    CHECK(strstr(last_log, why) != NULL);
}

/* The program frees a handle it holds n times: every UnLock reaches native
   DOS, the handle reads as the lock until the last, then it is gone and
   one more UnLock is refused */
static void release_all(ULONG h, int k, int n)
{
    for (int i = 0; i < n; i++)
    {
        int before = unlocks[k];
        CHECK(m68k_bptr_in(&ctx, h) == obj_lock[k]);
        call(thunk_dos_UnLock, h, 0);
        CHECK(unlocks[k] == before + 1);
        if (i + 1 < n)
        {
            examined = (BPTR)-1;
            CHECK(m68k_bptr_in(&ctx, h) == obj_lock[k]);
            CHECK(call(thunk_dos_Examine, h, M_FIB) == TRUE);
            CHECK(examined == obj_lock[k]);   /* not BNULL, the current directory */
        }
    }
    CHECK(m68k_bptr_in(&ctx, h) == BNULL);
    CHECK(holders[k] == 0);
    unlock_refused(h, "a released or unused handle");
}

/* Native DOS frees a lock of its own on an object the program holds n
   times. The handler shares the lock, so native's lock has the value of
   the program's: the program's handle and its holds stay, Examine still
   gets the lock, and each UnLock of the program reaches native DOS */
enum { BY_MATCHEND, BY_MATCHNEXT, BY_FREEDEVICEPROC, BY_NEXT_DEVICEPROC, BY_COUNT };
static void native_frees_its_own(int by, int n)
{
    struct AChain level = { NULL, BNULL };
    struct AnchorPath ap = { &level };
    ULONG h = 0, m;
    BPTR was[1];

    for (int i = 0; i < n; i++)
        h = call(thunk_dos_Lock, M_RAM, (ULONG)SHARED_LOCK);
    CHECK(h >= M68KEMU_HANDLE_BASE && holders[OBJ_RAM] == n);
    switch (by)
    {
    case BY_MATCHEND:   /* the base directory of a match, freed by MatchEnd */
        level.an_Lock = hold(OBJ_RAM);
        anchor_locks_dropped(&ctx, &ap);
        UnLock(level.an_Lock);
        break;
    case BY_MATCHNEXT:   /* a level MatchNext finished: its lock is freed and no longer in the chain */
        was[0] = hold(OBJ_RAM);
        UnLock(was[0]);
        anchor_locks_retired(&ctx, &ap, was, 1);
        break;
    default:   /* the lock a DevProc made for itself, freed with it or by the request for the next one */
        m = call(thunk_dos_GetDeviceProc_m, M_RAM, 0);
        CHECK(m && m68k_read32(&ctx, m + 4) == h);   /* dvp_Lock reads as the handle the program holds */
        CHECK(holders[OBJ_RAM] == n + 1);
        if (by == BY_FREEDEVICEPROC)
            call(thunk_dos_FreeDeviceProc_m, m, 0);
        else
            CHECK(call(thunk_dos_GetDeviceProc_m, M_RAM, m) == 0);
        break;
    }
    CHECK(holders[OBJ_RAM] == n);   /* native's hold went, the program's are left */
    examined = (BPTR)-1;
    CHECK(m68k_bptr_in(&ctx, h) == obj_lock[OBJ_RAM]);
    CHECK(call(thunk_dos_Examine, h, M_FIB) == TRUE);
    CHECK(examined == obj_lock[OBJ_RAM]);   /* not BNULL, the current directory */
    release_all(h, OBJ_RAM, n);
}

/* The handle still reads as the lock and Examine() gets it */
static void still_held(ULONG h, int k)
{
    examined = (BPTR)-1;
    CHECK(m68k_bptr_in(&ctx, h) == obj_lock[k]);
    CHECK(call(thunk_dos_Examine, h, M_FIB) == TRUE);
    CHECK(examined == obj_lock[k]);   /* not BNULL, the current directory */
}

/* The program starts a child with one directory tag, as CreateNewProc() */
#define M_TAGS  0x600
#define M_ENTRY 0x700
static void child_starts(ULONG tag, ULONG lock)
{
    m68k_write32(&ctx, M_TAGS, NP_Entry);
    m68k_write32(&ctx, M_TAGS + 4, M_ENTRY);
    m68k_write32(&ctx, M_TAGS + 8, tag);
    m68k_write32(&ctx, M_TAGS + 12, lock);
    m68k_write32(&ctx, M_TAGS + 16, TAG_DONE);
    CHECK(call(m68k_dos_CreateNewProc, M_TAGS, 0) != 0);
    cur_proc = &child_proc;
    memset(&ts_child, 0, sizeof(ts_child));
    cur_ts = &ts_child;
}

/* The child ends as child_entry() and DosEntry end it */
static void child_ends(void)
{
    m68k_home_done(&ctx, ts_child.home_borrowed);
    dos_entry_end(&child_proc);
    cur_proc = &proc_main;
    cur_ts = &ctx.tasks[0];
    free(child_data);
    child_data = NULL;
}

/* A lock the program holds twice (Lock and DupLock, the same lock) */
static ULONG held_twice(ULONG name, int k)
{
    ULONG h = call(thunk_dos_Lock, name, (ULONG)SHARED_LOCK);
    CHECK(h >= M68KEMU_HANDLE_BASE && call(thunk_dos_DupLock, h, 0) == h && holders[k] == 2);
    return h;
}

int main(void)
{
    struct AChain level = { NULL, BNULL };
    struct AnchorPath ap = { &level };
    ULONG h, h2, w, f1, f2, fh, b, m;
    BPTR was[1];
    unsigned before;
    int was_unlocks;

    ctx.mem = arena;
    ctx.mem_size = sizeof(arena);
    strcpy((char *)arena + M_RAM, "RAM:");
    strcpy((char *)arena + M_WORK, "WORK:");
    strcpy((char *)arena + M_OTHER, "OTHER:");
    strcpy((char *)arena + M_FILE, "RAM:file");
    strcpy((char *)arena + M_ASSIGN, "X");

    /* Lock twice: the same handle; one UnLock leaves it valid for Info and
       Examine; the second frees it; a third is refused */
    h = call(thunk_dos_Lock, M_RAM, (ULONG)SHARED_LOCK);
    h2 = call(thunk_dos_Lock, M_RAM, (ULONG)SHARED_LOCK);
    CHECK(h >= M68KEMU_HANDLE_BASE && h == h2);
    CHECK(holders[OBJ_RAM] == 2);
    before = native_unlocks;
    release_all(h, OBJ_RAM, 2);
    CHECK(native_unlocks == before + 2);
    CHECK(unlocks[OBJ_RAM] == 2);

    /* Lock and DupLock of it */
    h = call(thunk_dos_Lock, M_RAM, (ULONG)SHARED_LOCK);
    h2 = call(thunk_dos_DupLock, h, 0);
    CHECK(h2 == h);
    CHECK(holders[OBJ_RAM] == 2);
    release_all(h, OBJ_RAM, 2);

    /* A lock obtained once: one UnLock and the slot is gone, as before */
    w = call(thunk_dos_Lock, M_WORK, (ULONG)SHARED_LOCK);
    CHECK(w >= M68KEMU_HANDLE_BASE);
    release_all(w, OBJ_WORK, 1);

    /* A slot freed at zero is reused for another lock, which starts at one */
    h = call(thunk_dos_Lock, M_RAM, (ULONG)SHARED_LOCK);
    call(thunk_dos_Lock, M_RAM, (ULONG)SHARED_LOCK);
    call(thunk_dos_Lock, M_RAM, (ULONG)SHARED_LOCK);
    release_all(h, OBJ_RAM, 3);
    h2 = call(thunk_dos_Lock, M_OTHER, (ULONG)SHARED_LOCK);
    CHECK(h2 == h);   /* the lowest free slot */
    release_all(h2, OBJ_OTHER, 1);

    /* ParentDir, CreateDir, DupLockFromFH and ParentOfFH hand out the
       same shared lock again: each is one more hold */
    w = call(thunk_dos_Lock, M_WORK, (ULONG)SHARED_LOCK);
    fh = call(thunk_dos_Open, M_FILE, MODE_OLDFILE);
    h = call(thunk_dos_ParentDir, w, 0);
    CHECK(h >= M68KEMU_HANDLE_BASE && h != w && h != fh);
    CHECK(call(thunk_dos_Lock, M_RAM, (ULONG)SHARED_LOCK) == h);
    CHECK(call(thunk_dos_CreateDir, M_RAM, 0) == h);
    CHECK(call(thunk_dos_DupLockFromFH, fh, 0) == h);
    CHECK(call(thunk_dos_ParentOfFH, fh, 0) == h);
    CHECK(holders[OBJ_RAM] == 5);
    unlock_refused(fh, "a handle that holds no lock");   /* a file handle is not a lock */
    release_all(h, OBJ_RAM, 5);
    release_all(w, OBJ_WORK, 1);
    before = closes;
    call(thunk_dos_Close, fh, 0);
    CHECK(closes == before + 1 && m68k_bptr_in(&ctx, fh) == BNULL);

    /* A borrowed lock: never freed by the program, gone when its owner
       takes it back, as before */
    before = native_unlocks;
    b = m68k_lock_borrowed(&ctx, obj_lock[OBJ_WB]);
    CHECK(b >= M68KEMU_HANDLE_BASE);
    unlock_refused(b, "a borrowed lock");
    CHECK(m68k_bptr_in(&ctx, b) == obj_lock[OBJ_WB]);
    m68k_lock_retire(&ctx, obj_lock[OBJ_WB]);
    CHECK(m68k_bptr_in(&ctx, b) == BNULL);
    CHECK(native_unlocks == before);

    /* Borrowed and then also the program's (a DupLock that the handler
       answers with the same lock): the slot becomes owned, as before, and
       with the program's last hold it is borrowed again, until its owner
       takes it back */
    b = m68k_lock_borrowed(&ctx, obj_lock[OBJ_WB]);
    CHECK(call(thunk_dos_DupLock, b, 0) == b);
    CHECK(call(thunk_dos_DupLock, b, 0) == b);
    call(thunk_dos_UnLock, b, 0);
    call(thunk_dos_UnLock, b, 0);
    CHECK(holders[OBJ_WB] == 0 && m68k_bptr_in(&ctx, b) == obj_lock[OBJ_WB]);
    unlock_refused(b, "a borrowed lock");
    m68k_lock_retire(&ctx, obj_lock[OBJ_WB]);
    CHECK(m68k_bptr_in(&ctx, b) == BNULL);

    /* File handles through the same table: each Open its own handle, Close
       frees exactly that one, as before */
    f1 = call(thunk_dos_Open, M_FILE, MODE_OLDFILE);
    f2 = call(thunk_dos_Open, M_FILE, MODE_OLDFILE);
    CHECK(f1 >= M68KEMU_HANDLE_BASE && f2 >= M68KEMU_HANDLE_BASE && f1 != f2);
    call(thunk_dos_Close, f1, 0);
    CHECK(m68k_bptr_in(&ctx, f1) == BNULL);
    CHECK(m68k_bptr_in(&ctx, f2) != BNULL);
    call(thunk_dos_Close, f2, 0);
    CHECK(m68k_bptr_in(&ctx, f2) == BNULL);

    /* OpenFromLock takes one hold: a lock held twice stays for the other */
    h = call(thunk_dos_Lock, M_RAM, (ULONG)SHARED_LOCK);
    call(thunk_dos_Lock, M_RAM, (ULONG)SHARED_LOCK);
    fh = call(thunk_dos_OpenFromLock, h, 0);
    CHECK(fh >= M68KEMU_HANDLE_BASE && fh != h);
    CHECK(holders[OBJ_RAM] == 1);
    release_all(h, OBJ_RAM, 1);
    call(thunk_dos_Close, fh, 0);
    /* held once, the slot goes with it, as before */
    h = call(thunk_dos_Lock, M_RAM, (ULONG)SHARED_LOCK);
    fh = call(thunk_dos_OpenFromLock, h, 0);
    CHECK(fh && m68k_bptr_in(&ctx, h) != obj_lock[OBJ_RAM]);   /* the slot went (the file handle may take it) */
    unlock_refused(h, fh == h ? "a handle that holds no lock" : "a released or unused handle");
    call(thunk_dos_Close, fh, 0);

    /* AssignLock takes one hold on success only */
    h = call(thunk_dos_Lock, M_RAM, (ULONG)SHARED_LOCK);
    call(thunk_dos_Lock, M_RAM, (ULONG)SHARED_LOCK);
    assign_ok = FALSE;
    CHECK(call(thunk_dos_AssignLock, M_ASSIGN, h) == FALSE);
    CHECK(holders[OBJ_RAM] == 2 && m68k_bptr_in(&ctx, h) == obj_lock[OBJ_RAM]);
    assign_ok = TRUE;
    CHECK(call(thunk_dos_AssignLock, M_ASSIGN, h) == TRUE);
    CHECK(holders[OBJ_RAM] == 1);
    release_all(h, OBJ_RAM, 1);

    /* A lock of its own that native DOS frees, shared with a lock the
       program holds once and twice */
    for (int by = 0; by < BY_COUNT; by++)
    {
        native_frees_its_own(by, 1);
        native_frees_its_own(by, 2);
    }

    /* A lock of native's own that the program does not hold: it reads it
       borrowed and cannot free it, and the handle goes when native frees
       the lock, as before */
    m = call(thunk_dos_GetDeviceProc_m, M_OTHER, 0);
    b = m68k_read32(&ctx, m + 4);
    CHECK(b >= M68KEMU_HANDLE_BASE && m68k_bptr_in(&ctx, b) == obj_lock[OBJ_OTHER]);
    unlock_refused(b, "a borrowed lock");
    call(thunk_dos_FreeDeviceProc_m, m, 0);
    CHECK(m68k_bptr_in(&ctx, b) == BNULL && holders[OBJ_OTHER] == 0);
    level.an_Lock = hold(OBJ_WB);
    b = m68k_lock_borrowed(&ctx, level.an_Lock);
    anchor_locks_dropped(&ctx, &ap);
    UnLock(level.an_Lock);
    CHECK(m68k_bptr_in(&ctx, b) == BNULL && holders[OBJ_WB] == 0);
    /* and a handle that was never marked */
    level.an_Lock = BNULL;
    was[0] = hold(OBJ_WB);
    b = m68k_bptr_out(&ctx, was[0]);
    UnLock(was[0]);
    anchor_locks_retired(&ctx, &ap, was, 1);
    CHECK(m68k_bptr_in(&ctx, b) == BNULL && holders[OBJ_WB] == 0);

    /* Process directories */
    ctx.emu_task = &proc_main.pr_Task;

    /* A child gets one hold as NP_CurrentDir and ends in it: DosEntry frees
       that hold, the parent keeps its own */
    h = held_twice(M_RAM, OBJ_RAM);
    child_starts(NP_CurrentDir, h);
    CHECK(child_proc.pr_CurrentDir == obj_lock[OBJ_RAM] && holders[OBJ_RAM] == 2);
    child_ends();
    CHECK(holders[OBJ_RAM] == 1);
    still_held(h, OBJ_RAM);
    release_all(h, OBJ_RAM, 1);

    /* The child changes to a lock of its own and frees the directory it was
       given; DosEntry frees the child's lock and its handle goes */
    h = held_twice(M_RAM, OBJ_RAM);
    child_starts(NP_CurrentDir, h);
    w = call(thunk_dos_Lock, M_WORK, (ULONG)SHARED_LOCK);
    CHECK(call(thunk_dos_CurrentDir, w, 0) == h);
    was_unlocks = unlocks[OBJ_RAM];
    call(thunk_dos_UnLock, h, 0);
    CHECK(unlocks[OBJ_RAM] == was_unlocks + 1 && holders[OBJ_RAM] == 1);
    child_ends();
    CHECK(holders[OBJ_WORK] == 0 && m68k_bptr_in(&ctx, w) == BNULL);
    still_held(h, OBJ_RAM);
    release_all(h, OBJ_RAM, 1);

    /* The child goes back to the directory it was given and frees its own */
    h = held_twice(M_RAM, OBJ_RAM);
    child_starts(NP_CurrentDir, h);
    w = call(thunk_dos_Lock, M_WORK, (ULONG)SHARED_LOCK);
    CHECK(call(thunk_dos_CurrentDir, w, 0) == h);
    CHECK(call(thunk_dos_CurrentDir, h, 0) == w);
    release_all(w, OBJ_WORK, 1);
    child_ends();
    CHECK(holders[OBJ_RAM] == 1);
    still_held(h, OBJ_RAM);
    release_all(h, OBJ_RAM, 1);

    /* The emulator's process exchanges the directory it started in for a
       lock of its own; the program holds that directory too. It frees its
       own Lock(), uses the directory it got back, exchanges back and ends */
    memset(&ctx.tasks[0], 0, sizeof(ctx.tasks[0]));
    proc_main.pr_CurrentDir = hold(OBJ_OTHER);   /* RunHunk's DupLock of the caller's */
    h = call(thunk_dos_Lock, M_OTHER, (ULONG)SHARED_LOCK);
    w = call(thunk_dos_Lock, M_WORK, (ULONG)SHARED_LOCK);
    CHECK(holders[OBJ_OTHER] == 2 && call(thunk_dos_CurrentDir, w, 0) == h);
    was_unlocks = unlocks[OBJ_OTHER];
    call(thunk_dos_UnLock, h, 0);
    CHECK(unlocks[OBJ_OTHER] == was_unlocks + 1);
    still_held(h, OBJ_OTHER);
    CHECK(call(thunk_dos_CurrentDir, h, 0) == w);
    release_all(w, OBJ_WORK, 1);
    m68k_home_done(&ctx, m68k_main_home_borrowed(&ctx));
    dos_entry_end(&proc_main);
    CHECK(holders[OBJ_OTHER] == 0 && m68k_bptr_in(&ctx, h) == BNULL);
    /* the same where it frees the directory it got back and ends in its own */
    memset(&ctx.tasks[0], 0, sizeof(ctx.tasks[0]));
    proc_main.pr_CurrentDir = hold(OBJ_OTHER);
    h = call(thunk_dos_Lock, M_OTHER, (ULONG)SHARED_LOCK);
    w = call(thunk_dos_Lock, M_WORK, (ULONG)SHARED_LOCK);
    CHECK(call(thunk_dos_CurrentDir, w, 0) == h);
    release_all(h, OBJ_OTHER, 2);
    m68k_home_done(&ctx, m68k_main_home_borrowed(&ctx));
    dos_entry_end(&proc_main);
    CHECK(holders[OBJ_WORK] == 0 && m68k_bptr_in(&ctx, w) == BNULL);
    proc_main.pr_CurrentDir = BNULL;

    /* A child gets one hold as NP_HomeDir and ends with it */
    memset(&ctx.tasks[0], 0, sizeof(ctx.tasks[0]));
    h = held_twice(M_RAM, OBJ_RAM);
    child_starts(NP_HomeDir, h);
    CHECK(child_proc.pr_HomeDir == obj_lock[OBJ_RAM] && holders[OBJ_RAM] == 2);
    child_ends();
    CHECK(holders[OBJ_RAM] == 1);
    still_held(h, OBJ_RAM);
    release_all(h, OBJ_RAM, 1);

    /* SetProgramDir() of a lock held twice: one hold goes in, the other
       stays the program's to free; the exchange back gives the one put in
       back as the program's */
    proc_main.pr_HomeDir = hold(OBJ_WB);   /* the program directory RunHunk gave the process */
    h = held_twice(M_RAM, OBJ_RAM);
    b = call(thunk_dos_SetProgramDir, h, 0);
    CHECK(m68k_bptr_in(&ctx, b) == obj_lock[OBJ_WB] && proc_main.pr_HomeDir == obj_lock[OBJ_RAM]);
    still_held(h, OBJ_RAM);
    was_unlocks = unlocks[OBJ_RAM];
    call(thunk_dos_UnLock, h, 0);
    CHECK(unlocks[OBJ_RAM] == was_unlocks + 1 && holders[OBJ_RAM] == 1);
    h = call(thunk_dos_SetProgramDir, b, 0);
    release_all(h, OBJ_RAM, 1);
    m68k_home_done(&ctx, m68k_main_home_borrowed(&ctx));
    dos_entry_end(&proc_main);
    CHECK(holders[OBJ_WB] == 0 && m68k_bptr_in(&ctx, b) == BNULL);
    proc_main.pr_HomeDir = BNULL;

    /* The program runs in the caller's process, and RunHunk put in a
       program directory the program also holds: RunHunk frees its own, the
       program's handle stays (a child that outlives the program uses it) */
    memset(&ctx.tasks[0], 0, sizeof(ctx.tasks[0]));
    proc_main.pr_HomeDir = hold(OBJ_RAM);
    m68k_home_caller_set(&ctx, proc_main.pr_HomeDir);
    h = call(thunk_dos_Lock, M_RAM, (ULONG)SHARED_LOCK);
    CHECK(holders[OBJ_RAM] == 2);
    m68k_home_caller_done(&ctx, obj_lock[OBJ_RAM]);
    UnLock(SetProgramDir(BNULL));   /* RunHunk puts the caller's back and frees homeDir */
    CHECK(holders[OBJ_RAM] == 1);
    still_held(h, OBJ_RAM);
    release_all(h, OBJ_RAM, 1);

    CHECK(!freed_twice);
    for (int k = 0; k < OBJ_COUNT; k++)
        CHECK(holders[k] == 0);
    printf("lock handle count: %u checks passed\n", checks);
    free(ctx.handles);
    return 0;
}
