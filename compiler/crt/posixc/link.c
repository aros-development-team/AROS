/*
    Copyright (C) 2004-2026, The AROS Development Team. All rights reserved.

    POSIX.1-2008 function link().
*/

#include <proto/exec.h>
#include <proto/dos.h>
#include <dos/dos.h>
#include <dos/dosextens.h>
#include <errno.h>
#include <string.h>

#include "__upath.h"

/*****************************************************************************

    NAME */

#include <unistd.h>

        int link(

/*  SYNOPSIS */
        const char *oldpath,
        const char *newpath)

/*  FUNCTION
        Create a new name, newpath, for the existing file oldpath.

    INPUTS
        oldpath - the existing file.
        newpath - the name of the new link.

    RESULT
        0 on success, -1 on error with errno set.

    NOTES
        A hard link is made with MakeLink(). A directory cannot be linked,
        and a file system without hard links fails with EPERM, as on Linux.
        A newpath on another volume than oldpath fails with EXDEV.

    EXAMPLE

    BUGS

    SEE ALSO

    INTERNALS

******************************************************************************/
{
    BPTR lock;
    struct FileInfoBlock *fib;
    LONG ioerr = 0;
    int retval = -1;

    if (!oldpath || !newpath)
    {
        errno = EFAULT;
        return -1;
    }

    /* The translated name lives in a buffer the next translation reuses */
    if ((oldpath = __path_u2a(oldpath)) == NULL)
        return -1;
    lock = Lock((STRPTR)oldpath, SHARED_LOCK);
    if (lock == BNULL)
    {
        errno = __stdc_ioerr2errno(IoErr());
        return -1;
    }

    if ((fib = AllocDosObject(DOS_FIB, NULL)) == NULL)
        ioerr = ERROR_NO_FREE_STORE;
    else
    {
        if (!Examine(lock, fib))
            ioerr = IoErr();
        else if (fib->fib_DirEntryType > 0)
        {
            FreeDosObject(DOS_FIB, fib);
            UnLock(lock);
            errno = EPERM;
            return -1;
        }
        FreeDosObject(DOS_FIB, fib);
    }

    if (!ioerr)
    {
        const char *apath = __path_u2a(newpath);
        char *dir;
        size_t len;

        if (apath == NULL)
        {
            UnLock(lock);
            return -1;
        }

        /* MakeLink() hands the lock to the handler of newpath, which can
         * only use a lock of its own volume: compare the volumes first */
        len = PathPart((STRPTR)apath) - (STRPTR)apath;
        if ((dir = AllocVec(len + 1, MEMF_ANY)) == NULL)
            ioerr = ERROR_NO_FREE_STORE;
        else
        {
            BPTR dirlock;

            memcpy(dir, apath, len);
            dir[len] = '\0';
            dirlock = Lock(dir, SHARED_LOCK);
            FreeVec(dir);
            if (dirlock == BNULL)
                ioerr = IoErr();
            else
            {
                BOOL same = SameDevice(lock, dirlock);

                UnLock(dirlock);
                if (!same)
                {
                    UnLock(lock);
                    errno = EXDEV;
                    return -1;
                }
                if (MakeLink((STRPTR)apath, (SIPTR)lock, FALSE))
                    retval = 0;
                else
                    ioerr = IoErr();
            }
        }
    }
    UnLock(lock);

    if (ioerr == ERROR_ACTION_NOT_KNOWN || ioerr == ERROR_NOT_IMPLEMENTED)
        errno = EPERM;
    else if (ioerr)
        errno = __stdc_ioerr2errno(ioerr);
    return retval;
} /* link */

