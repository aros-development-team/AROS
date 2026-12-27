/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    Desc: m68kemu.library - native BPTR handles, call ring dump,
          watchdog and log
*/

#include <exec/types.h>
#include <exec/memory.h>
#include <exec/ports.h>
#include <proto/exec.h>
#include <proto/dos.h>
#include <dos/bptr.h>
#include <dos/dosextens.h>
#include <aros/debug.h>
#include <hardware/intbits.h>
#include <stddef.h>
#include <string.h>
#include <stdio.h>

#include "m68kemu_intern.h"
#include "m68kemu_offsets.h"
#include "m68kemu_thunks.h"

/* ── Native BPTR handles ──────────────────────────────────────────────
   A native BPTR is a 64-bit pointer on this side and cannot travel through
   a 32-bit m68k register. The m68k side gets an index into a table instead;
   the same native BPTR always maps to the same handle. Values outside the
   handle range are m68k BPTRs into containment (BSTRs, in-memory seglists)
   and translate by address. */

ULONG m68k_bptr_out(struct M68KEmuContext *ctx, BPTR b)
{
    ULONG i, free_slot = (ULONG)-1;

    if (b == BNULL)
        return 0;
    if (!ctx->handles)
    {
        ctx->handles = AllocVec(M68KEMU_MAX_HANDLES * sizeof(BPTR), MEMF_CLEAR);
        if (!ctx->handles)
            return 0;
    }
    for (i = 0; i < ctx->num_handles; i++)
    {
        if (ctx->handles[i] == b)
            return M68KEMU_HANDLE_BASE + i * 4;
        if (ctx->handles[i] == BNULL && free_slot == (ULONG)-1)
            free_slot = i;
    }
    if (free_slot == (ULONG)-1)
    {
        if (ctx->num_handles >= M68KEMU_MAX_HANDLES)
        {
            bug("[m68kemu] out of BPTR handles\n");
            return 0;
        }
        free_slot = ctx->num_handles++;
    }
    ctx->handles[free_slot] = b;
    ctx->handle_lock[free_slot] = 0;   /* a new handle is not marked as a lock until a lock call says so */
    return M68KEMU_HANDLE_BASE + free_slot * 4;
}

/* Every release of a slot goes through here. The count of releases
   tells a holder of a handle value whether the slot still holds what it
   held, also when native memory handed the same address out again */
static void handle_slot_release(struct M68KEmuContext *ctx, ULONG i)
{
    ctx->handles[i] = BNULL;
    ctx->handle_lock[i] = 0;
    ctx->handle_releases[i]++;
}

/* Slot i holds a lock nobody of the program holds or lends any more: it
   goes, unless native DOS still uses the same lock for a process of the
   program or for the pending Workbench arguments (a handler that returns
   one lock structure for all shared locks on an object, as RAM: does).
   Then the slot stays, borrowed, so the handle the program was given for
   it stays valid and is not handed out again for another value. taken:
   native DOS took the program's last hold and the lock lives on */
static void lock_slot_end(struct M68KEmuContext *ctx, ULONG i, BOOL taken)
{
    if (m68k_lock_in_use(ctx, ctx->handles[i], taken))
    {
        ctx->handle_lock[i] = M68KEMU_LOCK_BORROWED;
        return;
    }
    handle_slot_release(ctx, i);
}

/* The program's last hold on slot i goes. A lock lent to the program
   before it took a hold of its own (the slot was borrowed, or was marked
   borrowed again by its lender since) is still its lender's: the slot
   falls back to borrowed until the lender gives it back */
static void lock_hold_end(struct M68KEmuContext *ctx, ULONG i, BOOL taken)
{
    if (ctx->handle_lock[i] == M68KEMU_LOCK_OWNED && ctx->handle_lent[i])
    {
        ctx->handle_lock[i] = M68KEMU_LOCK_BORROWED;
        ctx->handle_lent[i] = 0;
        return;
    }
    lock_slot_end(ctx, i, taken);
}

/* A borrowed lock its owner takes back (Workbench, with the reply
   to its startup message): the slot goes, so the value is neither read nor
   passed on later; a slot that holds the lock as the program's own stays,
   no longer lent */
