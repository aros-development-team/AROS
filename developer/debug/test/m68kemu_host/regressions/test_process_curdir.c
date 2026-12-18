/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    Host regression for Process->pr_CurrentDir projection (+0x98) and
    CurrentDir() live sync:
    - Projects pr_CurrentDir only for the program's own processes (main
      emu_task and child processes with a task state), leaving foreign native
      processes at 0 without creating unretired borrowed lock handles.
    - Returns early in m68k_process_curdir() when the native pr_CurrentDir
      matches the value already projected, before looking up a handle.
    - Syncs guest pr_CurrentDir immediately on CurrentDir(), preserves direct
      guest writes while native pr_CurrentDir is unchanged, and retires
      projected starting directories when a process ends via m68k_home_done().
    - Covers both spawned processes and the caller's-process path.
    - Keeps the handle projected for a process's pr_CurrentDir (and the one
      GetProgramDir() gave for pr_HomeDir) valid when a handler returns one
      lock structure for all shared locks on an object, as RAM: does.
*/
#define _POSIX_C_SOURCE 200809L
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
typedef IPTR BPTR;
typedef int BOOL;
typedef void *APTR;
typedef const char *CONST_STRPTR;

#define TRUE  1
#define FALSE 0
#define BNULL ((BPTR)0)

#define NT_TASK    1
#define NT_MSGPORT 4
#define NT_PROCESS 13

#define PRF_FREECURRDIR (1UL << 5)

#define SHARED_LOCK    (-2)
#define EXCLUSIVE_LOCK (-1)
#define MEMF_ANY       0UL
#define MEMF_CLEAR     (1UL << 16)
#define ERROR_INVALID_LOCK 211
#define TAG_DONE       0UL
#define NP_Dummy       (0x80000000UL + 1000)
#define NP_Seglist     (NP_Dummy + 1)
#define NP_FreeSeglist (NP_Dummy + 2)
#define NP_Entry       (NP_Dummy + 3)
#define NP_Input       (NP_Dummy + 4)
#define NP_Output      (NP_Dummy + 5)
#define NP_CloseInput  (NP_Dummy + 6)
#define NP_CloseOutput (NP_Dummy + 7)
#define NP_Error       (NP_Dummy + 8)
#define NP_CloseError  (NP_Dummy + 9)
#define NP_CurrentDir  (NP_Dummy + 10)
#define NP_StackSize   (NP_Dummy + 11)
#define NP_Name        (NP_Dummy + 12)
#define NP_Priority    (NP_Dummy + 13)
#define NP_WindowPtr   (NP_Dummy + 15)
#define NP_HomeDir     (NP_Dummy + 16)
#define NP_Cli         (NP_Dummy + 18)
#define NP_ExitCode    (NP_Dummy + 24)
#define NP_ExitData    (NP_Dummy + 25)
#define NP_UserData    (NP_Dummy + 26)
#define GSLI_68KHUNK   5

#define BADDR(b)   ((APTR)((IPTR)(b) << 2))
#define MKBADDR(p) ((BPTR)((IPTR)(p) >> 2))

struct Node {
    struct Node *ln_Succ;
    struct Node *ln_Pred;
    UBYTE ln_Type;
    BYTE  ln_Pri;
    char *ln_Name;
};

struct MsgPort {
    struct Node mp_Node;
    UBYTE mp_Flags;
    UBYTE mp_SigBit;
    APTR  mp_SigTask;
};

struct FileLock {
    BPTR fl_Link;
    IPTR fl_Key;
    LONG fl_Access;
    struct MsgPort *fl_Task;
    BPTR fl_Volume;
};

struct Task {
    struct Node tc_Node;
    APTR tc_UserData;
};

struct TagItem {
    IPTR ti_Tag;
    IPTR ti_Data;
};

struct M68KGuestSeg {
    ULONG entry;
};

struct Process {
    struct Task pr_Task;
    struct MsgPort pr_MsgPort;
    BPTR pr_CurrentDir;
    BPTR pr_HomeDir;
    ULONG pr_Flags;
    BPTR pr_CIS;
    BPTR pr_COS;
    BPTR pr_CES;
    BPTR pr_CLI;
};

struct M68KStructLayout {
    const char *name;
    UWORD shadow_type;
};

struct MinNode {
    struct MinNode *mln_Succ;
    struct MinNode *mln_Pred;
};

struct MinList {
    struct MinNode *mlh_Head;
    struct MinNode *mlh_Tail;
    struct MinNode *mlh_TailPred;
};

struct M68KTaskState {
    struct MinNode node;
    struct Task *task;
    BOOL running;
    BPTR home_borrowed;
    BPTR curdir_put;
    BOOL process;
    ULONG handler_port[2];             /* create_proc() and child_entry() copy the pair */
    struct MsgPort *handler_native[2];
};

struct WBArg {
    BPTR wa_Lock;
    char *wa_Name;
};

struct WBStartup {
    ULONG sm_Message;   /* not read here */
    LONG sm_NumArgs;
    struct WBArg *sm_ArgList;
};

#include "constants.inc"

/* the mapping record of an Open() FileHandle (m68kemu_intern.h) */
struct M68KFileHandle { struct M68KFileHandle *next; BPTR native; ULONG guest, token; BOOL busy; };

/* exec lists, for the task states past tasks[] */
struct List;
#define IsListEmpty(l) (((struct MinList *)(l))->mlh_TailPred == (struct MinNode *)(l))
#define ForeachNode(l, n) \
    for ((n) = (void *)((struct MinList *)(l))->mlh_Head; ((struct MinNode *)(n))->mln_Succ; \
         (n) = (void *)((struct MinNode *)(n))->mln_Succ)
static void NewMinList(struct MinList *l)
{
    l->mlh_Head = (struct MinNode *)&l->mlh_Tail;
    l->mlh_Tail = NULL;
    l->mlh_TailPred = (struct MinNode *)&l->mlh_Head;
}
static void AddTailMin(struct MinList *l, struct MinNode *n)
{
    n->mln_Succ = (struct MinNode *)&l->mlh_Tail;
    n->mln_Pred = l->mlh_TailPred;
    l->mlh_TailPred->mln_Succ = n;
    l->mlh_TailPred = n;
}
static void AddTail(struct List *list, struct Node *node)
{ AddTailMin((struct MinList *)list, (struct MinNode *)node); }

struct M68KHoldWaiter {
    struct M68KHoldWaiter *next;
    struct Task *task;
};

struct M68KEmuContext {
    UBYTE *mem;
    ULONG mem_size;
    ULONG heap_next;
    ULONG m68k_proc;
    ULONG m68k_sysbase;
    ULONG seg_start;
    ULONG entry_point;
    ULONG m68k_argptr;
    struct Task *emu_task;
    BOOL main_task_reused;
    BPTR home_kept;
    BPTR curdir_kept;
    struct Task *curdir_caller_task;
    struct Message *wb_startup;
    ULONG wb_m68k;
    BOOL trace_calls;
    BOOL trace_end;
    BOOL faulted;
    LONG num_children;
    struct M68KChild *held_children;
    struct M68KHoldWaiter *hold_exiting;
    APTR native_procs[8];
    struct {
        ULONG m68k_addr;
        void *native_ptr;
        UWORD type;
        UBYTE saved_addr_only;
        UBYTE streams_valid;
        BPTR  stream_native[3];
        ULONG stream_handle[3];
        UBYTE curdir_valid, exec_task;
        BPTR  curdir_native;
    } shadow_map[M68KEMU_MAX_SHADOWS];
    UWORD num_shadows;
    BOOL shadow_full_logged;
    BPTR *handles;
    ULONG num_handles;
    struct M68KFileHandle *files;
    UBYTE handle_lock[M68KEMU_MAX_HANDLES];
    UWORD handle_owned[M68KEMU_MAX_HANDLES];
    UBYTE handle_lent[M68KEMU_MAX_HANDLES];
    ULONG handle_releases[M68KEMU_MAX_HANDLES];
    BOOL lock_refused_said;
    BOOL lock_read_refused_said;
    ULONG pc_ring[512];
    UWORD pc_ring_pos;
    char program_name[64];
    struct M68KTaskState tasks[M68KEMU_MAX_TASKS];
    struct M68KTaskState orphan;
    struct MinList more_tasks;
};

struct FakeCpu {
    ULONG d[8];
    ULONG a[8];
};

#define THUNK_D(n) (((struct FakeCpu *)cpu)->d[n])

static inline ULONG m68k_read32(struct M68KEmuContext *ctx, ULONG addr)
{
    if (addr >= ctx->mem_size || ctx->mem_size - addr < 4) return 0;
    UBYTE *p = ctx->mem + addr;
    return ((ULONG)p[0] << 24) | ((ULONG)p[1] << 16) |
           ((ULONG)p[2] << 8) | (ULONG)p[3];
}

static inline void m68k_write32(struct M68KEmuContext *ctx, ULONG addr, ULONG val)
{
    if (addr >= ctx->mem_size || ctx->mem_size - addr < 4) return;
    ctx->mem[addr]     = (UBYTE)(val >> 24);
    ctx->mem[addr + 1] = (UBYTE)(val >> 16);
    ctx->mem[addr + 2] = (UBYTE)(val >> 8);
    ctx->mem[addr + 3] = (UBYTE)val;
}

static inline void m68k_write16(struct M68KEmuContext *ctx, ULONG addr, UWORD val)
{
    if (addr >= ctx->mem_size || ctx->mem_size - addr < 2) return;
    ctx->mem[addr] = (UBYTE)(val >> 8);
    ctx->mem[addr + 1] = (UBYTE)val;
}

static const struct M68KStructLayout g_task_layout = { "Task", 12 };
static const struct M68KStructLayout g_port_layout = { "MsgPort", 193 };
static struct Task *g_current_task;
static LONG g_ioerr;

static const struct M68KStructLayout *shadow_find_layout(const char *name)
{
    if (strcmp(name, "Task") == 0) return &g_task_layout;
    if (strcmp(name, "MsgPort") == 0) return &g_port_layout;
    return NULL;
}

static void shadow_sync(struct M68KEmuContext *ctx, const struct M68KStructLayout *l,
                        ULONG m68k_addr, void *native)
{ (void)ctx; (void)l; (void)m68k_addr; (void)native; }
static void m68k_task_stack(struct M68KEmuContext *ctx, ULONG m68k, struct Task *task)
{ (void)ctx; (void)m68k; (void)task; }
static void m68k_process_port(struct M68KEmuContext *ctx, ULONG mproc, struct Task *task)
{ (void)ctx; (void)mproc; (void)task; }
static void m68k_process_windowptr(struct M68KEmuContext *ctx, ULONG mproc, struct Process *proc)
{ (void)ctx; (void)mproc; (void)proc; }
static struct Task *FindTask(CONST_STRPTR name) { (void)name; return g_current_task; }
static void SetIoErr(LONG e) { g_ioerr = e; }
static ULONG TypeOfMem(APTR p) { return p != NULL; }
static APTR AllocVec(ULONG size, ULONG flags)
{ return (flags & MEMF_CLEAR) ? calloc(1, size) : malloc(size); }
static unsigned g_log_count;
static BOOL g_fail_next_duplock;
static void m68k_log(struct M68KEmuContext *ctx, const char *fmt, ...)
{ (void)ctx; (void)fmt; g_log_count++; }
static void bug(const char *fmt, ...) { (void)fmt; }
static void *m68k_to_host(struct M68KEmuContext *ctx, ULONG a)
{ return (a && a < ctx->mem_size) ? (ctx->mem + a) : NULL; }
static void m68k_gil_publish_task(struct M68KEmuContext *ctx, struct Task *task, ULONG m68k)
{ (void)ctx; (void)task; (void)m68k; }
static void m68k_gil_hold(struct M68KEmuContext *ctx) { (void)ctx; }
static void m68k_gil_unhold(struct M68KEmuContext *ctx) { (void)ctx; }

static ULONG M68KEmu_GetD(void *cpu, int n) { return ((struct FakeCpu *)cpu)->d[n]; }
static BOOL m68k_in_mem(struct M68KEmuContext *ctx, ULONG a, ULONG n)
{ return a && (uint64_t)a + n <= ctx->mem_size; }
static void FreeVec(APTR p) { free(p); }
static void Forbid(void) {}
static void Permit(void) {}
static void m68k_gil_obtain(struct M68KEmuContext *ctx) { (void)ctx; }
static void m68k_gil_release(struct M68KEmuContext *ctx) { (void)ctx; }
static void m68k_context_hold(struct M68KEmuContext *ctx) { (void)ctx; }
static void m68k_context_release(struct M68KEmuContext *ctx) { (void)ctx; }
static void m68k_input_task_end(struct M68KEmuContext *ctx) { (void)ctx; }
static BOOL m68k_devices_take_hold(struct M68KEmuContext *ctx, struct Task *task,
                                   ULONG slots[2])
{ (void)ctx; (void)task; slots[0] = 0; slots[1] = 0; return FALSE; }
static void m68k_native_proc_exit(IPTR rc, IPTR data) { (void)rc; (void)data; }
static void m68k_set_child_stack(struct M68KEmuContext *ctx, ULONG mproc, struct Task *task,
                                 ULONG lo, ULONG hi)
{ (void)ctx; (void)mproc; (void)task; (void)lo; (void)hi; }
static APTR m68k_windowptr_in(struct M68KEmuContext *ctx, ULONG a) { (void)ctx; (void)a; return NULL; }
static ULONG m68k_next_tag(struct M68KEmuContext *ctx, ULONG *state)
{
    ULONG ti = *state;
    if (!ti || m68k_read32(ctx, ti) == TAG_DONE)
        return *state = 0;
    *state = ti + 8;
    return ti;
}
static LONG GetSegListInfo(BPTR seg, struct TagItem *t) { (void)seg; (void)t; return 0; }
static ULONG M68KEmu_LoadHunks(struct M68KEmuContext *ctx, BPTR seg) { (void)ctx; (void)seg; return 0; }
static void M68KEmu_FreeHunks(struct M68KEmuContext *ctx, ULONG entry) { (void)ctx; (void)entry; }
static BOOL M68KEmu_SegListTake(struct M68KEmuContext *ctx, ULONG seglist, struct M68KGuestSeg *to)
{ (void)ctx; (void)seglist; (void)to; return FALSE; }
static void M68KEmu_SegListFreeOwned(struct M68KEmuContext *ctx, struct M68KGuestSeg *seg)
{ (void)ctx; (void)seg; }

