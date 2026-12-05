/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    NewFontContents gives the program a copy it can read; DisposeFontContents frees it.
*/
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

typedef uint8_t UBYTE;
typedef uint16_t UWORD;
typedef uint32_t ULONG;
typedef uintptr_t IPTR, BPTR;
typedef int BOOL;
enum { FALSE, TRUE };
typedef void *APTR;
typedef char *STRPTR;
typedef const char *CONST_STRPTR;

enum { FCH_ID = 0x0f00, TFCH_ID = 0x0f02, OFCH_ID = 0x0f03, MAXFONTPATH = 256,
       MAXFONTNAME = 32, FSF_TAGGED = 0x80, TAG_DONE = 0, TAG_IGNORE = 1,
       TAG_MORE = 2, TAG_SKIP = 3, OT_Indirect = 0x8000,
       MEMF_PUBLIC = 1, MEMF_CLEAR = 1 << 16 };
enum { NAME = 0x400, NAME31 = 0x420, NAME32 = 0x450, BLOCK = 0x500, ENTRY = 260,
       BLOCK_SIZE = 4 + 2 * ENTRY, HANDLE = 0x7f000000,
       NATIVE_NULL = 0, ALLOC_FAIL = 1, FULL_TAGS = 2, OVER_TAGS = 3, NO_TAGS = 4 };
#define TA_DeviceDPI  0x80000001UL
#define OT_DotSize    0x80000002UL
#define OT_PointHeight 0x80000008UL
#define OT_OTagPath   0x80008014UL

struct FontContentsHeader { UWORD fch_FileID, fch_NumEntries; };
struct FontContents {
    char fc_FileName[MAXFONTPATH];
    UWORD fc_YSize;
    UBYTE fc_Style, fc_Flags;
};
struct TFontContents {
    char tfc_FileName[MAXFONTPATH - 2];
    UWORD tfc_TagCount, tfc_YSize;
    UBYTE tfc_Style, tfc_Flags;
};
struct TagItem { ULONG ti_Tag; IPTR ti_Data; };
#ifndef M68KEMU_MAX_FONTCONTENTS
#define M68KEMU_MAX_FONTCONTENTS 64
#endif
struct M68KEmuContext {
    UBYTE *mem;
    ULONG mem_size;
    BOOL low_guard;
    ULONG font_contents[M68KEMU_MAX_FONTCONTENTS];
    char program_name[32];
};
struct M68KThunkEntry {
    ULONG lvo;
    IPTR (*thunk)(struct M68KEmuContext *, void *);
};
struct M68KFakeLibBase {
    const struct M68KThunkEntry *thunks, *gen_thunks;
    ULONG num_thunks, num_gen_thunks;
};
static struct {
    struct FontContentsHeader header;
    struct FontContents entries[2];
} native;
static const struct FontContents fonts[] = { {"a/12", 0x0123, 2, 4}, {"a/23", 0x0234, 8, 0x40} };
static UBYTE memory[2048];
static struct M68KEmuContext guest = { memory, sizeof(memory), 1, {0}, "test" };
static ULONG regs[2] = { 0x1234 };
static ULONG expected_name_addr = NAME;
static unsigned failures, allocs, frees, disposals, handle_calls, new_calls, log_calls;
static UWORD mode;

static void check(BOOL ok, const char *what, int line)
{
    if (!ok) {
        fprintf(stderr, "FAIL line %d: %s\n", line, what);
        failures++;
    }
}
#define CHECK(x) check((x), #x, __LINE__)
#define THUNK_A(n) (((ULONG *)cpu)[n])
#define THUNK_PTR(n) (m68k_to_host_or_shadow(ctx, THUNK_A(n)))
#define m68k_low_write_trap(context, addr, who) CHECK(0)

static void m68k_log(struct M68KEmuContext *ctx, const char *fmt, ...)
{
    (void)ctx;
    (void)fmt;
    log_calls++;
}

static ULONG AROS_BE2LONG(ULONG x)
{
    const UBYTE *p = (const UBYTE *)&x;
    return ((ULONG)p[0] << 24) | ((ULONG)p[1] << 16) | ((ULONG)p[2] << 8) | p[3];
}