void m68k_lock_retire(struct M68KEmuContext *ctx, BPTR b)
{
    ULONG i;

    if (b == BNULL || !ctx->handles)
        return;
    for (i = 0; i < ctx->num_handles; i++)
        if (ctx->handles[i] == b)
        {
            if (ctx->handle_lock[i] == M68KEMU_LOCK_BORROWED)
                lock_slot_end(ctx, i, FALSE);
            else if (ctx->handle_lock[i] == M68KEMU_LOCK_OWNED)
                ctx->handle_lent[i] = 0;
            return;
        }
}

/* Native DOS freed a lock of its own (the lock of a pattern match level
   at MatchNext or MatchEnd, the lock a DevProc made for itself): a slot
   that holds the value borrowed or unmarked goes, so the value is neither
   passed on later nor taken for a lock if native memory hands the same
   address out again. A slot the program owns stays as it is. Native's
   lock has the value of a lock the program owns only when the handler
   shares one structure between shared locks, and then the program's
   holds keep the structure alive: its handle and its count are its own,
   no longer lent */
void m68k_lock_native_freed(struct M68KEmuContext *ctx, BPTR b)
{
    ULONG i;

    if (b == BNULL || !ctx->handles)
        return;
    for (i = 0; i < ctx->num_handles; i++)
        if (ctx->handles[i] == b)
        {
            if (ctx->handle_lock[i] != M68KEMU_LOCK_OWNED)
                lock_slot_end(ctx, i, FALSE);
            else
                ctx->handle_lent[i] = 0;
            return;
        }
}

/* Native DOS took a value the program held (OpenFromLock, AssignLock, a
   process that took its lock): the slot that holds it goes, so the value
   is neither passed on later nor taken for a lock if native memory hands
   the same address out again. A lock the program was given more than
   once is shared by native DOS, which counts its holders, so it is still
   alive: the call took one hold, and the slot stays for the others */
void m68k_bptr_drop_native(struct M68KEmuContext *ctx, BPTR b)
{
    ULONG i;

    if (b == BNULL || !ctx->handles)
        return;
    for (i = 0; i < ctx->num_handles; i++)
        if (ctx->handles[i] == b)
        {
            if (ctx->handle_lock[i] == M68KEMU_LOCK_OWNED && ctx->handle_owned[i] > 1)
            {
                ctx->handle_owned[i]--;
                return;
            }
            lock_hold_end(ctx, i, TRUE);
            return;
        }
}

/* Native DOS (DosEntry with PRF_FREECURRDIR) wants to free a lock the
   program installed with CurrentDir(). Consume one owned hold and return
   TRUE only when the program still owns a live hold on b; otherwise return
   FALSE (leaving borrowed or unmarked slots intact for their real owner)
   so the caller detaches pr_CurrentDir before DosEntry runs. */
BOOL m68k_lock_take_owned(struct M68KEmuContext *ctx, BPTR b)
{
    ULONG i;

    if (b == BNULL || !ctx->handles)
        return FALSE;
    for (i = 0; i < ctx->num_handles; i++)
        if (ctx->handles[i] == b)
        {
            if (ctx->handle_lock[i] != M68KEMU_LOCK_OWNED)
                return FALSE;
            if (ctx->handle_owned[i] > 1)
            {
                ctx->handle_owned[i]--;
                return TRUE;
            }
            lock_hold_end(ctx, i, FALSE);
            return TRUE;
        }
    return FALSE;
}

/* A lock a DOS call hands to the program: its handle is marked as owned
   (also a lock the program saw borrowed before, such as the old program
   directory SetProgramDir() gives up to it). Native DOS can return a
   lock the program already owns (a handler that shares one structure
   between shared locks): the handle is the same and counts one more hold */
ULONG m68k_lock_out(struct M68KEmuContext *ctx, BPTR b)
{
    ULONG v = m68k_bptr_out(ctx, b);

    if (v)
    {
        ULONG i = (v - M68KEMU_HANDLE_BASE) / 4;

        if (ctx->handle_lock[i] != M68KEMU_LOCK_OWNED)
        {
            ctx->handle_lent[i] = ctx->handle_lock[i] == M68KEMU_LOCK_BORROWED;   /* still its lender's too */
            ctx->handle_lock[i] = M68KEMU_LOCK_OWNED;
            ctx->handle_owned[i] = 1;
        }
        else if (ctx->handle_owned[i] < 0xFFFF)
            ctx->handle_owned[i]++;
    }
    return v;
}

/* A lock a process gives up to the program (the current directory or
   program directory it exchanges out): the program's, as m68k_lock_out()
   makes it, and no longer lent by that process */
