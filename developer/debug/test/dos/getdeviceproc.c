/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    Desc: GetDeviceProc() for a path with just the one target: a second call
          has to end the iteration.
*/

#include <stdio.h>
#include <proto/exec.h>
#include <proto/dos.h>

static int failures;

static void check(const char *what, CONST_STRPTR name)
{
    struct DevProc *dvp = GetDeviceProc(name, NULL);
    BOOL ok;

    if (dvp == NULL)
    {
        failures++;
        PrintFault(IoErr(), (STRPTR)what);
        return;
    }

    /* this frees the entry if there are no more of them */
    dvp = GetDeviceProc(name, dvp);
    ok = (dvp == NULL && IoErr() == ERROR_NO_MORE_ENTRIES);
    if (dvp != NULL)
        FreeDeviceProc(dvp);

    if (!ok)
        failures++;
    printf("  %s  %s\n", ok ? "ok  " : "FAIL", what);
}

int main(void)
{
    BPTR olddir;

    check("volume", "SYS:file");
    check("current directory", "file");

    /* without a lock the path is on the boot volume, and there's no
     * device node in the result */
    olddir = CurrentDir(BNULL);
    check("current directory without a lock", "file");
    CurrentDir(olddir);

    printf("%d failure(s)\n", failures);

    return failures ? RETURN_ERROR : RETURN_OK;
}
