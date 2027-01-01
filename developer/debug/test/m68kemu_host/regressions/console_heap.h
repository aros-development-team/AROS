/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.
*/

/* The console cases reserve the high end of each fixture's program
   memory. Reuse freed blocks without clearing them. */
#include "console_types.inc"
static BOOL fail_console_alloc;

static ULONG console_heap_alloc(struct M68KEmuContext *ctx, ULONG size, ULONG flags)
{
    if (size != 296 || flags)
        abort();
    if (fail_console_alloc)
        return 0;
    for (unsigned i = 0; i < 4; i++)
        if (!ctx->console_blocks[i])
        {
            ctx->console_blocks[i] = TRUE;
            return ctx->mem_size - (i + 1) * size;
        }
    return 0;
}

static void console_heap_free(struct M68KEmuContext *ctx, ULONG a, ULONG size)
{
    for (unsigned i = 0; i < 4; i++)
        if (ctx->console_blocks[i] && size == 296 && a == ctx->mem_size - (i + 1) * size)
        {
            ctx->console_blocks[i] = FALSE;
            return;
        }
    abort();
}
