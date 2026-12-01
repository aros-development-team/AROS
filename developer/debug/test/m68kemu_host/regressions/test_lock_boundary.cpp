/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    Host fixture for the owned file-lock handle boundary through the
    production handle table and lock helpers of m68kemu_runtime.c and the
    Lock, UnLock, CurrentDir, DupLock, ParentDir, OpenFromLock,
    GetProgramDir and AssignLock thunks, with native DOS replaced by opaque
    tokens (no pointer is ever followed): every valid lock route and NULL
    still reach native UnLock; the program directory is not marked owned,
    and OpenFromLock and AssignLock drop the lock on success; handle drops
    require aligned handles, and a lock native DOS frees itself (including
    during a MatchNext step) loses its slot and mark; a released handle, a
    handle whose slot now holds another kind of value, an address in the
    program's memory and an unaligned value are refused without a native
    call and without touching the slot, reported once per context without a
    native address.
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

#define TRUE  1
#define FALSE 0
#define BNULL ((BPTR)0)
#define MEMF_CLEAR (1UL << 16)
#define M68KEMU_MAX_HANDLES 1024
#define M68KEMU_HANDLE_BASE 0x7F000000UL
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
    BOOL lock_refused_said;
};

static UBYTE arena[0x1000];
static M68KEmuContext ctx;
struct AnyPtr { void *p; template <class T> operator T *() const { return static_cast<T *>(p); } };
static AnyPtr AllocVec(size_t n, ULONG) { return AnyPtr{ std::calloc(1, n) }; }
static void *m68k_to_host(M68KEmuContext *c, ULONG a) { return a ? c->mem + a : nullptr; }
static std::vector<std::string> logs;
static void m68k_log(M68KEmuContext *, const char *fmt, ...) { char b[512]; va_list ap; va_start(ap, fmt); std::vsnprintf(b, sizeof(b), fmt, ap); va_end(ap); logs.push_back(b); }
static void bug(const char *, ...) {}

/* native DOS as opaque tokens */
static BPTR next_token = 0x100, cur_dir = 0x50, prog_dir = 0x60;
static std::vector<BPTR> native_unlock;
static BPTR Lock(const char *, LONG) { return next_token += 4; }
static BOOL UnLock(BPTR b) { native_unlock.push_back(b); return TRUE; }
static BPTR CurrentDir(BPTR b) { BPTR old = cur_dir; cur_dir = b; return old; }
static BPTR DupLock(BPTR b) { return b ? next_token += 4 : BNULL; }
static BPTR ParentDir(BPTR b) { return b ? next_token += 4 : BNULL; }
static BPTR GetProgramDir() { return prog_dir; }
static BPTR next_fh = 0x9000;
static BPTR OpenFromLock(BPTR l) { return l ? next_fh += 4 : BNULL; }
static BOOL assign_ok = TRUE;
static BOOL AssignLock(CONST_STRPTR, BPTR) { return assign_ok; }
struct AChain { struct AChain *an_Child; struct AChain *an_Parent; BPTR an_Lock; };   /* the fields anchor_locks_retired reads */
struct AnchorPath { struct AChain *ap_Base; struct AChain *ap_Last; };
struct FakeCpu { ULONG d[8]; };
static ULONG M68KEmu_GetD(void *cpu, int n) { return static_cast<FakeCpu *>(cpu)->d[n]; }

#undef NULL
#define NULL nullptr
#include "runtime.inc"
#include "thunks.inc"
#include "gen.inc"

static unsigned checks;
#define CHECK(condition) do { ++checks; if (!(condition)) { \
    std::fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #condition); std::exit(1); } } while (0)

static IPTR call(IPTR (*f)(M68KEmuContext *, void *), ULONG d1, ULONG d2 = 0, ULONG caller = 0x1234)
{
    FakeCpu c = {};
    c.d[1] = d1; c.d[2] = d2;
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
    CHECK(pd && ctx.handle_lock[(pd - M68KEMU_HANDLE_BASE) / 4] == 0);   /* the program directory is borrowed */
    size_t before = native_unlock.size();
    call(thunk_dos_UnLock, d); call(thunk_dos_UnLock, p); call(thunk_dos_UnLock, old);
    CHECK(native_unlock.size() == before + 3 && native_unlock[before + 2] == 0x50);   /* the old current directory's lock */
    CHECK(call(thunk_dos_CurrentDir, 0) == l);   /* CurrentDir(NULL) gives back the program's lock as a lock handle */
    before = native_unlock.size(); ctx.lock_refused_said = FALSE;
    call(thunk_dos_UnLock, pd);                   /* freeing the borrowed program directory is refused */
    CHECK(native_unlock.size() == before && ctx.handles[(pd - M68KEMU_HANDLE_BASE) / 4] == prog_dir && logs.back().find("a handle that holds no lock") != std::string::npos);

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
    BPTR borrowed = 0x7700;
    ULONG bh = m68k_bptr_out(&ctx, borrowed);           /* a dvp_Lock or an_Lock handed out unmarked */
    CHECK(ctx.handle_lock[(bh - M68KEMU_HANDLE_BASE) / 4] == 0);
    ULONG back = call(thunk_dos_CurrentDir, bh);        /* old = CurrentDir(dp->dvp_Lock) */
    CHECK(call(thunk_dos_CurrentDir, back) == bh && ctx.handle_lock[(bh - M68KEMU_HANDLE_BASE) / 4] == 1);   /* promoted by the round trip */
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
    std::printf("m68kemu lock boundary: %u checks, 0 failed\n", checks);
    return 0;
}
