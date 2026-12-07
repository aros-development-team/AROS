/* Copyright (C) 2026, The AROS Development Team. All rights reserved.
   Author: Michele Dipace (@kaffeine1)
   FindName and OpenLibrary on libraries already recorded in the guest. */
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>

#include <exec/types.h>

#include "m68kemu_offsets.h"
#include "constants.inc"

struct List;
struct Node { UBYTE ln_Type; };
struct M68KTaskState { ULONG tail_pc, tail_d0, tail_a0, tail_a6; };
struct M68KLibraryRecord { char name[64]; ULONG base, reopen; };
struct M68KEmuContext
{
    UBYTE *mem;
    ULONG mem_size, m68k_sysbase;
    BOOL trace_calls;
    /* The thunks index the records the same way with either table shape. */
    struct M68KLibraryRecord *m68klibs;
    UWORD num_m68klibs;
    struct M68KTaskState task;
};
struct TestCPU { ULONG d[8], a[8]; };
#define THUNK_A(n) (((struct TestCPU *)cpu)->a[n])
#define THUNK_D(n) (((struct TestCPU *)cpu)->d[n])
#define THUNK_PTR(n) m68k_to_host(ctx, THUNK_A(n))

enum
{
    ARENA_SIZE = 4096, SYSBASE = 256,
    DISK_BASE = 1024, ADDED_BASE = 1280, BAD_NAME_BASE = 1536, LATE_BASE = 1792,
    DISK_REOPEN = 1060, ADDED_REOPEN = 1316,
    DISK_NAME = 2048, ADDED_NAME = 2080, RENAMED_NAME = 2112, UPPER_NAME = 2144,
    FILE_ALIAS = 2176, FILE_PATH = 2208, MISSING_NAME = 2240, PROJECTED_NAME = 2272,
    SHORT_NAME = 2304, LATE_NAME = 2336, END_NAME = ARENA_SIZE - 1,
    OPEN_COUNT = 32, LIB_VERSION = 33,
};

static UBYTE arena[ARENA_SIZE], saved[ARENA_SIZE];
static struct M68KLibraryRecord records[18] = {
    [0] = { "disk-file.library", DISK_BASE, DISK_REOPEN },
    [1] = { "Registered.library", ADDED_BASE, ADDED_REOPEN },
    [2] = { "bad-name.library", BAD_NAME_BASE, 0 },
    [17] = { "late.library", LATE_BASE, 0 },
};
static struct M68KEmuContext context = {
    .mem = arena, .mem_size = ARENA_SIZE, .m68k_sysbase = SYSBASE,
    .m68klibs = records, .num_m68klibs = 3,
};
static const struct M68KTaskState idle_tail = { 0x190, 0x222, 0x333, 0x444 };
static unsigned checks, failures, projection_calls, other_calls;

static void check(BOOL condition, const char *label)
{
    checks++;
    if (!condition)
    {
        printf("FAIL: %s\n", label);
        failures++;
    }
}

#include "accessors.inc"

static void *shadow_lookup(struct M68KEmuContext *ctx, ULONG addr)
{ (void)ctx; (void)addr; other_calls++; return NULL; }
static struct Node *FindName(struct List *list, CONST_STRPTR name)
{ (void)list; (void)name; other_calls++; return NULL; }
static ULONG shadow_create_by_name(struct M68KEmuContext *ctx, const char *name, void *node)
{ (void)ctx; (void)name; (void)node; other_calls++; return 0; }
static IPTR thunk_exec_FindPort(struct M68KEmuContext *ctx, void *cpu)
{ (void)ctx; (void)cpu; other_calls++; return 0; }
static IPTR thunk_exec_FindSemaphore(struct M68KEmuContext *ctx, void *cpu)
{ (void)ctx; (void)cpu; other_calls++; return 0; }
static ULONG M68KEmu_FindLibBase(struct M68KEmuContext *ctx, const char *name)
{ (void)ctx; (void)name; other_calls++; return 0; }
static ULONG M68KEmu_OpenLibrary(struct M68KEmuContext *ctx, const char *name)
{
    projection_calls++;
    return name == (const char *)ctx->mem + PROJECTED_NAME ? ctx->m68k_sysbase : 0;
}
static ULONG m68k_open_class_library(struct M68KEmuContext *ctx, const char *name, ULONG version)
{ (void)ctx; (void)name; (void)version; return 0; }
static ULONG M68KEmu_LoadM68KLibrary(struct M68KEmuContext *ctx, const char *name, ULONG version)
{ (void)ctx; (void)name; (void)version; other_calls++; return 0; }
static BOOL m68k_socket_task_open(struct M68KEmuContext *ctx)
{ (void)ctx; other_calls++; return 0; }
static struct M68KTaskState *m68k_ts(struct M68KEmuContext *ctx)
{ return &ctx->task; }
static STRPTR FilePart(STRPTR path)
{
    STRPTR basename = path;

    for (STRPTR p = path; *p; p++)
        if (*p == '/' || *p == ':')
            basename = p + 1;
    return basename;
}
static void bug(const char *format, ...)
{ (void)format; }

