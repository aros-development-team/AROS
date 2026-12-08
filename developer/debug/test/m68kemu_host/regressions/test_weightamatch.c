/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.
    Author: Michele Dipace (@kaffeine1)

    WeighTAMatch receives the size, style and flags of both attributes.
*/
#include <stdint.h>
#include <stdio.h>
#include <string.h>

typedef uint8_t UBYTE;
typedef uint16_t UWORD;
typedef int16_t WORD;
typedef uint32_t ULONG;
typedef uintptr_t IPTR;
typedef char *STRPTR;
typedef int BOOL;

#define TRUE 1
#define FALSE 0
#define FSF_TAGGED 0x80

struct TagItem { ULONG ti_Tag; IPTR ti_Data; };
struct TextAttr { STRPTR ta_Name; UWORD ta_YSize; UBYTE ta_Style, ta_Flags; };
struct TTextAttr
{
    STRPTR tta_Name;
    UWORD tta_YSize;
    UBYTE tta_Style, tta_Flags;
    struct TagItem *tta_Tags;
};

struct M68KEmuContext { UBYTE *mem; ULONG mem_size; };
struct fx_cpu { ULONG a[3]; };
#define THUNK_A(n) (((struct fx_cpu *)cpu)->a[n])

enum
{
    FX_REQUESTED = 0x100, FX_TARGET = 0x120,
    FX_REQUESTED_NAME = 0x200, FX_TARGET_NAME = 0x220,
    FX_TAGS = 0x300, FX_MEM_SIZE = 0x1000
};

static UBYTE fx_mem[FX_MEM_SIZE];
static unsigned int fx_calls, fx_failures;
static UBYTE fx_tagged;
static WORD fx_weight;

#define FX_CHECK(expr) do { \
    if (!(expr)) { \
        fprintf(stderr, "line %d: %s\n", __LINE__, #expr); \
        fx_failures++; \
    } \
} while (0)

static BOOL fx_outside(const void *p)
{
    return (const UBYTE *)p < fx_mem || (const UBYTE *)p >= fx_mem + FX_MEM_SIZE;
}

static void fx_check_attr(const struct TextAttr *attr, UWORD size, UBYTE style, UBYTE flags)
{
    /* the program's attribute is big-endian: the native side gets a copy */
    FX_CHECK(attr && fx_outside(attr));
    if (!attr || !fx_outside(attr))
        return;
    /* native does not read the name: none is taken from program memory */
    FX_CHECK(attr->ta_Name == NULL);
    FX_CHECK(attr->ta_YSize == size);
    FX_CHECK(attr->ta_Style == (style | fx_tagged));
    FX_CHECK(attr->ta_Flags == flags);
    /* a tagged attribute never hands the program's tag list to the native side */
    FX_CHECK(((const struct TTextAttr *)attr)->tta_Tags == NULL);
}

static WORD fx_weigh(const struct TextAttr *requested, const struct TextAttr *target,
                     struct TagItem *tags)
{
    fx_calls++;
    fx_check_attr(requested, 0x123, 2, 0x40);
    fx_check_attr(target, 0x204, 4, 0x22);
    FX_CHECK(tags == NULL);
    return fx_weight;
}

#define WeighTAMatch fx_weigh
#include "fx_thunks.inc"

static void fx_write32(ULONG addr, ULONG value)
{
    for (unsigned int i = 0; i < 4; i++)
        fx_mem[addr + i] = (UBYTE)(value >> (24 - 8 * i));
}

static void fx_attr(ULONG addr, ULONG name, UWORD size, UBYTE style, UBYTE flags)
{
    fx_write32(addr, name);
    fx_write32(addr + 4, ((ULONG)size << 16) | ((ULONG)style << 8) | flags);
}

static ULONG fx_dispatch(ULONG a0, ULONG a1, ULONG a2)
{
    struct M68KEmuContext ctx = { fx_mem, sizeof(fx_mem) };
    struct fx_cpu cpu = { { a0, a1, a2 } };
    IPTR (*thunk)(struct M68KEmuContext *, void *) = FX_THUNK;
    return thunk ? (ULONG)thunk(&ctx, &cpu) : 0;
}

static void fx_match(ULONG a2, WORD weight)
{
    unsigned int calls = fx_calls;
    fx_weight = weight;
    FX_CHECK((UWORD)fx_dispatch(FX_REQUESTED, FX_TARGET, a2) == (UWORD)weight);
    FX_CHECK(fx_calls == calls + 1);
}

static void fx_reject(ULONG a0, ULONG a1)
{
    unsigned int calls = fx_calls;
    FX_CHECK(fx_dispatch(a0, a1, 0) == 0);
    FX_CHECK(fx_calls == calls);
}

int main(void)
{
    memcpy(fx_mem + FX_REQUESTED_NAME, "requested.font", sizeof("requested.font"));
    memcpy(fx_mem + FX_TARGET_NAME, "target.font", sizeof("target.font"));
    fx_attr(FX_REQUESTED, FX_REQUESTED_NAME, 0x123, 2, 0x40);
    fx_attr(FX_TARGET, FX_TARGET_NAME, 0x204, 4, 0x22);
    fx_match(0, 0x4567);
    fx_match(0, 0);

    /* Tagged attributes and a tag list in A2: the weight does not depend on
       them, so tag pointers of any kind are neither followed nor refused. */
    fx_tagged = FSF_TAGGED;
    fx_mem[FX_REQUESTED + 6] |= FSF_TAGGED;
    fx_mem[FX_TARGET + 6] |= FSF_TAGGED;
    fx_write32(FX_REQUESTED + 8, FX_TAGS);
    fx_write32(FX_TARGET + 8, UINT32_MAX);
    fx_match(FX_TAGS, 0x7fff);
    fx_match(UINT32_MAX, 1);

    /* The name is not part of the weight: one the program left empty, or one
       outside its memory, changes nothing and the fonts are still weighed. */
    fx_write32(FX_REQUESTED, 0);
    fx_write32(FX_TARGET, UINT32_MAX);
    fx_match(0, 0x1234);

    /* An attribute that is not in the program's memory matches nothing. */
    fx_reject(0, FX_TARGET);
    fx_reject(FX_REQUESTED, 0);
    fx_reject(FX_MEM_SIZE - 4, FX_TARGET);
    fx_reject(FX_REQUESTED, FX_MEM_SIZE);
    fx_reject(UINT32_MAX, FX_TARGET);

    printf("WeighTAMatch: %u checks failed\n", fx_failures);
    return fx_failures != 0;
}
