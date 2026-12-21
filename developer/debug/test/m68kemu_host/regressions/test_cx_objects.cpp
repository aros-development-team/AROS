/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    Host fixture for the production commodities creation thunks and handle
    reservations.
*/
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

using ULONG = uint32_t;
using LONG = int32_t;
using IPTR = uintptr_t;
using BPTR = uintptr_t;
using APTR = void *;
using BOOL = int;
using UBYTE = uint8_t;
using BYTE = int8_t;
using UWORD = uint16_t;
using WORD = int16_t;
struct CxObj {};
struct MsgPort {};
struct Task {};

struct NewBroker
{
    BYTE nb_Version;
    APTR nb_Name, nb_Title, nb_Descr;
    WORD nb_Unique, nb_Flags;
    BYTE nb_Pri;
    MsgPort *nb_Port;
    WORD nb_ReservedChannel;
};

#include "constants.inc"

struct TestCPU
{
    ULONG d[8] = {}, a[8] = {};
};

struct Call
{
    ULONG type;
    IPTR a1, a2;
};

struct M68KEmuContext
{
    char program_name[64] = "RAM:Demo/Program";
    UBYTE mem[0x400] = {};
    ULONG mem_size = sizeof(mem);
    BPTR slots[M68KEMU_MAX_HANDLES] = {};
    BPTR *handles = nullptr;
    ULONG num_handles = 0;
    UBYTE handle_lock[M68KEMU_MAX_HANDLES] = {};
    ULONG handle_releases[M68KEMU_MAX_HANDLES] = {};
    bool fail_handle_alloc = false;
    bool fail_create = false;
    ULONG broker_calls = 0;
    LONG broker_error = CBERR_OK;
    bool broker_registered = false;
    BPTR slot_at_native_call = 0;
    bool pinned_at_native_call = false;
    bool pinned = false;
    ULONG twin_calls = 0;
    ULONG private_ports = 0;
    std::vector<Call> creates;
    std::vector<std::string> logs;
    char text[16] = "rawkey f2";
};

static Task this_task;
static MsgPort port_twin;
static MsgPort private_port;
static CxObj native_broker;
static CxObj native_objects[CX_ZERO + 1];
static constexpr BPTR BNULL = 0;
static constexpr ULONG TWIN_ADDR = 0x300;
static constexpr ULONG BROKER_ADDR = 0x100;
static constexpr ULONG ERROR_ADDR = 0x180;

static ULONG M68KEmu_GetD(void *cpu, int n) { return static_cast<TestCPU *>(cpu)->d[n]; }
static ULONG M68KEmu_GetA(void *cpu, int n) { return static_cast<TestCPU *>(cpu)->a[n]; }
static void *m68k_to_host(M68KEmuContext *ctx, ULONG a) { return a == 0x200 ? ctx->text : nullptr; }
static APTR shadow_lookup(M68KEmuContext *, ULONG a) { return a == TWIN_ADDR ? &port_twin : nullptr; }
static BOOL m68k_write_allowed(M68KEmuContext *, ULONG) { return 1; }
static void m68k_low_write_trap(M68KEmuContext *, ULONG, const char *) {}
static Task *FindTask(const void *) { return &this_task; }
static void bug(const char *) {}

static MsgPort *m68k_port_twin(M68KEmuContext *ctx, ULONG a, BOOL *own)
{
    ++ctx->twin_calls;
    if (!a)
    {
        *own = 1;
        ++ctx->private_ports;
        return &private_port;
    }
    *own = 0;
    return a == TWIN_ADDR ? &port_twin : nullptr;
}

static void m68k_port_twin_pin(M68KEmuContext *ctx, MsgPort *port)
{
    if (port == &port_twin)
        ctx->pinned = true;
}

static void record_native_entry(M68KEmuContext *ctx)
{
    ctx->slot_at_native_call = ctx->handles ? ctx->handles[0] : BNULL;
    ctx->pinned_at_native_call = ctx->pinned;
}

static CxObj *create_object(M68KEmuContext *ctx, ULONG type, IPTR a1, IPTR a2)
{
    record_native_entry(ctx);
    ctx->creates.push_back({type, a1, a2});
    return ctx->fail_create || type > CX_ZERO ? nullptr : &native_objects[type];
}

static CxObj *create_broker(M68KEmuContext *ctx, const NewBroker *nb, LONG *error)
{
    record_native_entry(ctx);
    ++ctx->broker_calls;
    *error = nb->nb_Version == NB_VERSION && nb->nb_Port == &port_twin
        ? ctx->broker_error : CBERR_SYSERR;
    if (*error != CBERR_OK)
        return nullptr;
    ctx->broker_registered = true;
    return &native_broker;
}

ULONG m68k_bptr_out(M68KEmuContext *ctx, BPTR value);

static ULONG m68k_native_out(M68KEmuContext *ctx, CxObj *co)
{
    return m68k_bptr_out(ctx, reinterpret_cast<BPTR>(co));
}

