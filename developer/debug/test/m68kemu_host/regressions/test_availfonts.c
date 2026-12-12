/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    AvailFonts 68k records and native scratch-buffer lifetime.
*/
#include <assert.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef uint8_t UBYTE;
typedef uint16_t UWORD;
typedef uint32_t ULONG;
typedef int32_t LONG;
typedef uintptr_t IPTR;
typedef int BOOL;
#define FALSE 0
#define TRUE 1
typedef char *STRPTR;
typedef void *APTR;

#define MEMF_ANY 0
#define AFF_MEMORY 1
#define AFF_DISK 2
#define AFF_SCALED 4
#define AFF_TAGGED 0x10000L
#define TAG_DONE 0
#define TA_DeviceDPI 0x80000001UL
#define MAXFONTPATH 256

struct TagItem { ULONG ti_Tag; IPTR ti_Data; };
struct TextAttr { STRPTR ta_Name; UWORD ta_YSize; UBYTE ta_Style, ta_Flags; };
struct TTextAttr {
    STRPTR tta_Name;
    UWORD tta_YSize;
    UBYTE tta_Style, tta_Flags;
    struct TagItem *tta_Tags;
};
struct AvailFontsHeader { UWORD afh_NumEntries; };
struct AvailFonts { UWORD af_Type; struct TextAttr af_Attr; };
struct TAvailFonts { UWORD taf_Type; struct TTextAttr taf_Attr; };

struct M68KEmuContext { UBYTE *mem; ULONG mem_size; BOOL low_guard; };
struct M68KThunkEntry {
    ULONG lvo;
    IPTR (*thunk)(struct M68KEmuContext *, void *);
};
struct Registers { ULONG a0, d[2]; };
#define THUNK_A(n) (((struct Registers *)cpu)->a0)
#define THUNK_D(n) (((struct Registers *)cpu)->d[n])
#define THUNK_PTR(n) (THUNK_A(n) && THUNK_A(n) < ctx->mem_size ? ctx->mem + THUNK_A(n) : NULL)

enum { FONT_COUNT = 3, MANY_FONTS = 180, BUFFER = 0x440, LARGE = 224, MARKER = 0xcc };
enum { NAME_BYTES = sizeof("alpha.font") + sizeof("beta.font") + sizeof("gamma.font") };
static const char *const names[FONT_COUNT] = { "alpha.font", "beta.font", "gamma.font" };

/* Bytes of a test font name with its terminator. */
static size_t name_size(const char *name)
{
    size_t len = 0;

    while (len < 64 && name[len] != '\0')
        len++;
    return len + 1;
}

static const UWORD types[FONT_COUNT] = { AFF_MEMORY, AFF_DISK, AFF_SCALED };
static const UWORD heights[FONT_COUNT] = { 9, 15, 20 };
static const UBYTE styles[FONT_COUNT] = { 1, 0x82, 4 }, font_flags[FONT_COUNT] = { 2, 0x20, 0x40 };
static const ULONG dpi = 0x12340056;

static UBYTE memory[0x1800];
static struct M68KEmuContext context = { memory, sizeof(memory), 1 };
static APTR native_buffer;
static size_t native_capacity;
static unsigned attempts, allocations, frees, native_calls, direct_calls, fail_attempt;
static unsigned mock_count = FONT_COUNT;
static BOOL add_pointer_tag, name_outside, drop_last_nul;
static const char outside_name[] = "outside.font";
static LONG force_shortage;
static unsigned checks, failures;

static void m68k_low_write_trap(struct M68KEmuContext *ctx, ULONG addr, const char *kind)
{
    (void)ctx;
    (void)addr;
    (void)kind;
    abort();
}

static APTR AllocVec(IPTR size, ULONG flags)
{
    (void)flags;
    assert(!native_buffer);
    if (++attempts == fail_attempt) return NULL;
    native_buffer = malloc(size);
    assert(native_buffer);
    native_capacity = size;
    allocations++;
    return native_buffer;
}

static void FreeVec(APTR ptr)
{
    assert(ptr && ptr == native_buffer);
    free(ptr);
    native_buffer = NULL;
    frees++;
}