static BPTR m68k_bptr_in(struct M68KEmuContext *ctx, ULONG lock)
{
    CHECK(ctx == &guest && lock == 0x1234);
    return 0x5678;
}

/* The generated base thunk passes a const string. */
static struct FontContentsHeader *NewFontContents(BPTR lock, CONST_STRPTR name)
{
    CHECK(lock == 0x5678 && name == (CONST_STRPTR)(memory + expected_name_addr));
    new_calls++;
    if (mode == NATIVE_NULL)
        return NULL;
    native.header = (struct FontContentsHeader){
        mode == ALLOC_FAIL ? FCH_ID :
        (mode == FULL_TAGS || mode == OVER_TAGS || mode == NO_TAGS ? TFCH_ID : mode), 2
    };
    memcpy(native.entries, fonts, sizeof(fonts));
    if (mode == OVER_TAGS) {
        /* A tag count larger than the entry can hold. Native writes those
           tags over the name; here the name stays, so the copy must drop it. */
        const UWORD count = MAXFONTPATH / sizeof(struct TagItem) + 1;
        char *bytes = native.entries[0].fc_FileName;
        memcpy(bytes + offsetof(struct TFontContents, tfc_TagCount), &count, sizeof(count));
        native.entries[0].fc_Style |= FSF_TAGGED;
    } else if (mode == NO_TAGS) {
        /* FSF_TAGGED without a tag list: native writes no tags, count 0. */
        native.entries[0].fc_Style |= FSF_TAGGED;
    } else if (mode == FULL_TAGS) {
        const UWORD count = MAXFONTPATH / sizeof(struct TagItem);
        struct TagItem item = { TAG_DONE, 0 };
        char *bytes = native.entries[0].fc_FileName;
        memset(bytes, 0, MAXFONTPATH);
        memcpy(bytes, &item, sizeof(item));
        memcpy(bytes + offsetof(struct TFontContents, tfc_TagCount), &count, sizeof(count));
        native.entries[0].fc_Style |= FSF_TAGGED;
    } else if (mode == TFCH_ID || mode == OFCH_ID) {
        const struct TagItem items[] = {
            { AROS_BE2LONG(TA_DeviceDPI), AROS_BE2LONG(0x00480060) },
            { AROS_BE2LONG(OT_OTagPath), AROS_BE2LONG((ULONG)(IPTR)name) },
            { AROS_BE2LONG(TAG_IGNORE), AROS_BE2LONG(0xdeadbeef) },
            { AROS_BE2LONG(OT_DotSize), AROS_BE2LONG(0x00640064) },
            { AROS_BE2LONG(OT_PointHeight), AROS_BE2LONG(0x00370000) },
            { TAG_DONE, 0 },
        };
        const UWORD count = 7; /* Native can leave unused slots after TAG_DONE. */
        char *bytes = native.entries[0].fc_FileName;
        memcpy(bytes + MAXFONTPATH - count * sizeof(*items), items, sizeof(items));
        memcpy(bytes + offsetof(struct TFontContents, tfc_TagCount), &count, sizeof(count));
        native.entries[0].fc_Style |= FSF_TAGGED;
    }
    return &native.header;
}

static void DisposeFontContents(struct FontContentsHeader *block)
{
    disposals++;
    if (block == &native.header)
        memset(&native, 0xcc, sizeof(native));
    else
        CHECK(0);
}

static ULONG m68k_native_out(struct M68KEmuContext *ctx, APTR ptr)
{
    CHECK(ctx == &guest);
    handle_calls++;
    return ptr ? HANDLE : 0;
}

static APTR m68k_to_host_or_shadow(struct M68KEmuContext *ctx, ULONG addr)
{
    CHECK(ctx == &guest);
    return addr == HANDLE && handle_calls ? &native.header : NULL;
}

static ULONG M68KEmu_HeapAlloc(struct M68KEmuContext *ctx, ULONG size, ULONG flags)
{
    allocs++;
    CHECK(ctx == &guest && size == BLOCK_SIZE && flags == (MEMF_PUBLIC | MEMF_CLEAR));
    if (mode == ALLOC_FAIL)
        return 0;
    memset(memory + BLOCK, 0, BLOCK_SIZE);
    return BLOCK;
}

