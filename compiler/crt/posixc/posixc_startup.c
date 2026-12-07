/*
    Copyright (C) 2010-2026, The AROS Development Team. All rights reserved.

    Additional startup code for posixc.library that is executed during
    init of a program that uses the library.
    This file is thus not part of posixc.library but is used by the
    startup section in posixc.conf
*/

#include <aros/symbolsets.h>
#include <proto/stdc.h>
#include <proto/stdcio.h>
#include <proto/posixc.h>

/* The task base may outlive this program when a library retains it.
   Save the previous bindings in the program, including for nested runs. */
static struct PosixCBase *program_posixc;
static struct StdCBase *previous_stdc;
static struct StdCIOBase *previous_stdcio;

static int __posixc_startup(void)
{
    struct PosixCBase *PosixCBase = __aros_getbase_PosixCBase();

    program_posixc = PosixCBase;
    previous_stdc = PosixCBase->StdCBase;
    previous_stdcio = PosixCBase->StdCIOBase;
    PosixCBase->StdCBase = __aros_getbase_StdCBase();
    PosixCBase->StdCIOBase = __aros_getbase_StdCIOBase();

    return PosixCBase->StdCBase != NULL
           && PosixCBase->StdCIOBase != NULL;
}

ADD2INIT(__posixc_startup, -50);

/* EXIT runs in reverse order, before the program closes its libraries. */
static void __posixc_shutdown(void)
{
    if (program_posixc)
    {
        program_posixc->StdCBase = previous_stdc;
        program_posixc->StdCIOBase = previous_stdcio;
        program_posixc = NULL;
    }
}

ADD2EXIT(__posixc_shutdown, -50);
