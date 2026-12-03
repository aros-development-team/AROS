/*
 * ntfs.handler - New Technology FileSystem handler
 *
 * Copyright (C) 2012-2025 The AROS Development Team
 *
 * This program is free software; you can redistribute it and/or modify it
 * under the same terms as AROS itself.
 *
 * $Id $
 */

#include <exec/execbase.h>

#include "debug.h"

#ifdef __MORPHOS__
ULONG __abox__ = 1;
#endif

extern LONG handler(struct ExecBase *);

__startup static AROS_PROCH(startup, argstr, argsize, sysBase)
{
    AROS_PROCFUNC_INIT

    return handler(sysBase);

    AROS_PROCFUNC_EXIT
}