static void M68KEmu_HeapFree(struct M68KEmuContext *ctx, ULONG addr, ULONG size)
{
    CHECK(ctx == &guest && addr == BLOCK && size == 0);
    frees++;
}
#include "newfontcontents.inc"

int main(void)
{
    const struct M68KFakeLibBase lib = {
        m68kemu_thunks_diskfont_manual, m68kemu_thunks_diskfont_gen,
        m68kemu_thunks_diskfont_manual_count, m68kemu_thunks_diskfont_gen_count,
    };
    const UWORD cases[] = { FCH_ID, TFCH_ID, OFCH_ID, FULL_TAGS, OVER_TAGS, NO_TAGS,
                            NATIVE_NULL, ALLOC_FAIL };
    memcpy(memory + NAME, "a.font", sizeof("a.font"));
    for (unsigned c = 0; c < sizeof(cases) / sizeof(*cases); c++) {
        mode = cases[c];
        BOOL tagged = mode == TFCH_ID || mode == OFCH_ID || mode == FULL_TAGS || mode == NO_TAGS;
        UWORD expect_id = mode == FULL_TAGS || mode == OVER_TAGS || mode == NO_TAGS ? TFCH_ID : mode;
        BOOL success = mode != NATIVE_NULL && mode != ALLOC_FAIL;
        allocs = frees = disposals = handle_calls = new_calls = 0;
        regs[1] = NAME;
        ULONG addr = dispatch(&guest, regs, &lib, 42);
        CHECK(addr == (success ? (ULONG)BLOCK : 0) && handle_calls == 0 && new_calls == 1);
        CHECK(allocs == (unsigned)(mode != NATIVE_NULL) && disposals == allocs);
        if (addr == BLOCK) {
            CHECK(m68k_read16(&guest, addr) == expect_id && m68k_read16(&guest, addr + 2) == 2);
            for (unsigned i = 0; i < 2; i++) {
                ULONG entry = addr + 4 + i * ENTRY;
                if ((mode == FULL_TAGS || mode == OVER_TAGS) && i == 0)
                    CHECK(memory[entry] == 0);
                else
                    CHECK(memcmp(memory + entry, fonts[i].fc_FileName, sizeof("a/12")) == 0);
                CHECK(m68k_read16(&guest, entry + 256) == fonts[i].fc_YSize);
                CHECK(memory[entry + 258] == (fonts[i].fc_Style | (tagged && !i ? FSF_TAGGED : 0)));
                CHECK(memory[entry + 259] == fonts[i].fc_Flags);
            }
            if (mode == OVER_TAGS) {
                /* the name area held native tags: the copy keeps nothing of it */
                UBYTE zeros[MAXFONTPATH] = {0};
                CHECK(memcmp(memory + addr + 4, zeros, sizeof(zeros)) == 0);
            }
            if (mode == NO_TAGS)
                CHECK(m68k_read16(&guest, addr + 4 + 254) == 0);
            if (mode == FULL_TAGS) {
                ULONG entry = addr + 4;
                CHECK(m68k_read16(&guest, entry + 254) == 1);
                CHECK(m68k_read32(&guest, entry + 248) == TAG_DONE);
            } else if (tagged && mode != NO_TAGS) {
                ULONG entry = addr + 4;
                /* all non-indirect value tags survive; control and OT_Indirect tags are skipped */
                const ULONG tags[] = {
                    TA_DeviceDPI, 0x00480060,
                    OT_DotSize, 0x00640064,
                    OT_PointHeight, 0x00370000,
                    TAG_DONE, 4,
                };
                CHECK(m68k_read16(&guest, entry + 254) == 4);
                CHECK(m68k_read16(&guest, entry + ENTRY + 254) == 0);
                for (unsigned i = 0; i < sizeof(tags) / sizeof(*tags); i++)
                    CHECK(m68k_read32(&guest, entry + 224 + 4 * i) == tags[i]);
                CHECK(m68k_read32(&guest, entry + 220) == 0);
            }
            m68k_write16(&guest, addr + 2, 0xffff); /* The heap records the size. */
        }
        if (success) {
            regs[1] = addr;
            CHECK(dispatch(&guest, regs, &lib, 48) == 0 && frees == 1 && disposals == 1);
            /* Double-dispose is ignored and logged, never freed twice. */
            unsigned logs_before = log_calls;
            CHECK(dispatch(&guest, regs, &lib, 48) == 0 && frees == 1 && log_calls == logs_before + 1);
        }
    }

    /* DisposeFontContents ignores NULL silently and ignores/logs non-bridge addresses. */
    unsigned before_disp = disposals, before_logs = log_calls;
    frees = 0;
    regs[1] = 0;
    CHECK(dispatch(&guest, regs, &lib, 48) == 0 && !frees && log_calls == before_logs);
    regs[1] = BLOCK + 16; /* interior program address not returned by NewFontContents */
    CHECK(dispatch(&guest, regs, &lib, 48) == 0 && !frees && log_calls == before_logs + 1);
    regs[1] = NAME; /* program's own data */
    CHECK(dispatch(&guest, regs, &lib, 48) == 0 && !frees && log_calls == before_logs + 2);
    regs[1] = sizeof(memory);
    CHECK(dispatch(&guest, regs, &lib, 48) == 0 && !frees && disposals == before_disp &&
          log_calls == before_logs + 3);

    /* fontName validation: NULL, >= MAXFONTNAME, and unterminated tail are refused. */
    mode = FCH_ID;
    new_calls = 0;
    regs[1] = 0;
    CHECK(dispatch(&guest, regs, &lib, 42) == 0 && new_calls == 0);
    regs[1] = sizeof(memory);
    CHECK(dispatch(&guest, regs, &lib, 42) == 0 && new_calls == 0);
    memset(memory + NAME32, 'x', MAXFONTNAME + 4);
    memory[NAME32 + MAXFONTNAME + 4] = '\0';
    regs[1] = NAME32;
    CHECK(dispatch(&guest, regs, &lib, 42) == 0 && new_calls == 0);
    memset(memory + sizeof(memory) - 8, 'y', 8);
    regs[1] = sizeof(memory) - 8;
    CHECK(dispatch(&guest, regs, &lib, 42) == 0 && new_calls == 0);

    /* A 31-character NUL-terminated fontName fits MAXFONTNAME and succeeds. */
    memset(memory + NAME31, 'z', MAXFONTNAME - 1);
    memory[NAME31 + MAXFONTNAME - 1] = '\0';
    expected_name_addr = NAME31;
    allocs = frees = disposals = new_calls = 0;
    regs[1] = NAME31;
    ULONG addr31 = dispatch(&guest, regs, &lib, 42);
    CHECK(addr31 == BLOCK && new_calls == 1 && allocs == 1 && disposals == 1);
    regs[1] = addr31;
    CHECK(dispatch(&guest, regs, &lib, 48) == 0 && frees == 1);
    expected_name_addr = NAME;

    /* Full tracking table refuses a further copy and recovers once a slot is freed. */
    for (unsigned i = 0; i < M68KEMU_MAX_FONTCONTENTS; i++)
        guest.font_contents[i] = 0x10000 + i * 8;
    before_logs = log_calls;
    new_calls = 0;
    regs[1] = NAME;
    CHECK(dispatch(&guest, regs, &lib, 42) == 0 && new_calls == 0 && log_calls == before_logs + 1);
    guest.font_contents[0] = 0;
    allocs = frees = disposals = new_calls = 0;
    ULONG recovered = dispatch(&guest, regs, &lib, 42);
    CHECK(recovered == BLOCK && new_calls == 1 && guest.font_contents[0] == BLOCK);
    regs[1] = recovered;
    CHECK(dispatch(&guest, regs, &lib, 48) == 0 && frees == 1 && guest.font_contents[0] == 0);
    memset(guest.font_contents, 0, sizeof(guest.font_contents));

    printf("NewFontContents: %u checks failed\n", failures);
    return failures ? 1 : 0;
}
