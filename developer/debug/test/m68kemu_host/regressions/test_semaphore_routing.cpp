/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    Host fixture for the routing of the program's semaphores through the
    production InitSemaphore, ObtainSemaphore, AttemptSemaphore and
    ReleaseSemaphore helpers of m68kemu_tasks.c: a semaphore in the
    program's memory runs there; a native one (a handle, or an address the
    program got for a native structure) goes to native Exec. A semaphore
    the program keeps at the address of a BOOPSI object it holds (a 68k
    class whose instance data starts at the object itself) is the
    program's: native Exec never gets the BOOPSI object as a semaphore.
    The same applies to the address of a BOOPSI class the program holds.
*/
#include <cstdarg>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

using ULONG = uint32_t;
using UWORD = uint16_t;
using WORD = int16_t;
using UBYTE = uint8_t;
using IPTR = uintptr_t;
using BOOL = int;
using APTR = void *;

#define TRUE  1
#define FALSE 0
#define NT_SIGNALSEM 15
#define MEMF_CLEAR (1UL << 16)
#define M68KEMU_HANDLE_BASE 0x7F000000UL

struct SignalSemaphore { int native; };
struct Task { int t; };
struct M68KEmuContext
{
    UBYTE *mem;
    ULONG mem_size;
    BOOL low_guard;
    struct { ULONG m68k_addr; void *native_ptr; UWORD type; } shadow_map[16];
    UWORD num_shadows;
    IPTR *handles;
    ULONG num_handles;
};
struct M68KTaskState { WORD semsig; };

static UBYTE arena[0x10000];
static IPTR handle_table[4];
static M68KEmuContext ctx = { arena, sizeof(arena), 0, {}, 0, handle_table, 4 };
static M68KTaskState ts_main = { -1 };
static Task me_task, peer_task;
static Task *current_task = &me_task;
static Task *FindTask(const void *) { return current_task; }
static ULONG m68k_process_of(M68KEmuContext *, Task *task) { return task == &me_task ? 0x5000 : 0x5100; }
static M68KTaskState *m68k_ts(M68KEmuContext *) { return &ts_main; }
static M68KTaskState *m68k_ts_find(M68KEmuContext *, Task *) { return &ts_main; }
static Task *signalled_task;
static ULONG signalled_mask, waited_mask, contended_sem;
static unsigned waits, delays;
static bool remove_on_wake, grant_on_wake, removed;
static void (*on_semaphore_wait)();
static void Signal(Task *task, ULONG mask) { signalled_task = task; signalled_mask = mask; }
static ULONG Wait(ULONG mask);
static void Delay(ULONG);
static int gil_releases;
static void m68k_gil_release(M68KEmuContext *) { gil_releases++; }

static void m68k_gil_release_wait(struct M68KEmuContext *ctx)
{
    m68k_gil_release(ctx);
}
static void m68k_gil_obtain(M68KEmuContext *) {}
static void m68k_low_write_trap(M68KEmuContext *, ULONG, const char *) {}
static ULONG heap_top = 0x8000;
static ULONG M68KEmu_HeapAlloc(M68KEmuContext *, ULONG size, ULONG) { ULONG a = heap_top; heap_top += (size + 7) & ~7u; return a; }
static void M68KEmu_HeapFree(M68KEmuContext *, ULONG, ULONG) {}

/* native Exec, recorded */
static std::vector<SignalSemaphore *> native_obtain, native_release, native_attempt;
static void ObtainSemaphore(SignalSemaphore *s) { native_obtain.push_back(s); }
static void ObtainSemaphoreShared(SignalSemaphore *s) { native_obtain.push_back(s); }
static BOOL AttemptSemaphore(SignalSemaphore *s) { native_attempt.push_back(s); return TRUE; }
static BOOL AttemptSemaphoreShared(SignalSemaphore *s) { native_attempt.push_back(s); return TRUE; }
static void ReleaseSemaphore(SignalSemaphore *s) { native_release.push_back(s); }