static LONG AvailFonts(STRPTR buffer, LONG bytes, LONG flags)
{
    BOOL tagged = (flags & AFF_TAGGED) != 0;
    struct TagItem tags[3];
    size_t items = 0;
    if (add_pointer_tag)
        tags[items++] = (struct TagItem){ 0x80008014UL, (IPTR)names[0] };
    tags[items++] = (struct TagItem){ TA_DeviceDPI, dpi };
    tags[items++] = (struct TagItem){ TAG_DONE, 0 };

    native_calls++;
    if (force_shortage)
        return force_shortage;
    size_t capacity = native_capacity;
    if (buffer != native_buffer || !buffer)
    {
        direct_calls++;
        if (!buffer || bytes < 0 || (size_t)bytes > sizeof(memory) - (size_t)(buffer - (char *)memory))
            return 1;
        capacity = bytes;
    }

    unsigned count = mock_count;
    size_t stride = tagged ? sizeof(struct TAvailFonts) : sizeof(struct AvailFonts);
    size_t tags_bytes = tagged ? items * sizeof(tags[0]) : 0;
    size_t total_names = 0;
    for (unsigned i = 0; i < count; i++)
        total_names += name_size(names[i % FONT_COUNT]);
    size_t required = sizeof(struct AvailFontsHeader) + count * stride + total_names + tags_bytes;
    /* Match the native undercount for tagged records with NULL tags. */
    size_t untagged_count = count > 1 ? count - 1 : 0;
    size_t charged = required - (tagged ? untagged_count * (stride - sizeof(struct AvailFonts)) : 0);
    struct AvailFontsHeader header = {0};
    if ((size_t)bytes < charged)
    {
        if ((size_t)bytes >= sizeof(header)) memcpy(buffer, &header, sizeof(header));
        return (LONG)(charged - (size_t)bytes);
    }
    if (capacity < required - total_names - tags_bytes) return 1;

    char *end = buffer + bytes, *record = buffer + sizeof(header);
    for (unsigned i = 0; i < count; i++, record += stride)
    {
        const char *fname = names[i % FONT_COUNT];
        size_t len = name_size(fname);
        end -= len;
        memcpy(end, fname, len);
        if (tagged)
        {
            struct TAvailFonts row = { types[i % FONT_COUNT], { end, heights[i % FONT_COUNT],
                                       styles[i % FONT_COUNT], font_flags[i % FONT_COUNT], NULL } };
            if (i == 1)
            {
                end -= tags_bytes;
                memcpy(end, tags, tags_bytes);
                memcpy(&row.taf_Attr.tta_Tags, &end, sizeof(row.taf_Attr.tta_Tags));
            }
            memcpy(record, &row, sizeof(row));
        }
        else
        {
            struct AvailFonts row = { types[i % FONT_COUNT], { end, heights[i % FONT_COUNT],
                                      styles[i % FONT_COUNT], font_flags[i % FONT_COUNT] } };
            memcpy(record, &row, sizeof(row));
        }
    }
    if (name_outside && !tagged && count)
    {
        const char *outside = outside_name;
        memcpy(buffer + sizeof(header) + offsetof(struct AvailFonts, af_Attr.ta_Name),
               &outside, sizeof(outside));
    }
    if (drop_last_nul)
        buffer[bytes - 1] = 'X';
    header.afh_NumEntries = (UWORD)count;
    memcpy(buffer, &header, sizeof(header));
    return 0;
}

#include "availfonts.inc"

static IPTR call(ULONG addr, ULONG bytes, BOOL tagged)
{
    struct Registers regs = { addr, { bytes, AFF_MEMORY | AFF_DISK | AFF_SCALED |
                                            (tagged ? AFF_TAGGED : 0) } };
    const struct M68KThunkEntry *tables[] = { manual_table, generated_table };
    for (unsigned i = 0; i < sizeof(tables) / sizeof(tables[0]); i++)
        for (const struct M68KThunkEntry *row = tables[i]; row->lvo; row++)
            if (row->lvo == 36 && row->thunk)
                return row->thunk(&context, &regs);
    return UINTPTR_MAX;
}

static UWORD read16(ULONG addr)
{
    return ((UWORD)memory[addr] << 8) | memory[addr + 1];
}

static ULONG read32(ULONG addr)
{
    return ((ULONG)read16(addr) << 16) | read16(addr + 2);
}

static void check(BOOL condition, const char *message)
{
    checks++;
    if (!condition)
    {
        failures++;
        fprintf(stderr, "FAIL %s\n", message);
    }
}

static void reset(void)
{
    assert(!native_buffer);
    memset(memory, MARKER, sizeof(memory));
    attempts = allocations = frees = native_calls = direct_calls = fail_attempt = 0;
    mock_count = FONT_COUNT;
    add_pointer_tag = name_outside = drop_last_nul = 0;
    force_shortage = 0;
}

