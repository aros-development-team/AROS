/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    Host fixture for the owned and borrowed file-lock handle boundary
    through the production handle table and lock helpers of
    m68kemu_runtime.c, the Lock, UnLock, CurrentDir, SetProgramDir,
    GetProgramDir, ExAll and ExAllEnd thunks of m68kemu_thunks.c,
    DupLock, ParentDir, OpenFromLock and AssignLock of m68kemu_thunks_gen.c,
    and the Workbench startup and process-exit helpers of m68kemu_tasks.c,
    with native DOS replaced by tokens and mock native locks and ports:
    every valid owned lock route and NULL still reach native UnLock;
    OpenFromLock and AssignLock drop the lock on success; handle drops
    require aligned handles, and a lock native DOS frees itself (including
    during a MatchNext step) loses its slot and mark; a released handle, a
    handle whose slot now holds another kind of value, an address in the
    program's memory and an unaligned value are refused without a native
    call and without touching the slot, reported once per context without a
    native address. ExAll and ExAllEnd reach native DOS with an owned,
    borrowed or validated unmarked lock. They refuse NULL and invalid
    handles. CurrentDir() preserves lock marks, validates unmarked locks,
    and returns the installed lock on refusal without exchanging it.
    Refusals for reading and for freeing are reported apart.
    SetProgramDir() exchanges the program directory per
    process without handing over an unowned or caller-kept directory,
    Workbench startup retires argument locks on reply or exit, and process
    exit retires borrowed program-directory handles.
*/
#include <cstdarg>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

using ULONG = uint32_t;
using UWORD = uint16_t;
using UBYTE = uint8_t;
using LONG = int32_t;
using IPTR = uintptr_t;
using BOOL = int;
using APTR = void *;
using BPTR = IPTR;
using CONST_STRPTR = const char *;
using STRPTR = char *;
struct Node { struct Node *ln_Succ, *ln_Pred; UBYTE ln_Type; };
#define NT_TASK 1
#define NT_MSGPORT 4
#define NT_PROCESS 13
#define SHARED_LOCK (-2)
#define EXCLUSIVE_LOCK (-1)
struct MsgPort
{
    struct Node mp_Node;
    UBYTE mp_Flags, mp_SigBit;
    APTR mp_SigTask;
    APTR mp_MsgList[3];
};
struct FileLock
{
    BPTR fl_Link;
    IPTR fl_Key;
    LONG fl_Access;
    struct MsgPort *fl_Task;
    BPTR fl_Volume;
};
struct Task { struct Node tc_Node; };
struct Process { struct Task pr_Task; BPTR pr_HomeDir; BPTR pr_CurrentDir; ULONG pr_Flags; };
#define PRF_FREECURRDIR (1L << 2)
struct SignalSemaphore { ULONG depth; };
#include "gil_type.inc"
struct M68KTaskState { BPTR home_borrowed; BPTR curdir_put; BOOL process; };
struct Message { struct Node mn_Node; };
struct WBArg { BPTR wa_Lock; STRPTR wa_Name; };
struct WBStartup { struct Message sm_Message; LONG sm_NumArgs; struct WBArg *sm_ArgList; };
struct M68KStructLayout { int unused; };

#define TRUE  1
#define FALSE 0
#define BNULL ((BPTR)0)
#define MEMF_CLEAR (1UL << 16)
#define M68KEMU_MAX_HANDLES 1024
#define M68KEMU_HANDLE_BASE 0x7F000000UL
#define MKBADDR(p) ((BPTR)(IPTR)(p) >> 2)
#define BADDR(b) ((APTR)((IPTR)(b) << 2))
#define THUNK_D(n) M68KEmu_GetD(cpu, n)

#include "file-record.inc"

struct M68KEmuContext
{
    struct M68KFileHandle *files;
    UBYTE *mem;
    ULONG mem_size;
    ULONG pc_ring[512];
    ULONG pc_ring_pos;
    BPTR *handles;
    ULONG num_handles;
    UBYTE handle_lock[M68KEMU_MAX_HANDLES];
    ULONG handle_releases[M68KEMU_MAX_HANDLES];
    UWORD handle_owned[M68KEMU_MAX_HANDLES];
    UBYTE handle_lent[M68KEMU_MAX_HANDLES];
    BOOL lock_refused_said;
    BOOL lock_read_refused_said;
    struct { ULONG m68k_addr; void *native_ptr; UWORD type; } shadow_map[8];
    UWORD num_shadows;
    struct Message *wb_startup;
    BOOL wb_queued;
    ULONG wb_m68k, wb_args, wb_argsize;
#include "gil_member.inc"
    APTR emu_task;
    BPTR home_kept;
    BPTR curdir_kept;
    struct Task *curdir_caller_task;
    struct M68KTaskState tasks[2];   /* slot 0 is the main task's */
};

static UBYTE arena[0x1000];
static M68KEmuContext ctx;
struct AnyPtr { void *p; template <class T> operator T *() const { return static_cast<T *>(p); } };
static AnyPtr AllocVec(size_t n, ULONG) { return AnyPtr{ std::calloc(1, n) }; }
static void FreeVec(void *p) { std::free(p); }
static void *m68k_to_host(M68KEmuContext *c, ULONG a) { return a ? c->mem + a : nullptr; }
static std::vector<std::string> logs;
static void m68k_log(M68KEmuContext *, const char *fmt, ...) { char b[512]; va_list ap; va_start(ap, fmt); std::vsnprintf(b, sizeof(b), fmt, ap); va_end(ap); logs.push_back(b); }
static void bug(const char *, ...) {}

/* Native DOS as opaque tokens, with mock objects for unmarked locks. */
static BPTR next_token = 0x100;
/* two processes of the program, each with its own program directory and state */
static Process proc_a = { { { nullptr, nullptr, NT_PROCESS } }, 0x60, 0x50, 0 }, proc_b = { { { nullptr, nullptr, NT_PROCESS } }, 0x70, 0x71, PRF_FREECURRDIR };
/* This fixture records lock coverage. The ExecBase fixtures run the real queue.
   Keep the native API typed as well, so passing a GIL to it fails compilation. */
static ULONG gil_max;
static void record_hold(ULONG &depth) { if (++depth > gil_max) gil_max = depth; }
static void ObtainSemaphore(SignalSemaphore *s) { record_hold(s->depth); }
static void ReleaseSemaphore(SignalSemaphore *s) { s->depth--; }
static void m68k_gil_hold(M68KEmuContext *c) { record_hold(c->gil.depth); }
static void m68k_gil_unhold(M68KEmuContext *c) { c->gil.depth--; }
static M68KTaskState ts_a, ts_b;
static Process *cur_proc = &proc_a;
static Task *task_override;
static M68KTaskState *cur_ts = &ts_a;
#define prog_dir (cur_proc->pr_HomeDir)
static Task *FindTask(const void *) { return task_override ? task_override : &cur_proc->pr_Task; }
static M68KTaskState *m68k_ts(M68KEmuContext *) { return cur_ts; }
static M68KTaskState *m68k_ts_find(M68KEmuContext *, Task *) { return cur_ts; }
static std::vector<BPTR> native_unlock, native_currentdir;
static MsgPort handler_port = { { nullptr, nullptr, NT_MSGPORT }, 0, 0, nullptr, {} };
static MsgPort doslist_port = { { nullptr, nullptr, NT_MSGPORT }, 0, 0, nullptr, {} };
static MsgPort wrong_node_type = { { nullptr, nullptr, NT_TASK }, 0, 0, nullptr, {} };
static BPTR volume_node;
static FileLock shared_lock = { BNULL, 1, SHARED_LOCK, &handler_port, BNULL };
static FileLock nil_lock = { BNULL, 0, SHARED_LOCK, nullptr, BNULL };
static FileLock exclusive_lock = { BNULL, 2, EXCLUSIVE_LOCK, &handler_port, MKBADDR(&volume_node) };
static FileLock bad_task_lock = { BNULL, 3, SHARED_LOCK, reinterpret_cast<MsgPort *>(IPTR(0xdead0)), BNULL };
static FileLock bad_type_lock = { BNULL, 4, SHARED_LOCK, &wrong_node_type, BNULL };
static FileLock bad_volume_lock = { BNULL, 5, SHARED_LOCK, &handler_port, BPTR(0x12344) };

