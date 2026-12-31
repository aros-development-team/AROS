/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.
*/

#include "callback_fixture.h"

static int commands;
#define m68k_fh_in(ctx, v, name) (v)
#define m68k_fh_port(ctx, v) FALSE
#define m68k_port_in(ctx, v) NULL
#define m68k_bptr_drop_native(ctx, dir) ((void)0)

static LONG SystemTagList(CONST_STRPTR cmd, struct TagItem *tags)
{
    commands++;
    CHECK(cmd == (CONST_STRPTR)(arena + OBJECT));
    CHECK(!FindTagItem(NP_ExitCode, tags));
    CHECK(!FindTagItem(NP_ExitData, tags));
    CHECK(GetTagData(SYS_Asynch, 0, tags) == 1);
    CHECK(GetTagData(SYS_Input, 0, tags) == SYS_DupStream);
    LONG *witness = (LONG *)GetTagData(SYS_CliNumPtr, 0, tags);
    if (witness) *witness = 32;
    return 17;
}

static LONG ScanVars(const void *hook, ULONG flags, const void *data)
{
    CHECK(!hook);
    return 9;
}

static BOOL ParseDate(const void *locale, const void *date, CONST_STRPTR fmt, const void *hook)
{
    CHECK(!hook);
    return TRUE;
}

#include "callback_vectors.inc"

int main(void)
{
    regs.d[1] = OBJECT;
    regs.d[2] = LIST;
    item(LIST, NP_ExitCode, CODE);
    item(LIST + 8, SYS_Input, SYS_DupStream);
    item(LIST + 16, TAG_SKIP, 1);
    item(LIST + 24, SYS_CliNumPtr, 0);
    item(LIST + 32, TAG_MORE, MORE);
    item(MORE, NP_ExitData, OBJECT);
    item(MORE + 8, SYS_Asynch, 1);
    item(MORE + 16, NP_ExitCode, CODE + 4);
    item(MORE + 24, SYS_CliNumPtr, OBJECT + 16);
    item(MORE + 32, TAG_DONE, 0);
    CHECK(CALL(dos_606) == 17 && commands == 1);
    CHECK(m68k_read32(&state, OBJECT + 16) == 32);
    CHECK(m68k_read32(&state, LIST + 4) == CODE);
    regs.d[1] = CODE;
    regs.d[2] = 0;
    CHECK(!CALL(dos_1014));
    regs.a[1] = OBJECT;
    regs.a[2] = OBJECT + 4;
    regs.a[3] = CODE;
    CHECK(!CALL(locale_162));
    return failures != 0;
}