static BOOL untouched(ULONG start, ULONG end)
{
    for (ULONG i = start; i < end; i++)
        if (memory[i] != MARKER) return 0;
    return 1;
}

static BOOL scratch_is_freed(unsigned minimum_calls)
{
    return native_calls >= minimum_calls && direct_calls == 0 &&
        allocations == native_calls && allocations == frees && !native_buffer;
}

static BOOL tag_array(ULONG addr, ULONG count, ULONG used)
{
    return addr >= BUFFER + 2 + count * 14 && !(addr & 1) &&
        addr <= BUFFER + used - 16 && read32(addr) == TA_DeviceDPI &&
        read32(addr + 4) == dpi && read32(addr + 8) == TAG_DONE && read32(addr + 12) == 0;
}

static void check_records(unsigned count, ULONG used, BOOL tagged)
{
    ULONG stride = tagged ? 14 : 10;
    ULONG records_end = 2 + count * stride;
    BOOL decoded = read16(BUFFER) == count;

    check(decoded, "big-endian entry count");
    for (unsigned i = 0; i < count; i++)
    {
        ULONG record = BUFFER + 2 + i * stride;
        check(decoded && read16(record) == types[i % FONT_COUNT] &&
              read16(record + 6) == heights[i % FONT_COUNT] &&
              memory[record + 8] == styles[i % FONT_COUNT] &&
              memory[record + 9] == font_flags[i % FONT_COUNT],
              "big-endian record type, height, style and flags");
        ULONG name = read32(record + 2);
        const char *fname = names[i % FONT_COUNT];
        size_t len = name_size(fname);
        check(decoded && name >= BUFFER + records_end && name <= BUFFER + used - len &&
              memcmp(memory + name, fname, len) == 0, "68k name pointer and string");
        if (tagged)
        {
            ULONG tags_addr = read32(record + 10);
            check(decoded && (i == 1 ? tag_array(tags_addr, count, used) : tags_addr == 0),
                  "68k tag pointer and big-endian tag items");
        }
    }
}

static void check_mode(BOOL tagged)
{
    ULONG stride = tagged ? 14 : 10;
    ULONG records_end = 2 + FONT_COUNT * stride;
    ULONG used = records_end + NAME_BYTES + (tagged ? 16 : 0);
    ULONG prefix2_used = 2 + 2 * stride + sizeof("alpha.font") + sizeof("beta.font") + (tagged ? 16 : 0);
    UBYTE expected[LARGE];

    reset();
    check(call(BUFFER, LARGE, tagged) == 0, "larger buffer fits");
    check_records(FONT_COUNT, used, tagged);
    check(untouched(BUFFER + used, sizeof(memory)), "tail beyond used bytes is untouched");
    check(native_calls == 1 && scratch_is_freed(1), "typical list completes in one native scan");
    memcpy(expected, memory + BUFFER, used);

    reset();
    check(call(BUFFER, used - 1, tagged) == 1, "one-byte shortage");
    check_records(2, prefix2_used, tagged);
    check(untouched(0, BUFFER) && untouched(BUFFER + prefix2_used, sizeof(memory)),
          "partial fill writes only the fitting prefix");
    check(native_calls == 1 && scratch_is_freed(1), "short call frees scratch");

    reset();
    check(call(BUFFER, 2, tagged) == used - 2, "two-byte buffer reports shortage");
    check(read16(BUFFER) == 0 && untouched(0, BUFFER) && untouched(BUFFER + 2, sizeof(memory)),
          "two-byte buffer receives count 0");
    check(scratch_is_freed(1), "two-byte call frees scratch");

    reset();
    check(call(BUFFER, used, tagged) == 0, "exact buffer fits");
    check(memcmp(expected, memory + BUFFER, used) == 0 && untouched(BUFFER + used, sizeof(memory)),
          "exact buffer has the same layout and preserves its tail");
    check(native_calls == 1 && scratch_is_freed(1), "exact call frees scratch");
}

