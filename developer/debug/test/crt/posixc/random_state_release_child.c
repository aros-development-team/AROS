/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    Allocate random state and let randomhold.library retain this posixc base.
*/

#define _GNU_SOURCE
#include <proto/exec.h>
#include <unistd.h>
#include <stdio.h>
#include <stdlib.h>

int main(int argc, char **argv)
{
    struct Library *lib;
    long value = random();

    if (access(argc > 1 ? "/SYS/C" : "/SYS", F_OK) != 0)
        return 20;

    lib = OpenLibrary((CONST_STRPTR)"PROGDIR:Libs/randomhold.library", 0);
    if (!lib)
    {
        printf("random_state_release_child: randomhold.library did not open\n");
        return 20;
    }
    CloseLibrary(lib);

    return value >= 0 ? 0 : 20;
}
