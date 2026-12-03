/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    Writes 5 bytes to a pipe and reads up to 64 in another process. The
    read has to return the 5 bytes; before the fix it waited for 59 more.
    The test closes the write end after 4 seconds, which ends such a read,
    so the program always returns and can be run again.
*/

#include <proto/exec.h>
#include <proto/dos.h>
#include <dos/dostags.h>

#include <stdio.h>
#include <string.h>

static BPTR readfh;
static struct Task *parent;
static BYTE donesig = -1;
static char buf[64];
static LONG got;

static void reader(void)
{
    got = Read(readfh, buf, sizeof(buf));
    Signal(parent, 1UL << donesig);
}

int main(void)
{
    BPTR writefh;
    char name[64];
    int i, rc = RETURN_FAIL;
    BOOL done = FALSE;

    writefh = Open("PIPE:*", MODE_NEWFILE);
    if (!writefh || !NameFromFH(writefh, name, sizeof(name)))
    {
        printf("SETUP FAILED: cannot open PIPE:* (error %ld)\n", (long)IoErr());
        if (writefh)
            Close(writefh);
        return RETURN_FAIL;
    }
    readfh = Open(name, MODE_OLDFILE);
    donesig = AllocSignal(-1);
    parent = FindTask(NULL);
    if (!readfh || donesig == -1)
    {
        printf("SETUP FAILED: no read end of %s or no signal\n", name);
        goto out;
    }

    if (Write(writefh, "Hello", 5) != 5)
    {
        printf("SETUP FAILED: write to %s (error %ld)\n", name, (long)IoErr());
        goto out;
    }

    if (!CreateNewProcTags(NP_Entry, (IPTR)reader, NP_Name, (IPTR)"partialread reader",
            TAG_DONE))
    {
        printf("SETUP FAILED: cannot start the reader process\n");
        goto out;
    }

    for (i = 0; i < 200 && !done; i++)
    {
        if (SetSignal(0, 0) & (1UL << donesig))
            done = TRUE;
        else
            Delay(1);
    }

    if (!done)
    {
        printf("FAIL: a read of %d bytes still waits with 5 bytes in the pipe\n",
            (int)sizeof(buf));
        // the end of the writer ends the read; wait for the reader to finish
        Close(writefh);
        writefh = BNULL;
        Wait(1UL << donesig);
    }
    else if (got == 5 && memcmp(buf, "Hello", 5) == 0)
    {
        printf("OK: the read returned the 5 bytes in the pipe\n");
        rc = RETURN_OK;
    }
    else
        printf("FAIL: the read returned %ld\n", (long)got);

out:
    if (writefh)
        Close(writefh);
    if (readfh)
        Close(readfh);
    if (donesig != -1)
        FreeSignal(donesig);
    return rc;
}