ULONG m68k_lock_taken(struct M68KEmuContext *ctx, BPTR b)
{
    ULONG v = m68k_lock_out(ctx, b);

    if (v)
        ctx->handle_lent[(v - M68KEMU_HANDLE_BASE) / 4] = 0;
    return v;
}

/* Keep the mark of an existing handle, including an unmarked handle. */
static ULONG lock_current_out(struct M68KEmuContext *ctx, BPTR b, UBYTE mark)
{
    ULONG v;

    if (b == BNULL)
        return 0;
    if (ctx->handles)
        for (ULONG i = 0; i < ctx->num_handles; i++)
            if (ctx->handles[i] == b)
                return M68KEMU_HANDLE_BASE + i * 4;

    v = m68k_bptr_out(ctx, b);
    if (v)
    {
        ctx->handle_lock[(v - M68KEMU_HANDLE_BASE) / 4] = mark;
        ctx->handle_owned[(v - M68KEMU_HANDLE_BASE) / 4] = 1;   /* read only while owned */
        ctx->handle_lent[(v - M68KEMU_HANDLE_BASE) / 4] = 0;
    }
    return v;
}

/* An unseen lock returned by a successful exchange is now the program's. */
ULONG m68k_lock_current(struct M68KEmuContext *ctx, BPTR b)
{
    return lock_current_out(ctx, b, M68KEMU_LOCK_OWNED);
}

/* On refusal the old lock stays installed, so a new handle is borrowed. */
ULONG m68k_lock_current_unchanged(struct M68KEmuContext *ctx, BPTR b)
{
    return lock_current_out(ctx, b, M68KEMU_LOCK_BORROWED);
}

/* A lock the program may read but not free, whose life m68kemu sees
   end (the program directory, a Workbench argument's lock, the lock of a
   pattern match level, the lock a DevProc made for itself): its handle is
   marked as borrowed, unless the program holds the same lock as its own;
   then it is lent as well, so it falls back to borrowed with the last
   hold of the program's */
ULONG m68k_lock_borrowed(struct M68KEmuContext *ctx, BPTR b)
{
    ULONG v = m68k_bptr_out(ctx, b);

    if (v && !ctx->handle_lock[(v - M68KEMU_HANDLE_BASE) / 4])
        ctx->handle_lock[(v - M68KEMU_HANDLE_BASE) / 4] = M68KEMU_LOCK_BORROWED;
    else if (v && ctx->handle_lock[(v - M68KEMU_HANDLE_BASE) / 4] == M68KEMU_LOCK_OWNED)
        ctx->handle_lent[(v - M68KEMU_HANDLE_BASE) / 4] = 1;
    return v;
}

/* The native lock behind a value the program gives back to free it:
   NULL stays NULL; otherwise only a live handle an owned lock call handed out.
   *ok is FALSE for anything else (a released or empty handle, a handle
   that holds another kind of value, an address in the program's memory,
   an unaligned value, or a borrowed lock); such a value is not passed
   to native code and its slot is left as it is. */
BPTR m68k_lock_in(struct M68KEmuContext *ctx, ULONG v, BOOL *ok)
{
    *ok = TRUE;
    if (v == 0)
        return BNULL;
    if (v >= M68KEMU_HANDLE_BASE && v < M68KEMU_HANDLE_BASE + M68KEMU_MAX_HANDLES * 4 && !((v - M68KEMU_HANDLE_BASE) & 3))
    {
        ULONG i = (v - M68KEMU_HANDLE_BASE) / 4;

        if (ctx->handles && i < ctx->num_handles && ctx->handles[i] != BNULL && ctx->handle_lock[i] == M68KEMU_LOCK_OWNED)
            return ctx->handles[i];
    }
    *ok = FALSE;
    return BNULL;
}

/* The program freed a lock m68k_lock_in() accepted, and native UnLock()
   has had it: one hold goes; with the last the slot goes back to its
   lender or goes (lock_hold_end) */
void m68k_lock_release(struct M68KEmuContext *ctx, ULONG v)
{
    if (v >= M68KEMU_HANDLE_BASE && v < M68KEMU_HANDLE_BASE + M68KEMU_MAX_HANDLES * 4 && !((v - M68KEMU_HANDLE_BASE) & 3))
    {
        ULONG i = (v - M68KEMU_HANDLE_BASE) / 4;

        if (!ctx->handles || i >= ctx->num_handles)
            return;
        if (ctx->handle_lock[i] == M68KEMU_LOCK_OWNED && ctx->handle_owned[i] > 1)
        {
            ctx->handle_owned[i]--;
            return;
        }
        lock_hold_end(ctx, i, FALSE);
    }
}

