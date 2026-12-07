/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    Allocate random state and let randomhold.library retain this posixc base.
*/

#include <proto/exec.h>
#include <stdio.h>
#include <stdlib.h>

int main(void)
{
    struct Library *lib;
    long value = random();

    lib = OpenLibrary((CONST_STRPTR)"PROGDIR:Libs/randomhold.library", 0);
    if (!lib)
    {
        printf("random_state_release_child: randomhold.library did not open\n");
        return 20;
    }
    CloseLibrary(lib);

    return value >= 0 ? 0 : 20;
}