/* the shadow map as m68kemu_thunks.c keeps it: the first entry for an address, of any kind */
static void *shadow_lookup(M68KEmuContext *c, ULONG a)
{
    for (UWORD i = 0; i < c->num_shadows; i++)
        if (c->shadow_map[i].m68k_addr == a)
            return c->shadow_map[i].native_ptr;
    return nullptr;
}
static void add_shadow(ULONG a, void *p, UWORD type)
{
    ctx.shadow_map[ctx.num_shadows].m68k_addr = a;
    ctx.shadow_map[ctx.num_shadows].native_ptr = p;
    ctx.shadow_map[ctx.num_shadows].type = type;
    ctx.num_shadows++;
}

static void list_addtail(M68KEmuContext *ctx, ULONG list, ULONG node);
static ULONG list_remhead(M68KEmuContext *ctx, ULONG list);

#undef NULL
#define NULL nullptr
#include "intern.inc"
static BOOL m68k_task_removed(M68KEmuContext *) { return removed; }

#include "tasks.inc"

#ifdef NO_SEM_AT_BOOPSI
#define SEM_SHADOW_BOBJ   31   /* the sources before the change have no names for them */
#define SEM_SHADOW_BCLASS 32
#endif

static unsigned checks;
#define CHECK(condition) do { ++checks; if (!(condition)) { \
    std::fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #condition); std::exit(1); } } while (0)

static WORD w16(ULONG a) { return (WORD)m68k_read16(&ctx, a); }

static void release_from_owner()
{
    CHECK(current_task == &peer_task && contended_sem);
    current_task = &me_task;
    m68k_sem_release(&ctx, contended_sem);
    current_task = &peer_task;
}

static ULONG Wait(ULONG mask)
{
    waited_mask = mask;
    if (remove_on_wake)
    {
        remove_on_wake = false;
        if (on_semaphore_wait)
            on_semaphore_wait();
        if (grant_on_wake)
            release_from_owner();
        removed = true;
        ++waits;
        return mask;
    }
    if (++waits == 1)
    {
        /* Simulate a private timer wake before the semaphore is granted. */
        CHECK(m68k_read32(&ctx, contended_sem + SS_OWNER) == 0x5000);
    }
    else
    {
        CHECK(waits == 2);
        release_from_owner();
    }
    return mask;
}

static void Delay(ULONG)
{
    ++delays;
    release_from_owner();
}

static ULONG queue_request(ULONG waiter)
{
    const ULONG req = M68KEmu_HeapAlloc(&ctx, SR_SIZE, MEMF_CLEAR);
    m68k_write32(&ctx, req + SR_WAITER, waiter);
    list_addtail(&ctx, contended_sem + SS_WAITQUEUE, req);
    sem_count(&ctx, contended_sem, SS_QUEUECOUNT, 1);
    return req;
}

static void check_empty_queue()
{
    const ULONG list = contended_sem + SS_WAITQUEUE;
    CHECK(m68k_read32(&ctx, list) == list + 4 && m68k_read32(&ctx, list + 8) == list);
}

static ULONG survivor[2];
static constexpr ULONG survivor_task[] = {0x5200, 0x5300};