/* TRUE iff v is a live owned lock handle holding its last owned reference. */
BOOL m68k_lock_owned_last(struct M68KEmuContext *ctx, ULONG v)
{
    if (v >= M68KEMU_HANDLE_BASE && v < M68KEMU_HANDLE_BASE + M68KEMU_MAX_HANDLES * 4 && !((v - M68KEMU_HANDLE_BASE) & 3))
    {
        ULONG i = (v - M68KEMU_HANDLE_BASE) / 4;

        if (ctx->handles && i < ctx->num_handles && ctx->handles[i] != BNULL &&
            ctx->handle_lock[i] == M68KEMU_LOCK_OWNED && ctx->handle_owned[i] <= 1)
            return TRUE;
    }
    return FALSE;
}

static BOOL lock_memory_valid(APTR ptr, IPTR size)
{
    IPTR addr = (IPTR)ptr;

    return ptr && !(addr & (sizeof(IPTR) - 1)) &&
           addr <= ~(IPTR)0 - (size - 1) &&
           TypeOfMem(ptr) && TypeOfMem((APTR)(addr + (size - 1)));
}

/* Unmarked locks can come from DosList or a shared DevProc. Check the
   native layout before accepting one. A NIL: lock can have no task port. */
static BOOL m68k_filelock_valid(BPTR b)
{
    APTR ptr = BADDR(b);
    struct FileLock lock;

    if (!lock_memory_valid(ptr, sizeof(lock)))
        return FALSE;
    memcpy(&lock, ptr, sizeof(lock));
    if (lock.fl_Access != SHARED_LOCK && lock.fl_Access != EXCLUSIVE_LOCK)
        return FALSE;
    if (lock.fl_Task &&
        (!lock_memory_valid(lock.fl_Task, sizeof(struct MsgPort)) ||
         ((const UBYTE *)lock.fl_Task)[offsetof(struct MsgPort, mp_Node.ln_Type)] != NT_MSGPORT))
        return FALSE;
    if (lock.fl_Volume != BNULL && !lock_memory_valid(BADDR(lock.fl_Volume), 1))
        return FALSE;
    return TRUE;
}

/* ExAll and ExAllEnd take the handler from the lock. Accept live owned and
   borrowed handles, and unmarked handles with a valid native FileLock layout.
   No handle mark changes here. *ok is FALSE for invalid inputs, including NULL. */
BPTR m68k_lock_read(struct M68KEmuContext *ctx, ULONG v, BOOL *ok)
{
    *ok = FALSE;
    if (v >= M68KEMU_HANDLE_BASE && v < M68KEMU_HANDLE_BASE + M68KEMU_MAX_HANDLES * 4 && !((v - M68KEMU_HANDLE_BASE) & 3))
    {
        ULONG i = (v - M68KEMU_HANDLE_BASE) / 4;

        if (ctx->handles && i < ctx->num_handles && ctx->handles[i] != BNULL &&
            (ctx->handle_lock[i] || m68k_filelock_valid(ctx->handles[i])))
        {
            *ok = TRUE;
            return ctx->handles[i];
        }
    }
    return BNULL;
}

/* CurrentDir() also accepts NULL to clear the current directory. */
BPTR m68k_lock_current_in(struct M68KEmuContext *ctx, ULONG v, BOOL *ok)
{
    if (v == 0)
    {
        *ok = TRUE;
        return BNULL;
    }
    return m68k_lock_read(ctx, v, ok);
}

/* One line per context for a refused lock value: the value as the program
   gave it, the caller and why; no native address. One line is kept for
   calls that free a lock and one for calls that read it, so neither hides
   the other */
static void lock_refused_line(struct M68KEmuContext *ctx, ULONG v, const char *what, BOOL *said)
{
    ULONG i = (v - M68KEMU_HANDLE_BASE) / 4;
    BOOL handle = v >= M68KEMU_HANDLE_BASE && v < M68KEMU_HANDLE_BASE + M68KEMU_MAX_HANDLES * 4 && !((v - M68KEMU_HANDLE_BASE) & 3);

    if (*said)
        return;
    *said = TRUE;
    m68k_log(ctx, "%s(%08lx) from %08lx: %s; not passed to native code", what, (unsigned long)v,
             (unsigned long)ctx->pc_ring[(ctx->pc_ring_pos - 2) & 511],
             !handle ? "not a lock handle" : (!ctx->handles || i >= ctx->num_handles || ctx->handles[i] == BNULL) ? "a released or unused handle"
             : ctx->handle_lock[i] == M68KEMU_LOCK_BORROWED ? "a borrowed lock" : "a handle that holds no lock");
}

