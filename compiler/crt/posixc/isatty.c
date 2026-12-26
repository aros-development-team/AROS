/*
    Copyright (C) 1995-2026, The AROS Development Team. All rights reserved.
*/

#include <proto/dos.h>
#include <dos/dos.h>
#include <dos/exall.h>

#include "__fdesc.h"

/*****************************************************************************

    NAME */

#include <unistd.h>

        int isatty(

/*  SYNOPSIS */
        int fd)
        
/*  FUNCTION

    INPUTS

    RESULT

    NOTES

    EXAMPLE

    BUGS

    SEE ALSO

    INTERNALS
        The pipe handler marks its handles interactive, so IsInteractive()
        alone calls a pipe a terminal and programs start pagers and colour
        output into it. A pipe answers ExamineFH() with ST_PIPEFILE; a
        console refuses ExamineFH() or reports another type.

******************************************************************************/
{
    fdesc *desc = __getfdesc(fd);
    struct FileInfoBlock *fib;
    LONG ioerr;
    int tty;

    /* A directory descriptor holds a lock, not a file handle */
    if (!desc || (desc->fcb->privflags & _FCB_ISDIR)
        || !IsInteractive(desc->fcb->handle))
        return 0;

    tty = 1;
    ioerr = IoErr();
    fib = AllocDosObject(DOS_FIB, NULL);
    if (fib)
    {
        if (ExamineFH(desc->fcb->handle, fib)
            && fib->fib_DirEntryType == ST_PIPEFILE)
            tty = 0;
        FreeDosObject(DOS_FIB, fib);
    }
    SetIoErr(ioerr);

    return tty;
}