static void withdraw_from_queue(unsigned position)
{
    const ULONG ss = contended_sem, list = ss + SS_WAITQUEUE;
    current_task = &me_task;
    CHECK(m68k_sem_obtain(&ctx, ss, FALSE, FALSE));
    for (unsigned i = 0; i < position; i++)
        survivor[i] = queue_request(survivor_task[i]);

    on_semaphore_wait = [] {
        for (unsigned i = 0; i < 2; i++)
            if (!survivor[i])
                survivor[i] = queue_request(survivor_task[i]);
    };
    current_task = &peer_task;
    waits = 0;
    grant_on_wake = false;
    remove_on_wake = true;
    CHECK(!m68k_sem_obtain(&ctx, ss, FALSE, FALSE) && waits == 1);
    CHECK(m68k_read32(&ctx, list) == survivor[0] &&
          m68k_read32(&ctx, survivor[0] + 4) == list &&
          m68k_read32(&ctx, survivor[0]) == survivor[1] &&
          m68k_read32(&ctx, survivor[1] + 4) == survivor[0] &&
          m68k_read32(&ctx, survivor[1]) == list + 4 &&
          m68k_read32(&ctx, list + 8) == survivor[1] &&
          w16(ss + SS_NESTCOUNT) == 1 && w16(ss + SS_QUEUECOUNT) == 2);
    removed = false;
    on_semaphore_wait = nullptr;
    release_from_owner();
    CHECK(m68k_read32(&ctx, ss + SS_OWNER) == survivor_task[0] &&
          !m68k_read32(&ctx, survivor[0] + SR_WAITER) && w16(ss + SS_NESTCOUNT) == 1);
    m68k_sem_release(&ctx, ss);
    CHECK(m68k_read32(&ctx, ss + SS_OWNER) == survivor_task[1] &&
          !m68k_read32(&ctx, survivor[1] + SR_WAITER) && w16(ss + SS_NESTCOUNT) == 1);
    m68k_sem_release(&ctx, ss);
    CHECK(w16(ss + SS_QUEUECOUNT) == -1 && w16(ss + SS_NESTCOUNT) == 0);
    check_empty_queue();
    survivor[0] = survivor[1] = 0;
}

static void cancel_shared_grant()
{
    const ULONG ss = contended_sem, list = ss + SS_WAITQUEUE;
    current_task = &me_task;
    CHECK(m68k_sem_obtain(&ctx, ss, FALSE, FALSE));
    on_semaphore_wait = [] {
        survivor[0] = queue_request(survivor_task[0] | 1);
        survivor[1] = queue_request(survivor_task[1]);
    };
    current_task = &peer_task;
    waits = 0;
    remove_on_wake = grant_on_wake = true;
    CHECK(!m68k_sem_obtain(&ctx, ss, TRUE, FALSE) && waits == 1 &&
          !m68k_read32(&ctx, ss + SS_OWNER) && w16(ss + SS_NESTCOUNT) == 1 &&
          w16(ss + SS_QUEUECOUNT) == 1 && !m68k_read32(&ctx, survivor[0] + SR_WAITER) &&
          m68k_read32(&ctx, list) == survivor[1] && m68k_read32(&ctx, list + 8) == survivor[1]);
    removed = false;
    on_semaphore_wait = nullptr;
    m68k_sem_release(&ctx, ss);
    CHECK(m68k_read32(&ctx, ss + SS_OWNER) == survivor_task[1] &&
          !m68k_read32(&ctx, survivor[1] + SR_WAITER) && w16(ss + SS_NESTCOUNT) == 1);
    m68k_sem_release(&ctx, ss);
    CHECK(w16(ss + SS_QUEUECOUNT) == -1 && w16(ss + SS_NESTCOUNT) == 0);
    check_empty_queue();
}

