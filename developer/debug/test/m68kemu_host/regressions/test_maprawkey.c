/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.
    Author: Michele Dipace (@kaffeine1)

    Exercise the MapRawKey vector with 68k event bytes and a recording
    native call. CPU registers and the guest memory arena are fixture doubles.
*/
#include <stdint.h>
#include <stdio.h>
#include <string.h>

typedef uint8_t UBYTE;
typedef uint16_t UWORD;
typedef int16_t WORD;
typedef uint32_t ULONG;
typedef int32_t LONG;
typedef uintptr_t IPTR;
typedef int BOOL;
typedef void *APTR;
typedef char *STRPTR;
typedef const char *CONST_STRPTR;

struct InputEvent
{
    struct InputEvent *ie_NextEvent;
    UBYTE ie_Class, ie_SubClass;
    UWORD ie_Code, ie_Qualifier;
    union
    {
        struct { WORD ie_x, ie_y; } ie_xy;
        APTR ie_addr;
        struct
        {
            UBYTE ie_prev1DownCode, ie_prev1DownQual;
            UBYTE ie_prev2DownCode, ie_prev2DownQual;
        } ie_dead;
    } ie_position;
    struct { ULONG tv_secs, tv_micro; } ie_TimeStamp;
};
#define ie_Prev1DownCode ie_position.ie_dead.ie_prev1DownCode
#define ie_Prev1DownQual ie_position.ie_dead.ie_prev1DownQual
#define ie_Prev2DownCode ie_position.ie_dead.ie_prev2DownCode
#define ie_Prev2DownQual ie_position.ie_dead.ie_prev2DownQual

struct KeyMap { UBYTE unused; };
struct M68KEmuContext
{
    UBYTE *mem;
    ULONG mem_size;
    APTR *handles;
    ULONG num_handles;
    struct { ULONG m68k_addr; APTR native_ptr; } shadow_map[1];
    UWORD num_shadows;
};
struct M68KThunkEntry
{
    UWORD lvo;
    IPTR (*thunk)(struct M68KEmuContext *, void *);
};
struct FixtureCPU { ULONG a[3], d[2]; };
#define THUNK_A(n) (((struct FixtureCPU *)cpu)->a[n])
#define THUNK_D(n) (((struct FixtureCPU *)cpu)->d[n])
#define THUNK_PTR(n) m68k_to_host_or_shadow(ctx, THUNK_A(n))

enum { MEM_SIZE = 0x800, EVENT = 0x480, BUFFER = 0x520, GUEST_MAP = 0x580, SHADOW_MAP = 0x600 };
/* Padding and alignment keep the generated thunk's invalid native arguments
   observable, including a full native read from a truncated guest event. */
static union
{
    struct InputEvent align;
    UBYTE bytes[MEM_SIZE + sizeof(struct InputEvent)];
} arena;

static const UBYTE event_bytes[] = {
    0x00, 0x00, 0x06, 0x80,             /* next event */
    0x01, 0x07, 0x00, 0x20, 0x00, 0x01, /* class, subclass, code, qualifier */
    0x31, 0x02, 0x32, 0x04,             /* previous key codes and qualifiers */
    0x12, 0x34, 0x56, 0x78, 0x00, 0x01, 0x02, 0x03
};
static const char mapped[] = "Ab";
static struct InputEvent seen_event;
static CONST_STRPTR seen_buffer;
static LONG seen_length;
static struct KeyMap *seen_map;
static unsigned calls, checks, failed;

/* The generated thunk types the buffer as CONST_STRPTR. The backing buffer
   is writable, so the double can record either thunk's argument and write. */
static WORD MapRawKey(struct InputEvent *event, CONST_STRPTR buffer, LONG length,
                      struct KeyMap *keymap)
{
    calls++;
    seen_buffer = buffer;
    seen_length = length;
    seen_map = keymap;
    if (!event)
        return 0;
    memcpy(&seen_event, event, sizeof(seen_event));
    if (!buffer || length < (LONG)(sizeof(mapped) - 1))
        return -1;
    memcpy((STRPTR)buffer, mapped, sizeof(mapped) - 1);
    return sizeof(mapped) - 1;
}

#include "maprawkey.inc"

static void call_maprawkey(struct M68KEmuContext *ctx, struct FixtureCPU *cpu)
{
    const struct M68KThunkEntry *tables[] = { manual_thunks, generated_thunks };
    cpu->d[0] = 0x11223344;
    for (unsigned i = 0; i < sizeof(tables) / sizeof(tables[0]); i++)
    {
        for (const struct M68KThunkEntry *entry = tables[i]; entry->thunk; entry++)
        {
            if (entry->lvo == 42)
            {
                cpu->d[0] = (ULONG)entry->thunk(ctx, cpu);
                return;
            }
        }
    }
}

#define CHECK(condition, message) do { \
    checks++; \
    if (!(condition)) { failed++; fprintf(stderr, "FAIL: %s\n", message); } \
} while (0)

