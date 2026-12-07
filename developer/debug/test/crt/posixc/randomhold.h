/* Copyright (C) 2026, The AROS Development Team. All rights reserved. */
#ifndef RANDOMHOLD_H
#define RANDOMHOLD_H

#include <exec/libraries.h>
#include <libraries/posixc.h>

struct RandomholdBase
{
    struct Library lib;
    struct PosixCBase *posixc;
    struct StdCBase *stdc;
    struct StdCIOBase *stdcio;
};

#endif