/* Tracked native locks: detects double-UnLock and leaks cleanly. */
#define MAX_TRACKED_LOCKS 64
static struct FileLock g_tracked_fl[MAX_TRACKED_LOCKS];
static int g_lock_holders[MAX_TRACKED_LOCKS];
static int g_lock_unlocks[MAX_TRACKED_LOCKS];
static int g_num_tracked_locks;
static BOOL g_double_unlock;
static unsigned g_native_unlocks;
/* TRUE: DupLock() and Lock("") return the structure they are given (or
   the current directory's) with one more holder, as RAM: does */
static BOOL g_shared_locks;

static void tracked_locks_reset(void)
{
    memset(g_tracked_fl, 0, sizeof(g_tracked_fl));
    memset(g_lock_holders, 0, sizeof(g_lock_holders));
    memset(g_lock_unlocks, 0, sizeof(g_lock_unlocks));
    g_num_tracked_locks = 0;
    g_double_unlock = FALSE;
    g_native_unlocks = 0;
}

static int tracked_lock_idx(BPTR b)
{
    for (int i = 0; i < g_num_tracked_locks; i++)
        if (MKBADDR(&g_tracked_fl[i]) == b)
            return i;
    return -1;
}

static BPTR tracked_lock_alloc(void)
{
    int idx = g_num_tracked_locks++;
    memset(&g_tracked_fl[idx], 0, sizeof(g_tracked_fl[idx]));
    g_tracked_fl[idx].fl_Access = SHARED_LOCK;
    g_lock_holders[idx] = 1;
    g_lock_unlocks[idx] = 0;
    return MKBADDR(&g_tracked_fl[idx]);
}

static BPTR shared_lock_hold(BPTR b)
{
    int idx = tracked_lock_idx(b);

    if (idx < 0)
        return BNULL;
    g_lock_holders[idx]++;
    return b;
}

static BPTR DupLock(BPTR b)
{
    if (b == BNULL)
        return BNULL;
    if (g_fail_next_duplock)
    {
        g_fail_next_duplock = FALSE;
        return BNULL;
    }
    if (g_shared_locks)
        return shared_lock_hold(b);
    return tracked_lock_alloc();
}

static void UnLock(BPTR b)
{
    int idx;

    if (b == BNULL)
        return;
    g_native_unlocks++;
    idx = tracked_lock_idx(b);
    if (idx >= 0)
    {
        g_lock_unlocks[idx]++;
        if (--g_lock_holders[idx] < 0)
            g_double_unlock = TRUE;
    }
}

static void dos_entry_end(struct Process *p)
{
    if (p->pr_Flags & PRF_FREECURRDIR)
        UnLock(p->pr_CurrentDir);
    UnLock(p->pr_HomeDir);
}

/* Mock native CreateNewProc mirroring rom/dos/createnewproc.c defaults:
   unspecified NP_CurrentDir duplicates parent's pr_CurrentDir and sets
   PRF_FREECURRDIR; explicit NP_CurrentDir=0 sets pr_CurrentDir=0 and clears
   PRF_FREECURRDIR. */
static struct Process g_spawned_pool[8];
static struct Process *g_recycle_process;
static int g_spawned_count;
static struct {
    BOOL curdir_given, homedir_given, input_given, output_given;
    BOOL closein_given, closeout_given;
    IPTR curdir, homedir, input, output, closein, closeout;
} g_last_cnp;

static BOOL g_fail_next_cnp = FALSE;

static struct Process *CreateNewProc(const struct TagItem *t)
{
    struct Process *me = (struct Process *)g_current_task;
    struct Process *p;
    IPTR cd = (IPTR)-1, hd = (IPTR)-1;

    memset(&g_last_cnp, 0, sizeof(g_last_cnp));
    for (int i = 0; t && t[i].ti_Tag != TAG_DONE; i++)
    {
        switch (t[i].ti_Tag)
        {
        case NP_CurrentDir:
            if (!g_last_cnp.curdir_given) { cd = t[i].ti_Data; g_last_cnp.curdir = cd; g_last_cnp.curdir_given = TRUE; }
            break;
        case NP_HomeDir:
            if (!g_last_cnp.homedir_given) { hd = t[i].ti_Data; g_last_cnp.homedir = hd; g_last_cnp.homedir_given = TRUE; }
            break;
        case NP_Input:
            if (!g_last_cnp.input_given) { g_last_cnp.input = t[i].ti_Data; g_last_cnp.input_given = TRUE; }
            break;
        case NP_Output:
            if (!g_last_cnp.output_given) { g_last_cnp.output = t[i].ti_Data; g_last_cnp.output_given = TRUE; }
            break;
        case NP_CloseInput:
            if (!g_last_cnp.closein_given) { g_last_cnp.closein = t[i].ti_Data; g_last_cnp.closein_given = TRUE; }
            break;
        case NP_CloseOutput:
            if (!g_last_cnp.closeout_given) { g_last_cnp.closeout = t[i].ti_Data; g_last_cnp.closeout_given = TRUE; }
            break;
        default:
            break;
        }
    }
    if (g_fail_next_cnp)
    {
        g_fail_next_cnp = FALSE;
        return NULL;
    }
    p = &g_spawned_pool[g_spawned_count++];
    if (g_recycle_process)
        p = g_recycle_process;
    memset(p, 0, sizeof(*p));
    p->pr_Task.tc_Node.ln_Type = NT_PROCESS;
    for (int i = 0; t && t[i].ti_Tag != TAG_DONE; i++)
        if (t[i].ti_Tag == NP_UserData)
            p->pr_Task.tc_UserData = (APTR)t[i].ti_Data;
    if (cd != (IPTR)-1)
        p->pr_CurrentDir = (BPTR)cd;
    else if (me && me->pr_Task.tc_Node.ln_Type == NT_PROCESS && me->pr_CurrentDir)
        p->pr_CurrentDir = DupLock(me->pr_CurrentDir);
    if (hd != (IPTR)-1)
        p->pr_HomeDir = (BPTR)hd;
    else if (me && me->pr_Task.tc_Node.ln_Type == NT_PROCESS && me->pr_HomeDir)
        p->pr_HomeDir = DupLock(me->pr_HomeDir);
    if (p->pr_CurrentDir)
        p->pr_Flags |= PRF_FREECURRDIR;
    return p;
}

typedef void (*child_hook_fn)(struct M68KEmuContext *ctx);
static child_hook_fn g_child_hook;

static ULONG M68KEmu_RunTask(struct M68KEmuContext *ctx, ULONG entry, ULONG stacktop, const ULONG regs[15])
{
    (void)entry; (void)stacktop; (void)regs;
    if (g_child_hook)
        g_child_hook(ctx);
    return 0;
}

static void m68k_ts_drop(struct M68KEmuContext *ctx)
{
    for (int i = 0; i < M68KEMU_MAX_TASKS; i++)
        if (ctx->tasks[i].task == g_current_task)
        {
            ctx->tasks[i].task = NULL;
            ctx->tasks[i].running = FALSE;
            return;
        }
}

static ULONG M68KEmu_HeapAlloc(struct M68KEmuContext *ctx, ULONG size, ULONG flags)
{
    ULONG a = (ctx->heap_next + 7u) & ~7u;
    if (a + size > ctx->mem_size) return 0;
    if (flags & MEMF_CLEAR) memset(ctx->mem + a, 0, size);
    ctx->heap_next = a + size;
    return a;
}

static void M68KEmu_HeapFree(struct M68KEmuContext *ctx, ULONG a, ULONG s)
{ (void)ctx; (void)a; (void)s; }

/* Minimal stubs for unused branches of extracted thunk_dos_DoPkt */
#define ACTION_DISK_INFO      25
#define ACTION_INFO           26
#define ACTION_LOCATE_OBJECT   8
#define ACTION_FREE_LOCK      15
#define ACTION_COPY_DIR       19
#define ACTION_PARENT         29
#define ACTION_SAME_LOCK      40
#define ACTION_EXAMINE_OBJECT 23
#define ACTION_EXAMINE_NEXT   24
#define ACTION_IS_FILESYSTEM  1027
#define ACTION_CURRENT_VOLUME  7
#define DOSFALSE               0
#define DOSTRUE               (-1)
#define LOCK_SAME              0
#define ERROR_ACTION_NOT_KNOWN 209

struct InfoData { ULONG pad; };
struct FileInfoBlock { ULONG pad; };
struct DosList { ULONG pad; };
typedef intptr_t SIPTR;
typedef char *STRPTR;

static APTR AllocMem(ULONG s, ULONG f) { (void)f; return calloc(1, s); }
static void FreeMem(APTR p, ULONG s) { (void)s; free(p); }
static LONG Info(BPTR l, struct InfoData *id) { (void)l; (void)id; return 0; }
static SIPTR DoPkt(struct MsgPort *p, LONG a, SIPTR a1, SIPTR a2, SIPTR a3, SIPTR a4, SIPTR a5)
{ (void)p; (void)a; (void)a1; (void)a2; (void)a3; (void)a4; (void)a5; return 0; }
static void infodata_out(struct M68KEmuContext *ctx, ULONG mi, struct InfoData *id) { (void)ctx; (void)mi; (void)id; }
static BPTR Lock(CONST_STRPTR n, LONG m)
{
    (void)m;
    if (g_shared_locks && n && !n[0] && g_current_task && g_current_task->tc_Node.ln_Type == NT_PROCESS)
        return shared_lock_hold(((struct Process *)g_current_task)->pr_CurrentDir);
    return BNULL;
}
static BPTR ParentDir(BPTR l) { (void)l; return BNULL; }
static LONG SameLock(BPTR a, BPTR b) { (void)a; (void)b; return 1; }
static struct FileInfoBlock *fib_native(struct M68KEmuContext *ctx, ULONG mf) { (void)ctx; (void)mf; return NULL; }
static LONG Examine(BPTR l, struct FileInfoBlock *f) { (void)l; (void)f; return 0; }
static LONG ExNext(BPTR l, struct FileInfoBlock *f) { (void)l; (void)f; return 0; }
static void fib_to_m68k(struct M68KEmuContext *ctx, ULONG mf, struct FileInfoBlock *f) { (void)ctx; (void)mf; (void)f; }
static ULONG m68k_doslist_out(struct M68KEmuContext *ctx, struct DosList *dl) { (void)ctx; (void)dl; return 0; }

static BPTR CurrentDir(BPTR lock)
{
    struct Process *pr = (struct Process *)g_current_task;
    BPTR old = pr->pr_CurrentDir;
    pr->pr_CurrentDir = lock;
    return old;
}

static BPTR SetProgramDir(BPTR lock)
{
    struct Process *pr = (struct Process *)g_current_task;
    BPTR old = pr->pr_HomeDir;
    pr->pr_HomeDir = lock;
    return old;
}

/* Open() FileHandles are checked by the filehandle regressions; here a
   stream keeps its table handle */
ULONG m68k_bptr_out(struct M68KEmuContext *ctx, BPTR b);
BPTR m68k_bptr_in(struct M68KEmuContext *ctx, ULONG v);
static ULONG m68k_fh_stream(struct M68KEmuContext *ctx, BPTR native) { return m68k_bptr_out(ctx, native); }
static BPTR m68k_fh_in(struct M68KEmuContext *ctx, ULONG v, const char *what) { (void)what; return m68k_bptr_in(ctx, v); }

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

static UBYTE g_arena[131072];

static void init_ctx(struct M68KEmuContext *ctx, struct Process *initial_proc)
{
    memset(ctx, 0, sizeof(*ctx));
    memset(g_arena, 0, sizeof(g_arena));
    ctx->mem = g_arena;
    ctx->mem_size = sizeof(g_arena);
    ctx->heap_next = 0x1000;
    NewMinList(&ctx->more_tasks);
    ctx->m68k_proc = M68KEmu_HeapAlloc(ctx, M68K_SIZEOF_PROCESS, MEMF_CLEAR);
    shadow_register(ctx, ctx->m68k_proc, &initial_proc->pr_Task, g_task_layout.shadow_type);
}

static ULONG call_currentdir(struct M68KEmuContext *ctx, ULONG arg)
{
    struct FakeCpu cpu;
    memset(&cpu, 0, sizeof(cpu));
    cpu.d[1] = arg;
    return (ULONG)thunk_dos_CurrentDir(ctx, &cpu);
}

static void call_unlock(struct M68KEmuContext *ctx, ULONG arg)
{
    struct FakeCpu cpu;
    memset(&cpu, 0, sizeof(cpu));
    cpu.d[1] = arg;
    thunk_dos_UnLock(ctx, &cpu);
}

static LONG call_dopkt_free_lock(struct M68KEmuContext *ctx, ULONG lock_handle)
{
    struct FakeCpu cpu;
    memset(&cpu, 0, sizeof(cpu));
    cpu.d[2] = ACTION_FREE_LOCK;
    cpu.d[3] = lock_handle;
    return (LONG)thunk_dos_DoPkt(ctx, &cpu);
}

static ULONG call_createproc(struct M68KEmuContext *ctx, ULONG name, LONG pri, ULONG seg, ULONG stack)
{
    struct FakeCpu cpu;
    memset(&cpu, 0, sizeof(cpu));
    cpu.d[1] = name;
    cpu.d[2] = (ULONG)pri;
    cpu.d[3] = seg;
    cpu.d[4] = stack;
    return (ULONG)m68k_dos_CreateProc(ctx, &cpu);
}

static ULONG call_createnewproc(struct M68KEmuContext *ctx, ULONG tags)
{
    struct FakeCpu cpu;
    memset(&cpu, 0, sizeof(cpu));
    cpu.d[1] = tags;
    return (ULONG)m68k_dos_CreateNewProc(ctx, &cpu);
}

static ULONG call_duplock(struct M68KEmuContext *ctx, ULONG lock_handle)
{
    struct FakeCpu cpu;
    memset(&cpu, 0, sizeof(cpu));
    cpu.d[1] = lock_handle;
    return (ULONG)thunk_dos_DupLock(ctx, &cpu);
}

static ULONG call_lock(struct M68KEmuContext *ctx, ULONG name, LONG mode)
{
    struct FakeCpu cpu;
    memset(&cpu, 0, sizeof(cpu));
    cpu.d[1] = name;
    cpu.d[2] = (ULONG)mode;
    return (ULONG)thunk_dos_Lock(ctx, &cpu);
}

static BOOL handle_table_contains(const struct M68KEmuContext *ctx, BPTR b)
{
    for (ULONG i = 0; i < ctx->num_handles; i++)
        if (ctx->handles[i] == b)
            return TRUE;
    return FALSE;
}