#include "thunks.inc"

static void put32(ULONG at, ULONG value)
{
    assert(m68k_in_mem(&context, at, 4));
    arena[at] = (UBYTE)(value >> 24);
    arena[at + 1] = (UBYTE)(value >> 16);
    arena[at + 2] = (UBYTE)(value >> 8);
    arena[at + 3] = (UBYTE)value;
}

static IPTR find_name(ULONG list_offset, ULONG name)
{
    struct TestCPU cpu = { .a = { SYSBASE + list_offset, name } };
    return thunk_exec_FindName(&context, &cpu);
}

static void setup(void)
{
    ULONG list = SYSBASE + M68K_EXECBASE_LIBLIST;

    /* The projected Exec base is the only node linked into this sample list. */
    put32(list, SYSBASE);
    put32(list + 8, SYSBASE);
    put32(SYSBASE, list + 4);
    put32(SYSBASE + 4, list);
    put32(SYSBASE + M68K_LIB_LNNAME, PROJECTED_NAME);
    put32(DISK_BASE + M68K_LIB_LNNAME, DISK_NAME);
    put32(ADDED_BASE + M68K_LIB_LNNAME, ADDED_NAME);
    put32(BAD_NAME_BASE + M68K_LIB_LNNAME, END_NAME);
    put32(LATE_BASE + M68K_LIB_LNNAME, LATE_NAME);
    arena[DISK_BASE + M68K_LIB_VERSION + 1] = LIB_VERSION;
    arena[DISK_BASE + OPEN_COUNT + 1] = 7;
    arena[ADDED_BASE + OPEN_COUNT + 1] = 3;

    strcpy((char *)arena + DISK_NAME, "DiskNode.library");
    strcpy((char *)arena + ADDED_NAME, "Registered.library");
    strcpy((char *)arena + RENAMED_NAME, "Renamed.library");
    strcpy((char *)arena + UPPER_NAME, "DISKNODE.LIBRARY");
    strcpy((char *)arena + FILE_ALIAS, "disk-file.library");
    strcpy((char *)arena + FILE_PATH, "LIBS68K:dir/DISK-FILE.LIBRARY");
    strcpy((char *)arena + MISSING_NAME, "xylophone.library");
    strcpy((char *)arena + PROJECTED_NAME, "exec.library");
    strcpy((char *)arena + SHORT_NAME, "DiskNode");
    strcpy((char *)arena + LATE_NAME, "late.library");
    arena[END_NAME] = 'x';
    for (unsigned i = 3; i < 17; i++)
        records[i] = records[2];
    context.task = idle_tail;
}

static BOOL tail_is(ULONG pc, ULONG d0, ULONG a0, ULONG a6)
{
    return context.task.tail_pc == pc && context.task.tail_d0 == d0 &&
           context.task.tail_a0 == a0 && context.task.tail_a6 == a6;
}

