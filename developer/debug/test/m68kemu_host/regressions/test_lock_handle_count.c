/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    Host fixture for a lock handle the program holds more than once,
    through the production handle table and lock helpers of
    m68kemu_runtime.c, the Lock, UnLock, Examine, Open and Close thunks of
    m68kemu_thunks.c, and DupLock, ParentDir, CreateDir, DupLockFromFH,
    ParentOfFH, OpenFromLock and AssignLock of m68kemu_thunks_gen.c. Native
    DOS is a mock handler that returns the same lock for the same object,
    as a handler does that shares one lock structure between shared locks,
    and counts its holders. The program gets one handle for both holds: it
    stays valid until the program has freed it as many times as it was
    given it, every UnLock reaches native DOS, and one more is refused. A
    lock held once, a reused slot, a borrowed lock and file handles behave
    as before; a call that takes the lock (OpenFromLock, AssignLock) takes
    one hold.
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

#define TRUE  1
#define FALSE 0
#define BNULL ((BPTR)0)
#define NT_MSGPORT 4
#define SHARED_LOCK (-2)
#define EXCLUSIVE_LOCK (-1)
#define MODE_OLDFILE 1005
#define MEMF_CLEAR (1UL << 16)
#define M68KEMU_MAX_HANDLES 1024
#define M68KEMU_HANDLE_BASE 0x7F000000UL
#define BADDR(b) ((APTR)((IPTR)(b) << 2))
#define MKBADDR(p) ((BPTR)(IPTR)(p) >> 2)
#define THUNK_D(n) M68KEmu_GetD(cpu, n)

struct M68KEmuContext
{
    UBYTE *mem;
    ULONG mem_size;
    ULONG pc_ring[512];
    ULONG pc_ring_pos;
    BPTR *handles;
    ULONG num_handles;
    UBYTE handle_lock[M68KEMU_MAX_HANDLES];
    UWORD handle_owned[M68KEMU_MAX_HANDLES];   /* used by the tree that counts holds */
    BOOL lock_refused_said;
    BOOL lock_read_refused_said;
};

struct FakeCpu { ULONG d[8]; };
static struct M68KEmuContext ctx;
static UBYTE arena[0x1000];
static char last_log[512];
static unsigned log_count;

static void *AllocVec(size_t n, ULONG flags) { (void)flags; return calloc(1, n); }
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
static void UnLock(BPTR b)
{
    int k = obj_of(b);
    native_unlocks++;
    if (k >= 0)
    {
        holders[k]--;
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

#include "defines.inc"
#include "protos.inc"
#include "runtime.inc"
#include "thunks.inc"
#include "gen.inc"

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

int main(void)
{
    ULONG h, h2, w, f1, f2, fh, b;
    unsigned before;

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
       goes with the program's last hold */
    b = m68k_lock_borrowed(&ctx, obj_lock[OBJ_WB]);
    CHECK(call(thunk_dos_DupLock, b, 0) == b);
    CHECK(call(thunk_dos_DupLock, b, 0) == b);
    release_all(b, OBJ_WB, 2);
    m68k_lock_retire(&ctx, obj_lock[OBJ_WB]);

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

    printf("lock handle count: %u checks passed\n", checks);
    free(ctx.handles);
    return 0;
}