static void test_spawned_curdir_and_foreign_isolation(void)
{
    struct M68KEmuContext ctx;
    struct Process launcher, parent, child, child2, foreign, ending_child;
    struct Task plain_task;
    struct FileLock fl_shell, fl_game, fl_dup, fl_other, fl_foreign, fl_end;
    BPTR l_shell, l_game, l_dup, l_other, l_foreign, l_end;
    ULONG mparent, mchild, mchild2, mforeign, mend, mtask;
    ULONG h_game, h_dup, h_other, h_end, old_h;
    BOOL ok;

    memset(&fl_shell, 0, sizeof(fl_shell));     fl_shell.fl_Access = SHARED_LOCK;
    memset(&fl_game, 0, sizeof(fl_game));       fl_game.fl_Access = SHARED_LOCK;
    memset(&fl_dup, 0, sizeof(fl_dup));         fl_dup.fl_Access = SHARED_LOCK;
    memset(&fl_other, 0, sizeof(fl_other));     fl_other.fl_Access = SHARED_LOCK;
    memset(&fl_foreign, 0, sizeof(fl_foreign)); fl_foreign.fl_Access = SHARED_LOCK;
    memset(&fl_end, 0, sizeof(fl_end));         fl_end.fl_Access = SHARED_LOCK;
    l_shell = MKBADDR(&fl_shell);
    l_game = MKBADDR(&fl_game);
    l_dup = MKBADDR(&fl_dup);
    l_other = MKBADDR(&fl_other);
    l_foreign = MKBADDR(&fl_foreign);
    l_end = MKBADDR(&fl_end);

    memset(&launcher, 0, sizeof(launcher));
    launcher.pr_Task.tc_Node.ln_Type = NT_PROCESS;
    launcher.pr_CurrentDir = l_shell;

    memset(&parent, 0, sizeof(parent));
    parent.pr_Task.tc_Node.ln_Type = NT_PROCESS;
    parent.pr_CurrentDir = l_game;
    parent.pr_Flags = PRF_FREECURRDIR;

    memset(&child, 0, sizeof(child));
    child.pr_Task.tc_Node.ln_Type = NT_PROCESS;
    child.pr_CurrentDir = BNULL;

    memset(&foreign, 0, sizeof(foreign));
    foreign.pr_Task.tc_Node.ln_Type = NT_PROCESS;
    foreign.pr_CurrentDir = l_foreign;

    memset(&plain_task, 0, sizeof(plain_task));
    plain_task.tc_Node.ln_Type = NT_TASK;

    init_ctx(&ctx, &launcher);

    /* 0. m68k_ts_main() on the spawned process populates pr_CurrentDir before
          the first 68k instruction using its own lock, not the launcher's. */
    g_current_task = &parent.pr_Task;
    m68k_ts_main(&ctx);
    h_game = m68k_read32(&ctx, ctx.m68k_proc + M68K_PR_CURRENTDIR);
    CHECK(h_game >= M68KEMU_HANDLE_BASE,
          "m68k_ts_main populates ThisTask->pr_CurrentDir before FindTask");
    CHECK(m68k_lock_read(&ctx, h_game, &ok) == l_game && ok,
          "ThisTask->pr_CurrentDir handle maps to process lock, not launcher's");
    CHECK(!handle_table_contains(&ctx, l_shell),
          "launcher's lock is never entered in handle table");
    CHECK(m68k_lock_in(&ctx, h_game, &ok) == BNULL && !ok,
          "ThisTask->pr_CurrentDir handle starts BORROWED (cannot UnLock directly)");

    /* 1. Calling CurrentDir(0) before FindTask(NULL) zeroes pr_CurrentDir and
          promotes the exchanged-out starting lock from BORROWED to OWNED. */
    old_h = call_currentdir(&ctx, 0);
    CHECK(old_h == h_game && parent.pr_CurrentDir == BNULL,
          "CurrentDir(0) before FindTask returns starting h_game");
    CHECK(m68k_read32(&ctx, ctx.m68k_proc + M68K_PR_CURRENTDIR) == 0,
          "CurrentDir(0) before FindTask immediately zeroes ThisTask->pr_CurrentDir");
    CHECK(m68k_lock_in(&ctx, old_h, &ok) == l_game && ok,
          "exchanged-out starting pr_CurrentDir promoted from BORROWED to OWNED");

    /* Restore l_game via CurrentDir(h_game) and verify FindTask(NULL) keeps it. */
    old_h = call_currentdir(&ctx, h_game);
    CHECK(old_h == 0 && parent.pr_CurrentDir == l_game,
          "CurrentDir(h_game) restores l_game");
    CHECK(m68k_read32(&ctx, ctx.m68k_proc + M68K_PR_CURRENTDIR) == h_game,
          "CurrentDir(h_game) restores guest pr_CurrentDir immediately");
    mparent = m68k_process_of(&ctx, &parent.pr_Task);
    CHECK(mparent == ctx.m68k_proc &&
          m68k_read32(&ctx, mparent + M68K_PR_CURRENTDIR) == h_game,
          "FindTask(NULL) preserves populated pr_CurrentDir");

    /* 2. Foreign native process (no task state, not emu_task): pr_CurrentDir
          stays 0 and no borrowed lock handle is created for it. */
    mforeign = m68k_process_of(&ctx, &foreign.pr_Task);
    CHECK(mforeign != 0 && m68k_read32(&ctx, mforeign + M68K_PR_CURRENTDIR) == 0,
          "foreign native process leaves pr_CurrentDir at 0");
    CHECK(!handle_table_contains(&ctx, l_foreign),
          "foreign native process lock is NOT entered as a borrowed handle");

    /* 3. Program child process (has ts): starts at 0, CurrentDir(h_dup) syncs it. */
    h_dup = m68k_lock_out(&ctx, l_dup);
    g_current_task = &child.pr_Task;
    m68k_ts(&ctx);
    mchild = m68k_process_of(&ctx, &child.pr_Task);
    CHECK(m68k_read32(&ctx, mchild + M68K_PR_CURRENTDIR) == 0,
          "child with BNULL pr_CurrentDir starts at 0");
    old_h = call_currentdir(&ctx, h_dup);
    CHECK(old_h == 0 && child.pr_CurrentDir == l_dup, "child CurrentDir(h_dup) succeeded");
    CHECK(m68k_read32(&ctx, mchild + M68K_PR_CURRENTDIR) == h_dup,
          "child guest pr_CurrentDir immediately synced to h_dup");

    /* 4. Parent switches to h_other -> immediate guest update, direct guest
          write preserved, refused CurrentDir leaves field alone, CurrentDir(same)
          and CurrentDir(0) resync immediately. */
    g_current_task = &parent.pr_Task;
    h_other = m68k_lock_out(&ctx, l_other);
    old_h = call_currentdir(&ctx, h_other);
    CHECK(old_h == h_game, "CurrentDir(h_other) returned h_game handle");
    CHECK(m68k_read32(&ctx, mparent + M68K_PR_CURRENTDIR) == h_other,
          "parent guest pr_CurrentDir immediately updated to h_other");

    m68k_write32(&ctx, mparent + M68K_PR_CURRENTDIR, 0x12345678u);
    mparent = m68k_process_of(&ctx, &parent.pr_Task);
    CHECK(m68k_read32(&ctx, mparent + M68K_PR_CURRENTDIR) == 0x12345678u,
          "direct guest write preserved across FindTask while native unchanged");

    g_ioerr = 0;
    call_currentdir(&ctx, 0xDEADBEEFu);
    CHECK(g_ioerr == ERROR_INVALID_LOCK &&
          m68k_read32(&ctx, mparent + M68K_PR_CURRENTDIR) == 0x12345678u,
          "refused CurrentDir does not overwrite pr_CurrentDir");

    old_h = call_currentdir(&ctx, h_other);
    CHECK(old_h == h_other &&
          m68k_read32(&ctx, mparent + M68K_PR_CURRENTDIR) == h_other,
          "CurrentDir(same) resyncs guest pr_CurrentDir over direct write");

    m68k_write32(&ctx, mparent + M68K_PR_CURRENTDIR, 0x12345678u);
    call_currentdir(&ctx, 0);
    CHECK(parent.pr_CurrentDir == BNULL &&
          m68k_read32(&ctx, mparent + M68K_PR_CURRENTDIR) == 0,
          "CurrentDir(0) zeroes guest pr_CurrentDir immediately");

    /* 5. Child with NP_CurrentDir already set (and its own ts) projects the
          shared-lock handle preserving OWNED mark & count; CurrentDir(0)
          bumps handle_owned to 2. */
    memset(&child2, 0, sizeof(child2));
    child2.pr_Task.tc_Node.ln_Type = NT_PROCESS;
    child2.pr_CurrentDir = l_other;
    ULONG idx_other = (h_other - M68KEMU_HANDLE_BASE) / 4;
    CHECK(ctx.handle_lock[idx_other] == M68KEMU_LOCK_OWNED && ctx.handle_owned[idx_other] == 1,
          "h_other starts OWNED with count 1");
    g_current_task = &child2.pr_Task;
    m68k_ts(&ctx);
    mchild2 = m68k_process_of(&ctx, &child2.pr_Task);
    CHECK(m68k_read32(&ctx, mchild2 + M68K_PR_CURRENTDIR) == h_other,
          "program child with NP_CurrentDir sees its directory on first FindTask");
    CHECK(ctx.handle_lock[idx_other] == M68KEMU_LOCK_OWNED && ctx.handle_owned[idx_other] == 1,
          "projecting shared-lock pr_CurrentDir preserves OWNED mark and count");
    old_h = call_currentdir(&ctx, 0);
    CHECK(old_h == h_other && ctx.handle_owned[idx_other] == 2 &&
          m68k_read32(&ctx, mchild2 + M68K_PR_CURRENTDIR) == 0,
          "child CurrentDir(0) on shared lock bumps handle_owned to 2 and clears pr_CurrentDir");

    /* 6. Child ending through m68k_home_done() retires its projected BORROWED
          pr_CurrentDir lock cleanly; and calling m68k_process_of() again while
          native pr_CurrentDir is unchanged returns early before handle lookup
          (so it does NOT re-enter the retired lock into the handle table). */
    memset(&ending_child, 0, sizeof(ending_child));
    ending_child.pr_Task.tc_Node.ln_Type = NT_PROCESS;
    ending_child.pr_CurrentDir = l_end;
    ending_child.pr_Flags = PRF_FREECURRDIR;
    g_current_task = &ending_child.pr_Task;
    m68k_ts(&ctx);
    mend = m68k_process_of(&ctx, &ending_child.pr_Task);
    h_end = m68k_read32(&ctx, mend + M68K_PR_CURRENTDIR);
    CHECK(h_end >= M68KEMU_HANDLE_BASE && m68k_lock_read(&ctx, h_end, &ok) == l_end && ok,
          "ending child projects starting pr_CurrentDir as BORROWED handle");
    m68k_home_done(&ctx, BNULL);
    CHECK(!handle_table_contains(&ctx, l_end) && m68k_lock_read(&ctx, h_end, &ok) == BNULL && !ok,
          "m68k_home_done retires ending child's projected BORROWED pr_CurrentDir");
    /* Early-return before handle lookup: native pr_CurrentDir is still l_end */
    m68k_process_of(&ctx, &ending_child.pr_Task);
    CHECK(!handle_table_contains(&ctx, l_end),
          "m68k_process_curdir returns early on unchanged native BPTR before handle lookup");

    /* 7. Plain NT_TASK ignored cleanly */
    mtask = m68k_process_of(&ctx, &plain_task);
    CHECK(mtask != 0 && m68k_read32(&ctx, mtask + M68K_PR_CURRENTDIR) == 0,
          "plain NT_TASK leaves pr_CurrentDir 0");

    free(ctx.handles);
}