// Model native calls with the current thunk's context, which stays local to the test.
#define AllocVec(size, flags) (ctx->fail_handle_alloc ? nullptr : ctx->slots)
#define CreateCxObj(type, a1, a2) create_object(ctx, type, a1, a2)
#define CxBroker(nb, error) create_broker(ctx, nb, error)

static void m68k_log(M68KEmuContext *ctx, const char *fmt, ...)
{
    char buf[256];
    va_list ap;
    va_start(ap, fmt);
    std::vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    ctx->logs.push_back(buf);
}

#include "functions.inc"

#undef CxBroker
#undef CreateCxObj
#undef AllocVec

static unsigned failures;
#define CHECK(condition) do { if (!(condition)) { \
    std::fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #condition); \
    ++failures; } } while (0)

static IPTR create(M68KEmuContext &ctx, ULONG type, ULONG a0, ULONG a1)
{
    TestCPU cpu;
    cpu.d[0] = type;
    cpu.a[0] = a0;
    cpu.a[1] = a1;
    return cx_Create(&ctx, &cpu);
}

static IPTR broker(M68KEmuContext &ctx, ULONG error_addr = ERROR_ADDR)
{
    TestCPU cpu;
    cpu.a[0] = BROKER_ADDR;
    cpu.d[0] = error_addr;
    ctx.mem[BROKER_ADDR] = NB_VERSION;
    m68k_write32(&ctx, BROKER_ADDR + 20, TWIN_ADDR);
    return cx_Broker(&ctx, &cpu);
}

static void creation_needs_a_handle()
{
    M68KEmuContext full;
    full.handles = full.slots;
    full.num_handles = M68KEMU_MAX_HANDLES;
    for (BPTR &slot : full.slots)
        slot = reinterpret_cast<BPTR>(&slot);

    CHECK(broker(full) == 0);
    CHECK(m68k_read32(&full, ERROR_ADDR) == CBERR_SYSERR);
    CHECK(full.broker_calls == 0 && !full.broker_registered);
    CHECK(!full.pinned);
    CHECK(create(full, CX_SEND, TWIN_ADDR, 0x66) == 0);
    CHECK(full.creates.empty() && full.twin_calls == 0);

    M68KEmuContext no_table;
    no_table.fail_handle_alloc = true;
    m68k_write32(&no_table, ERROR_ADDR, 0x1234);
    CHECK(broker(no_table, 0) == 0);
    CHECK(no_table.broker_calls == 0 && !no_table.broker_registered);
    CHECK(m68k_read32(&no_table, ERROR_ADDR) == 0x1234);
    CHECK(create(no_table, CX_FILTER, 0x200, 0) == 0);
    CHECK(no_table.creates.empty());
}

static void broker_failure_releases_reservation()
{
    M68KEmuContext ctx;
    ctx.broker_error = CBERR_DUP;
    CHECK(broker(ctx) == 0);
    CHECK(ctx.broker_calls == 1 && !ctx.broker_registered);
    CHECK(m68k_read32(&ctx, ERROR_ADDR) == CBERR_DUP);
    CHECK(ctx.slot_at_native_call != BNULL);
    CHECK(ctx.slots[0] == BNULL && ctx.handle_releases[0] == 1);
    CHECK(!ctx.pinned_at_native_call && !ctx.pinned);

    ctx.broker_error = CBERR_OK;
    CHECK(broker(ctx) == M68KEMU_HANDLE_BASE);
    CHECK(ctx.broker_registered && !ctx.pinned_at_native_call && ctx.pinned);
    CHECK(m68k_read32(&ctx, ERROR_ADDR) == CBERR_OK);
    CHECK(ctx.slot_at_native_call != BNULL && ctx.slot_at_native_call != ctx.slots[0]);
    CHECK(ctx.slots[0] == reinterpret_cast<BPTR>(&native_broker));
    CHECK(ctx.num_handles == 1 && ctx.handle_releases[0] == 2);
}

static void sender_failure_releases_reservation()
{
    M68KEmuContext ctx;
    ctx.fail_create = true;
    CHECK(create(ctx, CX_SEND, TWIN_ADDR, 0x66) == 0);
    CHECK(ctx.creates.size() == 1);
    CHECK(ctx.slot_at_native_call != BNULL);
    CHECK(ctx.slots[0] == BNULL && ctx.handle_releases[0] == 1);
    CHECK(!ctx.pinned_at_native_call && !ctx.pinned);

    ctx.fail_create = false;
    CHECK(create(ctx, CX_SEND, TWIN_ADDR, 0x66) == M68KEMU_HANDLE_BASE);
    CHECK(!ctx.pinned_at_native_call && ctx.pinned);
    CHECK(ctx.slot_at_native_call != BNULL && ctx.slot_at_native_call != ctx.slots[0]);
    CHECK(ctx.slots[0] == reinterpret_cast<BPTR>(&native_objects[CX_SEND]));
    CHECK(ctx.num_handles == 1 && ctx.handle_releases[0] == 2);
}