int main()
{
    static SignalSemaphore native_sem, other_native;
    static int native_object, native_class;

    /* 1: a semaphore in the program's memory with no shadow runs there */
    m68k_sem_init(&ctx, 0x3000);
    CHECK(arena[0x3000 + LN_TYPE] == NT_SIGNALSEM && w16(0x3000 + SS_QUEUECOUNT) == -1);
    CHECK(m68k_sem_obtain(&ctx, 0x3000, FALSE, FALSE) && native_obtain.empty());
    CHECK(m68k_read32(&ctx, 0x3000 + SS_OWNER) == 0x5000 && w16(0x3000 + SS_NESTCOUNT) == 1 && w16(0x3000 + SS_QUEUECOUNT) == 0);
    m68k_sem_release(&ctx, 0x3000);
    CHECK(native_release.empty() && w16(0x3000 + SS_QUEUECOUNT) == -1 && m68k_read32(&ctx, 0x3000 + SS_OWNER) == 0);

    /* 2: a semaphore at the address of a BOOPSI object the program holds (instance data from offset 0) is the program's */
    add_shadow(0x3100, &native_object, SEM_SHADOW_BOBJ);
    m68k_sem_init(&ctx, 0x3100);
    CHECK(arena[0x3100 + LN_TYPE] == NT_SIGNALSEM);
    CHECK(m68k_sem_obtain(&ctx, 0x3100, FALSE, FALSE) && native_obtain.empty() && gil_releases == 0);
    CHECK(m68k_read32(&ctx, 0x3100 + SS_OWNER) == 0x5000 && w16(0x3100 + SS_NESTCOUNT) == 1);
    CHECK(m68k_sem_obtain(&ctx, 0x3100, TRUE, TRUE) && native_attempt.empty() && w16(0x3100 + SS_NESTCOUNT) == 2);   /* nested, as attempt */
    m68k_sem_release(&ctx, 0x3100);
    m68k_sem_release(&ctx, 0x3100);
    CHECK(native_release.empty() && w16(0x3100 + SS_QUEUECOUNT) == -1 && m68k_read32(&ctx, 0x3100 + SS_OWNER) == 0);
    /* ObtainSemaphoreList over such a semaphore stays in the program's memory too */
    const ULONG list = 0x3400;
    m68k_write32(&ctx, list, 0x3100);                  /* lh_Head -> 0x3100 */
    m68k_write32(&ctx, list + 4, 0);                   /* lh_Tail == 0 (end-of-list sentinel) */
    m68k_write32(&ctx, list + 8, 0x3100);              /* lh_TailPred -> 0x3100 */
    m68k_write32(&ctx, 0x3100, list + 4);              /* 0x3100->ln_Succ -> lh_Tail */
    m68k_write32(&ctx, 0x3100 + 4, list);              /* 0x3100->ln_Pred -> lh_Head */
    m68k_sem_list(&ctx, list, TRUE);
    CHECK(native_obtain.empty() && m68k_read32(&ctx, 0x3100 + SS_OWNER) == 0x5000 && w16(0x3100 + SS_NESTCOUNT) == 1 && w16(0x3100 + SS_QUEUECOUNT) == 0);
    m68k_sem_list(&ctx, list, FALSE);
    CHECK(native_obtain.empty() && native_release.empty() && w16(0x3100 + SS_QUEUECOUNT) == -1);

    /* 3: an address whose shadow is a native structure of another kind still goes to native Exec */
    add_shadow(0x3200, &native_sem, 5);
    CHECK(m68k_sem_obtain(&ctx, 0x3200, FALSE, FALSE) && native_obtain.size() == 1 && native_obtain[0] == &native_sem && gil_releases == 1);
    m68k_sem_release(&ctx, 0x3200);
    CHECK(native_release.size() == 1 && native_release[0] == &native_sem);

    /* 4: a handle for a native semaphore (FindSemaphore) goes to native Exec */
    handle_table[1] = reinterpret_cast<IPTR>(&other_native);
    CHECK(m68k_sem_obtain(&ctx, M68KEMU_HANDLE_BASE + 4, FALSE, FALSE) && native_obtain.size() == 2 && native_obtain[1] == &other_native);
    CHECK(m68k_sem_obtain(&ctx, M68KEMU_HANDLE_BASE + 4, FALSE, TRUE) && native_attempt.size() == 1 && native_attempt[0] == &other_native);

    /* 5: a BOOPSI class's address is the program's too: a native class is never a semaphore */
    add_shadow(0x3300, &native_class, SEM_SHADOW_BCLASS);
    m68k_sem_init(&ctx, 0x3300);
    CHECK(m68k_sem_obtain(&ctx, 0x3300, FALSE, FALSE) && native_obtain.size() == 2 && m68k_read32(&ctx, 0x3300 + SS_OWNER) == 0x5000);
    m68k_sem_release(&ctx, 0x3300);
    CHECK(native_release.size() == 1 && w16(0x3300 + SS_QUEUECOUNT) == -1);
    /* a BOOPSI node's shadow and every other kind keep the native routing */
    add_shadow(0x3380, &native_class, SEM_SHADOW_BCLASS + 1);
    CHECK(m68k_sem_obtain(&ctx, 0x3380, FALSE, FALSE) && native_obtain.size() == 3 && native_obtain[2] == reinterpret_cast<SignalSemaphore *>(&native_class));

    /* 6: the first shadow for an address decides, as m68k_to_host_or_shadow does */
    add_shadow(0x3500, &native_sem, 5);
    add_shadow(0x3500, &native_object, SEM_SHADOW_BOBJ);
    CHECK(m68k_sem_obtain(&ctx, 0x3500, FALSE, FALSE) && native_obtain.size() == 4 && native_obtain[3] == &native_sem);
    add_shadow(0x3600, &native_object, SEM_SHADOW_BOBJ);
    add_shadow(0x3600, &native_sem, 5);
    m68k_sem_init(&ctx, 0x3600);
    CHECK(m68k_sem_obtain(&ctx, 0x3600, FALSE, FALSE) && native_obtain.size() == 4 && m68k_read32(&ctx, 0x3600 + SS_OWNER) == 0x5000);

    /* 7: no address and an address outside the program's memory without a handle reach no semaphore */
    CHECK(!m68k_sem_obtain(&ctx, 0, FALSE, FALSE) && !m68k_sem_obtain(&ctx, 0x00f00000, FALSE, FALSE) && native_obtain.size() == 4);

    /* 8: a task with no spare signal waits until the grant survives a timer wake. */
    contended_sem = 0x3800;
    add_shadow(0x5100, &peer_task, 1);
    m68k_sem_init(&ctx, contended_sem);
    CHECK(m68k_sem_obtain(&ctx, contended_sem, FALSE, FALSE));
    current_task = &peer_task;
    CHECK(m68k_sem_obtain(&ctx, contended_sem, FALSE, FALSE));
    CHECK(waits == 2 && delays == 0);
#ifdef SIGF_M68KEMU
    CHECK(waited_mask == SIGF_M68KEMU && signalled_mask == waited_mask && signalled_task == &peer_task);
#endif
    CHECK(m68k_read32(&ctx, contended_sem + SS_OWNER) == 0x5100 && w16(contended_sem + SS_NESTCOUNT) == 1);
    m68k_sem_release(&ctx, contended_sem);
    CHECK(w16(contended_sem + SS_QUEUECOUNT) == -1);

    for (bool grant : {false, true})
    {
        current_task = &me_task;
        CHECK(m68k_sem_obtain(&ctx, contended_sem, FALSE, FALSE));
        current_task = &peer_task;
        waits = 0;
        grant_on_wake = grant;
        remove_on_wake = true;
        CHECK(!m68k_sem_obtain(&ctx, contended_sem, FALSE, FALSE) && waits == 1 &&
              w16(contended_sem + SS_QUEUECOUNT) == ((grant) ? -1 : 0) &&
              w16(contended_sem + SS_NESTCOUNT) == ((grant) ? 0 : 1) &&
              m68k_read32(&ctx, contended_sem + SS_OWNER) == ((grant) ? 0u : 0x5000u));
        check_empty_queue();
        removed = false;
        if (!grant)
            release_from_owner();
    }

    for (unsigned position = 0; position < 3; position++)
        withdraw_from_queue(position);
    cancel_shared_grant();

    std::printf("m68kemu semaphore routing: %u checks, 0 failed\n", checks);
    return 0;
}