void m68k_lock_refused(struct M68KEmuContext *ctx, ULONG v, const char *what)
{
    lock_refused_line(ctx, v, what, &ctx->lock_refused_said);
}

void m68k_lock_read_refused(struct M68KEmuContext *ctx, ULONG v, const char *what)
{
    lock_refused_line(ctx, v, what, &ctx->lock_read_refused_said);
}

BPTR m68k_bptr_in(struct M68KEmuContext *ctx, ULONG v)
{
    if (v == 0)
        return BNULL;
    for (struct M68KFileHandle *file = ctx->files; file; file = file->next)
        if ((file->guest >> 2) == v)
            return file->native;
    if (v >= M68KEMU_HANDLE_BASE && v < M68KEMU_HANDLE_BASE + M68KEMU_MAX_HANDLES * 4)
    {
        ULONG i = (v - M68KEMU_HANDLE_BASE) / 4;
        if (ctx->handles && i < ctx->num_handles)
            return ctx->handles[i];
        return BNULL;
    }
    /* an m68k BPTR into containment */
    return MKBADDR(m68k_to_host(ctx, v << 2));
}

/* A pointer that a native function returned, as the program holds it: its
   address when it points into the program's memory, otherwise a handle. A
   native address does not fit a 32-bit register on every target, and where
   it does, as on targets whose memory lies below 4 GB, it can look like an
   address of the program; so the value is never handed out as it is. */
ULONG m68k_native_out(struct M68KEmuContext *ctx, APTR p)
{
    if (!p)
        return 0;
    if ((UBYTE *)p >= ctx->mem && (UBYTE *)p < ctx->mem + ctx->mem_size)
        return (ULONG)((UBYTE *)p - ctx->mem);
    return m68k_bptr_out(ctx, (BPTR)p);
}

void m68k_bptr_drop(struct M68KEmuContext *ctx, ULONG v)
{
    if (v >= M68KEMU_HANDLE_BASE && v < M68KEMU_HANDLE_BASE + M68KEMU_MAX_HANDLES * 4 && !((v - M68KEMU_HANDLE_BASE) & 3))   /* aligned handles only */
    {
        ULONG i = (v - M68KEMU_HANDLE_BASE) / 4;
        if (ctx->handles && i < ctx->num_handles)
            handle_slot_release(ctx, i);
    }
}

/* One line per context for a refused file handle value: the value as the
   program gave it, the caller and why; no native address. */
static void fh_refused_line(struct M68KEmuContext *ctx, ULONG v, const char *what)
{
    ULONG i = (v - M68KEMU_HANDLE_BASE) / 4;
    BOOL handle = v >= M68KEMU_HANDLE_BASE &&
                  v < M68KEMU_HANDLE_BASE + M68KEMU_MAX_HANDLES * 4 &&
                  !((v - M68KEMU_HANDLE_BASE) & 3);

    if (ctx->fh_refused_said)
        return;
    ctx->fh_refused_said = TRUE;
    m68k_log(ctx, "%s(%08lx) from %08lx: %s; not passed to native code",
             what, (unsigned long)v,
             (unsigned long)ctx->pc_ring[(ctx->pc_ring_pos - 2) & 511],
             !handle ? "not a live file handle"
             : (!ctx->handles || i >= ctx->num_handles || ctx->handles[i] == BNULL)
                 ? "a released or unused handle"
                 : "a lock handle");
}

/* The native FileHandle behind a value the program gives to DOS:
   NULL stays NULL; otherwise only a live Open() projection in ctx->files
   or a live non-lock handle in the handle range (borrowed streams,
   OpenFromLock). Anything else (including a closed FileHandle BPTR in
   program memory, an arbitrary guest address, a released handle or a lock
   handle) is logged once per context and becomes BNULL. */