static void known_address_keeps_its_handle()
{
    M68KEmuContext ctx;
    ctx.handles = ctx.slots;
    ctx.num_handles = 1;
    ctx.slots[0] = reinterpret_cast<BPTR>(&native_objects[CX_FILTER]);

    CHECK(create(ctx, CX_FILTER, 0x200, 0) == M68KEMU_HANDLE_BASE);
    CHECK(ctx.creates.size() == 1);
    CHECK(ctx.slots[0] == reinterpret_cast<BPTR>(&native_objects[CX_FILTER]));
    CHECK(ctx.num_handles == 2 && ctx.slots[1] == BNULL && ctx.handle_releases[1] == 1);
}

static void sender_without_destination()
{
    M68KEmuContext ctx;
    CHECK(create(ctx, CX_SEND, 0, 0x66) == M68KEMU_HANDLE_BASE);
    CHECK(ctx.creates.size() == 1 && ctx.creates[0].type == CX_SEND);
    CHECK(ctx.creates.size() == 1 && ctx.creates[0].a1 == 0 && ctx.creates[0].a2 == 0x66);
    CHECK(ctx.twin_calls == 0 && ctx.private_ports == 0);
}

static void custom_without_its_function()
{
    M68KEmuContext ctx;
    IPTR r = create(ctx, CX_CUSTOM, 0x00acc054, 0x1234);
    CHECK(r == M68KEMU_HANDLE_BASE);
    CHECK(ctx.creates.size() == 1 && ctx.creates[0].type == CX_CUSTOM &&
          ctx.creates[0].a1 == 0 && ctx.creates[0].a2 == 0x1234);
    CHECK(ctx.logs.size() == 1 && ctx.logs[0] == "RAM:Demo/Program: a 68k commodities custom function is not run");

    M68KEmuContext unnamed;
    unnamed.program_name[0] = 0;
    CHECK(create(unnamed, CX_CUSTOM, 0x00acc054, 0) != 0);
    CHECK(unnamed.logs.size() == 1 && unnamed.logs[0] == "68k program: a 68k commodities custom function is not run");

    M68KEmuContext failing;
    failing.fail_create = true;
    CHECK(create(failing, CX_CUSTOM, 0x00acc054, 7) == 0);
    CHECK(failing.creates.size() == 1 && failing.creates[0].a1 == 0 && failing.creates[0].a2 == 7);
}

static void other_types_unchanged()
{
    M68KEmuContext ctx;
    CHECK(create(ctx, CX_FILTER, 0x200, 0x22) != 0);
    CHECK(!ctx.creates.empty() && ctx.creates.back().type == CX_FILTER && ctx.creates.back().a1 == reinterpret_cast<IPTR>(ctx.text) && ctx.creates.back().a2 == 0x22);
    CHECK(create(ctx, CX_FILTER, 0, 0x22) != 0 && ctx.creates.back().a1 == 0);
    CHECK(create(ctx, CX_TYPEFILTER, 0x44, 0x55) != 0 && ctx.creates.back().a1 == 0x44 && ctx.creates.back().a2 == 0x55);
    CHECK(create(ctx, CX_SEND, TWIN_ADDR, 0x66) != 0 && !ctx.creates.empty() && ctx.creates.back().a1 == reinterpret_cast<IPTR>(&port_twin) && ctx.creates.back().a2 == 0x66);
    CHECK(create(ctx, CX_SIGNAL, 0x77, 0x88) != 0 && !ctx.creates.empty() && ctx.creates.back().a1 == reinterpret_cast<IPTR>(&this_task) && ctx.creates.back().a2 == 0x88);
    CHECK(create(ctx, CX_TRANSLATE, 0x99, 0xaa) != 0 && ctx.creates.back().a1 == 0 && ctx.creates.back().a2 == 0);
    CHECK(create(ctx, CX_DEBUG, 0xbb, 0xcc) != 0 && ctx.creates.back().a1 == 0xbb && ctx.creates.back().a2 == 0);
    CHECK(ctx.creates.size() == 7 && ctx.logs.empty());
}

static void callback_types_refused()
{
    for (ULONG type : {ULONG(CX_INVALID), ULONG(CX_BROKER), ULONG(CX_ZERO), ULONG(42)})
    {
        M68KEmuContext ctx;
        CHECK(create(ctx, type, 0x1000, 0x2000) == 0);
        CHECK(ctx.creates.empty());
        char want[160];
        std::snprintf(want, sizeof(want), "RAM:Demo/Program: commodities object type %lu needs a 68k callback, not supported yet", static_cast<unsigned long>(type));
        CHECK(ctx.logs.size() == 1 && ctx.logs[0] == want);
    }
}

int main()
{
    creation_needs_a_handle();
    broker_failure_releases_reservation();
    sender_failure_releases_reservation();
    known_address_keeps_its_handle();
    sender_without_destination();
    custom_without_its_function();
    other_types_unchanged();
    callback_types_refused();
    if (failures)
    {
        std::fputs("m68kemu commodities objects: failed\n", stderr);
        return 1;
    }
    std::puts("m68kemu commodities objects: passed");
}
