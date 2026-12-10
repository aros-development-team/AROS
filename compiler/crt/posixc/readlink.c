/*
    Copyright (C) 1995-2026, The AROS Development Team. All rights reserved.

    POSIX.1-2008 function readlink().
*/

#include <aros/debug.h>

#include <proto/exec.h>
#include <proto/dos.h>

#include <errno.h>
#include <string.h>

#include "__posixc_intbase.h"
#include "__upath.h"

/* Largest link target read for conversion to a Unix path */
#define UPATH_LINK_MAX 65536

/*
 * In Unix path mode read the whole target, convert it to a Unix path and
 * only then cut it to bufsize: cutting first would convert a truncated
 * AmigaDOS path. Returns the ReadLink() result for the buffer.
 */
static ssize_t readlink_upath(struct DevProc *dvp, const char *path,
                              char *buf, size_t bufsize)
{
    size_t size = bufsize < 256 ? 256 : bufsize + 1;

    for (;;)
    {
        char *tmp = AllocVec(size, MEMF_ANY);
        ssize_t res;

        if (tmp == NULL)
        {
            SetIoErr(ERROR_NO_FREE_STORE);
            return -1;
        }
        res = ReadLink(dvp->dvp_Port, dvp->dvp_Lock, (STRPTR)path, tmp, size);
        /* -2 or a result that fills the buffer: the target may be longer */
        if ((res == -2 || (res > 0 && (size_t)res >= size))
            && size < UPATH_LINK_MAX)
        {
            FreeVec(tmp);
            size *= 2;
            continue;
        }
        if (res > 0 && (size_t)res < size)
        {
            const char *upath;

            tmp[res] = '\0';
            upath = __path_a2u(tmp);
            if (upath == NULL)
            {
                SetIoErr(ERROR_NO_FREE_STORE);
                res = -1;
            }
            else
            {
                res = strnlen(upath, bufsize);
                memcpy(buf, upath, res);
            }
        }
        else if (res == -2 || res > 0)
        {
            SetIoErr(ERROR_LINE_TOO_LONG);
            res = -1;
        }
        FreeVec(tmp);
        return res;
    }
}

/*****************************************************************************

    NAME */
#include <unistd.h>

        ssize_t readlink(

/*  SYNOPSIS */
        const char *path,
        char       *buf,
        size_t      bufsize)

/*  FUNCTION
        Places the contents of a symbolic link in a buffer of given size. No NUL
        char is appended to the buffer.

    INPUTS
        path    - the path to the symbolic link
        buf     - pointer to the buffer where to store the symbolic link content
        bufsize - the size of the buffer in bytes

    RESULT
        The call returns the count of characters placed in the buffer if it
        succeeds, or a -1 if an error occurs, placing the error code in the
        global variable errno.
*/
{
    struct PosixCIntBase *PosixCBase =
        (struct PosixCIntBase *)__aros_getbase_PosixCBase();
    ssize_t          res = -1;
    struct DevProc   *dvp = NULL;
    LONG             error;
    struct Process   *me = (struct Process *)FindTask(NULL);

    /* check for empty path before potential conversion from "." to "" */
    if (PosixCBase->doupath && path && *path == '\0')
    {
        errno = ENOENT;
        return res;
    }

    path = __path_u2a(path);
    if (path == NULL)
        return res;

    dvp = GetDeviceProc(path, NULL);
    if (dvp == NULL)
    {
        errno = __stdc_ioerr2errno(IoErr());
        return res;
    }

    if (PosixCBase->doupath)
        res = readlink_upath(dvp, path, buf, bufsize);
    else
        res = ReadLink(dvp->dvp_Port, dvp->dvp_Lock, path, buf, bufsize);
    if (res == 0) {
        /* Filesystems that don't implement ACTION_READ_LINK (e.g. FAT)
           answer it with DOSFALSE (0). POSIX readlink() must fail with
           EINVAL on a non-symlink, so treat a 0 result as that error. */
        FreeDeviceProc(dvp);
        errno = EINVAL;
        return -1;
    }
    if (res == -1) {
        error = IoErr();
    } else {
        if (res == -2)
            res = bufsize;
        error = me->pr_Result2 = 0;
    }

    FreeDeviceProc(dvp);

    if (error)
        errno = __stdc_ioerr2errno(error);

    return res;
}
