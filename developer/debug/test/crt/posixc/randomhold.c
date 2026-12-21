/* Copyright (C) 2026, The AROS Development Team. All rights reserved. */

#include <aros/symbolsets.h>
#include "randomhold.h"

/* Keep the first opener's bindings for comparison after RunCommand(). */
static int remember_bases(struct RandomholdBase *base)
{
    base->posixc = __aros_getbase_PosixCBase();
    base->stdc = base->posixc->StdCBase;
    base->stdcio = base->posixc->StdCIOBase;
    return TRUE;
}

ADD2INITLIB(remember_bases, 0);