BPTR m68k_fh_in(struct M68KEmuContext *ctx, ULONG v, const char *what)
{
    if (v == 0)
        return BNULL;
    for (struct M68KFileHandle *file = ctx->files; file; file = file->next)
        if ((file->guest >> 2) == v)
            return file->native;
    if (v >= M68KEMU_HANDLE_BASE &&
        v < M68KEMU_HANDLE_BASE + M68KEMU_MAX_HANDLES * 4 &&
        !((v - M68KEMU_HANDLE_BASE) & 3))
    {
        ULONG i = (v - M68KEMU_HANDLE_BASE) / 4;

        if (ctx->handles && i < ctx->num_handles &&
            ctx->handles[i] != BNULL && !ctx->handle_lock[i])
            return ctx->handles[i];
    }
    fh_refused_line(ctx, v, what);
    return BNULL;
}

/* Files returned by Open() have their own mapping. Locks, seglists, and
   other native objects keep using the opaque BPTR table above. Each
   FileHandle has its own port in fh_Type; a closed one leaves its port to
   the next Open(), so a port value the program kept never names memory
   the program got back for something else. */
ULONG m68k_fh_project(struct M68KEmuContext *ctx, BPTR native)
{
    struct M68KFileHandle **link = &ctx->files_closed, *file;
    ULONG port;

    if (ctx->file_token == ~(ULONG)0)
        return 0;
    /* a closed handle's port that a process still has as its console or
       file system port stays out of use (see dos_handler_set()) */
    while ((file = *link) && m68k_port_remembered(ctx, file->port))
        link = &file->next;
    if (file)
        *link = file->next;
    else if (!(file = AllocVec(sizeof(*file), MEMF_CLEAR)))
        return 0;
    file->guest = M68KEmu_HeapAlloc(ctx, M68K_SIZEOF_FILEHANDLE, MEMF_CLEAR);
    if (file->guest && !file->port)
        file->port = M68KEmu_HeapAlloc(ctx, M68K_SIZEOF_MSGPORT, MEMF_CLEAR);
    if (!file->guest || !file->port)
    {
        if (file->guest)
            M68KEmu_HeapFree(ctx, file->guest, M68K_SIZEOF_FILEHANDLE);
        file->guest = 0;
        if (file->port)
        {
            file->next = ctx->files_closed;
            ctx->files_closed = file;
        }
        else
            FreeVec(file);
        return 0;
    }
    /* An idle guest port. PutMsg dispatches it directly. */
    port = file->port;
    memset(ctx->mem + port, 0, M68K_SIZEOF_MSGPORT);
    ctx->mem[port + 8] = NT_MSGPORT;
    ctx->mem[port + 14] = PA_IGNORE;
    m68k_write32(ctx, port + 20, port + 24);
    m68k_write32(ctx, port + 28, port + 20);
    file->native = native;
    file->busy = FALSE;
    file->token = ++ctx->file_token;
    m68k_write32(ctx, file->guest + M68K_FH_PORT, IsInteractive(native));
    m68k_write32(ctx, file->guest + M68K_FH_TYPE, port);
    m68k_write32(ctx, file->guest + M68K_FH_ARG1, file->token);
    file->next = ctx->files;
    ctx->files = file;
    return file->guest >> 2;
}

/* The record whose fh_Type port is this address: a live Open() handle,
   or a closed one keeping its port (native BNULL). NULL for any other. */
struct M68KFileHandle *m68k_fh_port(struct M68KEmuContext *ctx, ULONG port)
{
    struct M68KFileHandle *file;

    if (!port)
        return NULL;
    for (file = ctx->files; file; file = file->next)
        if (file->port == port)
            return file;
    for (file = ctx->files_closed; file; file = file->next)
        if (file->port == port)
            return file;
    return NULL;
}

/* A MsgPort the program gives to native code. The port in fh_Type of an
   Open() handle is in program memory: native gets the port in fh_Type of
   the native file instead, its handler's. The port of a closed handle
   is NULL until a later Open() takes it, then that file's port. */
struct MsgPort *m68k_port_in(struct M68KEmuContext *ctx, ULONG port)
{
    struct M68KFileHandle *file = m68k_fh_port(ctx, port);

    if (file)
        return file->native ? ((struct FileHandle *)BADDR(file->native))->fh_Type : NULL;
    return (struct MsgPort *)m68k_to_host_or_shadow(ctx, port);
}

/* Streams borrowed from DOS keep their opaque handles. A stream selected
   from one of our Open() handles keeps that handle's identity. */
ULONG m68k_fh_stream(struct M68KEmuContext *ctx, BPTR native)
{
    for (struct M68KFileHandle *file = ctx->files; file; file = file->next)
        if (file->native == native)
            return file->guest >> 2;
    return m68k_bptr_out(ctx, native);
}

