/*
 * Copyright (C) 2026, The AROS Development Team. All rights reserved.
 */

#include <inttypes.h>
#include <stdio.h>

typedef uintptr_t IPTR;
typedef void *APTR;

struct M68KEmuContext
{
    unsigned char mem[64];
};

struct fx_thunk_entry
{
    unsigned int lvo;
    IPTR (*thunk)(struct M68KEmuContext *, void *);
};

enum { fx_hook_address = 0x10 };
/* volatile: only the native stub changes it, and the thunk reaches that
   stub through the table, where a static analyser does not follow it */
static volatile unsigned int fx_calls;
static int fx_argument_set;     /* the last argument was not NULL */
static unsigned char fx_previous_hook;

static APTR fx_set_edit_hook(APTR hook)
{
    ++fx_calls;
    fx_argument_set = hook != NULL;
    return &fx_previous_hook;
}

static APTR fx_program_pointer(struct M68KEmuContext *ctx, uint32_t addr)
{
    return addr != 0 && addr < sizeof(ctx->mem) ? ctx->mem + addr : NULL;
}

static IPTR fx_native_out(struct M68KEmuContext *ctx, APTR ptr)
{
    (void)ctx;
    return ptr == NULL ? 0 : 0x80000000u;
}

#define SetEditHook fx_set_edit_hook
#define THUNK_PTR(n) fx_program_pointer(ctx, ((const uint32_t *)cpu)[n])
#define m68k_native_out fx_native_out
#include "setedithook.inc"

static int fx_check(const char *label, uint32_t address)
{
    /* The low byte of the 68k Hook's h_Entry points at program offset 0x30. */
    struct M68KEmuContext ctx = { .mem = { [fx_hook_address + 11] = 0x30 } };
    uint32_t registers[8] = { address };
    const struct fx_thunk_entry *entry;
    IPTR result;

    for (entry = fx_dispatch; entry->lvo != 0; ++entry)
        if (entry->lvo == 492 && entry->thunk != NULL)
            break;
    if (entry->lvo == 0)
    {
        fputs("Missing Intuition thunk for LVO 492\n", stderr);
        return 1;
    }

    fx_calls = 0;
    fx_argument_set = 0;
    result = entry->thunk(&ctx, registers);
    if (fx_calls != 0 || result != 0)
    {
        fprintf(stderr, "%s: SetEditHook calls=%u, last argument set=%d, result=%#" PRIxPTR "\n",
                label, fx_calls, fx_argument_set, result);
        return 1;
    }
    return 0;
}

static int fx_check_restore(void)
{
    /* Install a program hook, then pass back the returned "previous" value as
       programs do on cleanup (old = SetEditHook(&hook); SetEditHook(old);).
       Neither call may touch native SetEditHook(): passing NULL through would
       put back the default hook over one another program installed. */
    struct M68KEmuContext ctx = { .mem = { [fx_hook_address + 11] = 0x30 } };
    uint32_t install_regs[8] = { fx_hook_address };
    uint32_t restore_regs[8] = { 0 };
    const struct fx_thunk_entry *entry;
    IPTR old_hook, restored;

    for (entry = fx_dispatch; entry->lvo != 0; ++entry)
        if (entry->lvo == 492 && entry->thunk != NULL)
            break;
    if (entry->lvo == 0)
    {
        fputs("Missing Intuition thunk for LVO 492\n", stderr);
        return 1;
    }

    fx_calls = 0;
    fx_argument_set = 0;
    old_hook = entry->thunk(&ctx, install_regs);
    if (fx_calls != 0 || old_hook != 0)
    {
        fprintf(stderr, "install+restore (install): calls=%u, arg set=%d, old=%#" PRIxPTR "\n",
                fx_calls, fx_argument_set, old_hook);
        return 1;
    }

    restore_regs[0] = (uint32_t)old_hook;
    restored = entry->thunk(&ctx, restore_regs);
    if (fx_calls != 0 || restored != 0)
    {
        fprintf(stderr, "install+restore (restore): calls=%u, arg set=%d, result=%#" PRIxPTR "\n",
                fx_calls, fx_argument_set, restored);
        return 1;
    }
    return 0;
}

int main(void)
{
    int failed = fx_check("program hook", fx_hook_address);
    failed |= fx_check("null hook", 0);
    failed |= fx_check("outside program memory", 0x100);
    failed |= fx_check_restore();
    return failed;
}