static ULONG TypeOfMem(APTR p)
{
    const struct { const void *object; size_t size; } regions[] = {
        { &handler_port, sizeof(handler_port) }, { &doslist_port, sizeof(doslist_port) },
        { &wrong_node_type, sizeof(wrong_node_type) }, { &volume_node, sizeof(volume_node) },
        { &shared_lock, sizeof(shared_lock) }, { &nil_lock, sizeof(nil_lock) },
        { &exclusive_lock, sizeof(exclusive_lock) }, { &bad_task_lock, sizeof(bad_task_lock) },
        { &bad_type_lock, sizeof(bad_type_lock) }, { &bad_volume_lock, sizeof(bad_volume_lock) },
    };
    IPTR addr = reinterpret_cast<IPTR>(p);
    for (const auto &region : regions)
    {
        IPTR start = reinterpret_cast<IPTR>(region.object);
        if (addr >= start && addr - start < region.size)
            return 1;
    }
    return 0;
}

static BPTR Lock(const char *, LONG) { return next_token += 4; }
static BOOL UnLock(BPTR b) { native_unlock.push_back(b); return TRUE; }
static BPTR CurrentDir(BPTR b)
{
    BPTR old = cur_proc->pr_CurrentDir;
    native_currentdir.push_back(b);
    cur_proc->pr_CurrentDir = b;
    return old;
}
static BPTR DupLock(BPTR b) { return b ? next_token += 4 : BNULL; }
static BPTR ParentDir(BPTR b) { return b ? next_token += 4 : BNULL; }
static BPTR GetProgramDir() { return cur_proc->pr_HomeDir; }
static BPTR SetProgramDir(BPTR l) { BPTR old = cur_proc->pr_HomeDir; cur_proc->pr_HomeDir = l; return old; }
static BPTR next_fh = 0x9000;
static BPTR OpenFromLock(BPTR l) { return l ? next_fh += 4 : BNULL; }
static BOOL assign_ok = TRUE;
static BOOL AssignLock(CONST_STRPTR, BPTR) { return assign_ok; }
struct AChain { struct AChain *an_Child; struct AChain *an_Parent; BPTR an_Lock; };   /* the fields anchor_locks_retired reads */
struct AnchorPath { struct AChain *ap_Base; struct AChain *ap_Last; };
struct FakeCpu { ULONG d[8]; };

/* ExAll and ExAllEnd as native DOS answers them, recorded; the program's memory big-endian */
#define MEMF_ANY 0
#define DOSFALSE 0
#define ERROR_NO_FREE_STORE 103
#define ERROR_BAD_NUMBER 115
#define ERROR_INVALID_LOCK 211
#define ERROR_NO_MORE_ENTRIES 232
#define ED_NAME 1
#define ED_TYPE 2
#define ED_SIZE 3
#define ED_PROTECTION 4
#define ED_DATE 5
#define ED_COMMENT 6
#define ED_OWNER 7
#define ED_SIZE64 8
struct ExAllData { struct ExAllData *ed_Next; UBYTE *ed_Name; LONG ed_Type; ULONG ed_Size; ULONG ed_Prot; ULONG ed_Days, ed_Mins, ed_Ticks; UBYTE *ed_Comment; UWORD ed_OwnerUID, ed_OwnerGID; uint64_t ed_Size64; };
struct ExAllControl { ULONG eac_Entries; IPTR eac_LastKey; STRPTR eac_MatchString; void *eac_MatchFunc; };
static LONG io_err;
static LONG IoErr() { return io_err; }
static void SetIoErr(LONG e) { io_err = e; }
static std::vector<BPTR> native_exall, native_exallend;
static LONG ExAll(BPTR lock, APTR buf, LONG, LONG, ExAllControl *eac)
{
    native_exall.push_back(lock);
    ExAllData *ed = static_cast<ExAllData *>(buf);
    std::memset(ed, 0, sizeof(*ed));
    std::strcpy(reinterpret_cast<char *>(ed + 1), "entry");
    ed->ed_Name = reinterpret_cast<UBYTE *>(ed + 1);
    ed->ed_Type = -3;
    eac->eac_Entries = 1;
    eac->eac_LastKey = 0;
    SetIoErr(ERROR_NO_MORE_ENTRIES);
    return DOSFALSE;
}
static void ExAllEnd(BPTR lock, APTR, LONG, LONG, ExAllControl *) { native_exallend.push_back(lock); }
static BOOL m68k_in_mem(M68KEmuContext *c, ULONG a, ULONG n) { return a && (uint64_t)a + n <= c->mem_size; }
static ULONG m68k_read32(M68KEmuContext *c, ULONG a) { return (ULONG)c->mem[a] << 24 | (ULONG)c->mem[a + 1] << 16 | (ULONG)c->mem[a + 2] << 8 | c->mem[a + 3]; }
static void m68k_write32(M68KEmuContext *c, ULONG a, ULONG v) { c->mem[a] = v >> 24; c->mem[a + 1] = v >> 16; c->mem[a + 2] = v >> 8; c->mem[a + 3] = v; }
static void m68k_write16(M68KEmuContext *c, ULONG a, UWORD v) { c->mem[a] = v >> 8; c->mem[a + 1] = v; }
static ULONG M68KEmu_GetD(void *cpu, int n) { return static_cast<FakeCpu *>(cpu)->d[n]; }

#undef NULL
#define NULL nullptr
#include "defines.inc"
/* A lock a process of the program still uses keeps its slot when the
   program frees its holds (m68kemu_tasks.c); test-process-curdir covers
   that, here no slot is kept for it */
static BOOL m68k_lock_in_use(M68KEmuContext *, BPTR, BOOL) { return FALSE; }
#include "runtime.inc"
static void m68k_process_curdir_selected(struct M68KEmuContext *ctx, struct Task *task, BPTR lock)
{ (void)ctx; (void)task; (void)lock; }
#include "thunks.inc"
#include "gen.inc"
/* What the Workbench startup paths call around the locks, recorded */
static std::vector<struct Message *> replied;
static int removed, destroyed, heap_freed;
static const M68KStructLayout wbs_layout = { 0 };
static const M68KStructLayout *shadow_find_layout(const char *) { return &wbs_layout; }
static int destroyed_unlocked;
static void shadow_destroy(M68KEmuContext *c, const M68KStructLayout *, ULONG) { destroyed++; destroyed_unlocked += c->gil.depth == 0; }
static void M68KEmu_HeapFree(M68KEmuContext *, ULONG, ULONG) { heap_freed++; }
static void ReplyMsg(struct Message *m) { replied.push_back(m); }
static void Forbid() {}
static void Permit() {}
static void Remove(struct Node *) { removed++; }
#include "tasks.inc"

static unsigned checks;
#define CHECK(condition) do { ++checks; if (!(condition)) { \
    std::fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #condition); std::exit(1); } } while (0)

static IPTR call(IPTR (*f)(M68KEmuContext *, void *), ULONG d1, ULONG d2 = 0, ULONG caller = 0x1234, ULONG d3 = 0, ULONG d4 = 0, ULONG d5 = 0)
{
    FakeCpu c = {};
    c.d[1] = d1; c.d[2] = d2; c.d[3] = d3; c.d[4] = d4; c.d[5] = d5;
    ctx.pc_ring[ctx.pc_ring_pos & 511] = caller;
    ctx.pc_ring[(ctx.pc_ring_pos + 1) & 511] = 0x1e1e;
    ctx.pc_ring_pos += 2;
    return f(&ctx, &c);
}

