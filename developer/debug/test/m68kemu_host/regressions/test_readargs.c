/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.
*/
#include <assert.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef uint8_t UBYTE;
typedef const UBYTE *CONST_STRPTR;
typedef uint16_t UWORD;
typedef uint32_t ULONG;
typedef int32_t LONG;
typedef uintptr_t IPTR;
typedef uintptr_t BPTR;
typedef intptr_t SIPTR;
typedef void *APTR;
typedef int BOOL;
#define TRUE 1
#define FALSE 0
#define BNULL ((BPTR)0)
#include "declarations.inc"
#define RD_SIZE (shadow_gen_layouts[0].m68k_size)

struct M68KEmuContext
{
    UBYTE *mem;
    ULONG mem_size;
    BOOL low_guard, shadow_full_logged;
    char program_name[32];
    UWORD num_shadows, num_libs;
    struct { ULONG m68k_addr; } libs[1];
    struct {
        ULONG m68k_addr;
        void *native_ptr;
        UWORD type;
        UBYTE saved_addr_only;
    } shadow_map[M68KEMU_MAX_SHADOWS];
    BPTR *handles;
    ULONG num_handles, handle_releases[M68KEMU_MAX_HANDLES];
    UBYTE handle_lock[M68KEMU_MAX_HANDLES];
    struct M68KReadArgs rdargs_blocks[M68KEMU_MAX_RDARGS];
};

struct Cpu { ULONG d[4]; };
#define THUNK_D(n) (((struct Cpu *)cpu)->d[n])
#define CopyMem(src, dst, size) memmove((dst), (src), (size))
#define bug(...) abort()
#define D(x) do { x; } while (0)
#define m68k_log(...) abort()
#define m68k_low_write_trap(...) abort()
#define m68k_screen_extras(...) abort()
#define m68k_drawinfo_extras(...) abort()
#define m68k_textfont_extras(...) abort()

struct ExAllControl;
struct TagItem;
static struct TagItem *m68k_to_native_taglist(struct M68KEmuContext *ctx, ULONG addr)
{
    assert(ctx && !addr);
    return NULL;
}

static UBYTE arena[65536];
static ULONG next_block = 4096, sizes[sizeof(arena)], blocks, vectors;
static BOOL fail_heap;
static LONG io_error;

static ULONG M68KEmu_HeapAlloc(const struct M68KEmuContext *ctx, ULONG size, ULONG flags)
{
    ULONG m = next_block;
    assert(!flags && size && size <= ctx->mem_size - m);
    if (fail_heap)
        return 0;
    sizes[m] = size;
    next_block += (size + 3) & ~3u;
    blocks++;
    return m;
}

static void M68KEmu_HeapFree(const struct M68KEmuContext *ctx, ULONG m, ULONG size)
{
    assert(m < ctx->mem_size && size && sizes[m] == size);
    sizes[m] = 0;
    blocks--;
}

static APTR AllocVec(size_t size, ULONG flags)
{
    APTR p = (flags & MEMF_CLEAR) ? calloc(1, size) : malloc(size);
    assert(p);
    vectors++;
    return p;
}

static void FreeVec(APTR p)
{
    assert(p && vectors);
    vectors--;
    free(p);
}

#define AllocMem(size, flags) AllocVec(size, flags)
static void FreeMem(APTR p, size_t size)
{
    assert(size);
    FreeVec(p);
    io_error = 0; /* The thunk must preserve a failed parse's IoErr over cleanup. */
}

static LONG IoErr(void) { return io_error; }
static void SetIoErr(LONG error) { io_error = error; }

static struct RDArgs *owned;
static struct RDArgs implicit;
static ULONG parses, releases, disposals;
static BOOL fail_parse;

static APTR AllocDosObject(ULONG type, const struct TagItem *tags)
{
    assert(type == DOS_RDARGS && !tags && !owned);
    owned = AllocVec(sizeof(*owned), MEMF_CLEAR);
    return owned;
}

static void FreeDosObject(ULONG type, APTR obj)
{
    assert(type == DOS_RDARGS && owned && obj == owned && !owned->RDA_DAList);
    FreeVec(owned);
    owned = NULL;
    disposals++;
}

enum { TEMPLATE = 1024, ARRAY = 1152, LOCAL = 1280, SOURCE = 1408, HELP = 1536, WORK = 1664 };
static const char line[] = "x song 42 one two\n";
static const char pattern[] = "FILE,COUNT/N,FILES/M";
static const char help[] = "Choose a module";

