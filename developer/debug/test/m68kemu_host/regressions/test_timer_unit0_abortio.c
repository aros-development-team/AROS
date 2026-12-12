/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    Host regression test: both dev_AbortIO() and exec AbortIO()
    (m68k_AbortIO(), LVO -480) must abort in-flight timer.device
    UNIT_MICROHZ (unit 0) requests even though timer.device encodes unit 0
    as io_Unit == NULL.
*/

#include <stdint.h>
#include <stdio.h>
#include <string.h>

typedef uint8_t  UBYTE;
typedef int8_t   BYTE;
typedef uint16_t UWORD;
typedef int16_t  WORD;
typedef uint32_t ULONG;
typedef int32_t  LONG;
typedef int      BOOL;
typedef uintptr_t IPTR;
typedef void    *APTR;

#define TRUE  1
#define FALSE 0

struct Node {
    struct Node *ln_Succ;
    struct Node *ln_Pred;
    UBYTE ln_Type;
    BYTE  ln_Pri;
    char *ln_Name;
};

struct Message {
    struct Node mn_Node;
    APTR        mn_ReplyPort;
    UWORD       mn_Length;
};

struct Device { int dummy; };
struct Unit { int dummy; };

struct IORequest {
    struct Message io_Message;
    struct Device *io_Device;
    struct Unit   *io_Unit;
    UWORD          io_Command;
    UBYTE          io_Flags;
    BYTE           io_Error;
};

struct MsgPort { int dummy; };

#include "constants.inc"
#include "iomap.inc"

struct M68KEmuContext {
    struct M68KIoMap ioreqs[M68KEMU_MAX_IOREQS];
};

static ULONG fake_a1;
static int   checkio_done;
static int   abort_calls;
static struct IORequest *last_aborted;

static ULONG M68KEmu_GetA(void *cpu, int reg)
{
    (void)cpu;
    return reg == 1 ? fake_a1 : 0;
}

static struct IORequest *CheckIO(struct IORequest *io)
{
    return checkio_done ? io : NULL;
}

static void AbortIO(struct IORequest *io)
{
    abort_calls++;
    last_aborted = io;
}

#include "production.inc"

static int checks_run = 0;
static int checks_failed = 0;

#define CHECK(cond, msg) do { \
    checks_run++; \
    if (!(cond)) { \
        fprintf(stderr, "FAIL: %s\n", msg); \
        checks_failed++; \
    } \
} while (0)

static void setup_slot(struct M68KEmuContext *ctx, struct IORequest *io,
                       ULONG m68k_addr, UBYTE kind, BOOL pending,
                       struct Unit *unit)
{
    memset(ctx, 0, sizeof(*ctx));
    memset(io, 0, sizeof(*io));
    io->io_Unit = unit;
    ctx->ioreqs[0].m68k = m68k_addr;
    ctx->ioreqs[0].native = io;
    ctx->ioreqs[0].kind = kind;
    ctx->ioreqs[0].pending = pending;
    fake_a1 = m68k_addr;
    abort_calls = 0;
    last_aborted = NULL;
}

static void run_suite(const char *label,
                      IPTR (*fn)(struct M68KEmuContext *, void *))
{
    struct M68KEmuContext ctx;
    struct IORequest io;
    struct Unit unit1;
    char msg[128];

    /* 1. Pending UNIT_MICROHZ (io_Unit == NULL) timer request is aborted. */
    setup_slot(&ctx, &io, 0x00100000, DEV_TIMER, TRUE, NULL);
    checkio_done = 0;
    fn(&ctx, NULL);
    snprintf(msg, sizeof(msg), "%s: unit-0 timer (io_Unit == NULL) invokes AbortIO", label);
    CHECK(abort_calls == 1 && last_aborted == &io, msg);

    /* 2. Pending non-zero timer unit (UNIT_VBLANK) is aborted. */
    setup_slot(&ctx, &io, 0x00100040, DEV_TIMER, TRUE, &unit1);
    checkio_done = 0;
    fn(&ctx, NULL);
    snprintf(msg, sizeof(msg), "%s: non-zero timer unit invokes AbortIO", label);
    CHECK(abort_calls == 1 && last_aborted == &io, msg);

    /* 3. Idle (pending == FALSE) unit-0 timer request is a no-op. */
    setup_slot(&ctx, &io, 0x00100080, DEV_TIMER, FALSE, NULL);
    checkio_done = 0;
    fn(&ctx, NULL);
    snprintf(msg, sizeof(msg), "%s: idle unit-0 timer does not invoke AbortIO", label);
    CHECK(abort_calls == 0, msg);

    /* 4. Completed (CheckIO != NULL) unit-0 timer request is a no-op. */
    setup_slot(&ctx, &io, 0x001000c0, DEV_TIMER, TRUE, NULL);
    checkio_done = 1;
    fn(&ctx, NULL);
    snprintf(msg, sizeof(msg), "%s: completed unit-0 timer does not invoke AbortIO", label);
    CHECK(abort_calls == 0, msg);

    /* 5. Pending DEV_CONSOLE with NULL io_Unit still skips AbortIO. */
    setup_slot(&ctx, &io, 0x00100100, DEV_CONSOLE, TRUE, NULL);
    checkio_done = 0;
    fn(&ctx, NULL);
    snprintf(msg, sizeof(msg), "%s: console with NULL io_Unit does not invoke AbortIO", label);
    CHECK(abort_calls == 0, msg);

    /* 6. Pending DEV_AUDIO with NULL io_Unit still invokes AbortIO. */
    setup_slot(&ctx, &io, 0x00100140, DEV_AUDIO, TRUE, NULL);
    checkio_done = 0;
    fn(&ctx, NULL);
    snprintf(msg, sizeof(msg), "%s: audio with NULL io_Unit invokes AbortIO", label);
    CHECK(abort_calls == 1 && last_aborted == &io, msg);
}

int main(void)
{
    run_suite("dev_AbortIO", dev_AbortIO);
    run_suite("m68k_AbortIO", m68k_AbortIO);

    printf("test_timer_unit0_abortio: %d checks, %d failed\n",
           checks_run, checks_failed);
    return checks_failed ? 1 : 0;
}
