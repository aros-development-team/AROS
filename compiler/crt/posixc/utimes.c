/*
    Copyright (C) 1995-2026, The AROS Development Team. All rights reserved.

    POSIX.1-2008 utimes() function
*/

#include <dos/dos.h>
#include <proto/dos.h>

#include <errno.h>

#include "__upath.h"
#include <exec/memory.h>
#include <proto/exec.h>
#include <fcntl.h>
#include <string.h>
#include <strings.h>

#include "__fdesc.h"

static int __utimes_defer(const char *file, const struct DateStamp *ds);

/*****************************************************************************

    NAME */
#include <sys/time.h>

        int utimes(
/*  SYNOPSIS */

        const char *file,
        const struct timeval tvp[2])

/*  FUNCTION
        Change last access and last modification time of the given file to
        times specified in tvp array. If tvp is NULL, the current time will be
        used instead.

    INPUTS
        filename - Name of the file
        buf - Pointer to an array of two timeval structures. First structure
                specifies the last access time, second specifies the last
                modification time

    RESULT
        0 on success and -1 on error. If an error occurred, the global
        variable errno is set.

    NOTES
        The timeval structure has microsecond resolution, but in reality
        this function has time resolution of 1 tick.

    EXAMPLE

    BUGS
        Since AROS has no notion of last access time, it's silently ignored
        and only modification time of the file is set.

    SEE ALSO
        utime()

    INTERNALS

******************************************************************************/
{
    struct DateStamp ds;
    int deferred;

    if (!file) /*safety check */
    {
        errno = EFAULT;
        return -1;
    }

    file = __path_u2a(file);
    if (!file)
        return -1;

    if(tvp != NULL)
    {
        ULONG t = (ULONG)tvp[1].tv_sec - 2922 * 1440 * 60;

        ds.ds_Days   = t / (60*60*24);
        ds.ds_Minute = (t / 60) % (60*24);
        ds.ds_Tick   = (t % 60) * TICKS_PER_SECOND;
    }
    else
        DateStamp(&ds);

    deferred = __utimes_defer(file, &ds);

    if (SetFileDate(file, &ds) || deferred > 0)
        return 0;
    else
        errno = __stdc_ioerr2errno(IoErr());

    return -1;
}

/* DOS gives a written file the date of its close. Where this program has
   the file open for writing, leave the date with the open file for close()
   to set again. Returns the number of open files found. */
static int __utimes_defer(const char *file, const struct DateStamp *ds)
{
    const int namesize = 1024;
    int fd, slots, found = 0;
    char *name1, *name2;
    BPTR lock;

    lock = Lock(file, SHARED_LOCK);
    if (lock == BNULL)
        return 0;

    name1 = AllocVec(2 * namesize, MEMF_ANY);
    name2 = name1 + namesize;
    if (name1 != NULL && NameFromLock(lock, name1, namesize))
    {
        slots = __getfdslots();
        for (fd = 0; fd < slots; fd++)
        {
            fdesc *desc = __getfdesc(fd);
            fcb *fcb;

            if (desc == NULL)
                continue;
            fcb = desc->fcb;
            if ((fcb->privflags & _FCB_ISDIR)
                || !(fcb->flags & (O_WRONLY | O_RDWR)))
                continue;
            if (!NameFromFH(fcb->handle, name2, namesize)
                || stricmp(name1, name2) != 0)
                continue;

            if (fcb->closedate == NULL)
                fcb->closedate = AllocVec(sizeof(struct DateStamp), MEMF_ANY);
            if (fcb->closedate != NULL)
            {
                *fcb->closedate = *ds;
                found++;
            }
        }
    }
    FreeVec(name1);
    UnLock(lock);

    return found;
}