static void test_caller_process_path(void)
{
    struct M68KEmuContext ctx;
    struct Process caller;
    struct FileLock fl_cur, fl_home, fl_new;
    BPTR l_cur, l_home, l_new;
    ULONG h_cur, h_new, old_h;
    BOOL ok;

    memset(&fl_cur, 0, sizeof(fl_cur));   fl_cur.fl_Access = SHARED_LOCK;
    memset(&fl_home, 0, sizeof(fl_home)); fl_home.fl_Access = SHARED_LOCK;
    memset(&fl_new, 0, sizeof(fl_new));   fl_new.fl_Access = SHARED_LOCK;
    l_cur = MKBADDR(&fl_cur);
    l_home = MKBADDR(&fl_home);
    l_new = MKBADDR(&fl_new);

    memset(&caller, 0, sizeof(caller));
    caller.pr_Task.tc_Node.ln_Type = NT_PROCESS;
    caller.pr_CurrentDir = l_cur;
    caller.pr_HomeDir = l_home;

    /* Run in the caller's own process (stackSize == 0): shadow_init_execbase
       registered ctx.m68k_proc on caller, then m68k_home_caller_set() and
       m68k_ts_main() run on that same process. */
    init_ctx(&ctx, &caller);
    g_current_task = &caller.pr_Task;
    m68k_home_caller_set(&ctx, l_home);
    m68k_ts_main(&ctx);

    h_cur = m68k_read32(&ctx, ctx.m68k_proc + M68K_PR_CURRENTDIR);
    CHECK(h_cur >= M68KEMU_HANDLE_BASE && m68k_lock_read(&ctx, h_cur, &ok) == l_cur && ok,
          "caller's-process path projects caller's pr_CurrentDir on m68k_ts_main");
    CHECK(m68k_lock_in(&ctx, h_cur, &ok) == BNULL && !ok,
          "caller's starting pr_CurrentDir starts BORROWED");

    /* 1. Program switches directory: caller's lock MUST stay BORROWED so the
          program cannot UnLock the caller's current directory. */
    h_new = m68k_lock_out(&ctx, l_new);
    old_h = call_currentdir(&ctx, h_new);
    CHECK(old_h == h_cur && caller.pr_CurrentDir == l_new &&
          m68k_read32(&ctx, ctx.m68k_proc + M68K_PR_CURRENTDIR) == h_new,
          "caller's-process CurrentDir(h_new) syncs guest pr_CurrentDir");
    CHECK(m68k_lock_in(&ctx, old_h, &ok) == BNULL && !ok,
          "caller's-process exchanged-out pr_CurrentDir stays BORROWED (cannot UnLock)");
    tracked_locks_reset();
    BPTR l_c_real = tracked_lock_alloc();
    BPTR l_n_real = tracked_lock_alloc();
    caller.pr_CurrentDir = l_c_real;
    m68k_home_caller_set(&ctx, l_home);
    ULONG h_c_real = m68k_lock_borrowed(&ctx, l_c_real);
    ULONG h_n_real = m68k_lock_out(&ctx, l_n_real);
    old_h = call_currentdir(&ctx, h_n_real);
    CHECK(old_h == h_c_real && caller.pr_CurrentDir == l_n_real,
          "caller's-process CurrentDir(h_n_real) returns borrowed h_c_real");
    call_unlock(&ctx, old_h);
    CHECK(g_lock_holders[tracked_lock_idx(l_c_real)] == 1 && !g_double_unlock,
          "caller's-process refuses UnLock of caller's starting pr_CurrentDir");
    /* Program unlocks its own lock and exits WITHOUT restoring caller's dir */
    call_unlock(&ctx, h_n_real);
    CHECK(g_lock_holders[tracked_lock_idx(l_n_real)] == 0 && caller.pr_CurrentDir == BNULL,
          "caller's-process UnLock of installed lock detaches pr_CurrentDir");
    m68k_lock_current_unchanged(&ctx, l_home);
    ctx.tasks[0].task = NULL;   /* the main task's state went with its last run */
    m68k_home_caller_done(&ctx, l_home);
    CHECK(caller.pr_CurrentDir == l_c_real && g_lock_holders[tracked_lock_idx(l_c_real)] == 1,
          "m68k_home_caller_done restores caller's valid starting pr_CurrentDir");
    CHECK(!handle_table_contains(&ctx, l_home) && ctx.home_kept == BNULL,
          "m68k_home_caller_done retires borrowed homeDir and clears home_kept");
    ctx.tasks[0].task = &caller.pr_Task;   /* the program runs again in the same process */

    /* When the program leaves its own owned directory installed at exit in
       the caller's process, m68k_home_caller_done restores the caller's dir and
       frees the program's owned lock once (no leak). A borrowed lock left
       installed is NOT freed. */
    caller.pr_CurrentDir = l_c_real;
    BPTR l_own_left = tracked_lock_alloc();
    ULONG h_own_left = m68k_lock_out(&ctx, l_own_left);
    m68k_home_caller_set(&ctx, BNULL);
    call_currentdir(&ctx, h_own_left);
    CHECK(caller.pr_CurrentDir == l_own_left, "caller's-process switched to l_own_left");
    m68k_home_caller_done(&ctx, BNULL);
    CHECK(caller.pr_CurrentDir == l_c_real &&
          g_lock_holders[tracked_lock_idx(l_c_real)] == 1 &&
          g_lock_holders[tracked_lock_idx(l_own_left)] == 0 &&
          g_lock_unlocks[tracked_lock_idx(l_own_left)] == 1,
          "m68k_home_caller_done restores caller dir and frees program's owned lock once");

    /* Also verify caller starting at BNULL is restored to BNULL and program lock freed */
    caller.pr_CurrentDir = BNULL;
    BPTR l_tmp = tracked_lock_alloc();
    ULONG h_tmp = m68k_lock_out(&ctx, l_tmp);
    m68k_home_caller_set(&ctx, BNULL);
    call_currentdir(&ctx, h_tmp);
    CHECK(caller.pr_CurrentDir == l_tmp, "caller's-process switched from BNULL to l_tmp");
    m68k_home_caller_done(&ctx, BNULL);
    CHECK(caller.pr_CurrentDir == BNULL &&
          g_lock_holders[tracked_lock_idx(l_tmp)] == 0 &&
          g_lock_unlocks[tracked_lock_idx(l_tmp)] == 1,
          "m68k_home_caller_done restores BNULL and frees program's owned lock once");

    /* Borrowed lock left installed in caller's process is NOT freed on restore */
    BPTR l_bor = tracked_lock_alloc();
    ULONG h_bor = m68k_lock_borrowed(&ctx, l_bor);
    caller.pr_CurrentDir = l_c_real;
    m68k_home_caller_set(&ctx, BNULL);
    call_currentdir(&ctx, h_bor);
    m68k_home_caller_done(&ctx, BNULL);
    CHECK(caller.pr_CurrentDir == l_c_real &&
          g_lock_holders[tracked_lock_idx(l_bor)] == 1 &&
          g_lock_unlocks[tracked_lock_idx(l_bor)] == 0,
          "m68k_home_caller_done restores caller dir without freeing borrowed lock");
    UnLock(l_bor);
    UnLock(l_c_real);
    CHECK(!g_double_unlock, "caller's-process path has zero double UnLocks");

    free(ctx.handles);
}

/* Detached CreateProc child sequence:
   Parent reads ThisTask->pr_CurrentDir, DupLock()s it -> h_copy, spawns child
   via CreateProc(). Child calls CurrentDir(h_copy), then at exit calls
   UnLock(h_copy) without calling CurrentDir(0). Native DosEntry runs. */
static ULONG g_cp_copy_handle;
static BPTR  g_cp_copy_lock;
static ULONG g_cp_child_old;
static ULONG g_cp_child_pre_curdir;
static ULONG g_cp_child_mid_curdir;
static ULONG g_cp_child_post_curdir;
static BPTR  g_cp_child_post_native;

static void detached_child_body(struct M68KEmuContext *ctx)
{
    struct Process *me = (struct Process *)g_current_task;
    ULONG mchild = m68k_process_of(ctx, &me->pr_Task);

    g_cp_child_pre_curdir = m68k_read32(ctx, mchild + M68K_PR_CURRENTDIR);
    g_cp_child_old = call_currentdir(ctx, g_cp_copy_handle);
    g_cp_child_mid_curdir = m68k_read32(ctx, mchild + M68K_PR_CURRENTDIR);
    call_unlock(ctx, g_cp_copy_handle);
    g_cp_child_post_curdir = m68k_read32(ctx, mchild + M68K_PR_CURRENTDIR);
    g_cp_child_post_native = me->pr_CurrentDir;
}

static void test_createproc_and_unlock_installed(void)
{
    struct M68KEmuContext ctx;
    struct Process parent;
    BPTR l_parent, l_home, l_copy;
    ULONG h_parent, seg_addr, name_addr, port;
    struct Process *child;

    tracked_locks_reset();
    g_spawned_count = 0;

    l_parent = tracked_lock_alloc();
    l_home = tracked_lock_alloc();
    memset(&parent, 0, sizeof(parent));
    parent.pr_Task.tc_Node.ln_Type = NT_PROCESS;
    parent.pr_CurrentDir = l_parent;
    parent.pr_HomeDir = l_home;
    parent.pr_Flags = PRF_FREECURRDIR;

    init_ctx(&ctx, &parent);
    ctx.m68k_sysbase = 0x400;
    g_current_task = &parent.pr_Task;
    m68k_ts_main(&ctx);

    /* Parent reads ThisTask->pr_CurrentDir and DupLock()s it */
    h_parent = m68k_read32(&ctx, ctx.m68k_proc + M68K_PR_CURRENTDIR);
    CHECK(h_parent >= M68KEMU_HANDLE_BASE && m68k_bptr_in(&ctx, h_parent) == l_parent,
          "parent reads ThisTask->pr_CurrentDir");
    l_copy = DupLock(m68k_bptr_in(&ctx, h_parent));
    g_cp_copy_lock = l_copy;
    g_cp_copy_handle = m68k_lock_out(&ctx, l_copy);

    /* Guest segment & name for CreateProc("Worker", 0, seg, 4096) */
    name_addr = 0x2000;
    memcpy(ctx.mem + name_addr, "Worker", 7);
    seg_addr = 0x2100;
    m68k_write32(&ctx, seg_addr, 0);
    m68k_write32(&ctx, seg_addr + 4, 0x4E754E75u);

    port = call_createproc(&ctx, name_addr, 0, seg_addr >> 2, 4096);
    CHECK(port != 0 && g_spawned_count == 1, "CreateProc created child process");
    child = &g_spawned_pool[0];

    /* Native rom/dos/createproc.c passes NP_CurrentDir=0, NP_HomeDir=0,
       NP_Input=0, NP_Output=0, NP_CloseInput=FALSE, NP_CloseOutput=FALSE. */
    CHECK(g_last_cnp.curdir_given && g_last_cnp.curdir == 0,
          "CreateProc passes NP_CurrentDir=0 like native rom/dos/createproc.c");
    CHECK(g_last_cnp.homedir_given && g_last_cnp.homedir == 0,
          "CreateProc passes NP_HomeDir=0 like native rom/dos/createproc.c");
    CHECK(g_last_cnp.input_given && g_last_cnp.input == 0 &&
          g_last_cnp.output_given && g_last_cnp.output == 0 &&
          g_last_cnp.closein_given && g_last_cnp.closein == 0 &&
          g_last_cnp.closeout_given && g_last_cnp.closeout == 0,
          "CreateProc passes NP_Input/Output=0 and NP_CloseInput/Output=FALSE");
    CHECK(child->pr_CurrentDir == BNULL && (child->pr_Flags & PRF_FREECURRDIR) == 0,
          "CreateProc child starts with pr_CurrentDir=0 and PRF_FREECURRDIR=0");

    /* Run child: CurrentDir(h_copy), UnLock(h_copy), exit -> DosEntry */
    g_current_task = &child->pr_Task;
    g_child_hook = detached_child_body;
    child_entry();
    dos_entry_end(child);
    g_child_hook = NULL;
    g_current_task = &parent.pr_Task;

    CHECK(g_cp_child_pre_curdir == 0,
          "CreateProc child guest pr_CurrentDir starts 0");
    CHECK(g_cp_child_old == 0,
          "CreateProc child CurrentDir(h_copy) returns 0 (no leaked duplicate)");
    CHECK(g_cp_child_mid_curdir == g_cp_copy_handle,
          "CreateProc child guest pr_CurrentDir synced to h_copy");
    CHECK(g_cp_child_post_native == BNULL && g_cp_child_post_curdir == 0,
          "UnLock(h_copy) detaches native and guest pr_CurrentDir before freeing");
    CHECK(!g_double_unlock &&
          g_lock_holders[tracked_lock_idx(l_copy)] == 0 &&
          g_lock_unlocks[tracked_lock_idx(l_copy)] == 1,
          "CreateProc child exit ends with exactly 1 UnLock of l_copy and zero double UnLock");
    CHECK(g_lock_holders[tracked_lock_idx(l_parent)] == 1 &&
          g_lock_holders[tracked_lock_idx(l_home)] == 1,
          "Parent's starting locks untouched by CreateProc child");

    /* Parent exits cleanly */
    m68k_home_done(&ctx, BNULL);
    dos_entry_end(&parent);
    CHECK(!g_double_unlock &&
          g_lock_holders[tracked_lock_idx(l_parent)] == 0 &&
          g_lock_holders[tracked_lock_idx(l_home)] == 0,
          "Parent exit frees its locks cleanly with zero leaks or double UnLocks");

    free(ctx.handles);
}

/* CreateNewProc child (with PRF_FREECURRDIR=1):
   1. Child sees ThisTask->pr_CurrentDir BEFORE calling FindTask(NULL).
   2. Child calls CurrentDir(h_own) then UnLock(h_own) without restoring ->
      NO double-UnLock at DosEntry.
   3. Cross-task unlock & shared-lock double exit -> NO double-UnLock.
   4. Borrowed / unmarked lock left in pr_CurrentDir at exit -> detached so
      DosEntry never frees Workbench / pr_HomeDir / DosList locks.
   5. Other direction: CurrentDir(h_new) without freeing old, and CD handoff. */
static ULONG g_cnp_seen_curdir_before_findtask;
static ULONG g_cnp_child_mproc;
static ULONG g_cnp_own_handle;
static ULONG g_cnp_returned_old;

static void cnp_child_body(struct M68KEmuContext *ctx)
{
    /* Read guest pr_CurrentDir directly WITHOUT calling m68k_process_of/FindTask */
    g_cnp_seen_curdir_before_findtask = m68k_read32(ctx, g_cnp_child_mproc + M68K_PR_CURRENTDIR);
    /* Switch to h_own, then UnLock(h_own) directly without CurrentDir(0) */
    g_cnp_returned_old = call_currentdir(ctx, g_cnp_own_handle);
    call_unlock(ctx, g_cnp_own_handle);
}

