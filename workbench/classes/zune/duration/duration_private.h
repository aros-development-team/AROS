#ifndef DURATION_PRIVATE_H
#define DURATION_PRIVATE_H

/*
    Copyright (C) 2026, Andy Rexx. All rights reserved.
*/

#include <libraries/mui.h>

#define DURATION_MAX 2147483647L
#define DURATION_BUFSIZE 15

struct Duration_DATA
{
    LONG value;
    LONG defvalue;
    char buf[DURATION_BUFSIZE];
};

#endif /* DURATION_PRIVATE_H */