int main(void)
{
    struct KeyMap native_map, shadow_map;
    APTR handles[] = { &native_map };
    UBYTE *memory = arena.bytes;
    struct M68KEmuContext ctx = {
        .mem = memory, .mem_size = MEM_SIZE,
        .handles = handles, .num_handles = 1,
        .shadow_map = { { SHADOW_MAP, &shadow_map } }, .num_shadows = 1
    };
    struct FixtureCPU cpu = { .a = { EVENT, BUFFER, 0 }, .d = { 0, 8 } };
    struct InputEvent *null_event = NULL;

    memcpy(memory + EVENT, event_bytes, sizeof(event_bytes));
    memory[BUFFER + 2] = 0x5a;
    call_maprawkey(&ctx, &cpu);
    CHECK(calls == 1 && seen_buffer == (STRPTR)memory + BUFFER && seen_length == 8,
          "native receives the guest buffer and its length");
    /* Compare the pointer bytes so the base never evaluates a guest link as a native pointer. */
    CHECK(memcmp(&seen_event.ie_NextEvent, &null_event, sizeof(null_event)) == 0,
          "the native event has no next event");
    CHECK(seen_event.ie_Class == 1 && seen_event.ie_SubClass == 7 &&
          seen_event.ie_Code == 0x20 && seen_event.ie_Qualifier == 0x0001,
          "the raw key arrives with its subclass, code and qualifier");
    CHECK(seen_event.ie_Prev1DownCode == 0x31 && seen_event.ie_Prev1DownQual == 0x02 &&
          seen_event.ie_Prev2DownCode == 0x32 && seen_event.ie_Prev2DownQual == 0x04,
          "the previous keys arrive in the right members");
    CHECK(seen_event.ie_TimeStamp.tv_secs == 0x12345678 && seen_event.ie_TimeStamp.tv_micro == 0x00010203,
          "the native timestamp has both values");
    CHECK(memcmp(memory + BUFFER, mapped, sizeof(mapped) - 1) == 0 && memory[BUFFER + 2] == 0x5a,
          "the mapped bytes reach the guest buffer without a terminator write");
    CHECK(cpu.d[0] == 2, "D0 receives the character count");
    CHECK(seen_map == NULL, "A2 zero selects the default key map");

    cpu.d[1] = 1;
    calls = 0;
    call_maprawkey(&ctx, &cpu);
    CHECK(calls == 1 && cpu.d[0] == 0xffffffffU, "a native WORD -1 is sign-extended in D0");

    cpu.d[1] = 8;
    cpu.a[2] = GUEST_MAP;
    calls = 0;
    call_maprawkey(&ctx, &cpu);
    CHECK(calls == 1 && seen_map == NULL, "a guest KeyMap selects the default key map");
    cpu.a[2] = M68KEMU_HANDLE_BASE;
    calls = 0;
    call_maprawkey(&ctx, &cpu);
    CHECK(calls == 1 && seen_map == &native_map, "a handle resolves to its native key map");
    cpu.a[2] = SHADOW_MAP;
    calls = 0;
    call_maprawkey(&ctx, &cpu);
    CHECK(calls == 1 && seen_map == &shadow_map, "a registered copy resolves to its native key map");

    cpu.a[2] = 0;
    cpu.a[0] = MEM_SIZE + 8;
    calls = 0;
    call_maprawkey(&ctx, &cpu);
    CHECK(calls == 0 && cpu.d[0] == 0, "an event outside guest memory returns zero without a native call");
    cpu.a[0] = MEM_SIZE - 8;
    calls = 0;
    call_maprawkey(&ctx, &cpu);
    CHECK(calls == 0 && cpu.d[0] == 0, "a truncated event returns zero without a native call");

    cpu.a[0] = EVENT;
    cpu.a[1] = MEM_SIZE - 1;
    cpu.d[1] = 2;
    memory[MEM_SIZE - 1] = 0x5a;
    memory[MEM_SIZE] = 0xa5;
    calls = 0;
    call_maprawkey(&ctx, &cpu);
    CHECK(calls == 0 && cpu.d[0] == 0xffffffffU, "a length past the end is refused as overflow");
    CHECK(memory[MEM_SIZE - 1] == 0x5a && memory[MEM_SIZE] == 0xa5,
          "the refusal leaves both sides of the boundary intact");

    cpu.a[1] = MEM_SIZE - 2;
    calls = 0;
    call_maprawkey(&ctx, &cpu);
    CHECK(calls == 1 && cpu.d[0] == 2 && memcmp(memory + MEM_SIZE - 2, mapped, 2) == 0,
          "an exact fit at the end of guest memory succeeds");

    cpu.a[1] = BUFFER;
    cpu.d[1] = 0xffffffffU;
    calls = 0;
    call_maprawkey(&ctx, &cpu);
    CHECK(calls == 0 && cpu.d[0] == 0xffffffffU, "a negative length is refused as overflow");
    CHECK(memcmp(memory + EVENT, event_bytes, sizeof(event_bytes)) == 0,
          "the guest event is unchanged");

    printf("MapRawKey: %u checks, %u failed\n", checks, failed);
    return failed ? 1 : 0;
}
