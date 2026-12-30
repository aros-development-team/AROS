/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    A console opened with AUTO and WAIT gets its window with the first output.
    If nothing is written, there is no window that the user could close, so the
    console has to end when its last file handle is closed.

    The handler process keeps a lock on the directory it was started from. The
    test opens and closes such a console from its own drawer and then checks
    that the drawer is no longer in use.
*/

#include <dos/dos.h>
#include <proto/dos.h>
#include <proto/exec.h>

#include <stdio.h>

int main(void)
{
    char drawer[40];
    BPTR lock, old, console;
    int i;

    snprintf(drawer, sizeof(drawer), "T:consoleautowait-%lx", (unsigned long)(IPTR)FindTask(NULL));
    if (!(lock = CreateDir((STRPTR)drawer)))
    {
        printf("FAIL: cannot create %s\n", drawer);
        return RETURN_FAIL;
    }
    ChangeMode(CHANGE_LOCK, lock, SHARED_LOCK);

    old = CurrentDir(lock);
    console = Open("CON:////consoleautowait/CLOSE/AUTO/WAIT", MODE_OLDFILE);
    if (console)
        Close(console);
    CurrentDir(old);
    UnLock(lock);

    /* The handler ends asynchronously. Allow 5 seconds. */
    lock = BNULL;
    for (i = 0; i < 50 && !(lock = Lock((STRPTR)drawer, EXCLUSIVE_LOCK)); i++)
        Delay(5);
    if (lock)
        UnLock(lock);
    if (!DeleteFile((STRPTR)drawer))
        printf("cannot remove %s\n", drawer);

    if (!console)
    {
        printf("FAIL: cannot open the console\n");
        return RETURN_FAIL;
    }
    printf("%s: the console without a window %s\n", lock ? "PASS" : "FAIL",
           lock ? "has ended" : "is still running");
    return lock ? RETURN_OK : RETURN_ERROR;
}
