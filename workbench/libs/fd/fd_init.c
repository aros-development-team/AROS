/*
    Copyright (C) 2025-2026, The AROS Development Team. All rights reserved.
*/

#include <aros/symbolsets.h>
#include <proto/exec.h>

#include "fd_private.h"
#include LC_LIBDEFS_FILE

static int FD_Init(LIBBASETYPEPTR LIBBASE)
{
    ULONG i;

    InitSemaphore(&LIBBASE->fd_Lock);
    NEWLIST(&LIBBASE->fd_Programs);
    NEWLIST(&LIBBASE->fd_Aliases);

    for (i = 0; i < FD_OWNER_MAX; i++)
        LIBBASE->fd_OwnerHooks[i] = NULL;

    return TRUE;
}

static int FD_Expunge(LIBBASETYPEPTR LIBBASE)
{
    struct fd_program *prog;
    struct fd_alias *alias;

    while ((alias = (struct fd_alias *)RemHead((struct List *)&LIBBASE->fd_Aliases)) != NULL)
        FreeVec(alias);

    while ((prog = (struct fd_program *)RemHead((struct List *)&LIBBASE->fd_Programs)) != NULL)
    {
        if (prog->fp_Table)
            FreeVec(prog->fp_Table);
        FreeVec(prog);
    }

    return TRUE;
}

ADD2INITLIB(FD_Init, 0)
ADD2EXPUNGELIB(FD_Expunge, 0)
