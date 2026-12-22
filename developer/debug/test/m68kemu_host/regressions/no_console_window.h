/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.
*/
#include <stdlib.h>

struct Window { struct MsgPort *UserPort; };

/* These fixtures never open a window unit, including the IRQ case
   which uses only console unit -1. */
static APTR m68k_windowptr_in(const struct M68KEmuContext *ctx, ULONG addr)
{
    (void)ctx;
    (void)addr;
    abort();
}

BOOL m68k_console_unit_create(struct M68KEmuContext *ctx, struct M68KIoMap *m)
{
    (void)ctx;
    (void)m;
    abort();
}

void m68k_console_unit_out(struct M68KEmuContext *ctx, const struct M68KIoMap *m)
{
    (void)ctx;
    if (m->console_window)
        abort();
}

void m68k_console_unit_free(struct M68KEmuContext *ctx, struct M68KIoMap *m)
{
    (void)ctx;
    (void)m;
    abort();
}