static void test_createnewproc_and_teardown_guarantees(void)
{
    struct M68KEmuContext ctx;
    struct Process parent, task_a, task_b;
    BPTR l_parent, l_own, l_inherited, l_cross, l_twice, l_wb, l_unmarked, l_dir_a, l_dir_b, l_keep_old, l_keep_new, l_cd_old, l_cd_new;
    ULONG h_own, h_cross, h_twice, h_wb, h_unmarked, h_keep_new, h_cd_new, old_h;
    ULONG tags_addr, entry_addr;
    struct Process *child;
    int idx;

    tracked_locks_reset();
    g_spawned_count = 0;

    l_parent = tracked_lock_alloc();
    memset(&parent, 0, sizeof(parent));
    parent.pr_Task.tc_Node.ln_Type = NT_PROCESS;
    parent.pr_CurrentDir = l_parent;
    parent.pr_Flags = PRF_FREECURRDIR;

    init_ctx(&ctx, &parent);
    ctx.m68k_sysbase = 0x400;
    g_current_task = &parent.pr_Task;
    m68k_ts_main(&ctx);

    /* 1. CreateNewProc child inheriting parent's curdir (PRF_FREECURRDIR=1) */
    l_own = tracked_lock_alloc();
    h_own = m68k_lock_out(&ctx, l_own);
    g_cnp_own_handle = h_own;

    entry_addr = 0x2200;
    m68k_write32(&ctx, entry_addr, 0x4E754E75u);
    tags_addr = 0x2300;
    m68k_write32(&ctx, tags_addr + 0, (ULONG)NP_Entry);
    m68k_write32(&ctx, tags_addr + 4, entry_addr);
    m68k_write32(&ctx, tags_addr + 8, (ULONG)TAG_DONE);
    m68k_write32(&ctx, tags_addr + 12, 0);

    g_cnp_child_mproc = call_createnewproc(&ctx, tags_addr);
    CHECK(g_cnp_child_mproc != 0 && g_spawned_count == 1, "CreateNewProc created child");
    child = &g_spawned_pool[0];
    l_inherited = child->pr_CurrentDir;
    CHECK(l_inherited != BNULL && (child->pr_Flags & PRF_FREECURRDIR) != 0,
          "CreateNewProc child inherited parent curdir with PRF_FREECURRDIR");

    g_current_task = &child->pr_Task;
    g_child_hook = cnp_child_body;
    child_entry();
    dos_entry_end(child);
    g_child_hook = NULL;
    g_current_task = &parent.pr_Task;

    CHECK(g_cnp_seen_curdir_before_findtask >= M68KEMU_HANDLE_BASE &&
          m68k_bptr_in(&ctx, g_cnp_seen_curdir_before_findtask) == l_inherited,
          "CreateNewProc child guest pr_CurrentDir populated before first instruction / FindTask");
    CHECK(!g_double_unlock &&
          g_lock_holders[tracked_lock_idx(l_own)] == 0 &&
          g_lock_unlocks[tracked_lock_idx(l_own)] == 1,
          "CreateNewProc child UnLock of installed curdir causes zero double UnLock at DosEntry");
    /* Old inherited lock returned by CurrentDir(h_own) is OWNED and unlockable */
    call_unlock(&ctx, g_cnp_returned_old);
    CHECK(g_lock_holders[tracked_lock_idx(l_inherited)] == 0 &&
          g_lock_unlocks[tracked_lock_idx(l_inherited)] == 1,
          "CreateNewProc child's exchanged-out inherited lock unlocks cleanly once");

    /* 2. Cross-task unlock: task_a installs h_cross, task_b unlocks it, task_a exits */
    l_cross = tracked_lock_alloc();
    h_cross = m68k_lock_out(&ctx, l_cross);
    l_dir_a = tracked_lock_alloc();
    memset(&task_a, 0, sizeof(task_a));
    task_a.pr_Task.tc_Node.ln_Type = NT_PROCESS;
    task_a.pr_CurrentDir = l_dir_a;
    task_a.pr_Flags = PRF_FREECURRDIR;

    g_current_task = &task_a.pr_Task;
    m68k_ts(&ctx);
    old_h = call_currentdir(&ctx, h_cross);
    CHECK(task_a.pr_CurrentDir == l_cross, "task_a installed l_cross");

    g_current_task = &parent.pr_Task;
    call_unlock(&ctx, h_cross);
    CHECK(g_lock_holders[tracked_lock_idx(l_cross)] == 0, "parent unlocked l_cross");

    g_current_task = &task_a.pr_Task;
    m68k_home_done(&ctx, BNULL);
    CHECK(task_a.pr_CurrentDir == BNULL,
          "m68k_home_done detaches pr_CurrentDir when another task already unlocked it");
    dos_entry_end(&task_a);
    m68k_ts_drop(&ctx);
    CHECK(!g_double_unlock && g_lock_unlocks[tracked_lock_idx(l_cross)] == 1,
          "cross-task unlock + DosEntry has zero double UnLock");
    g_current_task = &parent.pr_Task;
    call_unlock(&ctx, old_h);
    CHECK(g_lock_holders[tracked_lock_idx(l_dir_a)] == 0, "task_a old dir freed cleanly");

    /* 3. Two PRF_FREECURRDIR tasks both install the same lock (1 hold) and both exit */
    l_twice = tracked_lock_alloc();
    h_twice = m68k_lock_out(&ctx, l_twice);
    l_dir_a = tracked_lock_alloc();
    l_dir_b = tracked_lock_alloc();
    memset(&task_a, 0, sizeof(task_a));
    task_a.pr_Task.tc_Node.ln_Type = NT_PROCESS;
    task_a.pr_CurrentDir = l_dir_a;
    task_a.pr_Flags = PRF_FREECURRDIR;
    memset(&task_b, 0, sizeof(task_b));
    task_b.pr_Task.tc_Node.ln_Type = NT_PROCESS;
    task_b.pr_CurrentDir = l_dir_b;
    task_b.pr_Flags = PRF_FREECURRDIR;

    g_current_task = &task_a.pr_Task;
    m68k_ts(&ctx);
    ULONG old_a = call_currentdir(&ctx, h_twice);
    g_current_task = &task_b.pr_Task;
    m68k_ts(&ctx);
    ULONG old_b = call_currentdir(&ctx, h_twice);

    g_current_task = &task_a.pr_Task;
    m68k_home_done(&ctx, BNULL);
    dos_entry_end(&task_a);
    m68k_ts_drop(&ctx);
    CHECK(g_lock_holders[tracked_lock_idx(l_twice)] == 0 && !g_double_unlock,
          "first exiting task frees the single hold of l_twice");

    g_current_task = &task_b.pr_Task;
    m68k_home_done(&ctx, BNULL);
    CHECK(task_b.pr_CurrentDir == BNULL,
          "second exiting task detaches already-consumed l_twice");
    dos_entry_end(&task_b);
    m68k_ts_drop(&ctx);
    CHECK(!g_double_unlock && g_lock_unlocks[tracked_lock_idx(l_twice)] == 1,
          "two tasks sharing one owned curdir hold cause zero double UnLock");
    g_current_task = &parent.pr_Task;
    call_unlock(&ctx, old_a);
    call_unlock(&ctx, old_b);

    /* 4. Borrowed lock (e.g. WBArg wa_Lock) and unmarked DosList lock left in
          pr_CurrentDir at exit with PRF_FREECURRDIR=1 must be detached, never freed. */
    l_wb = tracked_lock_alloc();
    h_wb = m68k_lock_borrowed(&ctx, l_wb);
    l_dir_a = tracked_lock_alloc();
    memset(&task_a, 0, sizeof(task_a));
    task_a.pr_Task.tc_Node.ln_Type = NT_PROCESS;
    task_a.pr_CurrentDir = l_dir_a;
    task_a.pr_Flags = PRF_FREECURRDIR;
    g_current_task = &task_a.pr_Task;
    m68k_ts(&ctx);
    old_h = call_currentdir(&ctx, h_wb);
    m68k_home_done(&ctx, BNULL);
    CHECK(task_a.pr_CurrentDir == BNULL,
          "m68k_home_done detaches borrowed lock left in pr_CurrentDir");
    dos_entry_end(&task_a);
    m68k_ts_drop(&ctx);
    idx = tracked_lock_idx(l_wb);
    CHECK(g_lock_holders[idx] == 1 && g_lock_unlocks[idx] == 0 &&
          m68k_bptr_in(&ctx, h_wb) == l_wb,
          "borrowed lock stays live and valid for its real owner after process exit");
    UnLock(l_wb);
    m68k_lock_native_freed(&ctx, l_wb);
    g_current_task = &parent.pr_Task;
    call_unlock(&ctx, old_h);

    l_unmarked = tracked_lock_alloc();
    h_unmarked = m68k_bptr_out(&ctx, l_unmarked);
    l_dir_b = tracked_lock_alloc();
    memset(&task_b, 0, sizeof(task_b));
    task_b.pr_Task.tc_Node.ln_Type = NT_PROCESS;
    task_b.pr_CurrentDir = l_dir_b;
    task_b.pr_Flags = PRF_FREECURRDIR;
    g_current_task = &task_b.pr_Task;
    m68k_ts(&ctx);
    old_h = call_currentdir(&ctx, h_unmarked);
    m68k_home_done(&ctx, BNULL);
    CHECK(task_b.pr_CurrentDir == BNULL,
          "m68k_home_done detaches unmarked lock left in pr_CurrentDir");
    dos_entry_end(&task_b);
    m68k_ts_drop(&ctx);
    idx = tracked_lock_idx(l_unmarked);
    CHECK(g_lock_holders[idx] == 1 && g_lock_unlocks[idx] == 0,
          "unmarked lock not freed by DosEntry on exit");
    UnLock(l_unmarked);
    g_current_task = &parent.pr_Task;
    call_unlock(&ctx, old_h);

    /* 5. Other direction:
          (a) program changes dir and never frees old lock -> DosEntry frees new
              lock once; old lock stays owned (matches native).
          (b) CD-style handoff: old = CurrentDir(new); UnLock(old); exit ->
              both freed once, zero leak, zero double UnLock. */
    l_keep_old = tracked_lock_alloc();
    l_keep_new = tracked_lock_alloc();
    h_keep_new = m68k_lock_out(&ctx, l_keep_new);
    memset(&task_a, 0, sizeof(task_a));
    task_a.pr_Task.tc_Node.ln_Type = NT_PROCESS;
    task_a.pr_CurrentDir = l_keep_old;
    task_a.pr_Flags = PRF_FREECURRDIR;
    g_current_task = &task_a.pr_Task;
    m68k_ts(&ctx);
    old_h = call_currentdir(&ctx, h_keep_new);
    m68k_home_done(&ctx, BNULL);
    dos_entry_end(&task_a);
    m68k_ts_drop(&ctx);
    CHECK(g_lock_holders[tracked_lock_idx(l_keep_new)] == 0 &&
          m68k_bptr_in(&ctx, h_keep_new) == BNULL &&
          g_lock_holders[tracked_lock_idx(l_keep_old)] == 1,
          "changing dir without freeing old frees new once at exit and leaves old owned");
    g_current_task = &parent.pr_Task;
    call_unlock(&ctx, old_h);

    l_cd_old = tracked_lock_alloc();
    l_cd_new = tracked_lock_alloc();
    h_cd_new = m68k_lock_out(&ctx, l_cd_new);
    memset(&task_b, 0, sizeof(task_b));
    task_b.pr_Task.tc_Node.ln_Type = NT_PROCESS;
    task_b.pr_CurrentDir = l_cd_old;
    task_b.pr_Flags = PRF_FREECURRDIR;
    g_current_task = &task_b.pr_Task;
    m68k_ts(&ctx);
    old_h = call_currentdir(&ctx, h_cd_new);
    call_unlock(&ctx, old_h);
    m68k_home_done(&ctx, BNULL);
    dos_entry_end(&task_b);
    m68k_ts_drop(&ctx);
    CHECK(g_lock_holders[tracked_lock_idx(l_cd_old)] == 0 &&
          g_lock_holders[tracked_lock_idx(l_cd_new)] == 0 &&
          m68k_bptr_in(&ctx, h_cd_new) == BNULL,
          "CD-style UnLock(CurrentDir(new)) + exit frees both locks once");

    /* Clean up parent */
    g_current_task = &parent.pr_Task;
    m68k_home_done(&ctx, BNULL);
    dos_entry_end(&parent);
    CHECK(!g_double_unlock, "all teardown guarantee checks have zero double UnLocks");
    for (int i = 0; i < g_num_tracked_locks; i++)
        CHECK(g_lock_holders[i] == 0, "every tracked lock balanced to 0 holders");

    free(ctx.handles);
}

