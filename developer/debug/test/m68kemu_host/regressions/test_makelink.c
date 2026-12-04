/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.
    Author: Michele Dipace (@kaffeine1)

    Host fixture for MakeLink's lock and string arguments.
*/
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef uint8_t UBYTE;
typedef uint16_t UWORD;
typedef int32_t LONG;
typedef uint32_t ULONG;
typedef uintptr_t IPTR, BPTR;
typedef intptr_t SIPTR;
typedef int BOOL;
typedef void *APTR;
typedef const char *CONST_STRPTR;

#include "makelink_constants.inc"

#define TRUE 1
#define FALSE 0
#define BNULL ((BPTR)0)
#define THUNK_D(n) (((ULONG *)cpu)[n])

struct M68KEmuContext
{
    UBYTE *mem;
    ULONG mem_size;
    BPTR *handles;
    ULONG num_handles;
    UBYTE handle_lock[M68KEMU_MAX_HANDLES];
    UWORD handle_owned[M68KEMU_MAX_HANDLES];
    UBYTE handle_lent[M68KEMU_MAX_HANDLES];
    ULONG handle_releases[M68KEMU_MAX_HANDLES];
};

struct M68KThunkEntry
{
    ULONG lvo;
    IPTR (*thunk)(struct M68KEmuContext *, void *);
};

struct M68KFakeLibBase
{
    const struct M68KThunkEntry *thunks, *gen_thunks;
    ULONG num_thunks, num_gen_thunks;
};

struct MsgPort { struct { UBYTE ln_Type; } mp_Node; };
struct FileLock
{
    BPTR fl_Link;
    IPTR fl_Key;
    LONG fl_Access;
    struct MsgPort *fl_Task;
    BPTR fl_Volume;
};

static struct FileLock unmarked_locks[] = {{.fl_Access = SHARED_LOCK}, {0}};
enum { UNMARKED_LOCK = 0x1350, OTHER_OBJECT = 0x2460 };

static APTR BADDR(BPTR b)
{
    if (b == UNMARKED_LOCK)
        return &unmarked_locks[0];
    if (b == OTHER_OBJECT)
        return &unmarked_locks[1];
    return NULL;
}

static ULONG TypeOfMem(APTR p)
{
    IPTR addr = (IPTR)p, start = (IPTR)unmarked_locks;

    return addr >= start && addr - start < sizeof(unmarked_locks);
}

static APTR AllocVec(size_t bytes, ULONG flags) { return calloc(1, bytes); }
static void bug(const char *format, ...) {}

static SIPTR ioerr;
static SIPTR IoErr(void) { return ioerr; }
static SIPTR SetIoErr(SIPTR value)
{
    SIPTR old = ioerr;

    ioerr = value;
    return old;
}

static struct
{
    unsigned calls;
    CONST_STRPTR name;
    SIPTR dest;
    LONG soft;
} observed;
static LONG native_result;

static LONG MakeLink(CONST_STRPTR name, SIPTR dest, LONG soft)
{
    observed.calls++;
    observed.name = name;
    observed.dest = dest;
    observed.soft = soft;
    SetIoErr(native_result ? 0 : ERROR_DISK_FULL);
    return native_result;
}

#include "makelink_thunks.inc"

enum { NAME_ADDR = 16, TARGET_ADDR = 64, TAIL_ADDR = 112 };
static const char link_name[] = "disk:link";
static unsigned checks, failures;

static void check_call(struct M68KEmuContext *ctx, const struct M68KFakeLibBase *lib,
                       const char *scenario, ULONG name, ULONG dest, LONG soft,
                       SIPTR expected_dest, ULONG expected_result, LONG expected_error,
                       BOOL reaches_native)
{
    ULONG regs[] = {0x55555555, name, dest, (ULONG)soft};

    memset(&observed, 0, sizeof(observed));
    native_result = reaches_native ? (LONG)expected_result : DOSTRUE;
    SetIoErr(123);
    regs[0] = (ULONG)dispatch(ctx, lib, 444, regs);
    LONG error = (LONG)dispatch(ctx, lib, 132, regs);

    checks++;
    if (regs[0] != expected_result || error != expected_error ||
        regs[1] != name || memcmp(ctx->mem + NAME_ADDR, link_name, sizeof(link_name)) ||
        observed.calls != (unsigned)reaches_native ||
        (reaches_native && (observed.name != (const char *)ctx->mem + name ||
                            observed.dest != expected_dest || observed.soft != soft)))
    {
        printf("FAIL %s: D0=%#lx IoErr=%ld native calls=%u\n",
               scenario, (unsigned long)regs[0], (long)error, observed.calls);
        failures++;
    }
}

static void check_link(struct M68KEmuContext *ctx, const struct M68KFakeLibBase *lib,
                       const char *scenario, ULONG dest, LONG soft, SIPTR expected_dest,
                       ULONG expected_result, LONG expected_error, BOOL reaches_native)
{
    check_call(ctx, lib, scenario, NAME_ADDR, dest, soft, expected_dest,
               expected_result, expected_error, reaches_native);
}