static void inspect_source(struct RDArgs *rd)
{
    struct CSource *src = &rd->RDA_Source;
    assert(src->CS_Buffer == arena + SOURCE && src->CS_Length == (LONG)sizeof(line) - 1);
    assert(src->CS_CurChr == 2 && !memcmp(src->CS_Buffer, line, sizeof(line)));
    assert(!rd->RDA_ExtHelp);
    if (rd->RDA_Flags & RDAF_NOALLOC)
    {
        assert(rd->RDA_BufSiz == 64 && rd->RDA_Buffer && rd->RDA_Buffer != arena + WORK);
        assert(rd->RDA_Buffer[63] == 123);
        memcpy(rd->RDA_Buffer, "song", sizeof("song"));
    }
    src->CS_CurChr = src->CS_Length;
    rd->RDA_Flags |= RDAF_STDIN;
}

static struct RDArgs *ReadArgs(CONST_STRPTR tmpl, SIPTR *array, struct RDArgs *rd)
{
    static LONG number = 42;
    static const char *const items[] = { "one", "two", NULL };

    assert(!strcmp((const char *)tmpl, pattern));
    parses++;
    if (!rd)
        rd = &implicit;
    else if (rd->RDA_Source.CS_Buffer)
        inspect_source(rd);
    else
        assert(rd->RDA_ExtHelp == arena + HELP && !strcmp((char *)rd->RDA_ExtHelp, help));
    assert(!rd->RDA_DAList);
    if (fail_parse)
    {
        array[0] = (SIPTR)"partial";
        SetIoErr(ERROR_BAD_NUMBER);
        return NULL;
    }
    rd->RDA_DAList = (IPTR)rd;
    array[0] = (SIPTR)((rd->RDA_Source.CS_Buffer) ? "song" : "shell");
    array[1] = (SIPTR)&number;
    array[2] = (SIPTR)items;
    return rd;
}

static void FreeArgs(struct RDArgs *rd)
{
    assert(rd && rd->RDA_DAList == (IPTR)rd);
    rd->RDA_DAList = 0;
    if (rd->RDA_Flags & RDAF_NOALLOC)
        FreeVec(rd->RDA_Buffer);
    releases++;
}

#include "thunks.inc"

