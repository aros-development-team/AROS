/*
    Copyright (C) 2023-2026, The AROS Development Team. All rights reserved.
*/

#include <proto/dos.h>
#include <dos/dos.h>

#include <errno.h>
#include <time.h>

#include "__fdesc.h"

/*****************************************************************************

    NAME */
#include <sys/select.h>
#include <stdarg.h>

        int select(

/*  SYNOPSIS */
        int nfds,
		fd_set *restrict readfds,
        fd_set *restrict writefds,
		fd_set *restrict exceptfds,
        struct timeval *restrict timeout)

/*  FUNCTION

    INPUTS

    RESULT

    NOTES

    EXAMPLE

    BUGS

    SEE ALSO

    INTERNALS

******************************************************************************/
{
    int fd, ready = 0, waitfd = -1;

    if (nfds < 0 || nfds > FD_SETSIZE)
    {
        errno = EINVAL;
        return -1;
    }

    /*
        Files are always ready. A descriptor of another subsystem (a socket
        selected without the network link library) is reported ready as
        well, so that the caller's read or write gives the answer. Only an
        interactive stream that is read can make the caller wait.
    */
    for (fd = 0; fd < nfds; fd++)
    {
        fdesc *desc;
        int rd = readfds && FD_ISSET(fd, readfds);
        int wr = writefds && FD_ISSET(fd, writefds);

        if (exceptfds && FD_ISSET(fd, exceptfds))
            FD_CLR(fd, exceptfds);
        if (!rd && !wr)
            continue;

        desc = __getfdesc(fd);
        if (desc == NULL && __getfdhooks(fd, NULL) == NULL)
        {
            errno = EBADF;
            return -1;
        }

        if (wr)
            ready++;
        if (rd)
        {
            if (desc != NULL && !(desc->fcb->privflags & _FCB_ISDIR)
                && IsInteractive(desc->fcb->handle))
            {
                if (waitfd < 0)
                    waitfd = fd;
                else
                    ready++;        /* only one stream is waited for */
            }
            else
                ready++;
        }
    }

    if (waitfd >= 0)
    {
        fdesc *desc = __getfdesc(waitfd);
        BOOL got = FALSE;

        if (ready > 0)
            got = WaitForChar(desc->fcb->handle, 0);
        else if (timeout != NULL)
        {
            /* WaitForChar() takes microseconds in a LONG */
            long long left = (long long)timeout->tv_sec * 1000000 + timeout->tv_usec;

            do
            {
                LONG chunk = left > 1000000 ? 1000000 : (LONG)left;

                got = WaitForChar(desc->fcb->handle, chunk);
                left -= chunk;
            } while (!got && left > 0);
        }
        else
        {
            while (!(got = WaitForChar(desc->fcb->handle, 1000000)))
                ;
        }

        if (got)
            ready++;
        else
            FD_CLR(waitfd, readfds);
    }
    else if (ready == 0 && timeout != NULL)
    {
        /* Nothing to wait for but the time */
        struct timespec ts;

        ts.tv_sec = timeout->tv_sec;
        ts.tv_nsec = timeout->tv_usec * 1000;
        nanosleep(&ts, NULL);
    }

    return ready;
}