int main(void)
{
    const struct M68KFakeLibBase lib = {
        fixture_thunks, fixture_gen_thunks,
        sizeof(fixture_thunks) / sizeof(*fixture_thunks),
        sizeof(fixture_gen_thunks) / sizeof(*fixture_gen_thunks),
    };
    UBYTE arena[128] = {0};
    struct M68KEmuContext ctx = {.mem = arena, .mem_size = sizeof(arena)};
    BPTR owned_lock = (BPTR)UINT64_C(0x100001234);
    BPTR borrowed_lock = 0x5678, released_lock = 0x9abc;
    ULONG owned = m68k_lock_out(&ctx, owned_lock);
    ULONG borrowed = m68k_lock_borrowed(&ctx, borrowed_lock);
    ULONG validated = m68k_bptr_out(&ctx, UNMARKED_LOCK);
    ULONG other = m68k_bptr_out(&ctx, OTHER_OBJECT);
    ULONG released = m68k_lock_out(&ctx, released_lock);
    SIPTR host_target = (SIPTR)(arena + TARGET_ADDR);

    if (!owned || !borrowed || !validated || !other || !released)
        abort();
    m68k_bptr_drop(&ctx, released);
    memcpy(arena + NAME_ADDR, link_name, sizeof(link_name));
    memcpy(arena + TARGET_ADDR, "disk:target", sizeof("disk:target"));

    check_link(&ctx, &lib, "owned lock", owned, 0, owned_lock, (ULONG)DOSTRUE, 0, TRUE);
    check_link(&ctx, &lib, "borrowed lock", borrowed, 0, borrowed_lock, (ULONG)DOSTRUE, 0, TRUE);
    check_link(&ctx, &lib, "unmarked lock", validated, 0, UNMARKED_LOCK, (ULONG)DOSTRUE, 0, TRUE);
    check_link(&ctx, &lib, "non-lock handle", other, 0, 0, DOSFALSE, ERROR_INVALID_LOCK, FALSE);
    check_link(&ctx, &lib, "zero lock", 0, 0, 0, DOSFALSE, ERROR_INVALID_LOCK, FALSE);
    check_link(&ctx, &lib, "released lock", released, 0, 0, DOSFALSE, ERROR_INVALID_LOCK, FALSE);
    check_link(&ctx, &lib, "never a handle", 8, 0, 0, DOSFALSE, ERROR_INVALID_LOCK, FALSE);
    check_link(&ctx, &lib, "soft=1", TARGET_ADDR, 1, host_target, (ULONG)DOSTRUE, 0, TRUE);
    check_link(&ctx, &lib, "soft=-1", TARGET_ADDR, -1, host_target, (ULONG)DOSTRUE, 0, TRUE);
    check_link(&ctx, &lib, "soft=0x100", TARGET_ADDR, 0x100, host_target, (ULONG)DOSTRUE, 0, TRUE);
    check_link(&ctx, &lib, "outside memory", sizeof(arena), 1, 0, DOSFALSE, ERROR_REQUIRED_ARG_MISSING, FALSE);
    check_link(&ctx, &lib, "native failure", TARGET_ADDR, 1, host_target, DOSFALSE, ERROR_DISK_FULL, TRUE);

    /* The last bytes of memory hold a string with no NUL after it. */
    memset(arena + TAIL_ADDR, 'x', sizeof(arena) - TAIL_ADDR);
    check_link(&ctx, &lib, "target without NUL", TAIL_ADDR, 1, 0,
               DOSFALSE, ERROR_REQUIRED_ARG_MISSING, FALSE);
    check_call(&ctx, &lib, "name without NUL", TAIL_ADDR, TARGET_ADDR, 1, 0,
               DOSFALSE, ERROR_REQUIRED_ARG_MISSING, FALSE);
    check_call(&ctx, &lib, "name without NUL, hard link", TAIL_ADDR, owned, 0, 0,
               DOSFALSE, ERROR_REQUIRED_ARG_MISSING, FALSE);
    check_call(&ctx, &lib, "name outside memory", sizeof(arena), TARGET_ADDR, 1, 0,
               DOSFALSE, ERROR_REQUIRED_ARG_MISSING, FALSE);
    check_call(&ctx, &lib, "zero name", 0, TARGET_ADDR, 1, 0,
               DOSFALSE, ERROR_REQUIRED_ARG_MISSING, FALSE);
    arena[sizeof(arena) - 1] = 0;
    check_link(&ctx, &lib, "target ending on the last byte", TAIL_ADDR, 1,
               (SIPTR)(arena + TAIL_ADDR), (ULONG)DOSTRUE, 0, TRUE);
    check_call(&ctx, &lib, "name ending on the last byte", TAIL_ADDR, TARGET_ADDR, 1,
               host_target, (ULONG)DOSTRUE, 0, TRUE);

    free(ctx.handles);
    printf("%u checks, %u failures\n", checks, failures);
    return failures != 0;
}