int main()
{
    ctx.mem = arena; ctx.mem_size = sizeof(arena);
    std::strcpy(reinterpret_cast<char *>(arena + 0x200), "RAM:");

    /* 1: Lock and UnLock: the native lock is freed once and the handle released */
    ULONG h = call(thunk_dos_Lock, 0x200, (ULONG)-2);
    CHECK(h == M68KEMU_HANDLE_BASE && ctx.handle_lock[0] == 1);
    call(thunk_dos_UnLock, h);
    CHECK(native_unlock.size() == 1 && native_unlock[0] == 0x104 && ctx.handles[0] == BNULL && ctx.handle_lock[0] == 0 && logs.empty());

    /* 2: NULL is still passed as NULL */
    call(thunk_dos_UnLock, 0);
    CHECK(native_unlock.size() == 2 && native_unlock[1] == BNULL && logs.empty());

    /* 3: the released handle again: refused, no native call, one line without a native address */
    call(thunk_dos_UnLock, h, 0, 0xbbd6ee);
    CHECK(native_unlock.size() == 2 && logs.size() == 1);
    CHECK(logs[0] == "UnLock(7f000000) from 00bbd6ee: a released or unused handle; not passed to native code");

    /* 4: the slot taken by another kind of native value: refused, the slot and its value untouched */
    ULONG h2 = m68k_native_out(&ctx, reinterpret_cast<APTR>(IPTR(0x7bc10)));
    CHECK(h2 == h && ctx.handle_lock[0] == 0);
    call(thunk_dos_UnLock, h, 0, 0xb32ca8);
    CHECK(native_unlock.size() == 2 && ctx.handles[0] == 0x7bc10 && logs.size() == 1);   /* once per context */
    ctx.lock_refused_said = FALSE;
    call(thunk_dos_UnLock, h, 0, 0xb32ca8);
    CHECK(logs.size() == 2 && logs[1] == "UnLock(7f000000) from 00b32ca8: a handle that holds no lock; not passed to native code");
    m68k_bptr_drop(&ctx, h2);

    /* 5: DupLock, ParentDir and CurrentDir's old lock hand out locks that UnLock accepts; GetProgramDir's lock is borrowed */
    ULONG l = call(thunk_dos_Lock, 0x200, (ULONG)-2);
    ULONG d = call(thunk_dos_DupLock, l), p = call(thunk_dos_ParentDir, l);
    ULONG old = call(thunk_dos_CurrentDir, l);
    ULONG pd = call(thunk_dos_GetProgramDir, 0);
    for (ULONG v : { d, p, old })
        CHECK(v && ctx.handle_lock[(v - M68KEMU_HANDLE_BASE) / 4] == 1);
    CHECK(pd && ctx.handle_lock[(pd - M68KEMU_HANDLE_BASE) / 4] == M68KEMU_LOCK_BORROWED);   /* the program directory is marked borrowed */
    size_t before = native_unlock.size();
    call(thunk_dos_UnLock, d); call(thunk_dos_UnLock, p); call(thunk_dos_UnLock, old);
    CHECK(native_unlock.size() == before + 3 && native_unlock[before + 2] == 0x50);   /* the old current directory's lock */
    CHECK(call(thunk_dos_CurrentDir, 0) == l);   /* CurrentDir(NULL) gives back the program's lock as a lock handle */
    before = native_unlock.size(); ctx.lock_refused_said = FALSE;
    call(thunk_dos_UnLock, pd);                   /* freeing the borrowed program directory is refused */
    char pdline[128];
    std::snprintf(pdline, sizeof(pdline), "UnLock(%08lx) from 00001234: a borrowed lock; not passed to native code", (unsigned long)pd);
    CHECK(native_unlock.size() == before && ctx.handles[(pd - M68KEMU_HANDLE_BASE) / 4] == prog_dir && logs.back() == pdline);

    /* 5b: ownership transfer: OpenFromLock and AssignLock take the lock on success (the handle goes), not on failure */
    ULONG o = call(thunk_dos_Lock, 0x200, (ULONG)-2);
    ULONG fh = call(thunk_dos_OpenFromLock, o);
    CHECK(fh && ctx.handle_lock[(fh - M68KEMU_HANDLE_BASE) / 4] == 0);
    before = native_unlock.size(); ctx.lock_refused_said = FALSE;
    call(thunk_dos_UnLock, o);                    /* the lock is the file handle's now */
    CHECK(native_unlock.size() == before);
    ULONG s = call(thunk_dos_Lock, 0x200, (ULONG)-2);
    assign_ok = FALSE;
    CHECK(call(thunk_dos_AssignLock, 0x200, s) == FALSE && ctx.handle_lock[(s - M68KEMU_HANDLE_BASE) / 4] == 1);   /* failed: still the program's */
    assign_ok = TRUE;
    CHECK(call(thunk_dos_AssignLock, 0x200, s) == TRUE && ctx.handles[(s - M68KEMU_HANDLE_BASE) / 4] == BNULL);   /* the assign owns it */
    CHECK(call(thunk_dos_AssignLock, 0x200, 0) == TRUE);   /* AssignLock(name, NULL) removes an assign: nothing to drop */

    /* 6: an address in the program's memory and an unaligned handle never reach native UnLock */
    ctx.lock_refused_said = FALSE;
    before = native_unlock.size();
    call(thunk_dos_UnLock, 0x80);                         /* an m68k BPTR into containment */
    call(thunk_dos_UnLock, M68KEMU_HANDLE_BASE + 2);      /* unaligned */
    CHECK(native_unlock.size() == before && logs.back() == "UnLock(00000080) from 00001234: not a lock handle; not passed to native code");

    /* 7: generation limit: a stale handle whose slot a newer Lock took frees that newer lock */
    ULONG a = call(thunk_dos_Lock, 0x200, (ULONG)-2);
    call(thunk_dos_UnLock, a);
    ULONG b = call(thunk_dos_Lock, 0x200, (ULONG)-2);
    CHECK(b == a);
    ULONG ia = (a - M68KEMU_HANDLE_BASE) / 4;
    BPTR newer = ctx.handles[ia];
    before = native_unlock.size();
    call(thunk_dos_UnLock, a);                            /* the program meant the first lock */
    CHECK(native_unlock.size() == before + 1 && native_unlock.back() == newer && ctx.handles[ia] == BNULL);

    /* 8: drops are for aligned handles only */
    ULONG q = call(thunk_dos_Lock, 0x200, (ULONG)-2);
    ULONG iq = (q - M68KEMU_HANDLE_BASE) / 4;
    m68k_bptr_drop(&ctx, q + 1);
    CHECK(ctx.handles[iq] != BNULL && ctx.handle_lock[iq] == 1);

    /* 9: native DOS freed a value itself: its slot goes with its mark, so the address reused later is no lock */
    BPTR borrowed = MKBADDR(&shared_lock);
    ULONG bh = m68k_bptr_out(&ctx, borrowed);           /* a dvp_Lock or an_Lock handed out unmarked */
    CHECK(ctx.handle_lock[(bh - M68KEMU_HANDLE_BASE) / 4] == 0);
    size_t dir_calls = native_currentdir.size();
    io_err = 42;
    ULONG back = call(thunk_dos_CurrentDir, bh);        /* old = CurrentDir(dp->dvp_Lock) */
    CHECK(native_currentdir.size() == dir_calls + 1 && native_currentdir.back() == borrowed && io_err == 42);
    CHECK(call(thunk_dos_CurrentDir, back) == bh && ctx.handle_lock[(bh - M68KEMU_HANDLE_BASE) / 4] == 0);
    m68k_bptr_drop_native(&ctx, borrowed);              /* FreeDeviceProc with DVPF_UNLOCK, or MatchEnd */
    CHECK(ctx.handles[(bh - M68KEMU_HANDLE_BASE) / 4] == BNULL && ctx.handle_lock[(bh - M68KEMU_HANDLE_BASE) / 4] == 0);
    ULONG again = m68k_native_out(&ctx, reinterpret_cast<APTR>(IPTR(borrowed)));   /* the same address, now a non-lock object */
    CHECK(ctx.handle_lock[(again - M68KEMU_HANDLE_BASE) / 4] == 0);
    before = native_unlock.size(); ctx.lock_refused_said = FALSE;
    call(thunk_dos_UnLock, bh);                          /* the old handle never reaches native UnLock */
    CHECK(native_unlock.size() == before);
    m68k_bptr_drop_native(&ctx, 0x12345678);             /* a value no slot holds, and NULL: nothing happens */
    m68k_bptr_drop_native(&ctx, BNULL);
    CHECK(ctx.handles[iq] != BNULL);

    /* 9a: a released slot now holds a DosList task port. Refusal returns
       the installed directory, borrowed if it had no handle yet. */
    ULONG released = call(thunk_dos_Lock, 0x200, SHARED_LOCK);
    call(thunk_dos_UnLock, released);
    BPTR port = MKBADDR(&doslist_port);
    ULONG port_handle = m68k_bptr_out(&ctx, port);
    ULONG port_slot = (port_handle - M68KEMU_HANDLE_BASE) / 4;
    CHECK(port_handle == released && ctx.handle_lock[port_slot] == 0);
    proc_a.pr_CurrentDir = 0x7b00;
    dir_calls = native_currentdir.size();
    size_t dir_logs = logs.size();
    io_err = 0;
    ctx.lock_read_refused_said = FALSE;
    ULONG installed = call(thunk_dos_CurrentDir, released);
    CHECK(native_currentdir.size() == dir_calls && proc_a.pr_CurrentDir == 0x7b00 && io_err == ERROR_INVALID_LOCK);
    CHECK(logs.size() == dir_logs + 1 && logs.back().rfind("CurrentDir(", 0) == 0 &&
          logs.back().find("a handle that holds no lock") != std::string::npos);
    CHECK(installed && m68k_bptr_in(&ctx, installed) == 0x7b00 &&
          ctx.handle_lock[(installed - M68KEMU_HANDLE_BASE) / 4] == M68KEMU_LOCK_BORROWED);
    before = native_unlock.size();
    call(thunk_dos_UnLock, installed);
    CHECK(native_unlock.size() == before && m68k_bptr_in(&ctx, installed) == 0x7b00);
    CHECK(call(thunk_dos_CurrentDir, installed) == installed && proc_a.pr_CurrentDir == 0x7b00);
    CHECK(ctx.handles[port_slot] == port && ctx.handle_lock[port_slot] == 0);
    CHECK(m68k_lock_current(&ctx, port) == port_handle && ctx.handle_lock[port_slot] == 0);
    call(thunk_dos_UnLock, port_handle);
    CHECK(native_unlock.size() == before && ctx.handles[port_slot] == port);
    proc_a.pr_CurrentDir = 0x7b04;
    ULONG fresh_dir = call(thunk_dos_CurrentDir, installed);
    CHECK(fresh_dir && m68k_bptr_in(&ctx, fresh_dir) == 0x7b04 &&
          ctx.handle_lock[(fresh_dir - M68KEMU_HANDLE_BASE) / 4] == M68KEMU_LOCK_OWNED);

    /* 9a2: invalid inputs preserve the installed lock and its mark.
       Unmarked NIL: and exclusive locks can be installed and restored. */
    ULONG live = call(thunk_dos_Lock, 0x200, SHARED_LOCK);
    CHECK(call(thunk_dos_CurrentDir, live) == installed);
    BPTR live_native = m68k_bptr_in(&ctx, live);
    ULONG bad_task = m68k_bptr_out(&ctx, MKBADDR(&bad_task_lock));
    ULONG bad_type = m68k_bptr_out(&ctx, MKBADDR(&bad_type_lock));
    ULONG bad_volume = m68k_bptr_out(&ctx, MKBADDR(&bad_volume_lock));
    ULONG empty = call(thunk_dos_Lock, 0x200, SHARED_LOCK);
    call(thunk_dos_UnLock, empty);
    CHECK(empty != live && m68k_bptr_in(&ctx, empty) == BNULL);
    const ULONG bad_inputs[] = {
        empty, live + 2, 0x80, M68KEMU_HANDLE_BASE + 4 * (M68KEMU_MAX_HANDLES - 1),
        bad_task, bad_type, bad_volume,
    };
    dir_calls = native_currentdir.size();
    for (ULONG v : bad_inputs)
    {
        io_err = 0;
        ULONG result = call(thunk_dos_CurrentDir, v);
        CHECK(native_currentdir.size() == dir_calls && proc_a.pr_CurrentDir == live_native &&
              io_err == ERROR_INVALID_LOCK);
        CHECK(result == live && ctx.handle_lock[(live - M68KEMU_HANDLE_BASE) / 4] == M68KEMU_LOCK_OWNED);
    }
    ULONG nil = m68k_bptr_out(&ctx, MKBADDR(&nil_lock));
    ULONG exclusive = m68k_bptr_out(&ctx, MKBADDR(&exclusive_lock));
    io_err = 77;
    CHECK(call(thunk_dos_CurrentDir, nil) == live && proc_a.pr_CurrentDir == MKBADDR(&nil_lock) &&
          native_currentdir.size() == dir_calls + 1 && io_err == 77);
    CHECK(call(thunk_dos_CurrentDir, bad_task) == nil && proc_a.pr_CurrentDir == MKBADDR(&nil_lock) &&
          native_currentdir.size() == dir_calls + 1 && io_err == ERROR_INVALID_LOCK &&
          ctx.handle_lock[(nil - M68KEMU_HANDLE_BASE) / 4] == 0);
    CHECK(call(thunk_dos_CurrentDir, exclusive) == nil && proc_a.pr_CurrentDir == MKBADDR(&exclusive_lock) &&
          ctx.handle_lock[(nil - M68KEMU_HANDLE_BASE) / 4] == 0);
    CHECK(call(thunk_dos_CurrentDir, 0) == exclusive && proc_a.pr_CurrentDir == BNULL &&
          ctx.handle_lock[(exclusive - M68KEMU_HANDLE_BASE) / 4] == 0);
    dir_calls = native_currentdir.size();
    io_err = 0;
    CHECK(call(thunk_dos_CurrentDir, bad_task) == 0 && native_currentdir.size() == dir_calls &&
          proc_a.pr_CurrentDir == BNULL && io_err == ERROR_INVALID_LOCK);

    Task non_process = { { nullptr, nullptr, NT_TASK } };
    task_override = &non_process;
    io_err = 0;
    CHECK(call(thunk_dos_CurrentDir, bad_task) == 0 && native_currentdir.size() == dir_calls &&
          io_err == ERROR_INVALID_LOCK);
    task_override = nullptr;
    ctx.lock_read_refused_said = FALSE;

    /* 9b: an unaligned handle given to OpenFromLock: the slot DOS took the lock from goes */
    ULONG u = call(thunk_dos_Lock, 0x200, (ULONG)-2);
    ULONG iu = (u - M68KEMU_HANDLE_BASE) / 4;
    BPTR lt = ctx.handles[iu];
    CHECK(call(thunk_dos_OpenFromLock, u + 1) != 0 && ctx.handles[iu] != lt && ctx.handle_lock[iu] == 0);   /* the lock's slot is gone (the file handle may reuse it, unmarked) */

    /* 10: a MatchNext step: a lock freed in a linked level or in a popped level loses its handle; live locks keep theirs */
    AChain l2 = { nullptr, nullptr, 0x5300 }, l1 = { &l2, nullptr, 0x5200 }, l0 = { &l1, nullptr, 0x5100 };
    AnchorPath ap = { &l0, &l2 };
    ULONG h0 = m68k_bptr_out(&ctx, 0x5100), h1 = m68k_bptr_out(&ctx, 0x5200), h2l = m68k_bptr_out(&ctx, 0x5300);
    BPTR was[3] = { 0x5100, 0x5200, 0x5300 };
    anchor_locks_retired(&ctx, &ap, was, 3);                 /* an ordinary step that freed nothing */
    CHECK(m68k_bptr_in(&ctx, h0) == 0x5100 && m68k_bptr_in(&ctx, h1) == 0x5200 && m68k_bptr_in(&ctx, h2l) == 0x5300);
    l1.an_Lock = BNULL; l1.an_Child = nullptr;               /* level 1 finished: its lock freed and cleared, level 2 popped */
    anchor_locks_retired(&ctx, &ap, was, 3);
    CHECK(m68k_bptr_in(&ctx, h0) == 0x5100 && m68k_bptr_in(&ctx, h1) == BNULL && m68k_bptr_in(&ctx, h2l) == BNULL && l1.an_Lock == BNULL);
    l1.an_Lock = 0x5400;                                     /* a new lock in the same level is untouched */
    ULONG h3 = m68k_bptr_out(&ctx, 0x5400);
    BPTR was2[2] = { 0x5100, 0x5400 };
    anchor_locks_retired(&ctx, &ap, was2, 2);
    CHECK(m68k_bptr_in(&ctx, h0) == 0x5100 && m68k_bptr_in(&ctx, h3) == 0x5400);
    /* 11: ExAll and ExAllEnd with the program's ExAllControl (its native one behind it) and buffer */
    const ULONG mctl = 0x400, mbuf = 0x500, bsize = 0x100;
    ExAllControl native_eac = {};
    ctx.shadow_map[ctx.num_shadows].m68k_addr = mctl;
    ctx.shadow_map[ctx.num_shadows].native_ptr = &native_eac;
    ctx.shadow_map[ctx.num_shadows].type = SHADOW_EXALL;
    ctx.num_shadows++;
    auto exall = [&](ULONG v) { m68k_write32(&ctx, mctl, 0x55); io_err = 0; return call(thunk_dos_ExAll, v, mbuf, 0x1234, bsize, ED_TYPE, mctl); };

    /* 11a: a lock the program owns reaches native ExAll; the entry comes back in 68k layout */
    ULONG own = call(thunk_dos_Lock, 0x200, (ULONG)-2);
    BPTR own_native = m68k_bptr_in(&ctx, own);
    CHECK(exall(own) == DOSFALSE && io_err == ERROR_NO_MORE_ENTRIES && native_exall.size() == 1 && native_exall[0] == own_native);
    CHECK(m68k_read32(&ctx, mctl) == 1 && m68k_read32(&ctx, mbuf) == 0 && m68k_read32(&ctx, mbuf + 4) == mbuf + 12
          && m68k_read32(&ctx, mbuf + 8) == (ULONG)-3 && std::strcmp(reinterpret_cast<char *>(arena + mbuf + 12), "entry") == 0);

    /* 11b: borrowed locks reach it too: the program directory, a match level's lock, a DevProc's own lock */
    size_t lines0 = logs.size();
    ULONG pdir = call(thunk_dos_GetProgramDir, 0);
    ULONG lvl = m68k_lock_borrowed(&ctx, 0x6100), dvp = m68k_lock_borrowed(&ctx, 0x6200);
    for (ULONG v : { pdir, lvl, dvp })
        CHECK(ctx.handle_lock[(v - M68KEMU_HANDLE_BASE) / 4] == M68KEMU_LOCK_BORROWED && exall(v) == DOSFALSE && io_err == ERROR_NO_MORE_ENTRIES
              && native_exall.back() == m68k_bptr_in(&ctx, v) && m68k_read32(&ctx, mctl) == 1);
    CHECK(native_exall.size() == 4 && native_exall[1] == prog_dir && native_exall[2] == 0x6100 && native_exall[3] == 0x6200 && logs.size() == lines0);

    /* 11c: borrowed is never owned: UnLock refuses it, also after CurrentDir() gives it back; an owned lock stays owned */
    before = native_unlock.size(); ctx.lock_refused_said = FALSE;
    call(thunk_dos_UnLock, lvl, 0, 0xb10000);
    CHECK(native_unlock.size() == before && logs.size() == lines0 + 1 && logs.back().find("UnLock") != std::string::npos && logs.back().find("a borrowed lock") != std::string::npos);
    ULONG was_dir = call(thunk_dos_CurrentDir, pdir);
    CHECK(call(thunk_dos_CurrentDir, was_dir) == pdir && ctx.handle_lock[(pdir - M68KEMU_HANDLE_BASE) / 4] == M68KEMU_LOCK_BORROWED);
    ctx.lock_refused_said = FALSE;
    call(thunk_dos_UnLock, pdir);
    CHECK(native_unlock.size() == before && ctx.handles[(pdir - M68KEMU_HANDLE_BASE) / 4] == prog_dir);
    CHECK(m68k_lock_borrowed(&ctx, own_native) == own && ctx.handle_lock[(own - M68KEMU_HANDLE_BASE) / 4] == M68KEMU_LOCK_OWNED);
    CHECK(m68k_lock_borrowed(&ctx, BNULL) == 0);

    /* 11d: NULL, a released handle, a handle past the table, an address in the program's memory, an unaligned value and a
       handle that holds another kind of value: no native call, DOSFALSE, ERROR_INVALID_LOCK, no entries, the slot untouched */
    ULONG other = m68k_native_out(&ctx, reinterpret_cast<APTR>(IPTR(0x7bc20)));   /* first, so it does not take the released slot */
    ULONG gone = call(thunk_dos_Lock, 0x200, (ULONG)-2);
    call(thunk_dos_UnLock, gone);
    CHECK(ctx.handle_lock[(other - M68KEMU_HANDLE_BASE) / 4] == 0 && other != gone && m68k_bptr_in(&ctx, gone) == BNULL);
    size_t lines = logs.size(), calls = native_exall.size();
    const ULONG invalid_locks[] = {
        0, gone, M68KEMU_HANDLE_BASE + 4 * (M68KEMU_MAX_HANDLES - 1),
        0x80, M68KEMU_HANDLE_BASE + 2, other, bad_type,
    };
    for (ULONG v : invalid_locks)
    {
        CHECK(exall(v) == DOSFALSE && io_err == ERROR_INVALID_LOCK && m68k_read32(&ctx, mctl) == 0 && native_exall.size() == calls);
    }
    CHECK(ctx.handles[(other - M68KEMU_HANDLE_BASE) / 4] == 0x7bc20 && ctx.handle_lock[(other - M68KEMU_HANDLE_BASE) / 4] == 0);
    CHECK(logs.size() == lines + 1 && logs.back() == "ExAll(00000000) from 00001234: not a lock handle; not passed to native code");   /* once per context */
    ctx.lock_read_refused_said = FALSE;
    exall(gone);
    char want[128];
    std::snprintf(want, sizeof(want), "ExAll(%08lx) from 00001234: a released or unused handle; not passed to native code", (unsigned long)gone);
    CHECK(logs.back() == want);
    ctx.lock_read_refused_said = FALSE;
    exall(other);
    CHECK(logs.back().find(": a handle that holds no lock; not passed") != std::string::npos);

    /* 11e: the reading line and the freeing line are apart: a refused UnLock does not hide a refused ExAll, nor the other way */
    ctx.lock_refused_said = FALSE; ctx.lock_read_refused_said = FALSE; lines = logs.size();
    call(thunk_dos_UnLock, gone);
    exall(gone);
    CHECK(logs.size() == lines + 2 && logs[lines].rfind("UnLock(", 0) == 0 && logs[lines + 1].rfind("ExAll(", 0) == 0);

    /* 11f: a bad ExAllControl or buffer is answered as before, ahead of the lock */
    lines = logs.size(); ctx.lock_read_refused_said = FALSE;
    CHECK(call(thunk_dos_ExAll, 0, mbuf, 0x1234, bsize, ED_TYPE, 0x480) == DOSFALSE && io_err == ERROR_BAD_NUMBER && logs.size() == lines && native_exall.size() == calls);
    CHECK(call(thunk_dos_ExAll, own, mbuf, 0x1234, 4, ED_TYPE, mctl) == DOSFALSE && io_err == ERROR_BAD_NUMBER && native_exall.size() == calls);

    /* 11g: a lock that works after a refusal still reaches native ExAll */
    CHECK(exall(own) == DOSFALSE && io_err == ERROR_NO_MORE_ENTRIES && native_exall.size() == calls + 1 && native_exall.back() == own_native);

    /* 11h: ExAllEnd: a lock the program owns or borrows reaches native ExAllEnd; anything else does not, and the scan still ends */
    m68k_write32(&ctx, mctl + 4, 0x77);
    call(thunk_dos_ExAllEnd, own, mbuf, 0x1234, bsize, ED_TYPE, mctl);
    call(thunk_dos_ExAllEnd, lvl, mbuf, 0x1234, bsize, ED_TYPE, mctl);
    CHECK(native_exallend.size() == 2 && native_exallend[0] == own_native && native_exallend[1] == 0x6100 && m68k_read32(&ctx, mctl + 4) == 0);
    m68k_write32(&ctx, mctl + 4, 0x77); ctx.lock_read_refused_said = FALSE; lines = logs.size();
    call(thunk_dos_ExAllEnd, 0, mbuf, 0x1234, bsize, ED_TYPE, mctl);
    call(thunk_dos_ExAllEnd, gone, mbuf, 0x1234, bsize, ED_TYPE, mctl);
    call(thunk_dos_ExAllEnd, bad_type, mbuf, 0x1234, bsize, ED_TYPE, mctl);
    CHECK(native_exallend.size() == 2 && m68k_read32(&ctx, mctl + 4) == 0 && logs.size() == lines + 1 && logs.back() == "ExAllEnd(00000000) from 00001234: not a lock handle; not passed to native code");

    /* 11i: a match level's lock that MatchNext freed loses its handle and is refused afterwards */
    AChain m1 = { nullptr, nullptr, BNULL }, m0 = { &m1, nullptr, 0x5100 };
    AnchorPath ap2 = { &m0, &m0 };
    ULONG lv2 = m68k_lock_borrowed(&ctx, 0x6300);
    BPTR was3[2] = { 0x5100, 0x6300 };
    m0.an_Child = nullptr;
    anchor_locks_retired(&ctx, &ap2, was3, 2);
    calls = native_exall.size();
    CHECK(m68k_bptr_in(&ctx, lv2) == BNULL && ctx.handle_lock[(lv2 - M68KEMU_HANDLE_BASE) / 4] == 0 && exall(lv2) == DOSFALSE && io_err == ERROR_INVALID_LOCK && native_exall.size() == calls);

    /* 11j: an unmarked DOS lock reaches both native calls and stays unmarked */
    BPTR unmarked_native = MKBADDR(&exclusive_lock);
    ULONG unmarked = m68k_bptr_out(&ctx, unmarked_native);
    CHECK(unmarked && ctx.handle_lock[(unmarked - M68KEMU_HANDLE_BASE) / 4] == 0);
    ctx.lock_read_refused_said = FALSE;
    lines = logs.size();
    size_t ends = native_exallend.size();
    IPTR more = exall(unmarked);
    m68k_write32(&ctx, mctl + 4, 0x77);
    call(thunk_dos_ExAllEnd, unmarked, mbuf, 0x1234, bsize, ED_TYPE, mctl);
    CHECK(more == DOSFALSE && io_err == ERROR_NO_MORE_ENTRIES && m68k_read32(&ctx, mctl) == 1 &&
          native_exall.size() == calls + 1 && native_exall.back() == unmarked_native);
    CHECK(native_exallend.size() == ends + 1 && native_exallend.back() == unmarked_native &&
          m68k_read32(&ctx, mctl + 4) == 0);
    CHECK(logs.size() == lines && m68k_bptr_in(&ctx, unmarked) == unmarked_native &&
          ctx.handle_lock[(unmarked - M68KEMU_HANDLE_BASE) / 4] == 0);

    /* 12: SetProgramDir() hands the old program directory over: owned, also when GetProgramDir() showed it borrowed first */
    ULONG home = call(thunk_dos_GetProgramDir, 0);
    BPTR home_native = prog_dir;
    CHECK(ctx.handle_lock[(home - M68KEMU_HANDLE_BASE) / 4] == M68KEMU_LOCK_BORROWED);
    ULONG newhome = call(thunk_dos_Lock, 0x200, (ULONG)-2);
    ULONG gave = call(thunk_dos_SetProgramDir, newhome);
    CHECK(gave == home && ctx.handle_lock[(gave - M68KEMU_HANDLE_BASE) / 4] == M68KEMU_LOCK_OWNED);
    CHECK(call(thunk_dos_GetProgramDir, 0) == newhome && ctx.handle_lock[(newhome - M68KEMU_HANDLE_BASE) / 4] == M68KEMU_LOCK_BORROWED);   /* the process's while installed */
    before = native_unlock.size();
    call(thunk_dos_UnLock, gave);                         /* the relinquished lock can be cleaned up */
    CHECK(native_unlock.size() == before + 1 && native_unlock.back() == home_native && ctx.handles[(gave - M68KEMU_HANDLE_BASE) / 4] == BNULL);
    BPTR newhome_native = m68k_bptr_in(&ctx, newhome);
    ctx.lock_refused_said = FALSE;
    call(thunk_dos_UnLock, newhome);                      /* installed: not the program's to free */
    CHECK(native_unlock.size() == before + 1 && logs.back().find("a borrowed lock") != std::string::npos);
    calls = native_exall.size();
    CHECK(exall(newhome) == DOSFALSE && io_err == ERROR_NO_MORE_ENTRIES && native_exall.back() == newhome_native);   /* still readable */
    /* 12b: the next exchange gives the installed lock back as the program's again */
    ULONG o2 = call(thunk_dos_Lock, 0x200, (ULONG)-2);
    CHECK(call(thunk_dos_SetProgramDir, o2) == newhome && ctx.handle_lock[(newhome - M68KEMU_HANDLE_BASE) / 4] == M68KEMU_LOCK_OWNED
          && ctx.handle_lock[(o2 - M68KEMU_HANDLE_BASE) / 4] == M68KEMU_LOCK_BORROWED);
    call(thunk_dos_UnLock, newhome);
    CHECK(native_unlock.size() == before + 2 && native_unlock.back() == newhome_native);
    /* 12c: putting in the directory that is already in keeps it the process's */
    CHECK(call(thunk_dos_SetProgramDir, o2) == o2 && ctx.handle_lock[(o2 - M68KEMU_HANDLE_BASE) / 4] == M68KEMU_LOCK_BORROWED);
    /* 12d: a lock put in that the program did not own (a match level's) comes back with the mark it had, never as the program's */
    ULONG lv3 = m68k_lock_borrowed(&ctx, 0x6900);
    CHECK(call(thunk_dos_SetProgramDir, lv3) == o2 && ctx.handle_lock[(o2 - M68KEMU_HANDLE_BASE) / 4] == M68KEMU_LOCK_OWNED && ts_a.home_borrowed == 0x6900);
    ULONG o3 = call(thunk_dos_Lock, 0x200, (ULONG)-2);
    CHECK(call(thunk_dos_SetProgramDir, o3) == lv3 && ctx.handle_lock[(lv3 - M68KEMU_HANDLE_BASE) / 4] == M68KEMU_LOCK_BORROWED && ts_a.home_borrowed == 0);
    before = native_unlock.size(); ctx.lock_refused_said = FALSE;
    call(thunk_dos_UnLock, lv3);
    CHECK(native_unlock.size() == before);
    ULONG odd = m68k_native_out(&ctx, reinterpret_cast<APTR>(IPTR(0x7bc40)));   /* a value of another kind put in */
    CHECK(call(thunk_dos_SetProgramDir, odd) == o3 && call(thunk_dos_SetProgramDir, o3) == odd && ctx.handle_lock[(odd - M68KEMU_HANDLE_BASE) / 4] == 0);
    CHECK(call(thunk_dos_SetProgramDir, 0) == o3 && ctx.handle_lock[(o3 - M68KEMU_HANDLE_BASE) / 4] == M68KEMU_LOCK_OWNED && call(thunk_dos_SetProgramDir, 0) == 0);
    /* CurrentDir() preserves the marks of existing handles (9 and 11c). */

    /* 13: the Workbench argument locks go back with the startup message, on the program's reply */
    WBArg wargs[3] = { { 0x6400, nullptr }, { 0x6500, nullptr }, { 0x6600, nullptr } };
    WBStartup wbs = { {}, 3, wargs };
    ULONG own_arg = m68k_lock_out(&ctx, 0x6600);         /* the program holds that one as its own */
    ULONG wa0 = m68k_lock_borrowed(&ctx, 0x6400), wa1 = m68k_lock_borrowed(&ctx, 0x6500), wa2 = m68k_lock_borrowed(&ctx, 0x6600);
    CHECK(wa2 == own_arg && ctx.handle_lock[(wa2 - M68KEMU_HANDLE_BASE) / 4] == M68KEMU_LOCK_OWNED);
    ctx.wb_startup = &wbs.sm_Message; ctx.wb_m68k = 0x700; ctx.wb_args = 0x720; ctx.wb_argsize = 24;
    calls = native_exall.size();
    CHECK(exall(wa0) == DOSFALSE && io_err == ERROR_NO_MORE_ENTRIES && native_exall.size() == calls + 1 && native_exall.back() == 0x6400);
    CHECK(!m68k_wbstartup_reply(&ctx, 0x704) && replied.empty() && m68k_bptr_in(&ctx, wa0) == 0x6400);   /* another message: nothing */
    CHECK(m68k_wbstartup_reply(&ctx, 0x700) && replied.size() == 1 && replied[0] == &wbs.sm_Message && ctx.wb_startup == nullptr && ctx.wb_m68k == 0);
    CHECK(m68k_bptr_in(&ctx, wa0) == BNULL && m68k_bptr_in(&ctx, wa1) == BNULL && ctx.handle_lock[(wa0 - M68KEMU_HANDLE_BASE) / 4] == 0);
    CHECK(m68k_bptr_in(&ctx, own_arg) == 0x6600 && ctx.handle_lock[(own_arg - M68KEMU_HANDLE_BASE) / 4] == M68KEMU_LOCK_OWNED);   /* the program's own stays */
    calls = native_exall.size(); ctx.lock_read_refused_said = FALSE;
    CHECK(exall(wa1) == DOSFALSE && io_err == ERROR_INVALID_LOCK && native_exall.size() == calls && logs.back().find("a released or unused handle") != std::string::npos);

    /* 13b: the program ended with the message unreplied (queued or taken): the same retirement before Workbench gets it back */
    WBArg wargs2[1] = { { 0x6700, nullptr } };
    WBStartup wbs2 = { {}, 1, wargs2 };
    ULONG wb2 = m68k_lock_borrowed(&ctx, 0x6700);
    ctx.wb_startup = &wbs2.sm_Message; ctx.wb_m68k = 0x740; ctx.wb_queued = TRUE;
    m68k_wbstartup_done(&ctx);
    CHECK(removed == 1 && replied.size() == 2 && replied[1] == &wbs2.sm_Message && m68k_bptr_in(&ctx, wb2) == BNULL && ctx.wb_startup == nullptr);
    CHECK(destroyed_unlocked == 1 && ctx.gil.depth == 0 && gil_max >= 1);   /* the end path holds the lock (the reply path in 13 ran from a thunk, which holds it) */

    /* 13c: a message the program never took made no marks: nothing is retired for it */
    WBArg wargs3[1] = { { 0x6800, nullptr } };
    WBStartup wbs3 = { {}, 1, wargs3 };
    ULONG other_borrow = m68k_lock_borrowed(&ctx, 0x6800);   /* the same native value, borrowed by another route */
    ctx.wb_startup = &wbs3.sm_Message; ctx.wb_m68k = 0; ctx.wb_queued = TRUE;
    m68k_wbstartup_done(&ctx);
    CHECK(replied.size() == 3 && m68k_bptr_in(&ctx, other_borrow) == 0x6800 && ctx.handle_lock[(other_borrow - M68KEMU_HANDLE_BASE) / 4] == M68KEMU_LOCK_BORROWED);
    m68k_wbstartup_done(&ctx);                              /* nothing left to reply */
    CHECK(replied.size() == 3);
    /* 14: the program (A) and a child (B) share the context; each exchange is its own */
    ULONG la = m68k_lock_borrowed(&ctx, 0x6a00);              /* a match level's lock A puts in */
    ULONG ob = call(thunk_dos_Lock, 0x200, (ULONG)-2);         /* B's own lock */
    ULONG oa = call(thunk_dos_Lock, 0x200, (ULONG)-2);
    BPTR a_home = proc_a.pr_HomeDir;
    CHECK(call(thunk_dos_SetProgramDir, la) == 0 && ts_a.home_borrowed == 0x6a00);   /* A's directory was NULL after 12 */
    cur_proc = &proc_b; cur_ts = &ts_b;
    ULONG b_home = call(thunk_dos_GetProgramDir, 0);
    CHECK(m68k_bptr_in(&ctx, b_home) == 0x70 && ctx.handle_lock[(b_home - M68KEMU_HANDLE_BASE) / 4] == M68KEMU_LOCK_BORROWED);
    CHECK(call(thunk_dos_SetProgramDir, ob) == b_home && ctx.handle_lock[(b_home - M68KEMU_HANDLE_BASE) / 4] == M68KEMU_LOCK_OWNED
          && ctx.handle_lock[(ob - M68KEMU_HANDLE_BASE) / 4] == M68KEMU_LOCK_BORROWED && ts_b.home_borrowed == 0 && ts_a.home_borrowed == 0x6a00);
    cur_proc = &proc_a; cur_ts = &ts_a;
    CHECK(call(thunk_dos_SetProgramDir, oa) == la && ctx.handle_lock[(la - M68KEMU_HANDLE_BASE) / 4] == M68KEMU_LOCK_BORROWED);   /* A's borrowed lock is not made A's */
    CHECK(proc_a.pr_HomeDir == m68k_bptr_in(&ctx, oa) && a_home != proc_a.pr_HomeDir);

    /* 14b: B ends: its program directory handle goes (DosEntry frees it next); A's and the program's own locks stay */
    cur_proc = &proc_b; cur_ts = &ts_b;
    ULONG pd_b = call(thunk_dos_GetProgramDir, 0);
    CHECK(pd_b == ob);
    ULONG xb = call(thunk_dos_Lock, 0x200, (ULONG)-2);
    ULONG cd_b = call(thunk_dos_CurrentDir, xb);              /* B's current directory, held as B's own after a CurrentDir() round trip */
    CHECK(m68k_bptr_in(&ctx, cd_b) == 0x71 && call(thunk_dos_CurrentDir, cd_b) == xb && proc_b.pr_CurrentDir == 0x71);
    call(thunk_dos_UnLock, xb);
    m68k_gil_hold(&ctx);   /* child_entry already owns the GIL */
    ULONG depth0 = ctx.gil.depth; gil_max = 0;
    m68k_home_done(&ctx, ts_b.home_borrowed);
    CHECK(ctx.gil.depth == depth0 && gil_max == depth0 + 1);    /* under the program's lock, nested where a child holds it */
    m68k_gil_unhold(&ctx);
    CHECK(ctx.gil.depth == 0);
    CHECK(m68k_bptr_in(&ctx, ob) == BNULL && ctx.handle_lock[(ob - M68KEMU_HANDLE_BASE) / 4] == 0);
    CHECK(m68k_bptr_in(&ctx, cd_b) == BNULL);                  /* PRF_FREECURRDIR: DosEntry frees it too, whatever its mark */
    CHECK(m68k_bptr_in(&ctx, b_home) == 0x70 && ctx.handle_lock[(b_home - M68KEMU_HANDLE_BASE) / 4] == M68KEMU_LOCK_OWNED);   /* given up to B's code: its own */
    CHECK(m68k_bptr_in(&ctx, oa) != BNULL && ctx.handle_lock[(oa - M68KEMU_HANDLE_BASE) / 4] == M68KEMU_LOCK_BORROWED);         /* A's installed directory */
    calls = native_exall.size(); ctx.lock_read_refused_said = FALSE;
    CHECK(exall(ob) == DOSFALSE && io_err == ERROR_INVALID_LOCK && native_exall.size() == calls);
    cur_proc = &proc_a; cur_ts = &ts_a;

    /* 14c: the value DOS takes and the claim checked come from one slot: an unaligned handle of an owned lock is put in and borrowed */
    ULONG ou = call(thunk_dos_Lock, 0x200, (ULONG)-2);
    BPTR ou_native = m68k_bptr_in(&ctx, ou);
    CHECK(call(thunk_dos_SetProgramDir, ou + 1) == oa && proc_a.pr_HomeDir == ou_native && ctx.handle_lock[(ou - M68KEMU_HANDLE_BASE) / 4] == M68KEMU_LOCK_BORROWED);
    before = native_unlock.size(); ctx.lock_refused_said = FALSE;
    call(thunk_dos_UnLock, ou);
    CHECK(native_unlock.size() == before);
    /* 14d: a non-handle value (an address in the program's memory) put in makes no claim and marks no slot */
    CHECK(call(thunk_dos_SetProgramDir, 0x80) == ou && ctx.handle_lock[(ou - M68KEMU_HANDLE_BASE) / 4] == M68KEMU_LOCK_OWNED && ts_a.home_borrowed != 0);
    /* 14e: the program runs in the caller's process and RunHunk put in no directory: the caller's is never given to the
       program as its own, and nothing of it goes at the end; the current directory is not touched either */
    proc_a.pr_HomeDir = 0x7400; proc_a.pr_CurrentDir = 0x7300; proc_a.pr_Flags = PRF_FREECURRDIR;
    ULONG cda = m68k_lock_out(&ctx, 0x7300);
    m68k_home_caller_set(&ctx, BNULL);
    CHECK(ctx.home_kept == 0x7400);
    ULONG pk = call(thunk_dos_GetProgramDir, 0);
    ULONG o5 = call(thunk_dos_Lock, 0x200, (ULONG)-2);
    CHECK(call(thunk_dos_SetProgramDir, o5) == pk && ctx.handle_lock[(pk - M68KEMU_HANDLE_BASE) / 4] == M68KEMU_LOCK_BORROWED);   /* still the caller's */
    before = native_unlock.size(); ctx.lock_refused_said = FALSE;
    call(thunk_dos_UnLock, pk);
    CHECK(native_unlock.size() == before);                     /* only the caller frees it, by its value */
    CHECK(call(thunk_dos_SetProgramDir, pk) == o5 && ctx.handle_lock[(o5 - M68KEMU_HANDLE_BASE) / 4] == M68KEMU_LOCK_OWNED);   /* put back: the program's lock is its own again */
    m68k_home_caller_done(&ctx, BNULL);
    CHECK(m68k_bptr_in(&ctx, pk) == 0x7400 && m68k_bptr_in(&ctx, cda) == 0x7300 && ctx.home_kept == 0 && ctx.gil.depth == 0);
    /* 14e2: RunHunk put in homeDir: an exchange does not hand it to the program; at the end exactly homeDir's slot goes */
    proc_a.pr_HomeDir = 0x7500;                                 /* SetProgramDir(homeDir) done natively by RunHunk */
    m68k_home_caller_set(&ctx, 0x7500);
    ULONG hh = call(thunk_dos_GetProgramDir, 0);
    ULONG o6 = call(thunk_dos_Lock, 0x200, (ULONG)-2);
    CHECK(call(thunk_dos_SetProgramDir, o6) == hh && ctx.handle_lock[(hh - M68KEMU_HANDLE_BASE) / 4] == M68KEMU_LOCK_BORROWED
          && ctx.handle_lock[(o6 - M68KEMU_HANDLE_BASE) / 4] == M68KEMU_LOCK_BORROWED);
    gil_max = 0;
    m68k_home_caller_done(&ctx, 0x7500);
    CHECK(m68k_bptr_in(&ctx, hh) == BNULL && m68k_bptr_in(&ctx, o6) != BNULL && m68k_bptr_in(&ctx, pk) == 0x7400 && gil_max == 1 && ctx.gil.depth == 0);
    proc_a.pr_HomeDir = 0x7400;                                 /* RunHunk put the caller's back (o6 is not freed natively) */
    /* 14f: GetProgramDir() never marks a value put in that the program did not own: another kind stays unmarked, a retired lock is not revived */
    ULONG odd2 = m68k_native_out(&ctx, reinterpret_cast<APTR>(IPTR(0x7bc80)));
    call(thunk_dos_SetProgramDir, odd2);
    CHECK(call(thunk_dos_GetProgramDir, 0) == odd2 && ctx.handle_lock[(odd2 - M68KEMU_HANDLE_BASE) / 4] == 0);
    calls = native_exall.size();
    CHECK(exall(odd2) == DOSFALSE && io_err == ERROR_INVALID_LOCK && native_exall.size() == calls);
    ULONG lr = m68k_lock_borrowed(&ctx, 0x6b00);
    call(thunk_dos_SetProgramDir, lr);
    m68k_bptr_drop_native(&ctx, 0x6b00);                       /* MatchNext freed that level's lock while it was put in */
    ULONG back2 = call(thunk_dos_GetProgramDir, 0);
    CHECK(m68k_bptr_in(&ctx, back2) == 0x6b00 && ctx.handle_lock[(back2 - M68KEMU_HANDLE_BASE) / 4] == 0 && exall(back2) == DOSFALSE && io_err == ERROR_INVALID_LOCK);
    /* 15: a process that ends with a directory put in from a value it did not own: DosEntry must not free it, so it is taken
       out natively and its slot stays for its owner; the main task's foreign directory is still known after its state went */
    Process proc_c = { { { nullptr, nullptr, NT_PROCESS } }, 0x7700, 0, 0 };
    M68KTaskState ts_c = {};
    cur_proc = &proc_c; cur_ts = &ts_c;
    ULONG lf = m68k_lock_borrowed(&ctx, 0x6c00);
    CHECK(call(thunk_dos_SetProgramDir, lf) != 0 && ts_c.home_borrowed == 0x6c00 && proc_c.pr_HomeDir == 0x6c00);
    m68k_home_done(&ctx, ts_c.home_borrowed);
    CHECK(proc_c.pr_HomeDir == 0 && m68k_bptr_in(&ctx, lf) == 0x6c00 && ctx.handle_lock[(lf - M68KEMU_HANDLE_BASE) / 4] == M68KEMU_LOCK_BORROWED && ctx.gil.depth == 0);
    ctx.tasks[0].home_borrowed = 0x6c00;
    CHECK(m68k_main_home_borrowed(&ctx) == 0x6c00);
    ctx.tasks[0].home_borrowed = 0;
    cur_proc = &proc_a; cur_ts = &ts_a;
    /* 15b: the end path reads the startup message under the lock: nothing left means nothing replied, the lock balanced */
    size_t rep0 = replied.size();
    ctx.wb_startup = nullptr;
    m68k_wbstartup_done(&ctx);
    CHECK(replied.size() == rep0 && ctx.gil.depth == 0);
    std::printf("m68kemu lock boundary: %u checks, 0 failed\n", checks);
    return 0;
}
