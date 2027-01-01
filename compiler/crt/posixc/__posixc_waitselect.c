/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.
*/

#include <proto/exec.h>
#include <proto/dos.h>
#include <dos/dos.h>
#include <errno.h>
#include <time.h>

#include "__fdesc.h"

/* Longest single wait, so that the signals are looked at in between */
#define WAIT_STEP 100000    /* microseconds */

/*****************************************************************************

    NAME */
#include <sys/select.h>

        int __posixc_waitselect(

/*  SYNOPSIS */
        int nfds,
        fd_set *restrict readfds,
        fd_set *restrict writefds,
        fd_set *restrict exceptfds,
        struct timeval *restrict timeout,
        ULONG *sigmask)

/*  FUNCTION
        Wait for descriptors of the C library, the way WaitSelect() of
        bsdsocket.library waits for sockets.

        A file or a pipe can always be read and written without delay as far
        as this function can tell, so it is reported ready. Only an
        interactive stream that is to be read can make the caller wait: until
        it has input, until the time is over, or until one of the signals in
        *sigmask arrives.

    INPUTS
        nfds      - the highest descriptor number in the sets plus one.
        readfds   - descriptors to be read from, or NULL. On return it holds
                    those that are ready.
        writefds  - descriptors to be written to, or NULL. Every valid one is
                    ready.
        exceptfds - descriptors to watch for exceptions, or NULL. It is
                    cleared: there are none.
        timeout   - the longest time to wait, or NULL to wait without limit.
        sigmask   - NULL, or the address of a mask of Exec signals that end
                    the wait. On return it holds those that arrived; they are
                    cleared in the task.

    RESULT
        The number of ready descriptors, 0 when the time is over or a signal
        arrived, or -1 with errno set to EINVAL or EBADF.

    NOTES
        Sockets are waited for with WaitSelect(). A descriptor that is not
        one of the C library's is reported ready here, so that the read or
        write on it gives the answer.

        Only one interactive stream is waited for. When several are given,
        the others are reported ready.

    SEE ALSO
        bsdsocket.library/WaitSelect()

******************************************************************************/
{
    int fd, ready = 0, waitfd = -1;
    ULONG wanted = sigmask ? *sigmask : 0;
    ULONG got = 0;

    if (sigmask)
        *sigmask = 0;

    if (nfds < 0 || nfds > FD_SETSIZE)
    {
        errno = EINVAL;
        return -1;
    }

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

    if (waitfd >= 0 || ready == 0)
    {
        fdesc *desc = waitfd >= 0 ? __getfdesc(waitfd) : NULL;
        BOOL input = FALSE;
        BOOL forever = timeout == NULL && ready == 0;
        long long left = 0;

        if (timeout != NULL && ready == 0)
            left = (long long)timeout->tv_sec * 1000000 + timeout->tv_usec;

        for (;;)
        {
            LONG step = (forever || left > WAIT_STEP) ? WAIT_STEP : (LONG)left;

            if (wanted && (got = SetSignal(0, wanted) & wanted) != 0)
                break;

            if (desc != NULL)
            {
                /* WaitForChar() takes microseconds in a LONG */
                input = WaitForChar(desc->fcb->handle, step);
                if (input)
                    break;
            }
            else if (step > 0)
            {
                struct timespec ts;

                ts.tv_sec = 0;
                ts.tv_nsec = step * 1000;
                nanosleep(&ts, NULL);
            }

            if (!forever)
            {
                left -= step;
                if (left <= 0)
                    break;
            }
        }

        if (input)
            ready++;
        else if (waitfd >= 0)
            FD_CLR(waitfd, readfds);

        if (got)
        {
            *sigmask = got;
            if (ready == 0)
                return 0;
        }
    }

    return ready;
}
