/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    Desc: shared steps of utimes(), utimensat() and futimens()
*/

#include <dos/dos.h>
#include <exec/memory.h>
#include <proto/dos.h>
#include <proto/exec.h>

#include <errno.h>
#include <fcntl.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>

#include "__fdesc.h"
#include "__posixc_time.h"
#include "__utimens.h"

#define NSEC_PER_TICK (1000000000L / TICKS_PER_SECOND)

static int valid_nsec(const struct timespec *ts)
{
    return ts->tv_nsec == UTIME_NOW || ts->tv_nsec == UTIME_OMIT
        || (ts->tv_nsec >= 0 && ts->tv_nsec < 1000000000L);
}

int __utimens_date(const struct timespec times[2], struct DateStamp *ds)
{
    long long local;

    if (times == NULL)
    {
        DateStamp(ds);
        return 1;
    }
    if (!valid_nsec(&times[0]) || !valid_nsec(&times[1]))
    {
        errno = EINVAL;
        return -1;
    }
    if (times[1].tv_nsec == UTIME_OMIT)
        return 0;
    if (times[1].tv_nsec == UTIME_NOW)
    {
        DateStamp(ds);
        return 1;
    }

    /* The inverse of __stat(): DOS dates count local time from 1978. */
    local = (long long)times[1].tv_sec - OFFSET_FROM_1970
          - (long long)__stdc_gmtoffset() * 60;
    if (local < 0 || local / (60*60*24) > 0x7fffffffLL)
    {
        errno = EINVAL;
        return -1;
    }
    ds->ds_Days   = (LONG)(local / (60*60*24));
    ds->ds_Minute = (LONG)((local / 60) % (60*24));
    ds->ds_Tick   = (LONG)((local % 60) * TICKS_PER_SECOND
                  + times[1].tv_nsec / NSEC_PER_TICK);
    return 1;
}

int __utimens_set(const char *apath, const struct DateStamp *ds, int follow)
{
    const char *target = apath;
    STRPTR resolved = NULL;
    BPTR lock = BNULL;
    ULONG size = 256;
    int result = -1;

    if (follow)
    {
        /* Lock follows soft links; its name is the object whose date
           changes. An exclusively locked file is set by its own name. */
        lock = Lock((CONST_STRPTR)apath, SHARED_LOCK);
        if (lock == BNULL && IoErr() != ERROR_OBJECT_IN_USE)
        {
            errno = __stdc_ioerr2errno(IoErr());
            return -1;
        }
        while (lock != BNULL)
        {
            resolved = AllocVec(size, MEMF_ANY);
            if (resolved == NULL)
            {
                errno = ENOMEM;
                goto out;
            }
            if (NameFromLock(lock, resolved, size))
            {
                target = (const char *)resolved;
                break;
            }
            FreeVec(resolved);
            resolved = NULL;
            if (IoErr() != ERROR_LINE_TOO_LONG || size >= 65536)
            {
                errno = __stdc_ioerr2errno(IoErr());
                goto out;
            }
            size *= 2;
        }
        if (lock != BNULL)
        {
            UnLock(lock);
            lock = BNULL;
        }
    }

    if (SetFileDate((CONST_STRPTR)target, (struct DateStamp *)ds))
        result = 0;
    else
        errno = __stdc_ioerr2errno(IoErr());

out:
    if (lock != BNULL)
        UnLock(lock);
    if (resolved != NULL)
        FreeVec(resolved);
    return result;
}

int __utimens_defer(const char *file, const struct DateStamp *ds)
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