static void test_createnewproc_and_detach_guards(void)
{
    struct M68KEmuContext ctx;
    struct Process parent, task_a, foreign;
    BPTR l_parent, l_home, l_owned, l_unmarked, l_shared, l_other, l_dir_a, l_pkt, l_foreign_own;
    ULONG h_parent, h_home, h_owned, h_unmarked, h_shared, h_other, h_pkt, h_foreign_own;
    ULONG tags_addr, entry_addr, mproc, old_h;
    struct Process *child;
    BOOL ok;

    tracked_locks_reset();
    g_spawned_count = 0;

    l_parent = tracked_lock_alloc();
    l_home = tracked_lock_alloc();
    memset(&parent, 0, sizeof(parent));
    parent.pr_Task.tc_Node.ln_Type = NT_PROCESS;
    parent.pr_CurrentDir = l_parent;
    parent.pr_HomeDir = l_home;
    parent.pr_Flags = PRF_FREECURRDIR;

    init_ctx(&ctx, &parent);
    ctx.m68k_sysbase = 0x400;
    g_current_task = &parent.pr_Task;
    m68k_ts_main(&ctx);

    entry_addr = 0x2200;
    m68k_write32(&ctx, entry_addr, 0x4E754E75u);

    /* Passing parent's own borrowed pr_CurrentDir and pr_HomeDir without
       DupLock() must DupLock() each for the child, leave parent slots borrowed,
       and end with every lock freed exactly once. */
    h_parent = m68k_read32(&ctx, ctx.m68k_proc + M68K_PR_CURRENTDIR);
    h_home = m68k_lock_borrowed(&ctx, l_home);
    tags_addr = 0x2400;
    m68k_write32(&ctx, tags_addr + 0,  (ULONG)NP_Entry);      m68k_write32(&ctx, tags_addr + 4,  entry_addr);
    m68k_write32(&ctx, tags_addr + 8,  (ULONG)NP_CurrentDir); m68k_write32(&ctx, tags_addr + 12, h_parent);
    m68k_write32(&ctx, tags_addr + 16, (ULONG)NP_HomeDir);    m68k_write32(&ctx, tags_addr + 20, h_home);
    m68k_write32(&ctx, tags_addr + 24, (ULONG)TAG_DONE);      m68k_write32(&ctx, tags_addr + 28, 0);

    mproc = call_createnewproc(&ctx, tags_addr);
    CHECK(mproc != 0 && g_spawned_count == 1, "CreateNewProc with borrowed pr_CurrentDir/pr_HomeDir succeeded");
    child = &g_spawned_pool[0];
    CHECK(child->pr_CurrentDir != BNULL && child->pr_CurrentDir != l_parent,
          "borrowed NP_CurrentDir was DupLock()ed into a distinct lock for the child");
    CHECK(child->pr_HomeDir != BNULL && child->pr_HomeDir != l_home,
          "borrowed NP_HomeDir was DupLock()ed into a distinct lock for the child");
    CHECK(m68k_lock_read(&ctx, h_parent, &ok) == l_parent && ok &&
          m68k_lock_read(&ctx, h_home, &ok) == l_home && ok,
          "parent's borrowed slots stayed intact");
    /* Child exits: frees its own dup copies once */
    g_current_task = &child->pr_Task;
    child_entry();
    dos_entry_end(child);
    g_current_task = &parent.pr_Task;
    CHECK(g_lock_holders[tracked_lock_idx(child->pr_CurrentDir)] == 0 &&
          g_lock_unlocks[tracked_lock_idx(child->pr_CurrentDir)] == 1 &&
          g_lock_holders[tracked_lock_idx(child->pr_HomeDir)] == 0 &&
          g_lock_unlocks[tracked_lock_idx(child->pr_HomeDir)] == 1 &&
          g_lock_holders[tracked_lock_idx(l_parent)] == 1 &&
          g_lock_holders[tracked_lock_idx(l_home)] == 1,
          "child teardown freed only its copies; parent locks still alive");

    /* Unmarked live FileLock handle is DupLock()ed; owned handle transfers directly */
    l_unmarked = tracked_lock_alloc();
    h_unmarked = m68k_bptr_out(&ctx, l_unmarked);
    l_owned = tracked_lock_alloc();
    h_owned = m68k_lock_out(&ctx, l_owned);
    m68k_write32(&ctx, tags_addr + 0,  (ULONG)NP_Entry);      m68k_write32(&ctx, tags_addr + 4,  entry_addr);
    m68k_write32(&ctx, tags_addr + 8,  (ULONG)NP_CurrentDir); m68k_write32(&ctx, tags_addr + 12, h_unmarked);
    m68k_write32(&ctx, tags_addr + 16, (ULONG)NP_HomeDir);    m68k_write32(&ctx, tags_addr + 20, h_owned);
    m68k_write32(&ctx, tags_addr + 24, (ULONG)TAG_DONE);      m68k_write32(&ctx, tags_addr + 28, 0);
    mproc = call_createnewproc(&ctx, tags_addr);
    CHECK(mproc != 0 && g_spawned_count == 2, "CreateNewProc with unmarked/owned locks succeeded");
    child = &g_spawned_pool[1];
    CHECK(child->pr_CurrentDir != BNULL && child->pr_CurrentDir != l_unmarked &&
          m68k_bptr_in(&ctx, h_unmarked) == l_unmarked,
          "unmarked NP_CurrentDir DupLock()ed and slot left alone");
    CHECK(child->pr_HomeDir == l_owned && m68k_bptr_in(&ctx, h_owned) == BNULL,
          "owned NP_HomeDir passed directly and owned slot consumed");
    g_current_task = &child->pr_Task;
    child_entry();
    dos_entry_end(child);
    g_current_task = &parent.pr_Task;
    UnLock(l_unmarked);

    /* Non-handle values are refused, logged, and never passed to native as BPTRs */
    unsigned logs_before = g_log_count;
    ctx.lock_read_refused_said = FALSE;
    m68k_write32(&ctx, tags_addr + 0,  (ULONG)NP_Entry);      m68k_write32(&ctx, tags_addr + 4,  entry_addr);
    m68k_write32(&ctx, tags_addr + 8,  (ULONG)NP_CurrentDir); m68k_write32(&ctx, tags_addr + 12, 0x00123456u);
    m68k_write32(&ctx, tags_addr + 16, (ULONG)NP_HomeDir);    m68k_write32(&ctx, tags_addr + 20, 0x00000400u);
    m68k_write32(&ctx, tags_addr + 24, (ULONG)TAG_DONE);      m68k_write32(&ctx, tags_addr + 28, 0);
    mproc = call_createnewproc(&ctx, tags_addr);
    CHECK(mproc != 0 && g_last_cnp.curdir_given && g_last_cnp.curdir == 0 &&
          g_last_cnp.homedir_given && g_last_cnp.homedir == 0 &&
          g_log_count > logs_before,
          "non-handle values refused, logged, and never passed to native as BPTRs");
    child = &g_spawned_pool[2];
    g_current_task = &child->pr_Task;
    child_entry();
    dos_entry_end(child);
    g_current_task = &parent.pr_Task;

    /* Failed DupLock() on borrowed lock logs and gives the child no directory */
    logs_before = g_log_count;
    g_fail_next_duplock = TRUE;
    m68k_write32(&ctx, tags_addr + 0,  (ULONG)NP_Entry);      m68k_write32(&ctx, tags_addr + 4,  entry_addr);
    m68k_write32(&ctx, tags_addr + 8,  (ULONG)NP_CurrentDir); m68k_write32(&ctx, tags_addr + 12, h_parent);
    m68k_write32(&ctx, tags_addr + 16, (ULONG)TAG_DONE);      m68k_write32(&ctx, tags_addr + 20, 0);
    mproc = call_createnewproc(&ctx, tags_addr);
    CHECK(mproc != 0 && g_last_cnp.curdir_given && g_last_cnp.curdir == 0 &&
          g_log_count > logs_before,
          "failed DupLock logs and gives the child no directory");
    child = &g_spawned_pool[3];
    g_current_task = &child->pr_Task;
    child_entry();
    dos_entry_end(child);
    g_current_task = &parent.pr_Task;

    /* All four CreateNewProc failure paths unlock DupLock() copies with zero leak */
    /* (1) 68k CreateNewProc failure */
    int before_locks = g_num_tracked_locks;
    g_fail_next_cnp = TRUE;
    m68k_write32(&ctx, tags_addr + 0,  (ULONG)NP_Entry);      m68k_write32(&ctx, tags_addr + 4,  entry_addr);
    m68k_write32(&ctx, tags_addr + 8,  (ULONG)NP_CurrentDir); m68k_write32(&ctx, tags_addr + 12, h_parent);
    m68k_write32(&ctx, tags_addr + 16, (ULONG)NP_HomeDir);    m68k_write32(&ctx, tags_addr + 20, h_home);
    m68k_write32(&ctx, tags_addr + 24, (ULONG)TAG_DONE);      m68k_write32(&ctx, tags_addr + 28, 0);
    mproc = call_createnewproc(&ctx, tags_addr);
    CHECK(mproc == 0 && g_num_tracked_locks == before_locks + 2 &&
          g_lock_holders[before_locks] == 0 && g_lock_holders[before_locks + 1] == 0,
          "failed 68k CreateNewProc unlocks DupLock() copies with zero leak");

    /* (2) Missing 68k entry failure */
    before_locks = g_num_tracked_locks;
    m68k_write32(&ctx, tags_addr + 0,  (ULONG)NP_CurrentDir); m68k_write32(&ctx, tags_addr + 4,  h_parent);
    m68k_write32(&ctx, tags_addr + 8,  (ULONG)NP_HomeDir);    m68k_write32(&ctx, tags_addr + 12, h_home);
    m68k_write32(&ctx, tags_addr + 16, (ULONG)TAG_DONE);      m68k_write32(&ctx, tags_addr + 20, 0);
    mproc = call_createnewproc(&ctx, tags_addr);
    CHECK(mproc == 0 && g_num_tracked_locks == before_locks + 2 &&
          g_lock_holders[before_locks] == 0 && g_lock_holders[before_locks + 1] == 0,
          "missing 68k entry failure unlocks DupLock() copies with zero leak");

    /* (3) Native seglist with native_procs table full */
    ULONG h_native_seg = m68k_bptr_out(&ctx, (BPTR)0x1234);
    for (int k = 0; k < 8; k++)
        ctx.native_procs[k] = &parent;
    before_locks = g_num_tracked_locks;
    m68k_write32(&ctx, tags_addr + 0,  (ULONG)NP_Seglist);    m68k_write32(&ctx, tags_addr + 4,  h_native_seg);
    m68k_write32(&ctx, tags_addr + 8,  (ULONG)NP_CurrentDir); m68k_write32(&ctx, tags_addr + 12, h_parent);
    m68k_write32(&ctx, tags_addr + 16, (ULONG)NP_HomeDir);    m68k_write32(&ctx, tags_addr + 20, h_home);
    m68k_write32(&ctx, tags_addr + 24, (ULONG)TAG_DONE);      m68k_write32(&ctx, tags_addr + 28, 0);
    mproc = call_createnewproc(&ctx, tags_addr);
    for (int k = 0; k < 8; k++)
        ctx.native_procs[k] = NULL;
    CHECK(mproc == 0 && g_num_tracked_locks == before_locks + 2 &&
          g_lock_holders[before_locks] == 0 && g_lock_holders[before_locks + 1] == 0,
          "full native_procs table failure unlocks DupLock() copies with zero leak");

    /* (4) Native seglist where native CreateNewProc fails */
    before_locks = g_num_tracked_locks;
    g_fail_next_cnp = TRUE;
    m68k_write32(&ctx, tags_addr + 0,  (ULONG)NP_Seglist);    m68k_write32(&ctx, tags_addr + 4,  h_native_seg);
    m68k_write32(&ctx, tags_addr + 8,  (ULONG)NP_CurrentDir); m68k_write32(&ctx, tags_addr + 12, h_parent);
    m68k_write32(&ctx, tags_addr + 16, (ULONG)NP_HomeDir);    m68k_write32(&ctx, tags_addr + 20, h_home);
    m68k_write32(&ctx, tags_addr + 24, (ULONG)TAG_DONE);      m68k_write32(&ctx, tags_addr + 28, 0);
    mproc = call_createnewproc(&ctx, tags_addr);
    CHECK(mproc == 0 && g_num_tracked_locks == before_locks + 2 &&
          g_lock_holders[before_locks] == 0 && g_lock_holders[before_locks + 1] == 0,
          "failed native seglist CreateNewProc unlocks DupLock() copies with zero leak");

    /* When task_a's installed lock had its slot freed by another task,
       CurrentDir(h_other) must hand back a BORROWED handle so UnLock(CurrentDir(x))
       cannot double-free it. */
    l_shared = tracked_lock_alloc();
    h_shared = m68k_lock_out(&ctx, l_shared);
    l_other = tracked_lock_alloc();
    h_other = m68k_lock_out(&ctx, l_other);
    l_dir_a = tracked_lock_alloc();
    memset(&task_a, 0, sizeof(task_a));
    task_a.pr_Task.tc_Node.ln_Type = NT_PROCESS;
    task_a.pr_CurrentDir = l_dir_a;
    task_a.pr_Flags = PRF_FREECURRDIR;
    g_current_task = &task_a.pr_Task;
    m68k_ts(&ctx);
    old_h = call_currentdir(&ctx, h_shared);
    /* Another task frees h_shared (slot is gone) */
    g_current_task = &parent.pr_Task;
    call_unlock(&ctx, h_shared);
    CHECK(g_lock_holders[tracked_lock_idx(l_shared)] == 0 &&
          !handle_table_contains(&ctx, l_shared),
          "parent freed l_shared and removed its slot");
    /* task_a swaps away from l_shared and tries to UnLock the returned handle */
    g_current_task = &task_a.pr_Task;
    ULONG stale_old = call_currentdir(&ctx, h_other);
    CHECK(stale_old >= M68KEMU_HANDLE_BASE && m68k_lock_in(&ctx, stale_old, &ok) == BNULL && !ok,
          "CurrentDir returns BORROWED handle when installed lock's slot is gone");
    call_unlock(&ctx, stale_old);
    CHECK(!g_double_unlock && g_lock_unlocks[tracked_lock_idx(l_shared)] == 1,
          "UnLock(CurrentDir(h_other)) refused and causes zero double UnLock");
    m68k_home_done(&ctx, BNULL);
    dos_entry_end(&task_a);
    m68k_ts_drop(&ctx);
    g_current_task = &parent.pr_Task;
    call_unlock(&ctx, old_h);

    /* DoPkt(ACTION_FREE_LOCK) on installed pr_CurrentDir detaches via
       m68k_curdir_before_free() before UnLock(). */
    l_pkt = tracked_lock_alloc();
    h_pkt = m68k_lock_out(&ctx, l_pkt);
    memset(&task_a, 0, sizeof(task_a));
    task_a.pr_Task.tc_Node.ln_Type = NT_PROCESS;
    task_a.pr_CurrentDir = BNULL;
    task_a.pr_Flags = PRF_FREECURRDIR;
    g_current_task = &task_a.pr_Task;
    m68k_ts(&ctx);
    mproc = m68k_process_of(&ctx, &task_a.pr_Task);
    call_currentdir(&ctx, h_pkt);
    CHECK(task_a.pr_CurrentDir == l_pkt && m68k_read32(&ctx, mproc + M68K_PR_CURRENTDIR) == h_pkt,
          "task_a installed l_pkt before ACTION_FREE_LOCK");
    CHECK(call_dopkt_free_lock(&ctx, h_pkt) == DOSTRUE,
          "DoPkt(ACTION_FREE_LOCK) succeeded");
    CHECK(task_a.pr_CurrentDir == BNULL && m68k_read32(&ctx, mproc + M68K_PR_CURRENTDIR) == 0,
          "ACTION_FREE_LOCK detached native and guest pr_CurrentDir");
    m68k_home_done(&ctx, BNULL);
    dos_entry_end(&task_a);
    m68k_ts_drop(&ctx);
    CHECK(!g_double_unlock && g_lock_holders[tracked_lock_idx(l_pkt)] == 0 &&
          g_lock_unlocks[tracked_lock_idx(l_pkt)] == 1,
          "ACTION_FREE_LOCK + DosEntry freed l_pkt exactly once");

    /* Foreign task calling UnLock on an owned lock must NOT allocate a task state */
    l_foreign_own = tracked_lock_alloc();
    h_foreign_own = m68k_lock_out(&ctx, l_foreign_own);
    memset(&foreign, 0, sizeof(foreign));
    foreign.pr_Task.tc_Node.ln_Type = NT_PROCESS;
    foreign.pr_CurrentDir = l_foreign_own;
    g_current_task = &foreign.pr_Task;
    CHECK(m68k_ts_find(&ctx, &foreign.pr_Task) == NULL, "foreign starts with no task state");
    call_unlock(&ctx, h_foreign_own);
    CHECK(m68k_ts_find(&ctx, &foreign.pr_Task) == NULL,
          "UnLock from foreign task does NOT create a task state");
    CHECK(g_lock_holders[tracked_lock_idx(l_foreign_own)] == 0, "foreign UnLock freed l_foreign_own");

    /* Parent teardown: parent's locks freed once */
    g_current_task = &parent.pr_Task;
    m68k_home_done(&ctx, BNULL);
    dos_entry_end(&parent);
    CHECK(!g_double_unlock, "zero double UnLocks across CreateNewProc and detach guards");
    for (int i = 0; i < g_num_tracked_locks; i++)
        CHECK(g_lock_holders[i] == 0, "every tracked lock balanced to 0 holders");

    free(ctx.handles);
}

/* A handler that returns one lock structure for all shared locks on an
   object (RAM:): DupLock() and Lock("") of the current directory give the
   program the very lock its process uses. The handle projected for
   pr_CurrentDir, and the one GetProgramDir() gave for pr_HomeDir, must stay
   valid while native DOS uses that lock, whatever path frees the program's
   own holds on it, in this process or in another of the program. */
static ULONG g_shared_parent_cur;

static void shared_child_body(struct M68KEmuContext *ctx)
{
    /* the child takes the parent's current directory as its own and frees
       the one it was started with: its pr_CurrentDir is now a lock the
       program put in, freed at its end with its last hold */
    ULONG d = call_duplock(ctx, g_shared_parent_cur);
    ULONG old_h = call_currentdir(ctx, d);

    call_unlock(ctx, old_h);
}

static BOOL projected_cur_valid(struct M68KEmuContext *ctx, ULONG h, BPTR l)
{
    BOOL ok;

    return m68k_read32(ctx, ctx->m68k_proc + M68K_PR_CURRENTDIR) == h &&
           m68k_lock_read(ctx, h, &ok) == l && ok;
}

/* The parent process of the program in a shared-lock handler: its current
   directory projected as *h, its program directory as GetProgramDir()
   gives it in *hh (when hh is not NULL) */