static unsigned checks, failed;
#define CHECK(c) \
    do { \
        checks++; \
        if (!(c)) { failed++; printf("FAIL line %d: %s\n", __LINE__, #c); } \
    } while (0)

static ULONG read_args(struct M68KEmuContext *ctx, ULONG m)
{
    struct Cpu cpu = { { 0, TEMPLATE, ARRAY, m } };
    memset(arena + ARRAY, 0, 12);
    return (ULONG)thunk_dos_ReadArgs(ctx, &cpu);
}

static void free_args(struct M68KEmuContext *ctx, ULONG m)
{
    struct Cpu cpu = { { 0, m } };
    thunk_dos_FreeArgs(ctx, &cpu);
}

static void free_object(struct M68KEmuContext *ctx, ULONG m)
{
    struct Cpu cpu = { { 0, DOS_RDARGS, m } };
    thunk_dos_FreeDosObject(ctx, &cpu);
}

static void source_at(struct M68KEmuContext *ctx, ULONG m, LONG flags)
{
    memset(arena + m, 0, RD_SIZE);
    m68k_write32(ctx, m + OFF_CS_Buffer, SOURCE);
    m68k_write32(ctx, m + OFF_CS_Length, sizeof(line) - 1);
    m68k_write32(ctx, m + OFF_CS_CurChr, 2);
    m68k_write32(ctx, m + OFF_RDA_Flags, flags);
    if (flags & RDAF_NOALLOC)
    {
        m68k_write32(ctx, m + OFF_RDA_Buffer, WORK);
        m68k_write32(ctx, m + OFF_RDA_BufSiz, 64);
        arena[WORK + 63] = 123;
    }
}

static void results(struct M68KEmuContext *ctx, const char *file)
{
    ULONG s = m68k_read32(ctx, ARRAY);
    ULONG n = m68k_read32(ctx, ARRAY + 4);
    ULONG a = m68k_read32(ctx, ARRAY + 8);
    ULONG first = m68k_read32(ctx, a), second = m68k_read32(ctx, a + 4);

    CHECK(s && s < sizeof(arena) && !strcmp((char *)arena + s, file));
    CHECK(m68k_read32(ctx, n) == 42 && m68k_in_mem(ctx, a, 12));
    CHECK(first && first < sizeof(arena) && !strcmp((char *)arena + first, "one"));
    CHECK(second && second < sizeof(arena) && !strcmp((char *)arena + second, "two"));
    CHECK(!m68k_read32(ctx, a + 8));
}

static void allocated(struct M68KEmuContext *ctx, BOOL object_first)
{
    struct Cpu cpu = { { 0, DOS_RDARGS } };
    ULONG m = (ULONG)thunk_dos_AllocDosObject(ctx, &cpu);
    ULONG before = releases, freed = disposals;

    CHECK(m68k_in_mem(ctx, m, RD_SIZE) && shadow_lookup(ctx, m) == owned);
    source_at(ctx, m, RDAF_NOPROMPT);
    CHECK(read_args(ctx, m) == m && owned->RDA_DAList && blocks == 2);
    results(ctx, "song");
    CHECK(m68k_read32(ctx, m + OFF_CS_CurChr) == sizeof(line) - 1);
    CHECK(m68k_read32(ctx, m + OFF_RDA_Flags) == (RDAF_NOPROMPT | RDAF_STDIN));
    CHECK(!m68k_read32(ctx, m + OFF_RDA_DAList));
    if (object_first)
        free_object(ctx, m);
    else
    {
        free_args(ctx, m);
        CHECK(owned && shadow_lookup(ctx, m) == owned && blocks == 1);
        free_object(ctx, m);
    }
    free_args(ctx, m);
    CHECK(releases == before + 1 && disposals == freed + 1);
    CHECK(!blocks && !owned && !ctx->num_shadows && !vectors);
}

static void program_source(struct M68KEmuContext *ctx)
{
    ULONG before = releases;

    source_at(ctx, LOCAL, 0);
    CHECK(read_args(ctx, LOCAL) == LOCAL);
    results(ctx, "song");
    free_args(ctx, LOCAL);
    CHECK(releases == before + 1 && !blocks && !vectors);
    source_at(ctx, LOCAL, RDAF_NOPROMPT | RDAF_NOALLOC);
    CHECK(read_args(ctx, LOCAL) == LOCAL);
    results(ctx, "song");
    CHECK(!strcmp((char *)arena + WORK, "song") && arena[WORK + 63] == 123);
    CHECK(!read_args(ctx, LOCAL) && IoErr() == ERROR_OBJECT_IN_USE);
    free_args(ctx, LOCAL);
    CHECK(releases == before + 2 && !blocks && !vectors);
    CHECK(m68k_read32(ctx, LOCAL + OFF_CS_Buffer) == SOURCE);
    CHECK(m68k_read32(ctx, LOCAL + OFF_CS_CurChr) == sizeof(line) - 1);
}

static void failures(struct M68KEmuContext *ctx)
{
    ULONG before = parses, freed = releases;

    source_at(ctx, LOCAL, RDAF_NOPROMPT | RDAF_NOALLOC);
    arena[WORK] = 0;
    fail_parse = TRUE;
    CHECK(!read_args(ctx, LOCAL) && parses == before + 1 && IoErr() == ERROR_BAD_NUMBER);
    fail_parse = FALSE;
    CHECK(!arena[WORK]);
    CHECK(m68k_read32(ctx, LOCAL + OFF_CS_CurChr) == sizeof(line) - 1);
    CHECK(m68k_read32(ctx, LOCAL + OFF_RDA_Flags) ==
           (RDAF_NOPROMPT | RDAF_NOALLOC | RDAF_STDIN));
    CHECK(!m68k_read32(ctx, ARRAY) && releases == freed && !vectors && !blocks);
    source_at(ctx, LOCAL, RDAF_NOPROMPT);
    fail_heap = TRUE;
    CHECK(!read_args(ctx, LOCAL) && IoErr() == ERROR_NO_FREE_STORE);
    fail_heap = FALSE;
    CHECK(releases == freed + 1 && !vectors && !blocks);
}

static void command_line(struct M68KEmuContext *ctx)
{
    ULONG before = releases;
    ULONG handle = read_args(ctx, 0);

    CHECK(handle >= M68KEMU_HANDLE_BASE && m68k_to_host_or_shadow(ctx, handle) == &implicit);
    results(ctx, "shell");
    memset(arena + LOCAL, 0, RD_SIZE);
    m68k_write32(ctx, LOCAL + OFF_RDA_ExtHelp, HELP);
    CHECK(read_args(ctx, LOCAL) == LOCAL && blocks == 2);
    results(ctx, "shell");
    free_args(ctx, LOCAL);
    CHECK(m68k_to_host_or_shadow(ctx, handle) == &implicit && blocks == 1);
    free_args(ctx, handle);
    CHECK(!m68k_to_host_or_shadow(ctx, handle) && releases == before + 2 && !blocks);
    FreeVec(ctx->handles);
    ctx->handles = NULL;
    CHECK(!vectors);
}

int main(void)
{
    static struct M68KEmuContext ctx;
    ctx.mem = arena;
    ctx.mem_size = sizeof(arena);
    memcpy(arena + TEMPLATE, pattern, sizeof(pattern));
    memcpy(arena + SOURCE, line, sizeof(line));
    memcpy(arena + HELP, help, sizeof(help));
    allocated(&ctx, FALSE);
    allocated(&ctx, TRUE);
    program_source(&ctx);
    failures(&ctx);
    command_line(&ctx);
    printf("readargs: %u checks, %u failures\n", checks, failed);
    return failed != 0;
}