BOOL m68k_fh_close(struct M68KEmuContext *ctx, ULONG handle)
{
    BPTR native = m68k_fh_in(ctx, handle, "Close");
    struct M68KFileHandle **link = &ctx->files;

    /* Close accepts live projections, opaque file handles and BNULL.
       An ordinary guest BPTR from the shared translator is not a file. */
    if (handle && !native)
    {
        SetIoErr(ERROR_INVALID_LOCK);
        return DOSFALSE;
    }
    if (native)
    {
        if (handle < M68KEMU_HANDLE_BASE)
            while (*link && ((*link)->guest >> 2) != handle)
                link = &(*link)->next;
        else
            while (*link && (*link)->native != native)
                link = &(*link)->next;
    }
    if (native && *link)
    {
        struct M68KFileHandle *file = *link;

        if (file->busy)
        {
            SetIoErr(ERROR_OBJECT_IN_USE);
            return DOSFALSE;
        }
        *link = file->next;
        memset(ctx->mem + file->guest, 0, M68K_SIZEOF_FILEHANDLE);
        M68KEmu_HeapFree(ctx, file->guest, M68K_SIZEOF_FILEHANDLE);
        file->native = BNULL;
        file->guest = file->token = 0;
        file->next = ctx->files_closed;
        ctx->files_closed = file;
    }
    for (ULONG i = 0; native && ctx->handles && i < ctx->num_handles; i++)
        if (ctx->handles[i] == native && !ctx->handle_lock[i])
        {
            m68k_bptr_drop(ctx, M68KEMU_HANDLE_BASE + i * 4);
            break;
        }
    return Close(native);
}

/* the last library calls (M68KEMU_TRACE=end), string compares only counted:
   a loop that walks a list hides the calls that drive it */
void m68k_dump_callring(struct M68KEmuContext *ctx)
{
    ULONG n = ctx->callring_pos < 2048 ? ctx->callring_pos : 2048, cmp = 0, shown = 0;

    for (ULONG i = ctx->callring_pos - n; i < ctx->callring_pos && shown < 200; i++)
    {
        ULONG k = i & 2047;
        if (!strcmp(ctx->callring[k].lib, "utility.library") &&
            (ctx->callring[k].lvo == 162 || ctx->callring[k].lvo == 168))
        {
            cmp++;
            continue;
        }
        if (cmp)
            bug("[m68kemu]   (%lu string compares)\n", (unsigned long)cmp);
        cmp = 0;
        shown++;
        bug("[m68kemu]   %s -%lu d0 %08lx d1 %08lx a0 %08lx a1 %08lx -> %08lx (from %08lx)\n",
            ctx->callring[k].lib, (unsigned long)ctx->callring[k].lvo,
            (unsigned long)ctx->callring[k].d0, (unsigned long)ctx->callring[k].d1,
            (unsigned long)ctx->callring[k].a0, (unsigned long)ctx->callring[k].a1,
            (unsigned long)ctx->callring[k].ret, (unsigned long)ctx->callring[k].from);
    }
    if (cmp)
        bug("[m68kemu]   (%lu string compares)\n", (unsigned long)cmp);
}

/* Diagnostic watchdog (M68KEMU_TRACE set): a native process that prints
   where the emulated CPU is every two seconds, so a stall inside one
   instruction shows up as a frozen count and PC */