int main(void)
{
    check_mode(0);
    check_mode(1);

    reset();
    check(call(sizeof(memory) - 8, LARGE, 1) == 0 && !native_calls && !attempts &&
          untouched(0, sizeof(memory)), "partial program span is refused before a native call");

    reset();
    check(call(0x200, LARGE, 0) == 0 && !native_calls && !attempts &&
          untouched(0, sizeof(memory)), "low-memory buffer under guard is refused untouched");

    for (unsigned bytes = 0; bytes < 2; bytes++)
    {
        reset();
        check(call(BUFFER, bytes, 0) == 2 + FONT_COUNT * 10 + NAME_BYTES - bytes &&
              untouched(0, sizeof(memory)) && scratch_is_freed(1), "buffer smaller than the count word");
    }

    /* Large font lists still grow the scratch buffer and catch tagged overlap. */
    reset();
    mock_count = MANY_FONTS;
    check(call(0, 0, 0) > 0 && native_calls == 2 && scratch_is_freed(2) &&
          untouched(0, sizeof(memory)), "large plain list grows native scratch");

    reset();
    mock_count = MANY_FONTS;
    check(call(0, 0, 1) > 0 && native_calls == 3 && scratch_is_freed(3) &&
          untouched(0, sizeof(memory)), "large tagged list grows scratch and retries overlap");

    for (unsigned fail = 1; fail <= 3; fail++)
    {
        reset();
        mock_count = MANY_FONTS;
        fail_attempt = fail;
        check(call(BUFFER, LARGE, 1) == 0 && attempts == fail &&
              scratch_is_freed(fail - 1) && read16(BUFFER) == 0 &&
              untouched(0, BUFFER) && untouched(BUFFER + 2, sizeof(memory)),
              "allocation failure writes count 0, returns 0, and frees earlier scratch");
    }

    reset();
    add_pointer_tag = 1;
    ULONG used = 2 + FONT_COUNT * 14 + NAME_BYTES + 16;
    check(call(BUFFER, used, 1) == 0, "exact tagged buffer fits after filtering");
    check(read16(BUFFER) == FONT_COUNT && tag_array(read32(BUFFER + 2 + 14 + 10), FONT_COUNT, used),
          "pointer-valued tag is omitted and the numeric tag survives");
    check(untouched(BUFFER + used, sizeof(memory)) && scratch_is_freed(1),
          "filtered call preserves its tail and frees scratch");

    /* NULL buffer with 0 bytes queries needed size; negative or non-zero NULL is refused. */
    reset();
    check(call(0, 0, 0) == 2 + FONT_COUNT * 10 + NAME_BYTES &&
          untouched(0, sizeof(memory)) && scratch_is_freed(1),
          "AvailFonts(NULL, 0) returns needed 68k size without writing");
    reset();
    check(call(0, 16, 0) == 0 && !native_calls && !attempts && untouched(0, sizeof(memory)),
          "AvailFonts(NULL, non-zero) is refused before a native call");
    reset();
    check(call(BUFFER, (ULONG)-1, 0) == 0 && !native_calls && !attempts && untouched(0, sizeof(memory)),
          "negative bufBytes is refused before a native call");

    /* Repeated positive shortage or negative shortage writes count 0 and stops cleanly. */
    reset();
    force_shortage = 16;
    check(call(BUFFER, LARGE, 0) == 0 && native_calls == 8 && scratch_is_freed(8) &&
          read16(BUFFER) == 0 && untouched(0, BUFFER) && untouched(BUFFER + 2, sizeof(memory)),
          "bounded growth writes count 0 and returns 0 on repeated shortage");
    reset();
    force_shortage = -4;
    check(call(BUFFER, LARGE, 0) == 0 && native_calls == 1 && scratch_is_freed(1) &&
          read16(BUFFER) == 0 && untouched(0, BUFFER) && untouched(BUFFER + 2, sizeof(memory)),
          "negative native shortage writes count 0 and returns 0 without leaking");

    reset();
    name_outside = 1;
    check(call(BUFFER, LARGE, 0) == 0 && read16(BUFFER) == FONT_COUNT &&
          read32(BUFFER + 4) > BUFFER && memory[read32(BUFFER + 4)] == 0 && scratch_is_freed(1),
          "a name pointer outside the native buffer gives an empty name");
    reset();
    drop_last_nul = 1;
    check(call(BUFFER, LARGE, 0) == 0 && read16(BUFFER) == FONT_COUNT &&
          read32(BUFFER + 4) > BUFFER && read32(BUFFER + 4) < BUFFER + LARGE - 12 &&
          memcmp(memory + read32(BUFFER + 4), "alpha.fontX", 12) == 0 && scratch_is_freed(1),
          "an unterminated name ends at the end of the native buffer");

    printf("AvailFonts: %u/%u checks passed\n", checks - failures, checks);
    return failures != 0;
}