static void shared_start(struct M68KEmuContext *ctx, struct Process *parent, ULONG *h, ULONG *hh)
{
    tracked_locks_reset();
    g_spawned_count = 0;
    memset(parent, 0, sizeof(*parent));
    parent->pr_Task.tc_Node.ln_Type = NT_PROCESS;
    parent->pr_CurrentDir = tracked_lock_alloc();
    parent->pr_HomeDir = tracked_lock_alloc();
    parent->pr_Flags = PRF_FREECURRDIR;
    init_ctx(ctx, parent);
    ctx->m68k_sysbase = 0x400;
    g_current_task = &parent->pr_Task;
    m68k_ts_main(ctx);
    *h = m68k_read32(ctx, ctx->m68k_proc + M68K_PR_CURRENTDIR);
    if (hh)
        *hh = m68k_lock_borrowed(ctx, parent->pr_HomeDir);
    g_shared_locks = TRUE;
}

/* The process ends: its own handles go, DosEntry frees each lock once */
static void shared_end(struct M68KEmuContext *ctx, struct Process *parent)
{
    BPTR l_cur = parent->pr_CurrentDir, l_home = parent->pr_HomeDir;

    g_shared_locks = FALSE;
    ctx->tasks[0].task = NULL;   /* the emulator's process ends after its state went */
    m68k_home_done(ctx, BNULL);
    CHECK(!handle_table_contains(ctx, l_cur) && !handle_table_contains(ctx, l_home),
          "the ending process's directories leave the handle table");
    dos_entry_end(parent);
    CHECK(!g_double_unlock, "zero double UnLocks with shared lock structures");
    for (int i = 0; i < g_num_tracked_locks; i++)
        CHECK(g_lock_holders[i] == 0, "every shared lock balanced to 0 holders");
    free(ctx->handles);
}

static ULONG shared_spawn(struct M68KEmuContext *ctx, ULONG tags_addr, ULONG cur, ULONG home)
{
    ULONG entry_addr = 0x2200, a = tags_addr;

    m68k_write32(ctx, entry_addr, 0x4E754E75u);
    m68k_write32(ctx, a, (ULONG)NP_Entry);          m68k_write32(ctx, a + 4, entry_addr); a += 8;
    if (cur)  { m68k_write32(ctx, a, (ULONG)NP_CurrentDir); m68k_write32(ctx, a + 4, cur);  a += 8; }
    if (home) { m68k_write32(ctx, a, (ULONG)NP_HomeDir);    m68k_write32(ctx, a + 4, home); a += 8; }
    m68k_write32(ctx, a, (ULONG)TAG_DONE);          m68k_write32(ctx, a + 4, 0);
    return call_createnewproc(ctx, tags_addr);
}

static void shared_child_run(struct Process *parent, struct Process *child)
{
    g_current_task = &child->pr_Task;
    child_entry();
    dos_entry_end(child);
    g_current_task = &parent->pr_Task;
}

/* l = DupLock(pr_CurrentDir) returns the same lock, so the same handle;
   UnLock(l) leaves the projected handle valid and borrowed, and its slot
   is not handed out for another lock */
static void test_shared_duplock_unlock(void)
{
    struct M68KEmuContext ctx;
    struct Process parent;
    ULONG h, d, h_new;
    BOOL ok;

    shared_start(&ctx, &parent, &h, NULL);
    d = call_duplock(&ctx, h);
    CHECK(d == h, "shared DupLock(pr_CurrentDir) returns the projected handle");
    call_unlock(&ctx, d);
    CHECK(projected_cur_valid(&ctx, h, parent.pr_CurrentDir),
          "after UnLock(DupLock(pr_CurrentDir)) the projected pr_CurrentDir is still the process's lock");
    CHECK(m68k_lock_in(&ctx, h, &ok) == BNULL && !ok,
          "after UnLock(DupLock(pr_CurrentDir)) the projected handle is borrowed again");
    h_new = m68k_lock_out(&ctx, tracked_lock_alloc());
    CHECK(h_new != h, "a new lock does not take the slot of the projected pr_CurrentDir");
    call_unlock(&ctx, h_new);
    d = call_duplock(&ctx, h);
    CHECK(d == h, "DupLock(pr_CurrentDir) still acts on the process's lock");
    call_unlock(&ctx, d);
    shared_end(&ctx, &parent);
}

/* Lock("", SHARED_LOCK) and UnLock() do the same */
static void test_shared_lock_empty_name(void)
{
    struct M68KEmuContext ctx;
    struct Process parent;
    ULONG h, d;

    shared_start(&ctx, &parent, &h, NULL);
    d = call_lock(&ctx, 0x2100, SHARED_LOCK);   /* an empty name: the arena is cleared */
    CHECK(d == h, "shared Lock(\"\") returns the projected handle");
    call_unlock(&ctx, d);
    CHECK(projected_cur_valid(&ctx, h, parent.pr_CurrentDir),
          "after UnLock(Lock(\"\")) the projected pr_CurrentDir is still the process's lock");
    shared_end(&ctx, &parent);
}

/* Holds the program owns on the current directory's lock: each UnLock()
   frees one native hold, none frees the process's own */
static void test_shared_hold_counts(void)
{
    struct M68KEmuContext ctx;
    struct Process parent;
    ULONG h, d, d2, old_h;
    BPTR l_cur;
    BOOL ok;

    shared_start(&ctx, &parent, &h, NULL);
    l_cur = parent.pr_CurrentDir;
    d = call_duplock(&ctx, h);
    d2 = call_duplock(&ctx, h);
    call_unlock(&ctx, d);
    CHECK(m68k_lock_in(&ctx, h, &ok) == l_cur && ok,
          "with two holds of the program, one UnLock() leaves the other owned");
    call_unlock(&ctx, d2);
    CHECK(projected_cur_valid(&ctx, h, l_cur) &&
          g_lock_holders[tracked_lock_idx(l_cur)] == 1,
          "the last UnLock() of the program's holds leaves the process's hold and handle");
    d = call_duplock(&ctx, h);
    old_h = call_currentdir(&ctx, d);   /* puts in the lock already in */
    CHECK(old_h == h && parent.pr_CurrentDir == l_cur, "CurrentDir() of the same lock changes nothing");
    call_unlock(&ctx, old_h);
    CHECK(projected_cur_valid(&ctx, h, l_cur) &&
          g_lock_holders[tracked_lock_idx(l_cur)] == 1,
          "UnLock(CurrentDir(DupLock(pr_CurrentDir))) leaves the process's hold and handle");
    shared_end(&ctx, &parent);
}

/* The handle GetProgramDir() gave stays valid after
   UnLock(DupLock(GetProgramDir())) */
static void test_shared_program_dir(void)
{
    struct M68KEmuContext ctx;
    struct Process parent;
    ULONG h, hh, d;
    BOOL ok;

    shared_start(&ctx, &parent, &h, &hh);
    d = call_duplock(&ctx, hh);
    CHECK(d == hh, "shared DupLock(GetProgramDir()) returns the program directory handle");
    call_unlock(&ctx, d);
    CHECK(m68k_lock_read(&ctx, hh, &ok) == parent.pr_HomeDir && ok,
          "after UnLock(DupLock(GetProgramDir())) its handle is still the program directory");
    shared_end(&ctx, &parent);
}

/* CreateNewProc() without NP_CurrentDir and NP_HomeDir: the child gets
   the parent's structures; its end leaves the parent's handles */
static void test_shared_child_inherits(void)
{
    struct M68KEmuContext ctx;
    struct Process parent;
    struct Process *child;
    ULONG h, hh, mproc;
    BOOL ok;

    shared_start(&ctx, &parent, &h, &hh);
    mproc = shared_spawn(&ctx, 0x2300, 0, 0);
    child = &g_spawned_pool[g_spawned_count - 1];
    CHECK(mproc != 0 && child->pr_CurrentDir == parent.pr_CurrentDir && child->pr_HomeDir == parent.pr_HomeDir,
          "a shared-lock child starts with the parent's lock structures");
    shared_child_run(&parent, child);
    CHECK(projected_cur_valid(&ctx, h, parent.pr_CurrentDir),
          "a child's end leaves the parent's projected pr_CurrentDir valid");
    CHECK(m68k_lock_read(&ctx, hh, &ok) == parent.pr_HomeDir && ok,
          "a child's end leaves the parent's program directory handle valid");
    shared_end(&ctx, &parent);
}

/* NP_CurrentDir and NP_HomeDir given as DupLock() of the parent's: the
   child takes the program's holds, the parent's handles stay */
static void test_shared_child_takes_duplock(void)
{
    struct M68KEmuContext ctx;
    struct Process parent;
    struct Process *child;
    ULONG h, hh, mproc;
    BOOL ok;

    shared_start(&ctx, &parent, &h, &hh);
    mproc = shared_spawn(&ctx, 0x2400, call_duplock(&ctx, h), call_duplock(&ctx, hh));
    child = &g_spawned_pool[g_spawned_count - 1];
    CHECK(mproc != 0 && child->pr_CurrentDir == parent.pr_CurrentDir && child->pr_HomeDir == parent.pr_HomeDir,
          "the child got the program's holds of the parent's structures");
    CHECK(projected_cur_valid(&ctx, h, parent.pr_CurrentDir),
          "CreateNewProc() taking DupLock(pr_CurrentDir) leaves the parent's projected pr_CurrentDir valid");
    CHECK(m68k_lock_read(&ctx, hh, &ok) == parent.pr_HomeDir && ok,
          "CreateNewProc() taking DupLock(GetProgramDir()) leaves the program directory handle valid");
    shared_child_run(&parent, child);
    CHECK(projected_cur_valid(&ctx, h, parent.pr_CurrentDir),
          "that child's end leaves the parent's projected pr_CurrentDir valid");
    shared_end(&ctx, &parent);
}

/* A child puts in the parent's current directory with CurrentDir() and
   ends holding it: its last hold goes at its end, the parent's handle
   stays */
static void test_shared_child_puts_parent_dir(void)
{
    struct M68KEmuContext ctx;
    struct Process parent;
    struct Process *child;
    ULONG h, mproc;
    BPTR l_x;

    shared_start(&ctx, &parent, &h, NULL);
    l_x = tracked_lock_alloc();
    mproc = shared_spawn(&ctx, 0x2500, m68k_lock_out(&ctx, l_x), 0);
    child = &g_spawned_pool[g_spawned_count - 1];
    CHECK(mproc != 0 && child->pr_CurrentDir == l_x, "the child starts in its own directory");
    g_shared_parent_cur = h;
    g_child_hook = shared_child_body;
    shared_child_run(&parent, child);
    g_child_hook = NULL;
    CHECK(child->pr_CurrentDir == parent.pr_CurrentDir, "the child put in the parent's current directory");
    CHECK(projected_cur_valid(&ctx, h, parent.pr_CurrentDir),
          "a child ending in the parent's current directory leaves the parent's projected pr_CurrentDir valid");
    shared_end(&ctx, &parent);
}

/* Workbench takes back an argument lock that is the same structure */
static void test_shared_retired_argument(void)
{
    struct M68KEmuContext ctx;
    struct Process parent;
    ULONG h;

    shared_start(&ctx, &parent, &h, NULL);
    m68k_lock_retire(&ctx, parent.pr_CurrentDir);
    CHECK(projected_cur_valid(&ctx, h, parent.pr_CurrentDir),
          "a retired lock of the same structure leaves the projected pr_CurrentDir valid");
    shared_end(&ctx, &parent);
}

/* The program runs in the caller's process, whose current directory is
   the shared structure: after the program puts that lock back in with
   CurrentDir(DupLock()) and native DOS takes the program's hold (as
   OpenFromLock() does), the caller's hold keeps it and the projected
   handle stays valid */
static void test_shared_caller_dir(void)
{
    struct M68KEmuContext ctx;
    struct Process caller;
    BPTR l_cur, l_x;
    ULONG h, lx, d, old_h;

    tracked_locks_reset();
    l_cur = tracked_lock_alloc();
    l_x = tracked_lock_alloc();
    memset(&caller, 0, sizeof(caller));
    caller.pr_Task.tc_Node.ln_Type = NT_PROCESS;
    caller.pr_CurrentDir = l_cur;
    init_ctx(&ctx, &caller);
    g_current_task = &caller.pr_Task;
    m68k_home_caller_set(&ctx, BNULL);
    m68k_ts_main(&ctx);
    h = m68k_read32(&ctx, ctx.m68k_proc + M68K_PR_CURRENTDIR);
    g_shared_locks = TRUE;

    lx = m68k_lock_out(&ctx, l_x);
    old_h = call_currentdir(&ctx, lx);
    CHECK(old_h == h, "the caller's directory comes back borrowed");
    d = call_duplock(&ctx, h);
    old_h = call_currentdir(&ctx, d);
    CHECK(old_h == lx && caller.pr_CurrentDir == l_cur, "the program put the caller's directory back in");
    m68k_bptr_drop_native(&ctx, l_cur);   /* native DOS takes the program's hold */
    CHECK(projected_cur_valid(&ctx, h, l_cur),
          "the caller's directory taken from the program leaves the projected pr_CurrentDir valid");
    call_unlock(&ctx, lx);
    m68k_home_caller_done(&ctx, BNULL);
    UnLock(l_cur);   /* what took the program's hold frees it */
    g_shared_locks = FALSE;
    CHECK(caller.pr_CurrentDir == l_cur && !g_double_unlock &&
          g_lock_holders[tracked_lock_idx(l_cur)] == 1 && g_lock_holders[tracked_lock_idx(l_x)] == 0,
          "the caller keeps its directory and its one hold");
    free(ctx.handles);
}

/* A native task that only ran a 68k callback of the program has a task
   state too, never dropped. It is not a process of the program: its
   directories are not read, alive or gone */
static void test_shared_foreign_task_state(void)
{
    struct M68KEmuContext ctx;
    struct Process parent, foreign;
    struct Process *gone;
    ULONG h, v;
    BPTR l_f, l_g;

    shared_start(&ctx, &parent, &h, NULL);
    l_f = tracked_lock_alloc();
    memset(&foreign, 0, sizeof(foreign));
    foreign.pr_Task.tc_Node.ln_Type = NT_PROCESS;
    foreign.pr_CurrentDir = l_f;
    ctx.tasks[5].task = &foreign.pr_Task;   /* as m68k_ts() gives it a state */
    v = m68k_lock_out(&ctx, shared_lock_hold(l_f));
    call_unlock(&ctx, v);
    CHECK(!handle_table_contains(&ctx, l_f),
          "a lock that is only a foreign task's current directory leaves the handle table");

    l_g = tracked_lock_alloc();
    gone = malloc(sizeof(*gone));
    memset(gone, 0, sizeof(*gone));
    gone->pr_Task.tc_Node.ln_Type = NT_PROCESS;
    gone->pr_CurrentDir = l_g;
    ctx.tasks[6].task = &gone->pr_Task;
    free(gone);   /* the task ended: its state stays, its Process is gone */
    v = m68k_lock_out(&ctx, shared_lock_hold(l_g));
    call_unlock(&ctx, v);
    CHECK(!handle_table_contains(&ctx, l_g),
          "a released lock leaves the handle table without reading an ended task's Process");
    ctx.tasks[5].task = NULL;
    ctx.tasks[6].task = NULL;
    UnLock(l_f);
    UnLock(l_g);
    shared_end(&ctx, &parent);
}

