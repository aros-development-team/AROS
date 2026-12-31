/*
    Copyright (C) 2027, The AROS Development Team. All rights reserved.

    Test: the results of ReadLink().

    FILE is an object that is no link. LINK is a soft link, and TARGET what
    ReadLink() has to return for it. Give full paths. For a CD:

        readlink CD0:file CD0:link "VOLUME:file"
*/

#include <dos/dos.h>
#include <dos/dosextens.h>
#include <proto/dos.h>

#include <string.h>

#define GUARD 0x55

static int failures;

static void check(const char *what, CONST_STRPTR name, ULONG size, LONG expected,
                  CONST_STRPTR target)
{
    static UBYTE buffer[300];
    struct DevProc *dvp = GetDeviceProc(name, NULL);
    LONG result, ioerr, i;
    BOOL ok;

    if (!dvp)
    {
        PrintFault(IoErr(), name);
        failures++;
        return;
    }

    memset(buffer, GUARD, sizeof(buffer));
    SetIoErr(0);
    result = ReadLink(dvp->dvp_Port, dvp->dvp_Lock, name, (STRPTR)buffer, size);
    ioerr = IoErr();
    FreeDeviceProc(dvp);

    /* IoErr() tells more about -1. The code depends on the file system. */
    ok = result == expected && (result != -1 || ioerr != 0);
    if (ok && target)
        ok = !strcmp((const char *)buffer, (const char *)target);
    for (i = size; i < (LONG)sizeof(buffer); i++)
    {
        if (buffer[i] != GUARD)
            ok = FALSE;
    }

    if (!ok)
    {
        buffer[sizeof(buffer) - 1] = 0;
        Printf((CONST_STRPTR)"FAIL: %s: %ld, IoErr() %ld, expected %ld\n", what,
               result, ioerr, expected);
        if (result > 0)
            Printf((CONST_STRPTR)"      the buffer has \"%s\"\n", buffer);
        failures++;
    }
}

int main(void)
{
    enum { ARG_FILE, ARG_LINK, ARG_TARGET, NUM_ARGS };
    IPTR args[NUM_ARGS] = { 0 };
    struct RDArgs *rda = ReadArgs((CONST_STRPTR)"FILE/A,LINK,TARGET", args, NULL);

    if (!rda)
    {
        PrintFault(IoErr(), (CONST_STRPTR)"readlink");
        return RETURN_FAIL;
    }

    check("no link", (CONST_STRPTR)args[ARG_FILE], 256, -1, NULL);
    check("no link, small buffer", (CONST_STRPTR)args[ARG_FILE], 4, -1, NULL);

    if (args[ARG_LINK] && args[ARG_TARGET])
    {
        CONST_STRPTR link = (CONST_STRPTR)args[ARG_LINK], target = (CONST_STRPTR)args[ARG_TARGET];
        LONG length = 0;

        while (target[length])
            length++;

        check("link", link, 256, length, target);
        check("link, exact buffer", link, length + 1, length, target);
        check("link, buffer too small", link, length, -2, NULL);
    }

    FreeArgs(rda);

    if (failures == 0)
        Printf((CONST_STRPTR)"PASS\n");

    return failures ? RETURN_FAIL : RETURN_OK;
}