#include <dos/dostags.h>
static struct M68KEmuContext *wd_ctx;
static void wd_entry(void)
{
    struct M68KEmuContext *ctx = wd_ctx;
    ULONG last = 0xFFFFFFFF, stuck = 0, ticks = 0;
    while (!ctx->watchdog_quit)
    {
        ULONG ic, pc;
        Delay(100);
        if (ctx->watchdog_quit) break;
        /* M68KEMU_TRACE=end: once the program has sat in one call for ten
           seconds, the calls that led there */
        if (ctx->trace_end && !ctx->trace_calls)
        {
            ic = ctx->icount_lo;
            stuck = ic == last ? stuck + 1 : 0;
            last = ic;
            if (stuck == 5 || ++ticks == 30)
            {
                bug("[m68kemu] %s %s, after %lu calls:\n",
                    ctx->program_name[0] ? ctx->program_name : "68k program",
                    stuck == 5 ? "has been in one library call for 10 s" : "is still running at 60 s",
                    (unsigned long)ctx->callring_pos);
                m68k_dump_callring(ctx);
                pc = ctx->pc_ring[(ctx->pc_ring_pos - 1) & 511];
                bug("[m68kemu]   now at pc %08lx (%04x %04x)\n", (unsigned long)pc,
                    (unsigned)m68k_read16(ctx, pc), (unsigned)m68k_read16(ctx, pc + 2));
                for (UWORD l = 0; l < ctx->num_libs; l++)
                    if (pc >= ctx->libs[l].jt_start && pc < ctx->libs[l].m68k_addr)
                        bug("[m68kemu]   in %s -%lu, called from %08lx\n", ctx->libs[l].name[0] ? ctx->libs[l].name : "(library)",
                            (unsigned long)(ctx->libs[l].m68k_addr - pc), (unsigned long)ctx->pc_ring[(ctx->pc_ring_pos - 2) & 511]);
            }
            continue;
        }
        if (!ctx->trace_calls) continue;           /* quiet until the trace starts */
        ic = ctx->icount_lo;
        pc = ctx->pc_ring[(ctx->pc_ring_pos - 1) & 511];
        bug("[m68kemu] WATCHDOG icount %lu%s pc %08lx op %04x %04x vbl %lu irq %d\n",
            (unsigned long)ic, ic == last ? " (STUCK)" : "", (unsigned long)pc,
            (unsigned)m68k_read16(ctx, pc), (unsigned)m68k_read16(ctx, pc + 2),
            (unsigned long)ctx->chipset.vbl_count, !!(ctx->chipset.intreq & INTF_VERTB));
        last = ic;
    }
    ctx->watchdog_quit = FALSE;
}

void m68k_watchdog_start(struct M68KEmuContext *ctx)
{
    wd_ctx = ctx;
    ctx->watchdog_quit = FALSE;
    ctx->watchdog_on = CreateNewProcTags(NP_Entry, (IPTR)wd_entry, NP_Name, (IPTR)"m68kemu watchdog",
                                         NP_Priority, 5, TAG_DONE) != NULL;
}

void m68k_watchdog_stop(struct M68KEmuContext *ctx)
{
    if (!ctx->watchdog_on) return;
    ctx->watchdog_quit = TRUE;
    while (ctx->watchdog_quit) Delay(10);
    ctx->watchdog_on = FALSE;
}

/* Messages about a program (it failed, a library is missing): to the
   system log, which LogDump and the log viewers read, so nothing paints
   over the screen; to the debug output as well while M68KEMU_TRACE is set. */
#include <resources/log.h>
static struct Library *m68k_LogResBase;
#define __LOG_LIBBASE m68k_LogResBase
#include <proto/log.h>
#include <stdarg.h>
#include <stdio.h>
static APTR m68k_loghandle;
static struct Node m68k_lognode = { .ln_Name = (char *)"m68kemu" };

static void m68k_log_v(struct M68KEmuContext *ctx, ULONG type, const char *fmt, va_list ap)
{
    char buf[256];

    vsnprintf(buf, sizeof(buf), fmt, ap);
    if (ctx && ctx->trace_calls)
        bug("[m68kemu] %s\n", buf);
    Forbid();
    if (!m68k_LogResBase)
    {
        m68k_LogResBase = OpenResource("log.resource");
        if (m68k_LogResBase)
            m68k_loghandle = logInitialise(&m68k_lognode);
    }
    Permit();
    if (m68k_LogResBase && m68k_loghandle)
    {
        /* the message is already formatted: plain text, no format arguments */
        char *c;
        for (c = buf; *c; c++)
            if (*c == '%') *c = '?';
        logAddEntryA(type | 20, m68k_loghandle, (CONST_STRPTR)"", (CONST_STRPTR)"m68kemu", 0,
                     (CONST_STRPTR)buf, (RAWARG)NULL);
    }
    else if (!ctx || !ctx->trace_calls)
        bug("[m68kemu] %s\n", buf);
}

void m68k_log(struct M68KEmuContext *ctx, const char *fmt, ...)
{
    va_list ap;

    va_start(ap, fmt);
    m68k_log_v(ctx, LOGF_Flag_Type_Error, fmt, ap);
    va_end(ap);
}

void m68k_log_info(struct M68KEmuContext *ctx, const char *fmt, ...)
{
    va_list ap;

    va_start(ap, fmt);
    m68k_log_v(ctx, LOGF_Flag_Type_Information, fmt, ap);
    va_end(ap);
}