/* On any handler: the program puts a lock in with CurrentDir() and native
   DOS takes the program's hold on it (AssignLock(), OpenFromLock(),
   NP_CurrentDir): the lock lives on and is still pr_CurrentDir, so its
   handle stays, borrowed, and DosEntry does not free it at the end */
static void test_installed_lock_taken_by_native(void)
{
    struct M68KEmuContext ctx;
    struct Process parent;
    ULONG h, hl, old_h, h_new, back;
    BPTR l;
    BOOL ok;

    shared_start(&ctx, &parent, &h, NULL);
    g_shared_locks = FALSE;
    l = tracked_lock_alloc();
    hl = m68k_lock_out(&ctx, l);
    old_h = call_currentdir(&ctx, hl);
    CHECK(old_h == h && parent.pr_CurrentDir == l, "CurrentDir() put the program's lock in");
    m68k_bptr_drop_native(&ctx, l);   /* as AssignLock("X", l) does */
    CHECK(projected_cur_valid(&ctx, hl, l),
          "a put-in lock native DOS took keeps the projected pr_CurrentDir valid");
    CHECK(m68k_lock_in(&ctx, hl, &ok) == BNULL && !ok, "that handle is borrowed: the program holds it no more");
    h_new = m68k_lock_out(&ctx, tracked_lock_alloc());
    CHECK(h_new != hl, "a new lock does not take the slot of the put-in lock native DOS took");
    call_unlock(&ctx, h_new);
    back = call_currentdir(&ctx, old_h);
    CHECK(back == hl && parent.pr_CurrentDir != l, "CurrentDir() back gives the borrowed handle");
    UnLock(l);   /* the assign goes */
    CHECK(g_lock_holders[tracked_lock_idx(l)] == 0, "the lock native DOS took is freed once, by its new owner");
    shared_end(&ctx, &parent);
}

/* A Workbench argument lock in a shared-lock handler: DupLock() and
   UnLock() of it give the handle back to Workbench, still valid */
static void test_shared_workbench_argument(void)
{
    struct M68KEmuContext ctx;
    struct Process parent;
    struct WBArg arg;
    struct WBStartup wbs;
    ULONG h, hw, d, old_h, back;
    BPTR w, s_dir;
    BOOL ok;

    shared_start(&ctx, &parent, &h, NULL);
    s_dir = parent.pr_CurrentDir;
    w = tracked_lock_alloc();
    arg.wa_Lock = w;
    arg.wa_Name = NULL;
    memset(&wbs, 0, sizeof(wbs));
    wbs.sm_NumArgs = 1;
    wbs.sm_ArgList = &arg;
    ctx.wb_startup = (struct Message *)&wbs;
    ctx.wb_m68k = 0x700;
    hw = m68k_lock_borrowed(&ctx, w);   /* as m68k_wbstartup_in() gives it */
    d = call_duplock(&ctx, hw);
    CHECK(d == hw, "shared DupLock(wa_Lock) returns the argument's handle");
    call_unlock(&ctx, d);
    CHECK(m68k_lock_read(&ctx, hw, &ok) == w && ok && m68k_lock_in(&ctx, hw, &ok) == BNULL && !ok,
          "after UnLock(DupLock(wa_Lock)) the argument's handle is Workbench's again, still valid");
    old_h = call_currentdir(&ctx, hw);
    CHECK(old_h == h && parent.pr_CurrentDir == w, "CurrentDir(wa_Lock) after UnLock(DupLock(wa_Lock)) is accepted");
    back = call_currentdir(&ctx, old_h);
    CHECK(back == hw && parent.pr_CurrentDir == s_dir, "CurrentDir() back gives the argument's handle");
    ctx.wb_m68k = 0;   /* the message goes back: its locks are retired */
    m68k_lock_retire(&ctx, w);
    ctx.wb_startup = NULL;
    CHECK(!handle_table_contains(&ctx, w), "a retired argument lock leaves the handle table");
    UnLock(w);   /* Workbench frees its lock */
    shared_end(&ctx, &parent);
}

/* A lock lent by native DOS for its own use (a DevProc lock): after
   DupLock() and UnLock() it is borrowed again, and goes when native DOS
   frees it */
static void test_shared_lent_lock_ends_with_lender(void)
{
    struct M68KEmuContext ctx;
    struct Process parent;
    ULONG h, hd, d;
    BPTR dl;
    BOOL ok;

    shared_start(&ctx, &parent, &h, NULL);
    dl = tracked_lock_alloc();
    hd = m68k_lock_borrowed(&ctx, dl);
    d = call_duplock(&ctx, hd);
    call_unlock(&ctx, d);
    CHECK(d == hd && m68k_lock_read(&ctx, hd, &ok) == dl && ok,
          "after UnLock(DupLock()) of a lent lock its handle is still the lender's lock");
    d = call_duplock(&ctx, hd);
    m68k_lock_native_freed(&ctx, dl);   /* the lender frees its hold: the program's stays */
    CHECK(m68k_lock_in(&ctx, hd, &ok) == dl && ok, "the program's hold outlives the lender's");
    UnLock(dl);
    call_unlock(&ctx, d);
    CHECK(!handle_table_contains(&ctx, dl), "the last hold after the lender's goes with the slot");
    shared_end(&ctx, &parent);
}

/* The program gives up its starting current directory, which is also
   the Workbench argument's lock (RAM:): UnLock() of the exchanged-out
   lock leaves the argument's handle */
static void test_shared_start_dir_is_argument(void)
{
    struct M68KEmuContext ctx;
    struct Process parent;
    struct WBArg arg;
    struct WBStartup wbs;
    ULONG h, hx, old_h;
    BPTR s_dir;
    BOOL ok;

    shared_start(&ctx, &parent, &h, NULL);
    s_dir = parent.pr_CurrentDir;
    arg.wa_Lock = shared_lock_hold(s_dir);   /* Workbench's own hold */
    arg.wa_Name = NULL;
    memset(&wbs, 0, sizeof(wbs));
    wbs.sm_NumArgs = 1;
    wbs.sm_ArgList = &arg;
    ctx.wb_startup = (struct Message *)&wbs;
    ctx.wb_m68k = 0x700;
    CHECK(m68k_lock_borrowed(&ctx, s_dir) == h, "the argument's handle is the starting directory's");
    hx = m68k_lock_out(&ctx, tracked_lock_alloc());
    old_h = call_currentdir(&ctx, hx);
    CHECK(old_h == h && m68k_lock_in(&ctx, old_h, &ok) == s_dir && ok, "the starting directory is the program's now");
    call_unlock(&ctx, old_h);
    CHECK(m68k_lock_read(&ctx, h, &ok) == s_dir && ok,
          "UnLock() of the exchanged-out starting directory leaves the Workbench argument's handle");
    ctx.wb_m68k = 0;
    m68k_lock_retire(&ctx, s_dir);
    ctx.wb_startup = NULL;
    UnLock(s_dir);   /* Workbench frees its hold */
    shared_end(&ctx, &parent);
}

/* The parent ends while a child that started in its directories runs:
   the child's projected pr_CurrentDir stays valid; the child's end frees
   the rest */
static struct Process *g_shared_parent;
static ULONG g_shared_child_h;
static BOOL g_shared_child_ok;

static void shared_parent_ends_body(struct M68KEmuContext *ctx)
{
    struct Task *child = g_current_task;
    BOOL ok;

    g_current_task = &g_shared_parent->pr_Task;
    ctx->tasks[0].task = NULL;   /* the emulator's process ends after its state went */
    m68k_home_done(ctx, BNULL);
    dos_entry_end(g_shared_parent);
    g_current_task = child;
    g_shared_child_ok = m68k_lock_read(ctx, g_shared_child_h, &ok) == ((struct Process *)child)->pr_CurrentDir && ok;
}

static void test_shared_parent_ends_first(void)
{
    struct M68KEmuContext ctx;
    struct Process parent;
    struct Process *child;
    ULONG h, mproc;
    BPTR l_cur, l_home;

    shared_start(&ctx, &parent, &h, NULL);
    l_cur = parent.pr_CurrentDir;
    l_home = parent.pr_HomeDir;
    mproc = shared_spawn(&ctx, 0x2300, 0, 0);
    child = &g_spawned_pool[g_spawned_count - 1];
    CHECK(mproc != 0 && child->pr_CurrentDir == l_cur, "the child starts in the parent's directory");
    g_shared_parent = &parent;
    g_shared_child_h = h;
    g_shared_child_ok = FALSE;
    g_child_hook = shared_parent_ends_body;
    g_current_task = &child->pr_Task;
    child_entry();
    g_child_hook = NULL;
    g_shared_parent = NULL;   /* parent is this function's */
    dos_entry_end(child);
    CHECK(g_shared_child_ok, "the parent's end leaves the running child's projected pr_CurrentDir valid");
    CHECK(!handle_table_contains(&ctx, l_cur) && !handle_table_contains(&ctx, l_home),
          "the child's end then takes the directories out of the handle table");
    CHECK(!g_double_unlock && g_lock_holders[tracked_lock_idx(l_cur)] == 0 &&
          g_lock_holders[tracked_lock_idx(l_home)] == 0, "each directory is freed once by each process");
    g_shared_locks = FALSE;
    g_current_task = &parent.pr_Task;
    free(ctx.handles);
}

/* A process of the program whose task state is past tasks[], behind a
   foreign one: its current directory is in use */
static void test_shared_process_in_more_tasks(void)
{
    struct M68KEmuContext ctx;
    struct Process parent, other, child2;
    struct M68KTaskState ts_other, ts_child2;
    ULONG h, hx, old_h;
    BPTR s_dir;
    BOOL ok;

    shared_start(&ctx, &parent, &h, NULL);
    s_dir = parent.pr_CurrentDir;
    memset(&other, 0, sizeof(other));
    other.pr_Task.tc_Node.ln_Type = NT_PROCESS;
    memset(&child2, 0, sizeof(child2));
    child2.pr_Task.tc_Node.ln_Type = NT_PROCESS;
    child2.pr_CurrentDir = shared_lock_hold(s_dir);
    memset(&ts_other, 0, sizeof(ts_other));
    ts_other.task = &other.pr_Task;
    memset(&ts_child2, 0, sizeof(ts_child2));
    ts_child2.task = &child2.pr_Task;
    ts_child2.process = TRUE;
    AddTailMin(&ctx.more_tasks, &ts_other.node);
    AddTailMin(&ctx.more_tasks, &ts_child2.node);
    hx = m68k_lock_out(&ctx, tracked_lock_alloc());
    old_h = call_currentdir(&ctx, hx);
    call_unlock(&ctx, old_h);
    CHECK(old_h == h && m68k_lock_read(&ctx, h, &ok) == s_dir && ok,
          "a process of the program past tasks[] keeps the handle of its current directory");
    NewMinList(&ctx.more_tasks);   /* the child ends */
    m68k_lock_native_freed(&ctx, s_dir);
    UnLock(child2.pr_CurrentDir);
    CHECK(!handle_table_contains(&ctx, s_dir), "after its end the directory leaves the handle table");
    shared_end(&ctx, &parent);
}

static void test_reused_first_task_curdir(void)
{
    struct M68KEmuContext ctx;
    struct Process first, creator = {0};
    ULONG saved, child, next;
    BPTR lock;
    BOOL ok;

    shared_start(&ctx, &first, &saved, NULL);
    g_shared_locks = FALSE;
    (void)m68k_process_of(&ctx, &first.pr_Task);
    m68k_ts_drop(&ctx);
    m68k_home_done(&ctx, BNULL);
    dos_entry_end(&first);

    creator.pr_Task.tc_Node.ln_Type = NT_PROCESS;
    creator.pr_CurrentDir = tracked_lock_alloc();
    creator.pr_Flags = PRF_FREECURRDIR;
    g_current_task = &creator.pr_Task;
    g_recycle_process = &first;
    child = shared_spawn(&ctx, 0x2600, 0, 0);
    g_recycle_process = NULL;

    g_current_task = &first.pr_Task;
    struct M68KTaskState *ts = m68k_ts(&ctx);   /* as the GIL acquire does before child_entry */
    ts->process = TRUE;
    lock = tracked_lock_alloc();
    next = m68k_lock_out(&ctx, lock);
    call_unlock(&ctx, call_currentdir(&ctx, next));
    CHECK(child && child != ctx.m68k_proc && !ctx.tasks[0].task && ts->task == &first.pr_Task &&
          m68k_lock_read(&ctx, m68k_read32(&ctx, child + M68K_PR_CURRENTDIR), &ok) == lock && ok &&
          m68k_read32(&ctx, ctx.m68k_proc + M68K_PR_CURRENTDIR) == saved,
          "CurrentDir updates the replacement and preserves the first Process's bytes");
    child_entry();
    dos_entry_end(&first);
    CHECK(child != ctx.m68k_proc && !g_double_unlock &&
          g_lock_holders[tracked_lock_idx(lock)] == 0,
          "the replacement's directory is released exactly once");
    dos_entry_end(&creator);
    free(ctx.handles);
}

int main(void)
{
    test_spawned_curdir_and_foreign_isolation();
    test_caller_process_path();
    test_createproc_and_unlock_installed();
    test_createnewproc_and_teardown_guarantees();
    test_createnewproc_and_detach_guards();
    test_shared_duplock_unlock();
    test_shared_lock_empty_name();
    test_shared_hold_counts();
    test_shared_program_dir();
    test_shared_child_inherits();
    test_shared_child_takes_duplock();
    test_shared_child_puts_parent_dir();
    test_shared_retired_argument();
    test_shared_caller_dir();
    test_shared_foreign_task_state();
    test_installed_lock_taken_by_native();
    test_shared_workbench_argument();
    test_shared_lent_lock_ends_with_lender();
    test_shared_start_dir_is_argument();
    test_shared_parent_ends_first();
    test_shared_process_in_more_tasks();
    test_reused_first_task_curdir();
    printf("process_curdir: %d checks, %d failures\n", g_checks, g_fails);
    return g_fails ? 1 : 0;
}