static void find_recorded(void)
{
    const ULONG list = M68K_EXECBASE_LIBLIST;

    memcpy(saved, arena, sizeof(arena));
    check(find_name(list, DISK_NAME) == DISK_BASE, "disk record matches its node name");
    check(find_name(list, ADDED_NAME) == ADDED_BASE, "AddLibrary record matches its node name");
    check(projection_calls == 0, "guest hits bypass the projection path");
    check(m68k_read16(&context, DISK_BASE + OPEN_COUNT) == 7 &&
          m68k_read16(&context, ADDED_BASE + OPEN_COUNT) == 3, "guest open counts are untouched");
    check(tail_is(idle_tail.tail_pc, idle_tail.tail_d0, idle_tail.tail_a0, idle_tail.tail_a6),
          "guest lookup preserves pending tail state");
    check(memcmp(saved, arena, sizeof(arena)) == 0, "guest memory and list links are untouched");

    check(find_name(list, UPPER_NAME) == 0, "guest node names are case-sensitive");
    check(find_name(list, SHORT_NAME) == 0, "a prefix without the full node name misses");
    check(find_name(list, FILE_ALIAS) == 0, "the recorded basename alone misses");
    check(find_name(list, FILE_PATH) == 0, "a DOS path to the recorded file misses");
    check(find_name(list, MISSING_NAME) == 0, "unknown name misses, including a truncated node name");
    check(find_name(list, LATE_NAME) == 0, "records beyond the live count are ignored");
    check(find_name(M68K_EXECBASE_DEVICELIST, DISK_NAME) == 0 &&
          find_name(M68K_EXECBASE_RESOURCELIST, ADDED_NAME) == 0, "library records apply only to LibList");

    unsigned before = projection_calls;
    check(find_name(list, 0) == 0 && find_name(list, END_NAME) == 0 &&
          projection_calls == before, "null and unterminated queries never reach projection");
    before = projection_calls;
    check(find_name(list, PROJECTED_NAME) == SYSBASE && projection_calls == before + 1,
          "projected library fallback returns the existing base");

    put32(ADDED_BASE + M68K_LIB_LNNAME, RENAMED_NAME);
    check(find_name(list, ADDED_NAME) == 0, "old name misses after a guest rename");
    check(find_name(list, RENAMED_NAME) == ADDED_BASE, "the live node name follows a guest rename");
    put32(ADDED_BASE + M68K_LIB_LNNAME, 0);
    check(find_name(list, RENAMED_NAME) == 0, "a missing node name is ignored");

    put32(ADDED_BASE + M68K_LIB_LNNAME, RENAMED_NAME);

    /* Model a grown table with a matching record past the old capacity. */
    context.num_m68klibs = 18;
    check(find_name(list, LATE_NAME) == LATE_BASE, "lookup visits records beyond the old capacity");
    context.num_m68klibs = 3;
    check(other_calls == 0, "FindName takes no other resolver, load or reopen path");
}

static void open_recorded(void)
{
    struct TestCPU cpu = { .d = { 0xabcd0000u | LIB_VERSION }, .a = { 0, FILE_PATH, [6] = SYSBASE } };

    check(thunk_exec_OpenLibrary(&context, &cpu) == DISK_BASE,
          "OpenLibrary reuses the file basename regardless of case and directory");
    check(tail_is(DISK_REOPEN, LIB_VERSION, 0, SYSBASE), "OpenLibrary queues the existing reopen code");

    context.task = idle_tail;
    cpu.d[0] = LIB_VERSION + 1;
    check(thunk_exec_OpenLibrary(&context, &cpu) == 0, "OpenLibrary rejects a higher version");
    check(tail_is(idle_tail.tail_pc, idle_tail.tail_d0, idle_tail.tail_a0, idle_tail.tail_a6),
          "version rejection preserves pending tail state");

    cpu.a[1] = ADDED_NAME;
    check(thunk_exec_OldOpenLibrary(&context, &cpu) == ADDED_BASE,
          "OldOpenLibrary still uses the stored AddLibrary name after a rename");
    check(tail_is(ADDED_REOPEN, 0, 0, SYSBASE), "OldOpenLibrary queues a version-zero reopen");
    check(other_calls == 0, "recorded OpenLibrary calls never try to load the guest file again");
}

int main(void)
{
    setup();
    find_recorded();
    open_recorded();
    printf("m68kemu FindName libraries: %u checks, %u failed\n", checks, failures);
    return failures ? 1 : 0;
}
