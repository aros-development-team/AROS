/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.
*/

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef uint8_t UBYTE;
typedef uint16_t UWORD;
typedef int16_t WORD;
typedef uint32_t ULONG;
typedef int32_t LONG;
typedef uintptr_t IPTR;
typedef uintptr_t BPTR;
typedef void *APTR;
typedef const char *CONST_STRPTR;
typedef int BOOL;
#define TRUE 1
#define FALSE 0
#define BNULL 0

struct TagItem { ULONG ti_Tag; IPTR ti_Data; };
struct M68KEmuContext
{
    UBYTE *mem;
    ULONG mem_size, num_handles, num_shadows;
    IPTR *handles;
    struct { ULONG m68k_addr; APTR native_ptr; } shadow_map[2];
    BOOL low_guard, trace_calls;
};
struct Registers { ULONG a[8], d[8]; };
static UBYTE arena[0x20000];
static struct M68KEmuContext state = { .mem = arena, .mem_size = sizeof(arena) };
static struct Registers regs = { 0 };
enum { LIST = 0x1000, MORE = 0x1200, CODE = 0x11000, OBJECT = 0x12000 };
static int failures;

#define CHECK(expr) do { if (!(expr)) { \
    fprintf(stderr, "%s(%d) failed %s\n", __FILE__, __LINE__, #expr); \
    failures++; } } while (0)
#define CALL(vector) vector(&state, &regs)

static ULONG M68KEmu_GetA(const struct Registers *cpu, int n) { return cpu->a[n]; }
static ULONG M68KEmu_GetD(const struct Registers *cpu, int n) { return cpu->d[n]; }
static void m68k_low_write_trap(const struct M68KEmuContext *ctx, ULONG addr, const char *why) { abort(); }
static IPTR M68KEmu_GuestValue(const struct M68KEmuContext *ctx, ULONG addr, IPTR value) { return value; }
static ULONG m68k_bptr_out(const struct M68KEmuContext *ctx, BPTR value) { return 0x7f000004; }
#define AllocVec(bytes, flags) calloc(1, (bytes))
#define FreeVec free

#include "callback_common.inc"

static void item(ULONG addr, ULONG tag, ULONG data)
{
    m68k_write32(&state, addr, tag);
    m68k_write32(&state, addr + 4, data);
}

/* Production has already flattened the program list. SystemTagList
   prepends a native pair of items ending in TAG_MORE. */
static struct TagItem *NextTagItem(struct TagItem **list)
{
    while (*list && (*list)->ti_Tag != TAG_DONE)
    {
        struct TagItem *t = (*list)++;
        if (t->ti_Tag == TAG_MORE)
            *list = (struct TagItem *)t->ti_Data;
        else if (t->ti_Tag != TAG_IGNORE)
            return t;
    }
    return NULL;
}

static struct TagItem *FindTagItem(ULONG tag, struct TagItem *list)
{
    struct TagItem *t;
    while ((t = NextTagItem(&list)))
        if (t->ti_Tag == tag)
            return t;
    return NULL;
}

static IPTR GetTagData(ULONG tag, IPTR fallback, struct TagItem *list)
{
    const struct TagItem *t = FindTagItem(tag, list);
    return t ? t->ti_Data : fallback;
}
